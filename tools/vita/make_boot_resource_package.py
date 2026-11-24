#!/usr/bin/env python3
"""Pack the host deploy tree and the native CPU store into one ux0-relative ZIP.

Device facts, taken from the code that consumes the archive:
  * the guest filesystem mounts its AOT exefs at AOT_EXEFS = "ux0:/data/mhxx/data"
    (src/platform/vita/aot_main.c:338), so member names are relative to that directory;
  * the native CPU store is rooted at NATIVE_CPU_STORE_ROOT = "ux0:/data/mhxx/data/native/cpu"
    (src/platform/vita/native_cpu_store.c:17), i.e. catalog.mrsc and members/ below
    native/cpu/ in this archive.

Archive layout (extract into ux0:/data/mhxx/data):
  nativeNX/<path>                      every regular file under <tree>/nativeNX, same path
  native/cpu/catalog.mrsc              the store catalog, byte-identical
  native/cpu/members/<file>            one member per catalog row, byte-identical
  boot-resource/deploy-manifest.json   the tree manifest, byte-identical
  boot-resource/package-info.json      generated provenance/counts; its honesty.rootReady
                                       is copied verbatim from deploy-manifest.json
  <NSO-NAME>                           optional --nso NAME=PATH top-level member named
                                       main, sdk or subsdk0..subsdk9; pre-gated on NSO0
                                       magic and a matching --nso-buildid NAME=<hex64>
  <TOP-NAME>                           optional --top NAME=PATH top-level member named
                                       exactly NAME, any [A-Za-z0-9._-]{1,40} with no
                                       slash, read twice until the size and SHA-256 are
                                       stable; a NAME already used by --nso is refused

The tree root is the deployment tree itself: it holds nativeNX/ and deploy-manifest.json.
It may also hold the store as catalog.mrsc + members/, but that store is packed only when
--store points at it (the optional store is never guessed from the tree layout).  Every
member is STORED: this archive is a copy, not a recompression.

All gates are re-run on the finished archive before the final path exists: testzip CRC,
exact member set (no extra, no missing), no duplicate names, every member under one of
the three top-level prefixes or an exact --nso/--top name, every entry STORED, catalog
row uniqueness on the raw 80-byte key (memcmp, strictly ascending); rows may share
content-addressed payloads, so members/ holds the UNIQUE referenced payloads (the row count
can exceed the file count), SHA-256 re-read
inside the ZIP equals the source for catalog.mrsc, every member, every NSO and every
--top file, and deploy-manifest.json byte equality.  A
failure prints one line, exits 90, deletes the temporary file, and leaves no output.
This is host-side packaging only: it claims no device acceptance and never upgrades the
manifest's rootReady value.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import stat as stat_mod
import struct
import zipfile
from pathlib import Path
from typing import NoReturn

EXIT_REFUSED = 90
CHUNK = 1024 * 1024

NATIVE_PREFIX = "nativeNX/"
STORE_PREFIX = "native/cpu/"
BOOT_PREFIX = "boot-resource/"
ALLOWED_PREFIXES = (NATIVE_PREFIX, STORE_PREFIX, BOOT_PREFIX)

DEPLOY_MANIFEST = "deploy-manifest.json"
DEPLOY_MANIFEST_MEMBER = BOOT_PREFIX + DEPLOY_MANIFEST
PACKAGE_INFO = BOOT_PREFIX + "package-info.json"

GUEST_FS_ROOT = "ux0:/data/mhxx/data"
NATIVE_STORE_ROOT = "ux0:/data/mhxx/data/native/cpu"

CATALOG_HEADER_BYTES = 16
CATALOG_ROW_BYTES = 128
STORE_ROW_KEY_BYTES = 80
STORE_ROW_SHA_BYTES = 32
CATALOG_MAGIC = b"MRSC"
CATALOG_VERSION = 1
CATALOG_FLAGS = 1
CATALOG_HEADER = struct.Struct("<4sHHII")

NSO_MAGIC = b"NSO0"
NSO_HEADER_BYTES = 0x60
NSO_BUILD_ID_OFFSET = 0x40
NSO_BUILD_ID_BYTES = 0x20
NSO_BUILD_ID_HEX = NSO_BUILD_ID_BYTES * 2
NSO_HEX_DIGITS = frozenset("0123456789abcdef")

NsoRow = tuple[str, Path, int, str, str]  # name, source path, bytes, sha256, build id
TopRow = tuple[str, Path, int, str]  # name, source path, bytes, sha256

TOP_NAME_MAX = 40
TOP_NAME_CHARS = frozenset("abcdefghijklmnopqrstuvwxyz"
                           "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                           "0123456789._-")


def die(msg: str) -> NoReturn:
    line = " ".join(str(msg).splitlines())
    os.write(2, f"make_boot_resource_package: {line}\n".encode("utf-8", "backslashreplace"))
    raise SystemExit(EXIT_REFUSED)


def io_die(what: str, exc: BaseException) -> NoReturn:
    die(f"{what}: {exc}")


def sha256_file(path: Path) -> tuple[int, str]:
    digest = hashlib.sha256()
    total = 0
    try:
        with path.open("rb") as stream:
            while True:
                block = stream.read(CHUNK)
                if not block:
                    break
                total += len(block)
                digest.update(block)
    except OSError as exc:
        io_die(f"cannot read {path}", exc)
    return total, digest.hexdigest()


def source_digest(path: Path) -> tuple[int, str]:
    if path.is_symlink():
        die(f"symlink in the source is refused: {path}")
    if not path.is_file():
        die(f"source entry is not a regular file: {path}")
    return sha256_file(path)


def load_deploy_manifest(tree: Path) -> tuple[bytes, bool]:
    path = tree / DEPLOY_MANIFEST
    if path.is_symlink():
        die(f"deploy manifest is a symlink, refusing it: {path}")
    if not path.is_file():
        die(f"deploy manifest not found: {path}")
    try:
        raw = path.read_bytes()
    except OSError as exc:
        io_die(f"cannot read {path}", exc)
    try:
        manifest = json.loads(raw.decode("utf-8"))
    except ValueError as exc:
        die(f"deploy manifest is not valid JSON: {path}: {exc}")
    if not isinstance(manifest, dict):
        die(f"deploy manifest is not a JSON object: {path}")
    if "rootReady" not in manifest:
        die(f"deploy manifest has no rootReady value: {path}")
    root_ready = manifest["rootReady"]
    if not isinstance(root_ready, bool):
        die(f"deploy manifest rootReady is not a boolean: {root_ready!r}")
    return raw, root_ready


def collect_tree(tree: Path) -> list[tuple[str, Path]]:
    native = tree / "nativeNX"
    if native.is_symlink():
        die(f"nativeNX is a symlink, refusing it: {native}")
    if not native.is_dir():
        die(f"deploy tree has no nativeNX directory: {native}")

    def walk_error(exc: OSError) -> None:
        io_die(f"cannot walk {native}", exc)

    rows: list[tuple[str, Path]] = []
    try:
        for dirpath, dirnames, filenames in os.walk(native, followlinks=False, onerror=walk_error):
            base = Path(dirpath)
            dirnames.sort()
            filenames.sort()
            for dirname in dirnames:
                child = base / dirname
                if child.is_symlink():
                    die(f"symlink directory in the deploy tree is refused: {child}")
            for filename in filenames:
                child = base / filename
                if child.is_symlink():
                    die(f"symlink file in the deploy tree is refused: {child}")
                try:
                    stat_result = child.stat()
                except OSError as exc:
                    io_die(f"cannot stat {child}", exc)
                if not stat_mod.S_ISREG(stat_result.st_mode):
                    die(f"non-regular file in the deploy tree: {child}")
                rel = child.relative_to(native)
                rows.append((NATIVE_PREFIX + rel.as_posix(), child))
    except OSError as exc:
        io_die(f"cannot walk {native}", exc)
    if not rows:
        die(f"deploy tree holds no files under {native}")
    rows.sort(key=lambda row: row[0])
    return rows


def collect_store(store: Path) -> tuple[Path, int, str, int, list[Path]]:
    if not store.is_dir():
        die(f"store directory not found: {store}")
    catalog = store / "catalog.mrsc"
    members_dir = store / "members"
    if catalog.is_symlink():
        die(f"store catalog is a symlink, refusing it: {catalog}")
    if not catalog.is_file():
        die(f"store catalog not found: {catalog}")
    if members_dir.is_symlink():
        die(f"store members directory is a symlink, refusing it: {members_dir}")
    if not members_dir.is_dir():
        die(f"store members directory not found: {members_dir}")

    try:
        with catalog.open("rb") as stream:
            header = stream.read(CATALOG_HEADER_BYTES)
    except OSError as exc:
        io_die(f"cannot read {catalog}", exc)
    if len(header) != CATALOG_HEADER_BYTES:
        die(f"catalog.mrsc is shorter than its {CATALOG_HEADER_BYTES}-byte header: {catalog}")
    magic, version, record_bytes, count, flags = CATALOG_HEADER.unpack(header)
    if magic != CATALOG_MAGIC:
        die(f"catalog.mrsc magic is {magic!r}, expected {CATALOG_MAGIC!r}")
    if version != CATALOG_VERSION or record_bytes != CATALOG_ROW_BYTES or flags != CATALOG_FLAGS:
        die(f"catalog.mrsc header is version={version} record={record_bytes} flags={flags}, "
            f"expected version={CATALOG_VERSION} record={CATALOG_ROW_BYTES} flags={CATALOG_FLAGS}")
    catalog_size, catalog_sha = sha256_file(catalog)
    expected_size = CATALOG_HEADER_BYTES + CATALOG_ROW_BYTES * count
    if catalog_size != expected_size:
        die(f"catalog.mrsc is {catalog_size} bytes, its header declares {count} rows "
            f"of {CATALOG_ROW_BYTES} bytes ({expected_size} bytes)")

    members: list[Path] = []
    try:
        with os.scandir(members_dir) as entries:
            for entry in entries:
                path = Path(entry.path)
                if path.is_symlink():
                    die(f"symlink store member is refused: {path}")
                if not entry.is_file(follow_symlinks=False):
                    die(f"store members/ holds a non-regular entry: {path}")
                members.append(path)
    except OSError as exc:
        io_die(f"cannot scan {members_dir}", exc)
    members.sort(key=lambda path: path.name)
    # Rows may share one content-addressed payload (the bridge matches the full
    # 80-byte key by memcmp; the stager dedups payload bytes by sha), so
    # members/ holds the UNIQUE referenced payloads and the row count can
    # exceed the file count.
    row_shas: set[str] = set()
    try:
        with catalog.open("rb") as stream:
            stream.seek(CATALOG_HEADER_BYTES)
            for _ in range(count):
                row = stream.read(CATALOG_ROW_BYTES)
                if len(row) != CATALOG_ROW_BYTES:
                    die(f"catalog.mrsc row read failed: {catalog}")
                row_shas.add(row[STORE_ROW_KEY_BYTES:STORE_ROW_KEY_BYTES + STORE_ROW_SHA_BYTES].hex())
    except OSError as exc:
        io_die(f"cannot read rows of {catalog}", exc)
    member_names = {path.name for path in members}
    expected_payload_names = {f"{sha}.cpu" for sha in row_shas}
    if member_names != expected_payload_names:
        diff = sorted(expected_payload_names.symmetric_difference(member_names))
        die(f"catalog rows reference {len(expected_payload_names)} unique payloads but "
            f"members/ holds {len(members)} files (first mismatch {diff[0] if diff else '?'})")
    return catalog, catalog_size, catalog_sha, count, members


def nso_name_ok(name: str) -> bool:
    if name in ("main", "sdk"):
        return True
    return name.startswith("subsdk") and len(name) == 7 and name[6] in "0123456789"


def parse_nso_build_id(text: str, source: str) -> str:
    lowered = text.lower()
    if len(lowered) != NSO_BUILD_ID_HEX or any(ch not in NSO_HEX_DIGITS for ch in lowered):
        die(f"{source}: build id must be {NSO_BUILD_ID_HEX} hex characters, got {text!r}")
    return lowered


def read_nso(name: str, path: Path, expected_build_id: str) -> tuple[int, str]:
    if path.is_symlink():
        die(f"--nso {name} source is a symlink, refusing it: {path}")
    if not path.is_file():
        die(f"--nso {name} source is not a regular file: {path}")
    first = sha256_file(path)
    if first[0] < NSO_HEADER_BYTES:
        die(f"--nso {name} is {first[0]} bytes, shorter than the "
            f"{NSO_HEADER_BYTES}-byte header: {path}")
    try:
        with path.open("rb") as stream:
            header = stream.read(NSO_HEADER_BYTES)
    except OSError as exc:
        io_die(f"cannot read {path}", exc)
    if len(header) != NSO_HEADER_BYTES:
        die(f"--nso {name} header is {len(header)} bytes, expected {NSO_HEADER_BYTES}: {path}")
    if header[:len(NSO_MAGIC)] != NSO_MAGIC:
        die(f"--nso {name} does not start with {NSO_MAGIC!r}: {path}")
    header_build_id = header[NSO_BUILD_ID_OFFSET:NSO_BUILD_ID_OFFSET + NSO_BUILD_ID_BYTES].hex()
    if header_build_id != expected_build_id:
        die(f"--nso {name} header build id {header_build_id} != "
            f"--nso-buildid {expected_build_id}")
    second = sha256_file(path)
    if second != first:
        die(f"--nso {name} changed between the two full reads: {path}")
    return first


def collect_nso(specs: list[str] | None,
                build_id_specs: list[str] | None) -> list[NsoRow]:
    if not specs:
        if build_id_specs:
            die("--nso-buildid is given without a matching --nso NAME=PATH")
        return []

    paths: dict[str, Path] = {}
    for spec in specs:
        name, sep, raw_path = spec.partition("=")
        if not sep or not name or not raw_path:
            die(f"--nso must be NAME=PATH, got {spec!r}")
        if not nso_name_ok(name):
            die(f"--nso name {name!r} is not one of main, sdk or subsdk0..subsdk9")
        if name in paths:
            die(f"--nso name {name} is given more than once")
        paths[name] = Path(raw_path)

    build_ids: dict[str, str] = {}
    for spec in build_id_specs or []:
        name, sep, text = spec.partition("=")
        if not sep or not name or not text:
            die(f"--nso-buildid must be NAME=HEX64, got {spec!r}")
        if name in build_ids:
            die(f"--nso-buildid name {name} is given more than once")
        build_ids[name] = parse_nso_build_id(text, f"--nso-buildid {name}")

    unlisted = sorted(set(build_ids) - set(paths))
    if unlisted:
        die(f"--nso-buildid given for name(s) without --nso: {unlisted}")
    missing = sorted(set(paths) - set(build_ids))
    if missing:
        die(f"--nso name(s) without --nso-buildid: {missing}")

    rows: list[NsoRow] = []
    for name in sorted(paths):
        size, digest = read_nso(name, paths[name], build_ids[name])
        rows.append((name, paths[name], size, digest, build_ids[name]))
    return rows


def read_top(name: str, path: Path) -> tuple[int, str]:
    if path.is_symlink():
        die(f"--top {name} source is a symlink, refusing it: {path}")
    if not path.is_file():
        die(f"--top {name} source is not a regular file: {path}")
    first = sha256_file(path)
    second = sha256_file(path)
    if second != first:
        die(f"--top {name} changed between the two full reads: {path}")
    return first


def collect_top(specs: list[str] | None) -> list[TopRow]:
    if not specs:
        return []

    paths: dict[str, Path] = {}
    for spec in specs:
        name, sep, raw_path = spec.partition("=")
        if not sep or not name or not raw_path:
            die(f"--top must be NAME=PATH, got {spec!r}")
        if len(name) > TOP_NAME_MAX:
            die(f"--top name {name!r} is longer than {TOP_NAME_MAX} characters")
        bad = sorted({ch for ch in name if ch not in TOP_NAME_CHARS})
        if bad:
            die(f"--top name {name!r} holds character(s) outside [A-Za-z0-9._-]: {bad}")
        if name in paths:
            die(f"--top name {name} is given more than once")
        paths[name] = Path(raw_path)

    rows: list[TopRow] = []
    for name in sorted(paths):
        size, digest = read_top(name, paths[name])
        rows.append((name, paths[name], size, digest))
    return rows


def build_expected(tree_rows: list[tuple[str, Path]], manifest_path: Path,
                   manifest_bytes: bytes, store_info,
                   nso_rows: list[NsoRow], top_rows: list[TopRow]) -> tuple[dict, dict]:
    expected: dict[str, tuple[str, int]] = {}
    sources: dict[str, Path] = {}

    def add(arcname: str, path: Path, known=None) -> None:
        if arcname in expected:
            die(f"duplicate member name: {arcname}")
        if known is None:
            size, digest = source_digest(path)
        else:
            size, digest = known
        expected[arcname] = (digest, size)
        sources[arcname] = path

    for arcname, path in tree_rows:
        add(arcname, path)
    manifest_sha = hashlib.sha256(manifest_bytes).hexdigest()
    add(DEPLOY_MANIFEST_MEMBER, manifest_path, (len(manifest_bytes), manifest_sha))
    if store_info is not None:
        catalog, catalog_size, catalog_sha, _count, members = store_info
        add(STORE_PREFIX + "catalog.mrsc", catalog, (catalog_size, catalog_sha))
        for member in members:
            add(STORE_PREFIX + "members/" + member.name, member)
    for name, path, size, digest, _build_id in nso_rows:
        add(name, path, (size, digest))
    for name, path, size, digest in top_rows:
        add(name, path, (size, digest))
    if PACKAGE_INFO in expected:
        die(f"source tree already owns the generated member name: {PACKAGE_INFO}")
    return expected, sources


def render_package_info(tree: Path, store: Path | None, member_count: int,
                        stored_bytes: int, catalog_rows: int,
                        root_ready: bool, nso_entries: list[dict],
                        top_entries: list[dict]) -> tuple[dict, bytes]:
    package = {
        "generatedFrom": {
            "tree": str(tree),
            "store": str(store) if store is not None else None,
        },
        "memberCount": member_count,
        "storedBytes": stored_bytes,
        "storeCatalogRows": catalog_rows,
        "nsoEntries": nso_entries,
        "layout": {
            "guestFsRoot": GUEST_FS_ROOT,
            "storeRoot": NATIVE_STORE_ROOT,
        },
        "honesty": {
            "rootReady": root_ready,
            "noDeviceAcceptance": True,
            "storedNoRecompression": True,
        },
    }
    if top_entries:
        package["topFileEntries"] = top_entries
    raw = (json.dumps(package, indent=2, sort_keys=True) + "\n").encode("utf-8")
    return package, raw


def verify_bundle(bundle: Path, expected: dict, package: dict, package_bytes: bytes,
                  manifest_bytes: bytes, catalog_rows: int, store_member_count: int,
                  root_ready: bool, label: str | None, top_names: set[str]) -> dict:
    expected_names = set(expected)
    expected_total = sum(size for _sha, size in expected.values())
    try:
        with zipfile.ZipFile(bundle) as archive:
            bad = archive.testzip()
            if bad is not None:
                die(f"CRC check failed on {bad}")
            infos = archive.infolist()
            names = [info.filename for info in infos]
            if len(names) != len(expected_names):
                die(f"the bundle holds {len(names)} members, packing wrote {len(expected_names)}")
            duplicates = len(names) - len(set(names))
            if duplicates:
                die(f"{duplicates} duplicate member name(s) in the bundle")
            got_names = set(names)
            extra = sorted(got_names - expected_names)
            missing = sorted(expected_names - got_names)
            if extra or missing:
                die(f"member set differs: extra={extra[:5]} missing={missing[:5]}")
            expected_top_level = sorted(top_names)
            top_level = sorted(name for name in names if "/" not in name)
            if top_level != expected_top_level:
                die(f"top-level member set {top_level[:5]} != "
                    f"--nso/--top names {expected_top_level[:5]}")
            stray = sorted(name for name in names
                           if not name.startswith(ALLOWED_PREFIXES) and name not in top_names)
            if stray:
                die(f"{len(stray)} member(s) outside the three allowed prefixes: {stray[:5]}")
            not_stored = sorted(info.filename for info in infos
                                if info.compress_type != zipfile.ZIP_STORED)
            if not_stored:
                die(f"{len(not_stored)} member(s) are not STORED: {not_stored[:5]}")

            total = 0
            for info in infos:
                name = info.filename
                expected_sha, expected_size = expected[name]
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
                    die(f"cannot re-read {name} from the bundle: {exc}")
                if size != expected_size:
                    die(f"{name} inside the bundle is {size} bytes, the source is {expected_size}")
                if digest.hexdigest() != expected_sha:
                    die(f"{name} SHA-256 inside the bundle differs from the source")
                total += size

            if total != expected_total:
                die(f"member bytes inside the bundle total {total}, expected {expected_total}")
            if total != package["storedBytes"]:
                die(f"member bytes inside the bundle total {total} != package-info storedBytes "
                    f"{package['storedBytes']}")

            try:
                inner_manifest = archive.read(DEPLOY_MANIFEST_MEMBER)
                inner_package_raw = archive.read(PACKAGE_INFO)
            except KeyError as exc:
                die(f"the bundle is missing a gate input: {exc}")
            if inner_manifest != manifest_bytes:
                die(f"{DEPLOY_MANIFEST_MEMBER} inside the bundle differs from the source file")
            try:
                inner_package = json.loads(inner_package_raw.decode("utf-8"))
            except ValueError as exc:
                die(f"{PACKAGE_INFO} inside the bundle does not parse: {exc}")
            if inner_package != package:
                die(f"{PACKAGE_INFO} inside the bundle differs from the generated content")
            if inner_package.get("memberCount") != len(names):
                die(f"{PACKAGE_INFO} memberCount {inner_package.get('memberCount')} != "
                    f"{len(names)} archive members")
            if inner_package.get("storedBytes") != total:
                die(f"{PACKAGE_INFO} storedBytes {inner_package.get('storedBytes')} != {total}")
            if inner_package.get("storeCatalogRows") != catalog_rows:
                die(f"{PACKAGE_INFO} storeCatalogRows {inner_package.get('storeCatalogRows')} != "
                    f"{catalog_rows}")
            layout = inner_package.get("layout") or {}
            if layout.get("guestFsRoot") != GUEST_FS_ROOT or layout.get("storeRoot") != NATIVE_STORE_ROOT:
                die(f"{PACKAGE_INFO} layout is not the device layout")
            honesty = inner_package.get("honesty") or {}
            if honesty.get("rootReady") != root_ready:
                die(f"{PACKAGE_INFO} rootReady {honesty.get('rootReady')!r} != manifest "
                    f"rootReady {root_ready!r}")
            if honesty.get("noDeviceAcceptance") is not True or honesty.get("storedNoRecompression") is not True:
                die(f"{PACKAGE_INFO} honesty flags are not the fixed host-side values")

            zip_store_members = [name for name in names
                                 if name.startswith(STORE_PREFIX + "members/")]
            # Rows may share payloads: the catalog row count can exceed the
            # member file count; the ZIP must hold exactly the member files.
            if len(zip_store_members) != store_member_count:
                die(f"store gate: members/ holds {store_member_count} files but the ZIP holds "
                    f"{len(zip_store_members)} {STORE_PREFIX}members members")
            if catalog_rows < len(zip_store_members):
                die(f"store gate: catalog.mrsc declares {catalog_rows} rows, fewer than the "
                    f"{len(zip_store_members)} unique payload files it must reference")

            if label is not None:
                try:
                    comment = archive.comment.decode("utf-8")
                except UnicodeDecodeError as exc:
                    die(f"ZIP comment is not UTF-8: {exc}")
                if comment != label:
                    die(f"ZIP comment {comment!r} != --name {label!r}")
    except (OSError, zipfile.BadZipFile) as exc:
        io_die(f"cannot re-read {bundle}", exc)
    return {
        "members": len(expected_names),
        "storedBytes": total,
        "storeMembers": len(zip_store_members),
    }


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Pack the host deploy tree and native CPU store into one ux0-relative boot-resource ZIP."
    )
    parser.add_argument("--tree", required=True,
                        help="deployment tree root holding nativeNX/ and deploy-manifest.json")
    parser.add_argument("--store",
                        help="native CPU store root holding catalog.mrsc and members/ (optional)")
    parser.add_argument("--out", required=True, help="output ZIP path (must not exist yet)")
    parser.add_argument("--name",
                        help="optional archive label written to and re-read from the ZIP comment")
    parser.add_argument("--nso", action="append", metavar="NAME=PATH",
                        help="repeatable top-level NSO member (main|sdk|subsdk0..9); "
                             "requires a matching --nso-buildid")
    parser.add_argument("--nso-buildid", action="append", metavar="NAME=HEX64",
                        help="repeatable expected NSO build id from header[0x40:0x60] (64 hex)")
    parser.add_argument("--top", action="append", metavar="NAME=PATH",
                        help="repeatable top-level member stored under exactly NAME "
                             "([A-Za-z0-9._-]{1,40}, no slash)")
    args = parser.parse_args()

    tree = Path(args.tree).resolve()
    store = Path(args.store).resolve() if args.store else None
    out = Path(args.out).resolve()

    if not tree.is_dir():
        die(f"deploy tree directory not found: {tree}")
    if store is not None and not store.is_dir():
        die(f"store directory not found: {store}")
    if os.path.lexists(out):
        die(f"refusing to reuse an output zip: {out}")
    if not out.parent.is_dir():
        die(f"output directory not found: {out.parent}")
    temporary = out.with_name(out.name + ".partial")
    if os.path.lexists(temporary):
        die(f"refusing to reuse a temporary zip: {temporary}")

    label = args.name
    if label is not None:
        if not label or label != label.strip() or "/" in label or "\\" in label:
            die(f"--name must be one non-empty path-free label, got {label!r}")
        try:
            label_bytes = label.encode("utf-8")
        except UnicodeEncodeError as exc:
            die(f"--name is not encodable as UTF-8: {exc}")
        if len(label_bytes) > 200:
            die("--name is longer than 200 UTF-8 bytes")
    else:
        label_bytes = None

    nso_rows = collect_nso(args.nso, args.nso_buildid)
    nso_entries = [{"name": name, "bytes": size, "sha256": digest, "buildId": build_id}
                   for name, _path, size, digest, build_id in nso_rows]
    nso_names = {name for name, _path, _size, _digest, _build_id in nso_rows}

    top_rows = collect_top(args.top)
    top_entries = [{"name": name, "bytes": size, "sha256": digest}
                   for name, _path, size, digest in top_rows]
    top_names = {name for name, _path, _size, _digest in top_rows}
    nso_top_clash = sorted(nso_names & top_names)
    if nso_top_clash:
        die(f"--top name(s) already given via --nso: {nso_top_clash}")

    manifest_path = tree / DEPLOY_MANIFEST
    manifest_bytes, root_ready = load_deploy_manifest(tree)
    tree_rows = collect_tree(tree)
    store_info = collect_store(store) if store is not None else None
    catalog_rows = store_info[3] if store_info is not None else 0
    store_member_count = len(store_info[4]) if store_info is not None else 0

    expected, sources = build_expected(tree_rows, manifest_path, manifest_bytes, store_info,
                                       nso_rows, top_rows)
    other_bytes = sum(size for _sha, size in expected.values())
    member_count = len(expected) + 1

    stored_bytes = other_bytes
    package = None
    package_bytes = b""
    for _attempt in range(12):
        candidate, raw = render_package_info(tree, store, member_count, stored_bytes,
                                             catalog_rows, root_ready, nso_entries,
                                             top_entries)
        total = other_bytes + len(raw)
        if total == stored_bytes:
            package, package_bytes = candidate, raw
            break
        stored_bytes = total
    if package is None:
        die(f"{PACKAGE_INFO} size did not converge")
    expected[PACKAGE_INFO] = (hashlib.sha256(package_bytes).hexdigest(), len(package_bytes))
    if len(expected) != member_count:
        die("internal member accounting is inconsistent")
    if sum(size for _sha, size in expected.values()) != stored_bytes:
        die("stored byte accounting is inconsistent")

    renamed = False
    try:
        try:
            with zipfile.ZipFile(temporary, "x", zipfile.ZIP_STORED, allowZip64=True) as archive:
                if label_bytes is not None:
                    archive.comment = label_bytes
                for arcname in sorted(expected):
                    if arcname == PACKAGE_INFO:
                        continue
                    archive.write(sources[arcname], arcname)
                archive.writestr(PACKAGE_INFO, package_bytes, compress_type=zipfile.ZIP_STORED)
        except (OSError, zipfile.BadZipFile) as exc:
            io_die(f"cannot write {temporary}", exc)

        summary = verify_bundle(temporary, expected, package, package_bytes, manifest_bytes,
                                catalog_rows, store_member_count, root_ready, label,
                                nso_names | top_names)
        if os.path.lexists(out):
            die(f"refusing to overwrite an output that appeared while packing: {out}")
        try:
            os.rename(temporary, out)
        except OSError as exc:
            io_die(f"cannot rename {temporary} to {out}", exc)
        renamed = True
    finally:
        if not renamed:
            try:
                if os.path.lexists(temporary):
                    os.unlink(temporary)
            except OSError:
                pass

    print(f"make_boot_resource_package: wrote {out}: {summary['members']} members, "
          f"{summary['storedBytes']} stored bytes, catalog rows {catalog_rows}, "
          f"{STORE_PREFIX}members members {summary['storeMembers']}, "
          f"all STORED, CRC and SHA-256 verified")


if __name__ == "__main__":
    try:
        main()
    except SystemExit:
        raise
    except Exception as exc:
        die(f"internal error: {type(exc).__name__}: {exc}")
