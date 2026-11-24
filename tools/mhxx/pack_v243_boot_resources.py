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
    native/cpu/nativeNX/eng/arc/warning_eng.arc
    native/cpu/nativeNX/eng/arc/title_eng.arc
                                         original ARC bytes, index inactive
    native/cpu/nativeNX/loc/arc/title.arc
                                         original ARC bytes, whole-container read
    native/cpu/nativeNX/loc/arc/resident.arc
                                         original ARC bytes, 197-member container
                                         read by the original loaders
    native/cpu/nativeNX/sound/bgm/title/bgm_title.stqr
    native/cpu/nativeNX/sound/bgm/title/wav/bgm_title.opus
    native/cpu/nativeNX/sound/bgm/title/wav/bgm_download.opus
                                         original title audio bytes, pinned
    native/title/<sha256(key)>.ttx       title TTX store (--title-textures)
    native/media/catalog.bin             MVMC v1 movie catalog, byte-identical
    native/media/clips/<key-sha>/...     movie00 clip.idx/video.h264/audio.aac
    boot-resource.json                   explicit NOT_READY package statement

Every packed ARC carries a deployment route that is declared by its path, not
read off the CPU manifest ``active`` flag:

    nativeNX/sa/NX/root.arc        host_index          the 92-byte host index
    nativeNX/eng/arc/*.arc         verbatim_container  original container bytes
    nativeNX/loc/arc/title.arc     verbatim_container  original container bytes
    nativeNX/loc/arc/resident.arc  verbatim_container  original container bytes

``"active": false`` therefore only means "no host index is published for this
ARC"; it is NOT read as "its members have no load path", because a verbatim
container gives every member a path through the original loader.  For each
verbatim container the packer checks that agreement: every CPU store row whose
exact raw 80-byte key is a member of a deployed container must also be present
in the deployment entry table as its content-addressed member, and the strict
inflation of that member (``tools/mhxx/arc.py``) must equal the row's SHA-256
and byte count.  A store row that no deployed container and no host index can
account for is refused, so a container and the catalog cannot drift apart
silently.

The two eng title ARCs and loc/arc/title.arc are packed verbatim because the
original loaders read them from the native CPU root on device; the two eng ARCs
stay inactive in the CPU manifest, so this packer does not claim that any title
ARC index is active.  loc/arc/title.arc is packed as a whole container for the
original sound loaders (SBKR/SRQR/STQR/ADPCM), together with the loose STQR and
the two title/battle-download Opus streams it references; no audio is decoded,
staged as WAV, or claimed to play.  With
``--title-textures`` the finished TTX files of ``stage_title_textures.py`` are
packed under ``native/title/`` (device root ``ux0:/data/mhxx/data/native/title``)
after re-deriving the TEX key census from the same two title ARCs.  No
rendering, GPU texture conversion, decoded or staged audio, movie decoder, MP4,
ROMFS image, VPK/ELF or legacy menu replacement is included.  The produced
manifest says ``status: NOT_READY`` and ``playable: false``.

The packer uses the generation manifest as the top-level NSO contract, the CPU
manifest + MRSC rows as the CPU member contract, the media manifest + MVMC
records as the clip contract, and the title ARC TEX table as the texture-key
census contract, which is the exact union of the 23 title ARC TEX keys and the
four single-level resident ARC TEX keys (the ten multi-level resident font atlas
pages stay on the original ARC path and must NOT appear as TTX files).  The nine
original direct-read ROMFS files are the only ROMFS bytes taken without a
manifest entry, and only at their fixed whitelist paths
(the first five by their original magic, the four title audio files by exact
size and SHA-256 because three of them carry no magic);
main.npdm is gated separately on the META header.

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

try:  # package form: python3 -m tools.mhxx.pack_v243_boot_resources
    from . import arc as arc_module
except ImportError:  # direct script form
    import arc as arc_module  # type: ignore[no-redef]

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
ZIP_ALLOWED_PREFIXES = ("native/cpu/", "native/media/", "native/title/")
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
# Type hash, size ceiling and name per MRSC kind.  The GFD/GII profiles are the
# read-only copies of GFD_TYPE_HASH/GFD_MAX_BYTES and GII_TYPE_HASH/GII_MAX_BYTES
# in tools/mhxx/native_cpu_resources.py; that tool stays the single definition.
CPU_PROFILES = {
    1: (0x76820D81, 16 * 1024 * 1024, "LMT"),
    2: (0x02358E1A, 64 * 1024 * 1024, "SPK"),
    3: (0x22948394, 16 * 1024 * 1024, "GUI"),
    4: (0x242BB29A, 16 * 1024 * 1024, "GMD"),
    5: (0x2D462600, 1 * 1024 * 1024, "GFD"),
    6: (0x07F768AF, 1 * 1024 * 1024, "GII"),
}

# Original ARC container header, as the ARC provider reads it (ARC\0/ARCS/ARCC
# plus version 0x11 and a u16 count over an 80-byte entry table).
ARC_MAGICS = (b"ARC\0", b"ARCS", b"ARCC")
ARC_VERSION = 0x11
ARC_HEADER_BYTES = 12
ARC_ENTRY_BYTES = 80
ARC_SIZE_MASK = 0x1FFFFFFF
TITLE_ARC_RELATIVES = ("nativeNX/eng/arc/warning_eng.arc",
                       "nativeNX/eng/arc/title_eng.arc")
# The whole-container read for the original resident set: 197 members,
# 15,895,979 original bytes.  It is packed verbatim like the other three ARCs.
RESIDENT_ARC_RELATIVE = "nativeNX/loc/arc/resident.arc"

# Title audio originals the original loaders read verbatim (docs/formats/
# title-audio-source.md): the whole loc/arc/title.arc container (78 members =
# 70 rSoundSourceADPCM + 2 rSoundBank + 2 rSoundRequest + 1 rSoundStreamRequest
# + quest/otomo/script), the loose STQR that is byte-identical to its member 74,
# and the two Opus streams that STQR names.  The STQR and Opus files carry no
# magic, so their identity is pinned by the exact size and SHA-256 below; the ARC
# gets the same container-header gate as the other ARCs on top of its pin.  The
# third STQR stream (sound\\bgm\\battle\\wav\\bgm_map01_bt) is deliberately not
# packed here; boot does not need it and the packer does not read STQR bodies.
TITLE_AUDIO_ARC_RELATIVE = "nativeNX/loc/arc/title.arc"
# (ARC_ROUTES below references it; it is defined above by name only.)
TITLE_AUDIO_ARC_RELATIVE_PLACEHOLDER = TITLE_AUDIO_ARC_RELATIVE
TITLE_AUDIO_STQR_RELATIVE = "nativeNX/sound/bgm/title/bgm_title.stqr"
TITLE_AUDIO_BGM_TITLE_RELATIVE = "nativeNX/sound/bgm/title/wav/bgm_title.opus"
TITLE_AUDIO_BGM_DOWNLOAD_RELATIVE = "nativeNX/sound/bgm/title/wav/bgm_download.opus"
# Archive member name -> exact original bytes and SHA-256.
DIRECT_READ_IDENTITY = {
    "native/cpu/" + TITLE_AUDIO_ARC_RELATIVE:
        (2021385, "ab8acf08b9580fa21b8e96fe4d764c09313679eb8494b6b2e0489b8e01c115f5"),
    "native/cpu/" + TITLE_AUDIO_STQR_RELATIVE:
        (961, "2ae5cdfc28fbcd8e378e21ddea1db5337c667523c3986db2d3e0f205f32d3028"),
    "native/cpu/" + TITLE_AUDIO_BGM_TITLE_RELATIVE:
        (783768, "ed79aa5d55b5316dfed5b948557d21af9dc4d070d675be20ce37039c4a7190a0"),
    "native/cpu/" + TITLE_AUDIO_BGM_DOWNLOAD_RELATIVE:
        (768888, "0526ce2c130f9f6beb2f82e0f341e7e14b5c3a5bcba85c5fa796dc7a8d2a2a0d"),
    # The original resident container, pinned like the title audio ARC: the whole
    # 15,895,979-byte file goes to the device unchanged for the original loaders.
    "native/cpu/" + RESIDENT_ARC_RELATIVE:
        (15895979, "66b9b2e5cb201bc1cde3ed89a68e515d42dbbd97d8ab8f687a96101725a4261d"),
}
# The four title audio originals only; the resident container shares the pinned
# direct-read mechanism but is not a title audio file.
TITLE_AUDIO_ORIGINAL_PATHS = tuple(
    "native/cpu/" + relative for relative in (
        TITLE_AUDIO_ARC_RELATIVE, TITLE_AUDIO_STQR_RELATIVE,
        TITLE_AUDIO_BGM_TITLE_RELATIVE, TITLE_AUDIO_BGM_DOWNLOAD_RELATIVE))

# Deployment route per ARC path.  The route says how a member is reached; the
# CPU manifest "active" flag only says whether a host index is published, so an
# inactive ARC whose route is verbatim_container still gives every member a load
# path through the original loader.
ARC_ROUTE_HOST_INDEX = "host_index"
ARC_ROUTE_VERBATIM = "verbatim_container"
ARC_ROUTES = {
    "nativeNX/sa/NX/root.arc": ARC_ROUTE_HOST_INDEX,
    TITLE_ARC_RELATIVES[0]: ARC_ROUTE_VERBATIM,
    TITLE_ARC_RELATIVES[1]: ARC_ROUTE_VERBATIM,
    TITLE_AUDIO_ARC_RELATIVE: ARC_ROUTE_VERBATIM,
    RESIDENT_ARC_RELATIVE: ARC_ROUTE_VERBATIM,
}
# Packed in this order; every one of them is gated by check_arc_header and read
# through tools/mhxx/arc.py for the store-row consistency check.
VERBATIM_ARC_RELATIVES = (TITLE_ARC_RELATIVES[0], TITLE_ARC_RELATIVES[1],
                          TITLE_AUDIO_ARC_RELATIVE, RESIDENT_ARC_RELATIVE)
CPU_MEMBER_PREFIX = "native/cpu/members/"

# Title texture store (docs/formats/title-texture-store.md, produced by
# tools/mhxx/stage_title_textures.py).  144-byte little-endian header:
# magic, version, 80-byte raw ARC key, width, height, format, level0Bytes,
# sourceMips, payloadBytes, sha256(payload).
TITLE_TEXTURE_ROOT = "ux0:/data/mhxx/data/native/title"
TITLE_TEXTURE_ZIP_PREFIX = "native/title/"
TITLE_TEXTURE_HEADER = struct.Struct("<4sI80sIIIIII32s")
TITLE_TEXTURE_HEADER_BYTES = TITLE_TEXTURE_HEADER.size
TITLE_TEXTURE_MAGIC = b"TTX\0"
TITLE_TEXTURE_VERSIONS = (1, 2)
TITLE_TEXTURE_FORMATS = (0, 1, 2)  # BC1, BC3, RGBA8
TITLE_TEXTURE_NAME_RE = re.compile(r"[0-9a-f]{64}\.ttx\Z")
TEX_MAGIC = b"TEX\0"
TEX_TYPE_HASH = 0x241F5DEB
TEX_MIPS_MASK = 0x1F
TEX_MAX_MIPS = 15
TEX_MAX_DIMENSION = 1 << 18
TITLE_TEX_UNIQUE = 23
TITLE_TEX_SINGLE = 20
TITLE_TEX_MULTI = TITLE_TEX_UNIQUE - TITLE_TEX_SINGLE
# resident.arc contributes only its single-level TEX members to the TTX store.
# The ten 11-level RGBA8 font atlas pages (GUI\02_common\font\font_festa_NN_HQ)
# stay on the original ARC path: the original rTexture factory reads their
# original Tegra span out of the verbatim container, and their page content is
# written at runtime.  A TTX file for one of them is refused by the census gate.
RESIDENT_TEX_SINGLE = 4
RESIDENT_TEX_MULTI = 10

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


def check_arc_header(relative: str, path: Path, size: int) -> int:
    """Gate the original ARC container header that is actually in the file."""
    header = read_prefix(path, ARC_HEADER_BYTES)
    if header[:4] not in ARC_MAGICS:
        refuse(f"{relative} does not start with one of "
               f"{[magic.decode('ascii') for magic in ARC_MAGICS]}")
    version, count = struct.unpack_from("<HH", header, 4)
    if version != ARC_VERSION:
        refuse(f"{relative} version 0x{version:04x} is not 0x{ARC_VERSION:04x}")
    if count < 1:
        refuse(f"{relative} declares no entries")
    if ARC_HEADER_BYTES + ARC_ENTRY_BYTES * count > size:
        refuse(f"{relative} declares {count} entries whose table does not fit in "
               f"{size} bytes")
    return count


def raw_arc_key(arc: arc_module.Arc, entry: arc_module.ArcEntry) -> bytes:
    """The exact 80 ARC entry bytes, checked field by field against the entry."""
    start = ARC_HEADER_BYTES + entry.index * ARC_ENTRY_BYTES
    key = arc.data[start:start + ARC_ENTRY_BYTES]
    if len(key) != ARC_ENTRY_BYTES:
        refuse(f"{arc.path}: entry {entry.index} raw key is short")
    name, type_hash, compressed, size_flags, offset = arc_module.ENTRY.unpack(key)
    if (name.split(b"\0", 1)[0] != entry.name.encode("ascii", "replace") or
            type_hash != entry.type_hash or compressed != entry.compressed_size or
            size_flags & ARC_SIZE_MASK != entry.declared_size or
            size_flags >> 29 != entry.flags or offset != entry.offset):
        refuse(f"{arc.path}: entry {entry.index} raw key does not match the table")
    return key


def load_arc(game: Path, relative: str, label: str,
             cache: dict[str, arc_module.Arc]) -> arc_module.Arc:
    """Read one original ROMFS ARC once per run: header gate, then strict ARC0.

    The same container is read by the TEX census and by the store-row consistency
    check, so the parsed ARC is cached.  Nothing is ever written back.
    """
    cached = cache.get(relative)
    if cached is not None:
        return cached
    path = game / "romfs" / relative
    info = regular_file(path, f"{label} {relative}")
    declared = check_arc_header(relative, path, info.st_size)
    try:
        arc = arc_module.Arc(path)
        entries = arc.entries
    except arc_module.ArcError as exc:
        refuse(f"{label} {relative} is not a readable ARC0 container: {exc}")
    if len(entries) != declared:
        refuse(f"{label} {relative} header count {declared} != parsed "
               f"{len(entries)}")
    cache[relative] = arc
    return arc


def tex_members(arc: arc_module.Arc, relative: str,
                label: str) -> list[tuple[bytes, int]]:
    """Every ``(raw 80-byte key, source mip count)`` TEX member, in table order."""
    found: list[tuple[bytes, int]] = []
    for entry in arc.entries:
        try:
            data = arc.member_data(entry)
        except arc_module.ArcError as exc:
            refuse(f"{label} {relative} member {entry.index} refused: {exc}")
        if data[:4] != TEX_MAGIC:
            continue
        if entry.type_hash != TEX_TYPE_HASH:
            refuse(f"{label} {relative} member {entry.index} has TEX magic with "
                   f"type hash 0x{entry.type_hash:08x}")
        mips = struct.unpack_from("<I", data, 8)[0] & TEX_MIPS_MASK
        if not 1 <= mips <= TEX_MAX_MIPS:
            refuse(f"{label} {relative} member {entry.index} declares {mips} "
                   "source mips")
        found.append((raw_arc_key(arc, entry), mips))
    return found


def _tex_census(members: list[tuple[bytes, int]], label: str,
                keep: int | None) -> dict[str, int]:
    """SHA-256(raw 80-byte key) -> source mips for the given TEX members.

    ``keep`` selects the mip count to keep (1 = single-level only) or None for
    every TEX member.  A key that appears twice with different mip counts is
    refused.
    """
    census: dict[str, int] = {}
    for key, mips in members:
        if keep is not None and mips != keep:
            continue
        digest = sha256_bytes(key)
        previous = census.get(digest)
        if previous is not None and previous != mips:
            refuse(f"{label} TEX key {digest} appears with two mip counts "
                   f"({previous} and {mips})")
        census[digest] = mips
    return census


def title_texture_census(game: Path,
                         arcs: dict[str, arc_module.Arc] | None = None) -> dict[str, int]:
    """Unique title TEX keys as SHA-256(80-byte ARC key) -> source mip count.

    Same basis as tools/mhxx/stage_title_textures.py: every member of the two
    title ARCs is strict-inflated by tools/mhxx/arc.py and selected by its
    ``TEX\0`` payload magic, and the identity is the exact raw ARC entry key.
    ``arcs`` is the per-run parsed-ARC cache shared with the route check.
    """
    cache = {} if arcs is None else arcs
    census: dict[str, int] = {}
    for relative in TITLE_ARC_RELATIVES:
        members = tex_members(load_arc(game, relative, "title ARC", cache),
                              relative, "title ARC")
        census.update(_tex_census(members, "title ARC", None))
    single = sum(1 for value in census.values() if value == 1)
    if (len(census) != TITLE_TEX_UNIQUE or single != TITLE_TEX_SINGLE or
            len(census) - single != TITLE_TEX_MULTI):
        refuse(f"title ARC TEX census is {len(census)} unique keys "
               f"({single} single-level, {len(census) - single} multi-level), "
               f"expected {TITLE_TEX_UNIQUE} ({TITLE_TEX_SINGLE}+{TITLE_TEX_MULTI})")
    return census


def resident_tex_census(game: Path,
                        arcs: dict[str, arc_module.Arc] | None = None) -> dict[str, int]:
    """Single-level resident TEX keys as SHA-256(80-byte key) -> source mip count.

    Only ``source_mips == 1`` members join the TTX store, on the same basis as
    the title census (strict inflate, ``TEX\0`` payload magic, raw 80-byte key).
    The multi-level members are counted and a changed count is refused, but they
    are deliberately NOT part of the store: the original ``rTexture`` factory
    reads their original Tegra span out of the verbatim container, and the ten
    ``font_festa_NN_HQ`` pages are written at runtime.
    """
    cache = {} if arcs is None else arcs
    relative = RESIDENT_ARC_RELATIVE
    arc = load_arc(game, relative, "resident ARC", cache)
    members = tex_members(arc, relative, "resident ARC")
    census = _tex_census(members, "resident ARC", 1)
    multi = sum(1 for _key, mips in members if mips > 1)
    if len(census) != RESIDENT_TEX_SINGLE or multi != RESIDENT_TEX_MULTI:
        refuse(f"resident ARC TEX census is {len(census)} single-level and {multi} "
               f"multi-level, expected {RESIDENT_TEX_SINGLE} single-level in the "
               f"store and {RESIDENT_TEX_MULTI} multi-level on the original path")
    return census


def read_title_texture(path: Path) -> tuple[dict, int, str, str]:
    """Stream one TTX file once: header fields, total size, payload and file SHA."""
    regular_file(path, "title texture")
    payload_digest = hashlib.sha256()
    file_digest = hashlib.sha256()
    payload_size = 0
    try:
        with path.open("rb") as stream:
            header = stream.read(TITLE_TEXTURE_HEADER_BYTES)
            if len(header) != TITLE_TEXTURE_HEADER_BYTES:
                refuse(f"{path} is shorter than its {TITLE_TEXTURE_HEADER_BYTES}-byte "
                       "header")
            file_digest.update(header)
            while True:
                block = stream.read(CHUNK)
                if not block:
                    break
                payload_size += len(block)
                payload_digest.update(block)
                file_digest.update(block)
    except OSError as exc:
        refuse(f"cannot read title texture {path}: {exc}")
    magic, version, key, width, height, fmt, level0, mips, payload_bytes, sha = \
        TITLE_TEXTURE_HEADER.unpack(header)
    fields = {
        "magic": magic,
        "version": version,
        "key": key,
        "keySha256": sha256_bytes(key),
        "typeHash": struct.unpack_from("<I", key, 64)[0],
        "width": width,
        "height": height,
        "format": fmt,
        "level0Bytes": level0,
        "sourceMips": mips,
        "payloadBytes": payload_bytes,
        "payloadSha256": sha.hex(),
    }
    if payload_size != payload_bytes:
        refuse(f"{path.name} holds {payload_size} payload bytes but declares "
               f"{payload_bytes}; the file is not {TITLE_TEXTURE_HEADER_BYTES} + "
               f"{payload_bytes} bytes")
    return fields, TITLE_TEXTURE_HEADER_BYTES + payload_size, \
        payload_digest.hexdigest(), file_digest.hexdigest()


def tight_level0_bytes(fields: dict) -> int | None:
    """GXM level-0 length implied by width/height/format, or None if unknown."""
    width, height = fields["width"], fields["height"]
    if fields["format"] == 2:
        return width * height * 4
    blocks = ((width + 3) // 4) * ((height + 3) // 4)
    if fields["format"] == 0:
        return blocks * 8
    if fields["format"] == 1:
        return blocks * 16
    return None


def check_title_texture_shape(path: Path, fields: dict) -> None:
    """One TTX header against itself: magic, version, key, shape and level 0."""
    name = path.name
    if fields["magic"] != TITLE_TEXTURE_MAGIC:
        refuse(f"{name} does not start with {TITLE_TEXTURE_MAGIC!r}")
    if fields["version"] not in TITLE_TEXTURE_VERSIONS:
        refuse(f"{name} version {fields['version']} is not 1 or 2")
    if fields["typeHash"] != TEX_TYPE_HASH:
        refuse(f"{name} key type field 0x{fields['typeHash']:08x} is not TEX "
               f"0x{TEX_TYPE_HASH:08x}")
    if fields["keySha256"] != name[:-len(".ttx")]:
        refuse(f"{name} is not named after SHA-256 of its embedded 80-byte key")
    if fields["format"] not in TITLE_TEXTURE_FORMATS:
        refuse(f"{name} format {fields['format']} is not BC1/BC3/RGBA8")
    for label in ("width", "height"):
        value = fields[label]
        if value < 1 or value > TEX_MAX_DIMENSION or value & (value - 1):
            refuse(f"{name} {label} {value} is not a power of two <= "
                   f"{TEX_MAX_DIMENSION}")
    if not 1 <= fields["sourceMips"] <= TEX_MAX_MIPS:
        refuse(f"{name} declares {fields['sourceMips']} source mips")
    expected_level0 = tight_level0_bytes(fields)
    if fields["level0Bytes"] != expected_level0:
        refuse(f"{name} level0Bytes {fields['level0Bytes']} != the {expected_level0} "
               f"bytes its {fields['width']}x{fields['height']} format "
               f"{fields['format']} requires")


def check_title_texture_chain(path: Path, fields: dict, payload_sha: str,
                              census: dict[str, int]) -> None:
    """One TTX payload against the ARC census (title plus resident single-level)
    and its declared version."""
    name = path.name
    width, height, mips = fields["width"], fields["height"], fields["sourceMips"]
    source_mips = census.get(fields["keySha256"])
    if source_mips is None:
        refuse(f"{name} embeds a key that is not in the title/resident ARC TEX "
               f"census")
    if source_mips != mips:
        refuse(f"{name} declares {mips} source mips but the source ARC declares "
               f"{source_mips}")
    if payload_sha != fields["payloadSha256"]:
        refuse(f"{name} payload SHA-256 {payload_sha} != the header "
               f"{fields['payloadSha256']}")
    if fields["version"] == 1:
        if mips != 1:
            refuse(f"{name} is TTX v1 with {mips} source mips; only single-level "
                   "sources are accepted as v1")
        if fields["payloadBytes"] != fields["level0Bytes"]:
            refuse(f"{name} is TTX v1 with payloadBytes != level0Bytes")
        return
    chain = sum(max(1, width >> level) * max(1, height >> level) * 4
                for level in range(mips))
    if fields["format"] != 2 or width != height or mips != width.bit_length():
        refuse(f"{name} is TTX v2 but {width}x{height} format {fields['format']} "
               f"with {mips} levels is not a complete square RGBA8 chain")
    if fields["payloadBytes"] != chain:
        refuse(f"{name} is TTX v2 with payloadBytes {fields['payloadBytes']} != the "
               f"{chain} bytes of its {mips}-level chain")


def add_title_textures(store: Path, census: dict[str, int],
                       entries: dict[str, dict],
                       resident_keys: frozenset[str] = frozenset()) -> dict:
    """Validate the whole TTX store against the census and add native/title/."""
    directory(store, "title texture store")
    try:
        with os.scandir(store) as listing:
            names = set()
            for item in listing:
                path = Path(item.path)
                if path.is_symlink():
                    refuse(f"title texture is a symlink: {path}")
                if not item.is_file(follow_symlinks=False):
                    refuse(f"title texture store holds a non-regular entry: {path}")
                names.add(path.name)
    except OSError as exc:
        refuse(f"cannot scan title texture store: {exc}")
    for name in sorted(names):
        if TITLE_TEXTURE_NAME_RE.fullmatch(name) is None:
            refuse(f"title texture store holds a non-TTX entry: {name}")
    expected = {f"{digest}.ttx" for digest in census}
    if names != expected:
        missing = sorted(expected - names)
        extra = sorted(names - expected)
        refuse(f"title texture store does not match the title/resident ARC TEX "
               f"census ({TITLE_TEX_UNIQUE} title keys + "
               f"{RESIDENT_TEX_SINGLE} resident single-level keys): "
               f"missing={missing[:3]} extra={extra[:3]}")
    versions = dict.fromkeys(TITLE_TEXTURE_VERSIONS, 0)
    single = multi = total_bytes = 0
    for name in sorted(names):
        fields, size, payload_sha, file_sha = read_title_texture(store / name)
        check_title_texture_shape(store / name, fields)
        check_title_texture_chain(store / name, fields, payload_sha, census)
        add_entry(entries, f"{TITLE_TEXTURE_ZIP_PREFIX}{name}", store / name,
                  size, file_sha)
        versions[fields["version"]] += 1
        if fields["sourceMips"] == 1:
            single += 1
        else:
            multi += 1
        total_bytes += size
    return {
        "path": TITLE_TEXTURE_ZIP_PREFIX.rstrip("/"),
        "deviceRoot": TITLE_TEXTURE_ROOT,
        "storeRoot": display_path(store),
        "sourceArcs": ([*TITLE_ARC_RELATIVES, RESIDENT_ARC_RELATIVE]
                       if resident_keys else list(TITLE_ARC_RELATIVES)),
        "files": len(names),
        "bytes": total_bytes,
        "headerBytes": TITLE_TEXTURE_HEADER_BYTES,
        "versions": {str(version): count for version, count in versions.items()},
        "singleLevel": single,
        "fullChain": multi,
        "census": {"uniqueKeys": len(census),
                   "titleArcKeys": TITLE_TEX_UNIQUE,
                   "titleArcSingleLevel": TITLE_TEX_SINGLE,
                   "titleArcMultiLevel": TITLE_TEX_MULTI,
                   "residentSingleLevelKeys": len(resident_keys),
                   "residentMultiLevelKeysExcluded": RESIDENT_TEX_MULTI,
                   "storeSingleLevel": single,
                   "storeFullChain": multi},
        "active": False,
        "note": ("TTX v1 stores level 0 of a single-level source and TTX v2 the "
                 "complete square RGBA8 chain; the store is a preparation layer "
                 "that the original loader probes by exact 80-byte key, and "
                 "neither the title ARC indices nor a GPU load is active. The "
                 f"{len(resident_keys)} resident keys are the single-level "
                 f"resident ARC members only; the {RESIDENT_TEX_MULTI} "
                 "multi-level font atlas pages stay on the original ARC path and "
                 "a TTX file for one of them is refused here."),
    }


def route_of(relative: str) -> str:
    """The declared deployment route of an ARC path, by path and nothing else."""
    return ARC_ROUTES.get(relative, "undeclared")


def check_verbatim_store_rows(game: Path, rows: dict[bytes, dict],
                              entries: dict[str, dict], host_index: bytes | None,
                              arcs: dict[str, arc_module.Arc]) -> dict:
    """Route gate plus store-row consistency for the packed ARCs.

    ``root.arc`` is the host index: its 92 bytes are the published index, and
    every entry it declares must have a CPU store row.  The other packed ARCs are
    verbatim containers: their members are reached by the original loader reading
    the original container bytes, which is why ``"active": false`` in the CPU
    manifest only means "no host index is published" and is never read as "the
    members have no load path".

    For a verbatim container that claim is checked, not asserted: every CPU store
    row whose exact raw 80-byte key is a member of a deployed container must be
    present in the deployment entry table as its content-addressed member, and
    the strict inflation of that member by tools/mhxx/arc.py must equal the row's
    SHA-256 and byte count.  A store row that neither a deployed container nor
    the host index accounts for is refused, so a verbatim container and the
    catalog cannot drift apart unnoticed.
    """
    containers: list[dict] = []
    reached: set[bytes] = set()
    for relative in VERBATIM_ARC_RELATIVES:
        arcname = f"native/cpu/{relative}"
        if entries.get(arcname) is None:
            refuse(f"verbatim container {arcname} is not in the deployment entry "
                   f"table")
        arc = load_arc(game, relative, "verbatim ARC", arcs)
        indexes = []
        for entry in arc.entries:
            row = rows.get(raw_arc_key(arc, entry))
            if row is None:
                continue
            try:
                data = arc.member_data(entry)
            except arc_module.ArcError as exc:
                refuse(f"{relative} member {entry.index} ({entry.name}) does not "
                       f"inflate for CPU store row {row['row']}: {exc}")
            digest = sha256_bytes(data)
            if digest != row["sha256"] or len(data) != row["bytes"]:
                refuse(f"{relative} member {entry.index} ({entry.name}) inflates to "
                       f"{len(data)} bytes SHA-256 {digest}, but CPU store row "
                       f"{row['row']} declares {row['bytes']} bytes SHA-256 "
                       f"{row['sha256']}")
            member_arcname = f"{CPU_MEMBER_PREFIX}{digest}.cpu"
            member = entries.get(member_arcname)
            if (member is None or member["sha256"] != digest or
                    member["bytes"] != row["bytes"]):
                refuse(f"CPU store row {row['row']} ({row['name']}) has no matching "
                       f"{member_arcname} entry of {row['bytes']} bytes in the "
                       f"deployment entry table")
            reached.add(raw_arc_key(arc, entry))
            indexes.append(row["row"])
        containers.append({
            "path": arcname, "source": f"romfs/{relative}",
            "route": ARC_ROUTE_VERBATIM, "manifestActive": False,
            "members": len(arc.entries), "storeRows": len(indexes),
            "storeRowIndexes": sorted(indexes), "rowsMatchPayload": len(indexes),
            "note": ("members are reached by the original loader from these "
                     "original container bytes; no host index is published"),
        })
    host_rows = 0
    host_key: bytes | None = None
    if host_index is not None:
        version, count = struct.unpack_from("<HH", host_index, 4)
        if (len(host_index) != ARC_HEADER_BYTES + ARC_ENTRY_BYTES or
                version != ARC_VERSION or count != 1):
            refuse(f"host index declares {count} version-0x{version:04x} entries in "
                   f"{len(host_index)} bytes; the host_index route needs exactly one")
        host_key = host_index[ARC_HEADER_BYTES:]
        if host_key not in rows:
            host_name = host_key[:64].split(b"\0", 1)[0].decode("ascii", "replace")
            refuse(f"the host index member {host_name} has no CPU store row")
        host_rows = 1
        reached.add(host_key)
    unaccounted = sorted((row["row"], row["name"]) for key, row in rows.items()
                         if key not in reached)
    if unaccounted:
        refuse("CPU store rows are not reachable from a deployed verbatim container "
               f"or the host index: {unaccounted[:3]}")
    return {
        "routes": {relative: route_of(relative) for relative in ARC_ROUTES},
        "hostIndex": {"path": "native/cpu/nativeNX/sa/NX/root.arc",
                      "route": ARC_ROUTE_HOST_INDEX,
                      "indexBytes": None if host_index is None else len(host_index),
                      "entriesDeclared": host_rows,
                      "rows": host_rows,
                      "everyIndexMemberHasRow": host_rows == 1},
        "containers": containers,
        "rowsTotal": len(rows),
        "rowsInVerbatimContainers": sum(c["storeRows"] for c in containers),
        "consistent": True,
        "activeFlagMeaning": ('"active": false means no host index is published for '
                              'that ARC; it does not mean its members have no load '
                              'path, because a verbatim_container route gives every '
                              'member the original loader path'),
    }


def build_plan(game: Path, generation: Path, cpu: Path, media: Path,
               title_textures: Path | None = None) -> dict:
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
    rows_by_key: dict[bytes, dict] = {}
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
        if key in rows_by_key:
            refuse(f"CPU catalog repeats the raw 80-byte key of row {index}")
        rows_by_key[key] = {
            "row": index, "sha256": digest, "bytes": native_bytes, "kind": kind,
            "name": key[:64].split(b"\0", 1)[0].decode("ascii", "replace"),
        }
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

    # Per-ARC record: the route is declared by the path, the manifest only tells
    # whether a host index is published.  "active": false therefore never reads as
    # "these members have no load path".
    title_arcs: dict[str, dict] = {}
    for rel in TITLE_ARC_RELATIVES:
        item = archive_by_rel.get(rel)
        if item is None:
            refuse(f"CPU manifest has no title ARC {rel}")
        if item.get("active") is not False:
            refuse(f"title ARC {rel} is not explicitly inactive")
        title_arcs[rel] = {
            "active": False,
            "activeMeans": "no host index published; members keep the verbatim "
                           "container path",
            "route": route_of(rel),
            "status": item.get("status"),
            "reason": item.get("reason"),
        }
    resident_arc_record = archive_by_rel.get(RESIDENT_ARC_RELATIVE)
    if resident_arc_record is not None and resident_arc_record.get("active") is not False:
        refuse(f"resident ARC {RESIDENT_ARC_RELATIVE} is not explicitly inactive")
    title_arcs[RESIDENT_ARC_RELATIVE] = {
        "active": False,
        "activeMeans": "no host index published; members keep the verbatim "
                       "container path",
        "route": route_of(RESIDENT_ARC_RELATIVE),
        "status": (resident_arc_record or {}).get("status", "NOT_IN_CPU_MANIFEST"),
        "reason": (resident_arc_record or {}).get("reason"),
        "manifestDeclaresArc": resident_arc_record is not None,
    }

    # An empty magics tuple means the file has no original magic; its identity is
    # then carried entirely by DIRECT_READ_IDENTITY below.
    direct_files = (
        ("native/cpu/nativeNX/serial.srt",
         "romfs/nativeNX/serial.srt", (b"_CAPCOM_",), False),
        ("native/cpu/nativeNX/system/app_shader/AppShaderPackage.mfx",
         "romfs/nativeNX/system/app_shader/AppShaderPackage.mfx", (b"MFX\0",), False),
        ("native/cpu/nativeNX/eng/arc/warning_eng.arc",
         "romfs/nativeNX/eng/arc/warning_eng.arc", ARC_MAGICS, True),
        ("native/cpu/nativeNX/eng/arc/title_eng.arc",
         "romfs/nativeNX/eng/arc/title_eng.arc", ARC_MAGICS, True),
        ("native/cpu/" + TITLE_AUDIO_ARC_RELATIVE,
         "romfs/" + TITLE_AUDIO_ARC_RELATIVE, ARC_MAGICS, True),
        ("native/cpu/" + TITLE_AUDIO_STQR_RELATIVE,
         "romfs/" + TITLE_AUDIO_STQR_RELATIVE, (), False),
        ("native/cpu/" + TITLE_AUDIO_BGM_TITLE_RELATIVE,
         "romfs/" + TITLE_AUDIO_BGM_TITLE_RELATIVE, (), False),
        ("native/cpu/" + TITLE_AUDIO_BGM_DOWNLOAD_RELATIVE,
         "romfs/" + TITLE_AUDIO_BGM_DOWNLOAD_RELATIVE, (), False),
        ("native/cpu/" + RESIDENT_ARC_RELATIVE,
         "romfs/" + RESIDENT_ARC_RELATIVE, ARC_MAGICS, True),
    )
    direct_info = []
    for arcname, relative, magics, is_arc in direct_files:
        source = game / relative
        info = regular_file(source, f"original direct-read file {relative}")
        if magics:
            if info.st_size < len(magics[0]):
                refuse(f"{relative} is shorter than its {len(magics[0])}-byte magic")
            if read_prefix(source, len(magics[0])) not in magics:
                refuse(f"{relative} does not start with the expected original magic")
        if is_arc:
            check_arc_header(relative, source, info.st_size)
        size, digest = sha256_file(source)
        pinned = DIRECT_READ_IDENTITY.get(arcname)
        if pinned is not None:
            if size != pinned[0]:
                refuse(f"{relative} is {size} bytes, expected the original "
                       f"{pinned[0]} bytes")
            if digest != pinned[1]:
                refuse(f"{relative} SHA-256 {digest} is not the original "
                       f"{pinned[1]}")
        add_entry(entries, arcname, source, size, digest)
        direct_info.append({
            "path": arcname,
            "source": f"romfs/{relative.removeprefix('romfs/')}",
            "bytes": size,
            "sha256": digest,
        })

    # Route gate: root.arc is the host index, the four ARCs above are verbatim
    # containers, and every CPU store row of a deployed container must be deployed
    # too and equal its strictly-inflated member.
    arcs: dict[str, arc_module.Arc] = {}
    store_row_check = check_verbatim_store_rows(game, rows_by_key, entries,
                                                root_index, arcs)

    title_texture_info = None
    resident_tex_keys = frozenset()
    if title_textures is not None:
        census = title_texture_census(game, arcs)
        resident_tex_keys = frozenset(resident_tex_census(game, arcs))
        clash = sorted(resident_tex_keys & set(census))
        if clash:
            refuse(f"resident ARC TEX key {clash[0]} is also a title ARC TEX key")
        census.update(dict.fromkeys(resident_tex_keys, 1))
        title_texture_info = add_title_textures(title_textures, census, entries,
                                                resident_tex_keys)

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
    contains = [
        "ExeFS main, sdk and main.npdm as original bytes",
        (f"the CPU store: catalog.mrsc with {expected_rows} MRSC v1 rows over "
         f"{len(payloads)} unique payload members (kinds {sorted(row_kinds)}), "
         "plus the active 92-byte nativeNX/sa/NX/root.arc index"),
        ("four original direct-read ROMFS files as verbatim bytes: serial.srt, "
         "system/app_shader/AppShaderPackage.mfx, eng/arc/warning_eng.arc and "
         "eng/arc/title_eng.arc"),
        ("the title audio originals as verbatim bytes: the whole "
         "nativeNX/loc/arc/title.arc container (78 members = 70 ADPCM sources + 2 "
         "SBKR + 2 SRQR + 1 STQR + quest/otomo/script), the loose "
         "sound/bgm/title/bgm_title.stqr that equals its member 74, and the "
         "bgm_title and bgm_download Opus streams that STQR references"),
    ]
    if title_texture_info is not None:
        contains.append(
            f"the title texture preparation layer: "
            f"{title_texture_info['files']} TTX files under "
            f"{title_texture_info['path']} "
            f"({title_texture_info['versions']['1']} v1 single-level, "
            f"{title_texture_info['versions']['2']} v2 complete RGBA8 chains), "
            f"validated against the {TITLE_TEX_UNIQUE}-key TEX census of the two "
            f"title ARCs plus the {len(resident_tex_keys)} single-level "
            f"resident ARC keys")
    contains.append(
        "the original resident container as verbatim bytes: the whole "
        f"{RESIDENT_ARC_RELATIVE} (197 members, "
        f"{DIRECT_READ_IDENTITY['native/cpu/' + RESIDENT_ARC_RELATIVE][0]} bytes, "
        "size and SHA-256 pinned), the route of the two eng title ARCs and of "
        "loc/arc/title.arc included: every member of a verbatim container is "
        "reached by the original loader from these bytes, and the "
        f"{store_row_check['rowsInVerbatimContainers']} CPU store rows that belong "
        "to a deployed container were re-inflated from the packed container and "
        "equal their rows")
    contains.append("the movie00 MVMC v1 catalog and its three native clip files")
    still_missing = [
        ("the title ARC indices are not activated: warning_eng.arc and "
         "title_eng.arc are packed for the original loader but stay inactive in "
         "the CPU manifest"),
        ("audio consumption is not device-verified: the title audio originals are "
         "in this package, but the ARC resource-factory bridge refuses the sound "
         "type hashes (0x15d782fb, 0x1bcc4966, 0x167dbbff, 0x79c47b59) at the ARC "
         "loader call site, so nothing here proves a bank, request, stream or "
         "sound effect was loaded, opened or heard"),
        ("the third STQR stream sound\\bgm\\battle\\wav\\bgm_map01_bt is not packed "
         "(boot does not request it; the title and download streams are)"),
        ("the title GUI ARC activation audit is open: packing the original ARC "
         "bytes does not show that the title flow asked the original loader for "
         "any of these members"),
        ("resident consumption is not device-verified: the container is deployed "
         "and its store rows agree with its members, but no device-side Load, "
         "font page, GUI, GII or sound request from resident.arc has been shown"),
        ("the font page content is not closed at runtime: the ten multi-level "
         "font_festa_*_HQ pages are deliberately not in the TTX store, their page "
         "writer is unverified, and their content is written at runtime"),
        ("rendering and GXM presentation are not implemented or device-verified; "
         "a multi-level TEX on the original path is not a drawn texture, and a TTX "
         "file on disk is not a loaded texture"),
        ("the movie decoder, Extractor, A/V output and presentation are pending; "
         "media bytes are offline data only"),
    ]
    metadata = {
        "schema": "mhgu-vita-boot-resources/1",
        "status": "NOT_READY",
        "playable": False,
        "installRoot": INSTALL_ROOT,
        "readme": (
            "NOT_READY: this ZIP is the v243 boot-resource subset, not a playable "
            "game. The title ARCs, the resident container, the title audio "
            "originals and the native/title TTX layer are packed as a preparation "
            "layer only; only the 92-byte root.arc host index is published, no "
            "texture is loaded or drawn, no audio is decoded or proven to play and "
            "movie playback is unverified."
        ),
        "arcRoutes": store_row_check["routes"],
        "activeIndexMeaning": store_row_check["activeFlagMeaning"],
        "contains": contains,
        "stillMissing": still_missing,
        "notReadyReasons": [
            ("no host index is published for warning_eng.arc, title_eng.arc or "
             "resident.arc: their original container bytes and the TTX store are "
             "packed, and only the 92-byte nativeNX/sa/NX/root.arc index is "
             "active. That is an index statement, not a member-path statement"),
            ("the CPU members are original CPU bytes; GPU/TEX conversion and "
             "rendering are not implemented"),
            ("menu BGM and sound effects are not wired: the original title audio "
             "bytes are packed, but no device-side consumer, decode or playback "
             "is verified for them"),
            ("the movie catalog/media subtree is offline data only; decoder, "
             "Extractor, A/V output and GXM presentation are pending"),
            ("the TTX store is not activated: nothing here proves a title texture "
             "was probed, loaded, sampled or displayed on the device"),
        ],
        "titleArcsActive": False,
        "titleArcOriginalsIncluded": True,
        "titleAudioOriginalsIncluded": True,
        "titleTextureStoreIncluded": title_texture_info is not None,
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
            "titleArcOriginals": [item["path"] for item in direct_info if
                                  item["path"] in
                                  {f"native/cpu/{rel}" for rel in TITLE_ARC_RELATIVES}],
            "titleAudioOriginals": [item["path"] for item in direct_info
                                    if item["path"] in TITLE_AUDIO_ORIGINAL_PATHS],
            "residentArcOriginal": ("native/cpu/" + RESIDENT_ARC_RELATIVE),
            "arcRoutes": store_row_check["routes"],
            "hostIndexRoute": store_row_check["hostIndex"],
            "verbatimContainers": store_row_check["containers"],
            "storeRowConsistency": {
                "rowsTotal": store_row_check["rowsTotal"],
                "rowsInVerbatimContainers":
                    store_row_check["rowsInVerbatimContainers"],
                "hostIndexRows": store_row_check["hostIndex"]["rows"],
                "everyRowDeployedAndEqualToStrictInflation": True,
                "consistent": store_row_check["consistent"],
            },
            "note": (f"MRSC rows may share one content-addressed payload; the "
                     f"{expected_rows} rows reference {len(payloads)} unique "
                     "members, including CPU bytes from the inactive title ARCs "
                     f"and resident.arc. No title or resident host index is "
                     "published; that is an index statement only. The two eng "
                     "title ARCs, loc/arc/title.arc and loc/arc/resident.arc are "
                     "packed verbatim as whole containers, so the original loader "
                     "can reach their members from the native CPU root on device, "
                     "and every store row that belongs to one of those containers "
                     "was re-inflated from the packed container and matched. No "
                     "sound profile, font page or device-side type acceptance is "
                     "claimed for any member."),
        },
        "nativeTitle": {
            "textureStore": title_texture_info,
            "note": ("native/title is a preparation layer for the original "
                     "rTexture Load seam: the loader probes this device root by "
                     "exact 80-byte ARC key. It is not an activation record and "
                     "no GPU load, sample or drawn frame is claimed."),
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
            ("original ROMFS image and every ROMFS file except the nine fixed "
             "direct-read whitelist files"),
            "legacy replacement menu resources",
            "VPK, SELF, VELF, ELF and other program archives",
            ("media manifest/status sidecars, per-clip status sidecars and MP4 "
             "wrappers (catalog.bin and the three clip files are included)"),
            "inactive ARC index sidecars and all non-catalog CPU members",
            ("decoded or staged audio (no WAV/PCM/OGG), the battle BGM stream "
             "sound\\bgm\\battle\\wav\\bgm_map01_bt, and every other sound file: "
             "only the four pinned title audio originals are packed"),
            ("the ten multi-level font_festa_*_HQ font pages, which are not part "
             "of the TTX store and stay on the original ARC path inside the "
             "deployed resident container"),
            ("every other resident.arc member beyond the four single-level TEX "
             "files in the TTX store and the CPU store rows: they are reachable as "
             "verbatim container bytes only and have no reviewed consumer"),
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
        "title_arc_originals": sum(1 for item in direct_info
                                   if item["path"].endswith(".arc")),
        "title_audio_originals": sum(1 for item in direct_info
                                     if item["path"] in TITLE_AUDIO_ORIGINAL_PATHS),
        "title_textures": (title_texture_info["files"]
                           if title_texture_info is not None else 0),
        "media_clip": key.decode("ascii"),
        "verbatim_containers": len(store_row_check["containers"]),
        "verbatim_store_rows": store_row_check["rowsInVerbatimContainers"],
        "host_index_rows": store_row_check["hostIndex"]["rows"],
        "resident_original": 1,
        "resident_textures": len(resident_tex_keys),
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
    parser.add_argument("--title-textures", default=None,
                        help="optional title TTX store (stage_title_textures.py "
                             "output); its key set must equal the title ARC TEX "
                             "census, and it is packed as native/title/")
    parser.add_argument("--out", required=True,
                        help="output ZIP path; must not exist and must be fresh")
    args = parser.parse_args(argv)

    game = Path(args.game).expanduser().resolve()
    generation = Path(args.generation).expanduser().resolve()
    cpu = Path(args.cpu).expanduser().resolve()
    media = Path(args.media).expanduser().resolve()
    title_textures = (None if args.title_textures is None else
                      Path(args.title_textures).expanduser().resolve())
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
        plan = build_plan(game, generation, cpu, media, title_textures)
        started = True
        write_bundle(partial, plan)
        zip_size, zip_sha = verify_bundle(partial, plan)
        publish(partial, out)
        print(f"pack_v243_boot_resources: wrote {out}: {plan['member_count']} members, "
              f"{plan['payload_bytes']} payload bytes, {zip_size} ZIP bytes, "
              f"sha256 {zip_sha}, CPU rows {plan['cpu_rows']}, "
              f"CPU unique members {plan['cpu_members']}, "
              f"media {plan['media_clip']}, "
              f"ARC originals {plan['title_arc_originals']} "
              f"(resident.arc {plan['resident_original']}), "
              f"title audio originals {plan['title_audio_originals']}, "
              f"title textures {plan['title_textures']} "
              f"(resident single-level {plan['resident_textures']}), "
              f"verbatim containers {plan['verbatim_containers']} with "
              f"{plan['verbatim_store_rows']} matching store rows, "
              f"host index rows {plan['host_index_rows']}, "
              "status NOT_READY")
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
