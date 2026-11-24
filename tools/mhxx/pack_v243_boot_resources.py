#!/usr/bin/env python3
"""Pack the current v243 boot-resource subset into one ux0-relative ZIP.

This is a deliberately narrow packer for the files that already exist in
``build/native-title-v243``.  It does not stage, convert, decompress, mount or
rebuild anything; every input is already a maintained output or an original
read-only game file.  It is not a game runtime and it never claims that the
result is playable.

Archive layout (extract at the ux0 root, i.e. below ``ux0:/data/mhxx/data``):

    main, sdk, main.npdm                 original ExeFS blobs (top level)
    native/cpu/catalog.mrsc              MRSC v1 store catalog, byte-identical
    native/cpu/members/<sha>.cpu         every unique payload referenced by it
    native/cpu/nativeNX/sa/NX/root.arc   the active 92-byte CPU index only
    native/cpu/nativeNX/serial.srt       original direct-read bytes
    native/cpu/nativeNX/system/app_shader/AppShaderPackage.mfx
                                         original direct-read bytes
    native/media/catalog.bin             MVMC v1 movie catalog, byte-identical
    native/media/clips/<key-sha>/...     movie00 clip.idx/video.h264/audio.aac
    boot-resource.json                   explicit NOT_READY package statement

The title ARCs (``warning_eng.arc`` and ``title_eng.arc``) are inactive in the
CPU manifest and are not packed.  No rendering, GPU texture conversion, menu
audio, movie decoder, MP4, ROMFS image, VPK/ELF or legacy menu replacement is
included.  The produced manifest says ``status: NOT_READY`` and
``playable: false``.

The packer uses the generation manifest as the top-level NSO contract, the CPU
manifest + MRSC rows as the CPU member contract, and the media manifest + MVMC
records as the clip contract.  The two original direct-read ROMFS files are
the only ROMFS bytes taken without a manifest entry, and only at their fixed
whitelist paths; main.npdm is gated separately on the META header.

Output policy: a fresh ``<out>.partial`` is written with ZIP members STORED and
fixed metadata; the finished archive is re-read for CRC, exact member set and
per-member streaming SHA-256 before it is published to ``--out``.  An existing
output or partial is refused.  A failure keeps the partial file (it is never
deleted, retried or overwritten) and does not create the final path.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import stat as stat_module
import struct
import zipfile
from pathlib import Path, PurePosixPath
from typing import NoReturn

EXIT_REFUSED = 90
EXIT_FAILED = 91
CHUNK = 1024 * 1024

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_GAME = REPO_ROOT / "references/repacks/switch_pack/updated"
DEFAULT_GENERATION = REPO_ROOT / "build/native-title-v243/generated/manifest.json"
DEFAULT_CPU = REPO_ROOT / "build/native-title-v243/native-cpu"
DEFAULT_MEDIA = REPO_ROOT / "build/native-title-v243/movie00-media-v2"

INSTALL_ROOT = "ux0:/data/mhxx/data"
BOOT_METADATA = "boot-resource.json"
TOP_LEVEL_NAMES = ("main", "sdk", "main.npdm")
ZIP_ALLOWED_TOP_LEVEL = frozenset((*TOP_LEVEL_NAMES, BOOT_METADATA))
ZIP_ALLOWED_PREFIXES = ("native/cpu/", "native/media/")
ZIP_COMMENT = b"MHGU-Vita v243 boot resources NOT_READY"

NSO_MAGIC = b"NSO0"
NSO_HEADER_BYTES = 0x60
NSO_BUILD_ID_OFFSET = 0x40
NSO_BUILD_ID_BYTES = 0x20
NPDM_MAGIC = b"META"
NPDM_HEADER_BYTES = 0x80

CATALOG_HEADER_BYTES = 16
CATALOG_ROW_BYTES = 128
CPU_KEY_BYTES = 80
CPU_SHA_BYTES = 32
CPU_FLAGS_STAGED = 1
CPU_MAX_ROWS = 16384
CPU_SIZE_MASK = 0x1FFFFFFF
CPU_PROFILES = {
    1: (0x76820D81, 16 * 1024 * 1024, "LMT"),
    2: (0x02358E1A, 64 * 1024 * 1024, "SPK"),
    3: (0x22948394, 16 * 1024 * 1024, "GUI"),
    4: (0x242BB29A, 16 * 1024 * 1024, "GMD"),
}

MEDIA_CATALOG_HEADER_BYTES = 16
MEDIA_CATALOG_RECORD_BYTES = 160
MEDIA_CATALOG_KEY_BYTES = 64
MEDIA_CATALOG_DIR_BYTES = 96
MEDIA_CATALOG_VERSION = 1
MEDIA_CATALOG_COUNT = 1
MEDIA_KEY = b"nativeNX/movie/movie00.mp4"
MEDIA_FILE_NAMES = ("audio.aac", "clip.idx", "video.h264")
MEDIA_COMBINED_ORDER = ("clip.idx", "video.h264", "audio.aac")
MEDIA_DIR_RE = re.compile(r"clips/[0-9a-f]{64}\Z")
SHA256_RE = re.compile(r"[0-9a-f]{64}\Z")


class PackError(Exception):
    def __init__(self, message: str, code: int = EXIT_REFUSED):
        super().__init__(message)
        self.message = message
        self.code = code


def refuse(message: str) -> NoReturn:
    raise PackError(message, EXIT_REFUSED)


def fail(message: str) -> NoReturn:
    raise PackError(message, EXIT_FAILED)


def eprint(message: str) -> None:
    os.write(2, (message + "\n").encode("utf-8", "backslashreplace"))


def display_path(path: Path) -> str:
    try:
        return path.resolve().relative_to(REPO_ROOT).as_posix()
    except (OSError, ValueError):
        return str(path.resolve())


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> tuple[int, str]:
    digest = hashlib.sha256()
    size = 0
    try:
        with path.open("rb") as stream:
            while True:
                block = stream.read(CHUNK)
                if not block:
                    break
                size += len(block)
                digest.update(block)
    except OSError as exc:
        refuse(f"cannot read {path}: {exc}")
    return size, digest.hexdigest()


def regular_file(path: Path, label: str) -> os.stat_result:
    if path.is_symlink():
        refuse(f"{label} is a symlink, refusing: {path}")
    try:
        info = path.stat()
    except OSError as exc:
        refuse(f"{label} cannot be statted: {path}: {exc}")
    if not stat_module.S_ISREG(info.st_mode):
        refuse(f"{label} is not a regular file: {path}")
    return info


def directory(path: Path, label: str) -> None:
    if path.is_symlink():
        refuse(f"{label} is a symlink, refusing: {path}")
    try:
        info = path.stat()
    except OSError as exc:
        refuse(f"{label} cannot be statted: {path}: {exc}")
    if not stat_module.S_ISDIR(info.st_mode):
        refuse(f"{label} is not a directory: {path}")


def read_json(path: Path, label: str) -> tuple[dict, bytes, str]:
    regular_file(path, label)
    try:
        raw = path.read_bytes()
    except OSError as exc:
        refuse(f"cannot read {label} {path}: {exc}")
    try:
        document = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        refuse(f"{label} is not valid UTF-8 JSON: {path}: {exc}")
    if not isinstance(document, dict):
        refuse(f"{label} is not a JSON object: {path}")
    return document, raw, sha256_bytes(raw)


def get_dict(parent: dict, key: str, label: str) -> dict:
    value = parent.get(key)
    if not isinstance(value, dict):
        refuse(f"{label}.{key} is missing or not a JSON object")
    return value


def get_list(parent: dict, key: str, label: str) -> list:
    value = parent.get(key)
    if not isinstance(value, list):
        refuse(f"{label}.{key} is missing or not a JSON array")
    return value


def get_str(parent: dict, key: str, label: str) -> str:
    value = parent.get(key)
    if not isinstance(value, str) or not value:
        refuse(f"{label}.{key} is missing or not a non-empty string")
    return value


def get_int(parent: dict, key: str, label: str, minimum: int | None = None,
            maximum: int | None = None) -> int:
    value = parent.get(key)
    if isinstance(value, bool) or not isinstance(value, int):
        refuse(f"{label}.{key} is missing or not an integer")
    if minimum is not None and value < minimum:
        refuse(f"{label}.{key} is below {minimum}")
    if maximum is not None and value > maximum:
        refuse(f"{label}.{key} is above {maximum}")
    return value


def get_sha(parent: dict, key: str, label: str) -> str:
    value = get_str(parent, key, label)
    if SHA256_RE.fullmatch(value) is None:
        refuse(f"{label}.{key} is not a lowercase SHA-256")
    return value


def require(condition: bool, message: str) -> None:
    if not condition:
        refuse(message)


def read_prefix(path: Path, size: int) -> bytes:
    regular_file(path, "original prefix source")
    try:
        with path.open("rb") as stream:
            data = stream.read(size)
    except OSError as exc:
        refuse(f"cannot read {path}: {exc}")
    if len(data) != size:
        refuse(f"{path} is shorter than {size} bytes")
    return data


def nul_field(field: bytes, label: str) -> bytes:
    nul = field.find(b"\0")
    if nul < 0:
        refuse(f"{label} has no NUL terminator")
    if any(field[nul + 1:]):
        refuse(f"{label} has non-zero bytes after its NUL terminator")
    return field[:nul]


def check_arcname(arcname: str) -> None:
    if not arcname or "\0" in arcname or "\\" in arcname or arcname.startswith("/"):
        refuse(f"unsafe archive member name: {arcname!r}")
    parts = PurePosixPath(arcname).parts
    if not parts or any(part in ("", ".", "..") for part in parts):
        refuse(f"unsafe archive member name: {arcname!r}")
    lowered = arcname.lower()
    if lowered.endswith((".vpk", ".mp4", ".zip", ".elf", ".self", ".velf")):
        refuse(f"forbidden archive member type: {arcname}")
    if lowered == "romfs.bin" or lowered.startswith("romfs/"):
        refuse(f"original ROMFS image/tree is not allowed: {arcname}")
    if arcname in ZIP_ALLOWED_TOP_LEVEL:
        return
    if not arcname.startswith(ZIP_ALLOWED_PREFIXES):
        refuse(f"archive member outside the boot-resource whitelist: {arcname}")


def add_entry(entries: dict[str, dict], arcname: str, source: Path | None,
              size: int, sha256: str) -> None:
    check_arcname(arcname)
    if arcname in entries:
        refuse(f"duplicate archive member name: {arcname}")
    if isinstance(size, bool) or not isinstance(size, int) or size < 0:
        refuse(f"invalid size for {arcname}: {size!r}")
    if SHA256_RE.fullmatch(sha256) is None:
        refuse(f"invalid SHA-256 for {arcname}: {sha256!r}")
    entries[arcname] = {"source": source, "bytes": size, "sha256": sha256}


def build_plan(game: Path, generation: Path, cpu: Path, media: Path) -> dict:
    directory(game, "game root")
    directory(cpu, "CPU root")
    directory(media, "media root")

    generation_doc, generation_raw, generation_sha = read_json(
        generation, "generation manifest")
    modules = get_list(generation_doc, "modules", "generation manifest")
    require(len(modules) == 2, "generation manifest must contain exactly main and sdk")
    module_by_name: dict[str, dict] = {}
    for index, module in enumerate(modules):
        if not isinstance(module, dict):
            refuse(f"generation manifest modules[{index}] is not an object")
        name = get_str(module, "name", f"generation manifest modules[{index}]")
        if name in module_by_name:
            refuse(f"generation manifest repeats module {name}")
        module_by_name[name] = module
    require(set(module_by_name) == {"main", "sdk"},
            f"generation manifest modules are {sorted(module_by_name)}, expected main/sdk")

    top_entries: dict[str, dict] = {}
    top_level: dict[str, dict] = {}
    for name in ("main", "sdk"):
        module = module_by_name[name]
        nso_path = game / "exefs" / name
        info = regular_file(nso_path, f"NSO {name}")
        if info.st_size < NSO_HEADER_BYTES:
            refuse(f"NSO {name} is shorter than its {NSO_HEADER_BYTES}-byte header")
        try:
            with nso_path.open("rb") as stream:
                header = stream.read(NSO_HEADER_BYTES)
        except OSError as exc:
            refuse(f"cannot read NSO {name}: {exc}")
        if len(header) != NSO_HEADER_BYTES or header[:4] != NSO_MAGIC:
            refuse(f"NSO {name} does not start with {NSO_MAGIC!r}")
        actual_build_id = header[NSO_BUILD_ID_OFFSET:
                                NSO_BUILD_ID_OFFSET + NSO_BUILD_ID_BYTES].hex()
        expected_build_id = get_str(
            module, "header_build_id", f"generation manifest module {name}").lower()
        if SHA256_RE.fullmatch(expected_build_id) is None:
            refuse(f"generation manifest {name}.header_build_id is not 64 hex")
        if actual_build_id != expected_build_id:
            refuse(f"NSO {name} header build id {actual_build_id} != manifest "
                   f"{expected_build_id}")
        nso_size, nso_sha = sha256_file(nso_path)
        expected_sha = get_sha(module, "nso_sha256",
                               f"generation manifest module {name}")
        if nso_size != get_int(module, "nso_bytes",
                               f"generation manifest module {name}", minimum=1):
            refuse(f"NSO {name} size {nso_size} != generation manifest nso_bytes")
        if nso_sha != expected_sha:
            refuse(f"NSO {name} SHA-256 {nso_sha} != generation manifest nso_sha256")
        add_entry(top_entries, name, nso_path, nso_size, nso_sha)
        top_level[name] = {
            "path": name,
            "bytes": nso_size,
            "sha256": nso_sha,
            "magic": NSO_MAGIC.decode("ascii"),
            "buildId": actual_build_id,
        }

    npdm_path = game / "exefs" / "main.npdm"
    npdm_info = regular_file(npdm_path, "main.npdm")
    if npdm_info.st_size < NPDM_HEADER_BYTES:
        refuse(f"main.npdm is shorter than its {NPDM_HEADER_BYTES}-byte header")
    npdm_prefix = read_prefix(npdm_path, len(NPDM_MAGIC))
    if npdm_prefix != NPDM_MAGIC:
        refuse(f"main.npdm does not start with {NPDM_MAGIC!r}")
    npdm_size, npdm_sha = sha256_file(npdm_path)
    add_entry(top_entries, "main.npdm", npdm_path, npdm_size, npdm_sha)
    top_level["main.npdm"] = {
        "path": "main.npdm",
        "bytes": npdm_size,
        "sha256": npdm_sha,
        "magic": NPDM_MAGIC.decode("ascii"),
    }

    entries: dict[str, dict] = {}
    for name in TOP_LEVEL_NAMES:
        entries[name] = top_entries[name]

    cpu_doc, cpu_raw, cpu_sha = read_json(cpu / "manifest.json", "CPU manifest")
    if cpu_doc.get("catalogWritten") is not True:
        refuse("CPU manifest does not say catalogWritten=true")
    catalog_doc = get_dict(cpu_doc, "catalog", "CPU manifest")
    if get_str(catalog_doc, "path", "CPU manifest catalog") != "catalog.mrsc":
        refuse("CPU manifest catalog.path is not catalog.mrsc")
    catalog_path = cpu / "catalog.mrsc"
    regular_file(catalog_path, "CPU catalog")
    try:
        catalog_raw = catalog_path.read_bytes()
    except OSError as exc:
        refuse(f"cannot read CPU catalog: {exc}")
    catalog_size = len(catalog_raw)
    catalog_sha = sha256_bytes(catalog_raw)
    if catalog_size != get_int(catalog_doc, "bytes", "CPU manifest catalog",
                               minimum=CATALOG_HEADER_BYTES):
        refuse(f"CPU catalog size {catalog_size} != CPU manifest bytes")
    if catalog_sha != get_sha(catalog_doc, "sha256", "CPU manifest catalog"):
        refuse("CPU catalog SHA-256 != CPU manifest catalog.sha256")
    if get_str(catalog_doc, "format", "CPU manifest catalog") != "MRSC":
        refuse("CPU catalog format is not MRSC")
    if get_int(catalog_doc, "version", "CPU manifest catalog") != 1:
        refuse("CPU catalog version is not 1")
    if get_int(catalog_doc, "recordSize", "CPU manifest catalog") != CATALOG_ROW_BYTES:
        refuse("CPU catalog recordSize is not 128")
    if get_int(catalog_doc, "flags", "CPU manifest catalog") != CPU_FLAGS_STAGED:
        refuse("CPU catalog flags are not STAGED_CPU_DATA (1)")
    expected_rows = get_int(catalog_doc, "count", "CPU manifest catalog",
                            minimum=1, maximum=CPU_MAX_ROWS)
    if catalog_size != CATALOG_HEADER_BYTES + CATALOG_ROW_BYTES * expected_rows:
        refuse(f"CPU catalog is {catalog_size} bytes, header count {expected_rows} "
               f"needs {CATALOG_HEADER_BYTES + CATALOG_ROW_BYTES * expected_rows}")
    if catalog_raw[:4] != b"MRSC":
        refuse("CPU catalog does not start with MRSC")
    magic, version, row_bytes, rows_declared, flags = struct.unpack_from(
        "<4sHHII", catalog_raw, 0)
    if (magic, version, row_bytes, flags) != (
            b"MRSC", 1, CATALOG_ROW_BYTES, CPU_FLAGS_STAGED):
        refuse("CPU catalog header is not MRSC v1 / row 128 / flags 1")
    if rows_declared != expected_rows:
        refuse(f"CPU catalog header count {rows_declared} != manifest count {expected_rows}")

    payloads: dict[str, dict] = {}
    previous_key: bytes | None = None
    row_kinds: set[int] = set()
    row_bytes_total = 0
    for index in range(expected_rows):
        offset = CATALOG_HEADER_BYTES + index * CATALOG_ROW_BYTES
        row = catalog_raw[offset:offset + CATALOG_ROW_BYTES]
        key = row[:CPU_KEY_BYTES]
        digest = row[CPU_KEY_BYTES:CPU_KEY_BYTES + CPU_SHA_BYTES].hex()
        native_bytes = struct.unpack_from("<Q", row, 112)[0]
        kind, row_flags = struct.unpack_from("<II", row, 120)
        type_hash = struct.unpack_from("<I", row, 64)[0]
        size_flags = struct.unpack_from("<I", row, 72)[0]
        profile = CPU_PROFILES.get(kind)
        if profile is None:
            refuse(f"CPU catalog row {index} has unsupported kind {kind}")
        expected_type_hash, max_bytes, kind_name = profile
        if row_flags != 0:
            refuse(f"CPU catalog row {index} row flags are not 0")
        if native_bytes == 0 or native_bytes > max_bytes:
            refuse(f"CPU catalog row {index} nativeBytes {native_bytes} is outside "
                   f"the {kind_name} range")
        if type_hash != expected_type_hash:
            refuse(f"CPU catalog row {index} type hash 0x{type_hash:08x} != "
                   f"0x{expected_type_hash:08x} for {kind_name}")
        if (size_flags & CPU_SIZE_MASK) != native_bytes:
            refuse(f"CPU catalog row {index} sizeFlags declared size "
                   f"{size_flags & CPU_SIZE_MASK} != nativeBytes {native_bytes}")
        if previous_key is not None and key <= previous_key:
            refuse(f"CPU catalog rows are not strictly ascending at row {index}")
        previous_key = key
        row_bytes_total += native_bytes
        existing = payloads.get(digest)
        if existing is None:
            payloads[digest] = {"bytes": native_bytes, "kind": kind}
        elif existing != {"bytes": native_bytes, "kind": kind}:
            refuse(f"CPU catalog reuses SHA-256 {digest} with different metadata")
        row_kinds.add(kind)

    catalog_kinds = catalog_doc.get("kinds")
    if isinstance(catalog_kinds, list) and sorted(row_kinds) != sorted(catalog_kinds):
        refuse("CPU catalog row kinds differ from CPU manifest catalog.kinds")
    total_member_bytes = sum(item["bytes"] for item in payloads.values())
    if "totalBytes" in catalog_doc and get_int(
            catalog_doc, "totalBytes", "CPU manifest catalog") != row_bytes_total:
        refuse("CPU catalog totalBytes != sum of row nativeBytes")
    if "stagedCPUFiles" in cpu_doc and get_int(
            cpu_doc, "stagedCPUFiles", "CPU manifest", minimum=1) != len(payloads):
        refuse("CPU manifest stagedCPUFiles != unique catalog payload count")
    if "stagedCPUBytes" in cpu_doc and get_int(
            cpu_doc, "stagedCPUBytes", "CPU manifest", minimum=1) != total_member_bytes:
        refuse("CPU manifest stagedCPUBytes != unique catalog payload bytes")
    if "uniquePayloadBytes" in catalog_doc and get_int(
            catalog_doc, "uniquePayloadBytes", "CPU manifest catalog") != \
            total_member_bytes:
        refuse("CPU catalog uniquePayloadBytes != sum of unique member bytes")

    members_dir = cpu / "members"
    directory(members_dir, "CPU members")
    expected_member_names = {f"{digest}.cpu" for digest in payloads}
    try:
        with os.scandir(members_dir) as listing:
            member_names = set()
            for item in listing:
                path = Path(item.path)
                if path.is_symlink():
                    refuse(f"CPU member is a symlink: {path}")
                if not item.is_file(follow_symlinks=False):
                    refuse(f"CPU members/ holds a non-regular entry: {path}")
                member_names.add(path.name)
    except OSError as exc:
        refuse(f"cannot scan CPU members: {exc}")
    if member_names != expected_member_names:
        missing = sorted(expected_member_names - member_names)
        extra = sorted(member_names - expected_member_names)
        refuse(f"CPU members/ does not match catalog payloads: "
               f"missing={missing[:5]} extra={extra[:5]}")
    for digest in sorted(payloads):
        member_path = members_dir / f"{digest}.cpu"
        member_size, member_sha = sha256_file(member_path)
        if member_sha != digest:
            refuse(f"CPU member {member_path.name} SHA-256 {member_sha} != filename")
        if member_size != payloads[digest]["bytes"]:
            refuse(f"CPU member {member_path.name} size {member_size} != catalog "
                   f"{payloads[digest]['bytes']}")
        add_entry(entries, f"native/cpu/members/{member_path.name}",
                  member_path, member_size, member_sha)
    add_entry(entries, "native/cpu/catalog.mrsc", catalog_path,
              catalog_size, catalog_sha)

    archives = get_list(cpu_doc, "archives", "CPU manifest")
    archive_by_rel: dict[str, dict] = {}
    for index, archive in enumerate(archives):
        if not isinstance(archive, dict):
            refuse(f"CPU manifest archives[{index}] is not an object")
        rel = get_str(archive, "relativeArc", f"CPU manifest archives[{index}]")
        if rel in archive_by_rel:
            refuse(f"CPU manifest repeats archive {rel}")
        archive_by_rel[rel] = archive
    root_rel = "nativeNX/sa/NX/root.arc"
    root_arc = archive_by_rel.get(root_rel)
    if root_arc is None:
        refuse(f"CPU manifest has no {root_rel}")
    active_archives = [rel for rel, item in archive_by_rel.items()
                       if item.get("active") is True]
    if active_archives != [root_rel]:
        refuse(f"CPU manifest active archives are {active_archives}, expected only "
               f"{root_rel}")
    if root_arc.get("cpuConversionUnitComplete") is not True:
        refuse("root.arc CPU conversion unit is not marked complete")
    active_index = get_dict(root_arc, "activeIndex", "CPU manifest root.arc")
    if get_str(active_index, "path", "CPU active index") != root_rel:
        refuse("CPU active index path is not root.arc")
    if get_int(active_index, "bytes", "CPU active index") != 92:
        refuse("CPU active index is not 92 bytes")
    if active_index.get("indexOnly") is not True:
        refuse("CPU active index is not marked indexOnly")
    if active_index.get("metadataOnly") is not True:
        refuse("CPU active index is not marked metadataOnly")
    root_index_sha = get_sha(active_index, "sha256", "CPU active index")
    root_index_path = cpu / root_rel
    root_index_info = regular_file(root_index_path, "CPU root.arc index")
    if root_index_info.st_size != 92:
        refuse(f"CPU root.arc index is {root_index_info.st_size} bytes, expected 92")
    try:
        root_index = root_index_path.read_bytes()
    except OSError as exc:
        refuse(f"cannot read CPU root.arc index: {exc}")
    if sha256_bytes(root_index) != root_index_sha:
        refuse("CPU root.arc index SHA-256 != manifest activeIndex.sha256")
    original_root_path = game / "romfs" / root_rel
    original_prefix = read_prefix(original_root_path, 92)
    if original_prefix != root_index:
        refuse("CPU root.arc index differs from the original ROMFS first 92 bytes")
    add_entry(entries, f"native/cpu/{root_rel}", root_index_path,
              len(root_index), root_index_sha)

    title_arcs: dict[str, dict] = {}
    for rel in ("nativeNX/eng/arc/warning_eng.arc",
                "nativeNX/eng/arc/title_eng.arc"):
        item = archive_by_rel.get(rel)
        if item is None:
            refuse(f"CPU manifest has no title ARC {rel}")
        if item.get("active") is not False:
            refuse(f"title ARC {rel} is not explicitly inactive")
        title_arcs[rel] = {
            "active": False,
            "status": item.get("status"),
            "reason": item.get("reason"),
        }

    direct_files = (
        ("native/cpu/nativeNX/serial.srt",
         "romfs/nativeNX/serial.srt", b"_CAPCOM_"),
        ("native/cpu/nativeNX/system/app_shader/AppShaderPackage.mfx",
         "romfs/nativeNX/system/app_shader/AppShaderPackage.mfx", b"MFX\0"),
    )
    direct_info = []
    for arcname, relative, magic in direct_files:
        source = game / relative
        info = regular_file(source, f"original direct-read file {relative}")
        if info.st_size < len(magic):
            refuse(f"{relative} is shorter than its {len(magic)}-byte magic")
        if read_prefix(source, len(magic)) != magic:
            refuse(f"{relative} does not start with the expected original magic")
        size, digest = sha256_file(source)
        add_entry(entries, arcname, source, size, digest)
        direct_info.append({
            "path": arcname,
            "source": f"romfs/{relative.removeprefix('romfs/')}",
            "bytes": size,
            "sha256": digest,
        })

    media_doc, media_raw, media_sha = read_json(media / "manifest.json", "media manifest")
    if media_doc.get("schema") != "mhgu-vita-movie-catalog/1":
        refuse("media manifest schema is not mhgu-vita-movie-catalog/1")
    if media_doc.get("status") != "complete":
        refuse("media manifest status is not complete")
    if media_doc.get("scopeComplete") is not True:
        refuse("media manifest scopeComplete is not true")
    if media_doc.get("playable") is not False or media_doc.get("gameComplete") is not False:
        refuse("media manifest is not the expected non-playable movie00 subset")
    if get_int(media_doc, "clipCount", "media manifest") != MEDIA_CATALOG_COUNT:
        refuse("media manifest clipCount is not 1")
    media_catalog_doc = get_dict(media_doc, "catalog", "media manifest")
    if get_str(media_catalog_doc, "file", "media manifest catalog") != "catalog.bin":
        refuse("media manifest catalog.file is not catalog.bin")
    media_catalog_path = media / "catalog.bin"
    regular_file(media_catalog_path, "media catalog")
    try:
        media_catalog_raw = media_catalog_path.read_bytes()
    except OSError as exc:
        refuse(f"cannot read media catalog: {exc}")
    media_catalog_size = len(media_catalog_raw)
    media_catalog_sha = sha256_bytes(media_catalog_raw)
    if media_catalog_size != get_int(media_catalog_doc, "bytes",
                                     "media manifest catalog",
                                     minimum=MEDIA_CATALOG_HEADER_BYTES):
        refuse("media catalog size != media manifest bytes")
    if media_catalog_sha != get_sha(media_catalog_doc, "sha256",
                                    "media manifest catalog"):
        refuse("media catalog SHA-256 != media manifest catalog.sha256")
    if get_int(media_catalog_doc, "count", "media manifest catalog") != MEDIA_CATALOG_COUNT:
        refuse("media catalog count is not 1")
    if get_int(media_catalog_doc, "version", "media manifest catalog") != MEDIA_CATALOG_VERSION:
        refuse("media catalog version is not 1")
    if get_int(media_catalog_doc, "headerBytes", "media manifest catalog") != \
            MEDIA_CATALOG_HEADER_BYTES:
        refuse("media catalog headerBytes is not 16")
    if get_int(media_catalog_doc, "recordBytes", "media manifest catalog") != \
            MEDIA_CATALOG_RECORD_BYTES:
        refuse("media catalog recordBytes is not 160")
    if media_catalog_raw[:4] != b"MVMC":
        refuse("media catalog does not start with MVMC")
    if media_catalog_size != (MEDIA_CATALOG_HEADER_BYTES +
                              MEDIA_CATALOG_RECORD_BYTES * MEDIA_CATALOG_COUNT):
        refuse("media catalog size is not header + one record")
    magic, version, header_bytes, count, record_bytes = struct.unpack_from(
        "<4sHHII", media_catalog_raw, 0)
    if (magic, version, header_bytes, count, record_bytes) != (
            b"MVMC", MEDIA_CATALOG_VERSION, MEDIA_CATALOG_HEADER_BYTES,
            MEDIA_CATALOG_COUNT, MEDIA_CATALOG_RECORD_BYTES):
        refuse("media catalog header is not MVMC v1 / 16 / 1 / 160")
    record = media_catalog_raw[MEDIA_CATALOG_HEADER_BYTES:
                               MEDIA_CATALOG_HEADER_BYTES + MEDIA_CATALOG_RECORD_BYTES]
    key = nul_field(record[:MEDIA_CATALOG_KEY_BYTES], "media catalog key")
    directory_value = nul_field(
        record[MEDIA_CATALOG_KEY_BYTES:
               MEDIA_CATALOG_KEY_BYTES + MEDIA_CATALOG_DIR_BYTES],
        "media catalog directory")
    if key != MEDIA_KEY:
        refuse(f"media catalog key is {key!r}, expected {MEDIA_KEY!r}")
    expected_directory = b"clips/" + hashlib.sha256(key).hexdigest().encode("ascii")
    if directory_value != expected_directory:
        refuse("media catalog directory is not clips/<sha256(key)>")
    if MEDIA_DIR_RE.fullmatch(directory_value.decode("ascii")) is None:
        refuse("media catalog directory shape is not clips/<64 lower hex>")

    clips = get_list(media_doc, "clips", "media manifest")
    if len(clips) != MEDIA_CATALOG_COUNT:
        refuse("media manifest must contain exactly one movie00 clip")
    clip = clips[0]
    if not isinstance(clip, dict):
        refuse("media manifest clips[0] is not an object")
    if get_str(clip, "resourceKey", "media manifest clip") != key.decode("ascii"):
        refuse("media manifest clip resourceKey differs from catalog key")
    if get_str(clip, "directory", "media manifest clip") != directory_value.decode("ascii"):
        refuse("media manifest clip directory differs from catalog record")
    files = get_list(clip, "files", "media manifest clip")
    if len(files) != len(MEDIA_FILE_NAMES):
        refuse("media manifest clip does not list exactly three native files")
    file_by_name: dict[str, dict] = {}
    for index, file_entry in enumerate(files):
        if not isinstance(file_entry, dict):
            refuse(f"media manifest clip.files[{index}] is not an object")
        name = get_str(file_entry, "name", f"media manifest clip.files[{index}]")
        if name in file_by_name:
            refuse(f"media manifest repeats clip file {name}")
        file_by_name[name] = file_entry
    if set(file_by_name) != set(MEDIA_FILE_NAMES):
        refuse(f"media clip files are {sorted(file_by_name)}, expected {MEDIA_FILE_NAMES}")

    clip_dir = media / directory_value.decode("ascii")
    directory(clip_dir, "media clip directory")
    try:
        with os.scandir(clip_dir) as listing:
            actual_files = set()
            for item in listing:
                path = Path(item.path)
                if path.is_symlink():
                    refuse(f"media clip entry is a symlink: {path}")
                if not item.is_file(follow_symlinks=False):
                    refuse(f"media clip directory holds a non-regular entry: {path}")
                actual_files.add(path.name)
    except OSError as exc:
        refuse(f"cannot scan media clip directory: {exc}")
    if actual_files != set(MEDIA_FILE_NAMES):
        refuse(f"media clip directory holds {sorted(actual_files)}, "
               f"expected {sorted(MEDIA_FILE_NAMES)}")

    clip_files_info = []
    clip_copied_bytes = 0
    for name in MEDIA_FILE_NAMES:
        file_doc = file_by_name[name]
        path = clip_dir / name
        size, digest = sha256_file(path)
        if size != get_int(file_doc, "bytes", f"media manifest clip file {name}",
                           minimum=0):
            refuse(f"media clip file {name} size {size} != manifest bytes")
        if digest != get_sha(file_doc, "sha256", f"media manifest clip file {name}"):
            refuse(f"media clip file {name} SHA-256 != manifest sha256")
        arcname = f"native/media/{directory_value.decode('ascii')}/{name}"
        add_entry(entries, arcname, path, size, digest)
        clip_files_info.append({"path": arcname, "name": name,
                                "bytes": size, "sha256": digest})
        clip_copied_bytes += size
    if "copiedBytes" in clip and get_int(clip, "copiedBytes",
                                         "media manifest clip") != clip_copied_bytes:
        refuse("media manifest clip copiedBytes != sum of clip files")
    if "copiedBytes" in media_doc and get_int(media_doc, "copiedBytes",
                                              "media manifest") != clip_copied_bytes:
        refuse("media manifest copiedBytes != sum of clip files")
    combined = hashlib.sha256()
    for name in MEDIA_COMBINED_ORDER:
        try:
            with (clip_dir / name).open("rb") as stream:
                while True:
                    block = stream.read(CHUNK)
                    if not block:
                        break
                    combined.update(block)
        except OSError as exc:
            refuse(f"cannot read media clip file {name}: {exc}")
    if "dataSha256" in media_doc and get_sha(
            media_doc, "dataSha256", "media manifest") != combined.hexdigest():
        refuse("media manifest dataSha256 != concatenated clip files")
    for name in ("indexSha256", "videoSha256", "audioSha256"):
        if name in clip:
            expected_name = {"indexSha256": "clip.idx",
                             "videoSha256": "video.h264",
                             "audioSha256": "audio.aac"}[name]
            if get_sha(clip, name, "media manifest clip") != \
                    file_by_name[expected_name].get("sha256"):
                refuse(f"media manifest clip {name} differs from {expected_name}")
    add_entry(entries, "native/media/catalog.bin", media_catalog_path,
              media_catalog_size, media_catalog_sha)

    resource_bytes = sum(entry["bytes"] for entry in entries.values())
    member_count = len(entries) + 1  # boot-resource.json is added below
    metadata = {
        "schema": "mhgu-vita-boot-resources/1",
        "status": "NOT_READY",
        "playable": False,
        "installRoot": INSTALL_ROOT,
        "readme": (
            "NOT_READY: this ZIP is the v243 boot-resource subset, not a playable "
            "game. The title ARCs are inactive; no rendering, menu audio, movie "
            "playback or GPU texture conversion is included."
        ),
        "notReadyReasons": [
            ("warning_eng.arc and title_eng.arc remain inactive; only the active "
             "92-byte nativeNX/sa/NX/root.arc index is present"),
            ("the CPU members are original CPU bytes; GPU/TEX conversion and "
             "rendering are not implemented"),
            "menu BGM and sound effects are not wired",
            ("the movie catalog/media subtree is offline data only; decoder, "
             "Extractor, A/V output and GXM presentation are pending"),
        ],
        "titleArcsActive": False,
        "rootArcIndexActive": True,
        "renderingSupported": False,
        "menuAudioSupported": False,
        "moviePlaybackSupported": False,
        "gpuTextureConversion": False,
        "memberCount": member_count,
        "resourceBytes": resource_bytes,
        "topLevel": top_level,
        "nativeCpu": {
            "catalog": {
                "path": "native/cpu/catalog.mrsc",
                "bytes": catalog_size,
                "sha256": catalog_sha,
                "format": "MRSC",
                "version": 1,
                "recordBytes": CATALOG_ROW_BYTES,
                "flags": CPU_FLAGS_STAGED,
                "rows": expected_rows,
                "rowBytes": row_bytes_total,
                "uniqueMembers": len(payloads),
                "uniqueMemberBytes": total_member_bytes,
            },
            "rootArcIndex": {
                "path": "native/cpu/nativeNX/sa/NX/root.arc",
                "bytes": len(root_index),
                "sha256": root_index_sha,
                "active": True,
                "indexOnly": True,
                "metadataOnly": True,
                "matchesOriginalRomfsFirst92Bytes": True,
            },
            "directOriginalFiles": direct_info,
            "note": (f"MRSC rows may share one content-addressed payload; the "
                     f"{expected_rows} rows reference {len(payloads)} unique "
                     "members, including CPU bytes from inactive title ARCs, "
                     "but no title ARC index is active."),
        },
        "nativeMedia": {
            "catalog": {
                "path": "native/media/catalog.bin",
                "bytes": media_catalog_size,
                "sha256": media_catalog_sha,
                "format": "MVMC",
                "version": MEDIA_CATALOG_VERSION,
                "headerBytes": MEDIA_CATALOG_HEADER_BYTES,
                "recordBytes": MEDIA_CATALOG_RECORD_BYTES,
                "count": MEDIA_CATALOG_COUNT,
            },
            "clips": [{
                "resourceKey": key.decode("ascii"),
                "directory": f"native/media/{directory_value.decode('ascii')}",
                "files": clip_files_info,
            }],
            "decoder": "pending",
            "playbackSupported": False,
        },
        "titleArcs": title_arcs,
        "excluded": [
            ("original ROMFS image and every ROMFS file except the two fixed "
             "direct-read whitelist files"),
            "legacy replacement menu resources",
            "VPK, SELF, VELF, ELF and other program archives",
            ("media manifest/status sidecars, per-clip status sidecars and MP4 "
             "wrappers (catalog.bin and the three clip files are included)"),
            "inactive ARC index sidecars and all non-catalog CPU members",
        ],
        "gameRoot": display_path(game),
        "inputManifests": {
            "generation": {
                "path": display_path(generation),
                "bytes": len(generation_raw),
                "sha256": generation_sha,
            },
            "cpu": {
                "path": display_path(cpu / "manifest.json"),
                "bytes": len(cpu_raw),
                "sha256": cpu_sha,
            },
            "media": {
                "path": display_path(media / "manifest.json"),
                "bytes": len(media_raw),
                "sha256": media_sha,
            },
        },
        "tool": "tools/mhxx/pack_v243_boot_resources.py",
    }
    metadata_raw = (json.dumps(metadata, ensure_ascii=False, indent=2,
                               sort_keys=True) + "\n").encode("utf-8")
    add_entry(entries, BOOT_METADATA, None, len(metadata_raw),
              sha256_bytes(metadata_raw))

    return {
        "entries": entries,
        "metadata": metadata,
        "metadata_bytes": metadata_raw,
        "member_count": len(entries),
        "payload_bytes": sum(entry["bytes"] for entry in entries.values()),
        "cpu_rows": expected_rows,
        "cpu_members": len(payloads),
        "title_arcs": title_arcs,
        "media_clip": key.decode("ascii"),
    }


def write_bundle(path: Path, plan: dict) -> None:
    try:
        with zipfile.ZipFile(path, "x", compression=zipfile.ZIP_STORED,
                             allowZip64=True) as archive:
            archive.comment = ZIP_COMMENT
            for arcname in sorted(plan["entries"]):
                entry = plan["entries"][arcname]
                info = zipfile.ZipInfo(arcname, date_time=(1980, 1, 1, 0, 0, 0))
                info.compress_type = zipfile.ZIP_STORED
                info.create_system = 3
                info.external_attr = 0o100644 << 16
                source = entry["source"]
                if source is None:
                    archive.writestr(info, plan["metadata_bytes"],
                                     compress_type=zipfile.ZIP_STORED)
                    continue
                try:
                    with source.open("rb") as src, archive.open(info, "w") as dst:
                        while True:
                            block = src.read(CHUNK)
                            if not block:
                                break
                            dst.write(block)
                except OSError as exc:
                    fail(f"cannot write {arcname} into {path}: {exc}")
    except PackError:
        raise
    except (OSError, zipfile.BadZipFile) as exc:
        fail(f"cannot write {path}: {exc}")


def verify_bundle(path: Path, plan: dict) -> tuple[int, str]:
    expected = {name: (entry["sha256"], entry["bytes"])
                for name, entry in plan["entries"].items()}
    total = 0
    try:
        with zipfile.ZipFile(path) as archive:
            bad = archive.testzip()
            if bad is not None:
                fail(f"CRC check failed on {bad}")
            infos = archive.infolist()
            names = [info.filename for info in infos]
            if len(names) != len(expected):
                fail(f"bundle holds {len(names)} members, expected {len(expected)}")
            if len(names) != len(set(names)):
                fail("bundle holds duplicate member names")
            if set(names) != set(expected):
                extra = sorted(set(names) - set(expected))
                missing = sorted(set(expected) - set(names))
                fail(f"bundle member set differs: extra={extra[:5]} "
                     f"missing={missing[:5]}")
            if sorted(name for name in names if "/" not in name) != sorted(
                    ZIP_ALLOWED_TOP_LEVEL):
                fail("bundle top-level member set is not main/sdk/main.npdm/"
                     f"{BOOT_METADATA}")
            for info in infos:
                if info.is_dir():
                    fail(f"bundle member is a directory: {info.filename}")
                if info.compress_type != zipfile.ZIP_STORED:
                    fail(f"bundle member is not STORED: {info.filename}")
                check_arcname(info.filename)
            for name in sorted(expected):
                expected_sha, expected_size = expected[name]
                info = archive.getinfo(name)
                if info.file_size != expected_size:
                    fail(f"{name} inside bundle is {info.file_size} bytes, "
                         f"expected {expected_size}")
                digest = hashlib.sha256()
                size = 0
                try:
                    with archive.open(info, "r") as stream:
                        while True:
                            block = stream.read(CHUNK)
                            if not block:
                                break
                            size += len(block)
                            digest.update(block)
                except (OSError, zipfile.BadZipFile, RuntimeError) as exc:
                    fail(f"cannot re-read {name} from bundle: {exc}")
                if size != expected_size:
                    fail(f"{name} re-read is {size} bytes, expected {expected_size}")
                if digest.hexdigest() != expected_sha:
                    fail(f"{name} SHA-256 inside bundle differs from the source")
                total += size
            try:
                metadata_raw = archive.read(BOOT_METADATA)
            except KeyError as exc:
                fail(f"bundle is missing {BOOT_METADATA}: {exc}")
            if metadata_raw != plan["metadata_bytes"]:
                fail(f"{BOOT_METADATA} inside bundle differs from generated bytes")
            try:
                metadata = json.loads(metadata_raw.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError) as exc:
                fail(f"{BOOT_METADATA} does not parse: {exc}")
            if metadata.get("status") != "NOT_READY":
                fail(f"{BOOT_METADATA} status is not NOT_READY")
            if metadata.get("playable") is not False:
                fail(f"{BOOT_METADATA} playable is not false")
            for key in ("titleArcsActive", "renderingSupported",
                        "menuAudioSupported", "moviePlaybackSupported",
                        "gpuTextureConversion"):
                if metadata.get(key) is not False:
                    fail(f"{BOOT_METADATA} {key} is not false")
            if metadata.get("memberCount") != len(expected):
                fail(f"{BOOT_METADATA} memberCount != archive members")
            if metadata.get("resourceBytes") != total - len(metadata_raw):
                fail(f"{BOOT_METADATA} resourceBytes != archive payload bytes")
            forbidden = sorted(name for name in names
                               if name.lower().endswith((".vpk", ".mp4"))
                               or name.lower() == "romfs.bin"
                               or name.lower().startswith("romfs/"))
            if forbidden:
                fail(f"bundle contains forbidden resource(s): {forbidden[:5]}")
    except PackError:
        raise
    except (OSError, zipfile.BadZipFile, KeyError) as exc:
        fail(f"cannot re-read bundle {path}: {exc}")
    if total != plan["payload_bytes"]:
        fail(f"bundle payload total {total} != planned {plan['payload_bytes']}")
    return sha256_file(path)


def publish(partial: Path, out: Path) -> None:
    if os.path.lexists(out):
        fail(f"refusing to overwrite output that appeared while packing: {out}")
    try:
        os.link(partial, out)
    except FileExistsError:
        fail(f"refusing to overwrite output that appeared while packing: {out}")
    except OSError as exc:
        fail(f"cannot publish {out} from {partial}: {exc}")
    try:
        os.unlink(partial)
    except OSError as exc:
        eprint(f"pack_v243_boot_resources: warning: published {out}, but could not "
               f"remove {partial}: {exc}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Pack the v243 boot-resource subset into a fresh ux0-relative ZIP.")
    parser.add_argument("--game", default=str(DEFAULT_GAME),
                        help="updated/ game root (default: %(default)s)")
    parser.add_argument("--generation", default=str(DEFAULT_GENERATION),
                        help="generated/manifest.json (default: %(default)s)")
    parser.add_argument("--cpu", default=str(DEFAULT_CPU),
                        help="native-cpu/ store root (default: %(default)s)")
    parser.add_argument("--media", default=str(DEFAULT_MEDIA),
                        help="movie00-media-v2/ media root (default: %(default)s)")
    parser.add_argument("--out", required=True,
                        help="output ZIP path; must not exist and must be fresh")
    args = parser.parse_args(argv)

    game = Path(args.game).expanduser().resolve()
    generation = Path(args.generation).expanduser().resolve()
    cpu = Path(args.cpu).expanduser().resolve()
    media = Path(args.media).expanduser().resolve()
    out = Path(args.out).expanduser().resolve()
    partial = out.with_name(out.name + ".partial")
    started = False

    try:
        if os.path.lexists(out):
            refuse(f"refusing to reuse an output zip: {out}")
        if os.path.lexists(partial):
            refuse(f"refusing to reuse a partial zip: {partial}")
        if not out.parent.is_dir():
            refuse(f"output directory not found: {out.parent}")
        plan = build_plan(game, generation, cpu, media)
        started = True
        write_bundle(partial, plan)
        zip_size, zip_sha = verify_bundle(partial, plan)
        publish(partial, out)
        print(f"pack_v243_boot_resources: wrote {out}: {plan['member_count']} members, "
              f"{plan['payload_bytes']} payload bytes, {zip_size} ZIP bytes, "
              f"sha256 {zip_sha}, CPU rows {plan['cpu_rows']}, "
              f"CPU unique members {plan['cpu_members']}, "
              f"media {plan['media_clip']}, status NOT_READY")
        return 0
    except PackError as exc:
        eprint(f"pack_v243_boot_resources: {exc.message}")
        if started and os.path.lexists(partial):
            eprint(f"pack_v243_boot_resources: partial kept: {partial}")
        return exc.code
    except Exception as exc:  # noqa: BLE001 - one-line CLI failure, no retry
        eprint(f"pack_v243_boot_resources: internal error: "
               f"{type(exc).__name__}: {exc}")
        if started and os.path.lexists(partial):
            eprint(f"pack_v243_boot_resources: partial kept: {partial}")
        return EXIT_FAILED


if __name__ == "__main__":
    raise SystemExit(main())
