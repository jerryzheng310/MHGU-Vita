#!/usr/bin/env python3
"""Pack the MHGU 1.4.0 Switch resources into one installable bundle for the Vita port.

The app reads its inputs from ux0:/data/mhxx/data (five exefs blobs plus the romfs tree) and the
game VPK carries none of them, so this tool produces the matching side of the delivery: a single
zip whose member names are already ux0-relative.  Extracting it on top of the emulator's ux0
directory is the whole deployment step:

    <Vita3K>/Vita3K/ux0/  +  MHGU-resources-1.4.0.zip  ->  ux0/data/mhxx/data/{main,...,romfs/...}

Why a packager instead of a folder copy: a 12 GB, 35k-file tree copied by hand can lose entries,
and the runtime only notices much later (one unreadable romfs entry aborts the whole boot-time
scan, src/aot/runtime/romfs.c).  So every limit the runtime enforces at boot is checked here, on
the machine that still has the source tree, and the bundle is refused instead of shipped:

  * the five exefs blobs exist with the exact byte sizes of the 1.4.0 dump (the same identity
    rule src/platform/vita/resource_check.c applies on the device);
  * romfs root contains nativeNX, the name the guest asks for;
  * path depth <= 32 (romfs.c scan bound), one component <= 254 bytes (its 256-byte dirent name),
    and the ux0 host path the runtime will build < 2048 bytes (FS_PATH_MAX in src/aot/runtime/fs.c);
  * no entry whose name starts with '.', because the boot-time scan skips those and the file would
    silently not exist on device;
  * no two entries in one directory whose names differ only by case: the target is NTFS, where the
    second one would overwrite the first during extraction.

Compression is STORED on purpose: the archives and movies are already compressed, so deflating
costs minutes of CPU and buys nothing.  Every failure is one loud line naming the step; there is no
partial success and no silent skip.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import zipfile
from pathlib import Path
from typing import NoReturn

EXIT_REFUSED = 90
CHUNK = 4 * 1024 * 1024

# The device-side identity rule, kept as the literal table from src/platform/vita/resource_check.c.
EXEFS_SIZES = (
    ('main', 14291042),
    ('sdk', 4139430),
    ('main.npdm', 1476),
    ('rtld', 7004),
    ('subsdk0', 3276847),
)
ZIP_PREFIX = 'data/mhxx/data/'
MANIFEST = 'MHGU-resources-manifest.json'

# Runtime bounds, repeated here so a refusal happens at packing time (file:line of the real check).
MAX_DEPTH = 32            # src/aot/runtime/romfs.c scan()
MAX_COMPONENT = 254       # romfs.c reads a 256-byte d_name and needs room for the NUL
MAX_HOST_PATH = 2048      # FS_PATH_MAX in src/aot/runtime/fs.c
HOST_PREFIX = 'ux0:/data/mhxx/data/romfs/'


def die(msg: str) -> NoReturn:
    os.write(2, f'make_resource_package: {msg}\n'.encode())
    raise SystemExit(EXIT_REFUSED)


def io_die(what: str, exc: BaseException) -> NoReturn:
    die(f'{what}: {exc}')


def sha256_of(path: Path) -> tuple[int, str]:
    h = hashlib.sha256()
    size = 0
    try:
        with path.open('rb') as stream:
            while True:
                block = stream.read(CHUNK)
                if not block:
                    break
                size += len(block)
                h.update(block)
    except OSError as exc:
        io_die(f'cannot read {path}', exc)
    return size, h.hexdigest()


def check_tree(romfs: Path) -> list[tuple[str, int]]:
    """Every runtime-side constraint the boot scan would apply, evaluated once here."""
    problems: list[str] = []
    rels: list[tuple[str, int]] = []
    for dirpath, dirnames, filenames in os.walk(romfs, onerror=lambda e: problems.append(f'walk: {e}')):
        base = Path(dirpath)
        rel_dir = base.relative_to(romfs).as_posix()
        for name in list(dirnames) + list(filenames):
            if name.startswith('.'):
                problems.append(f'dot-prefixed entry (the boot scan skips it): {rel_dir}/{name}')
            if len(name) > MAX_COMPONENT:
                problems.append(f'component longer than {MAX_COMPONENT}: {rel_dir}/{name}')
        dirnames.sort()
        filenames.sort()
        # NTFS folds case: two names that differ only by case would overwrite each other.
        seen: dict[str, str] = {}
        for name in list(dirnames) + list(filenames):
            key = name.casefold()
            if key in seen and seen[key] != name:
                problems.append(f'case collision on the target volume: {rel_dir}/{seen[key]} vs {name}')
            seen[key] = name
        for name in filenames:
            full = base / name
            rel = full.relative_to(romfs).as_posix()
            try:
                size = full.stat().st_size
            except OSError as exc:
                io_die(f'cannot stat {full}', exc)
            depth = len(Path(rel).parts)
            if depth > MAX_DEPTH:
                problems.append(f'depth {depth} > {MAX_DEPTH}: {rel}')
            if len(HOST_PREFIX + rel) >= MAX_HOST_PATH:
                problems.append(f'host path >= {MAX_HOST_PATH}: {rel}')
            if size == 0:
                problems.append(f'empty file: {rel}')
            rels.append((rel, size))
    if problems:
        for p in problems[:20]:
            os.write(2, f'make_resource_package: {p}\n'.encode())
        die(f'{len(problems)} structural problem(s) in {romfs}')
    rels.sort()
    return rels


def read_only(path: Path) -> list[str]:
    """The include list of a subset bundle: one source-relative prefix per line, '#' a comment.

    A prefix matches a romfs file when it is the file itself or one of its directories, so
    'romfs/nativeNX/arc/ui' takes that whole subtree and 'romfs/nativeNX/loc/arc/resident.arc' one file.
    An entry matching nothing is refused rather than ignored: a silently dropped line is how a subset
    bundle ends up missing the one arc the run needed.  exefs is NOT filtered -- resource_check.c verifies
    every exefs blob by exact size on the device, so a partial exefs would only be found after install."""
    entries: list[str] = []
    try:
        lines = path.read_text('utf-8').splitlines()
    except OSError as exc:
        io_die(f'cannot read {path}', exc)
    for line in lines:
        entry = line.strip()
        if not entry or entry.startswith('#'):
            continue
        if entry.startswith('/') or entry.startswith('romfs/') is False:
            die(f'only-list entry must be a romfs-relative path (romfs/...): {entry}')
        entries.append(entry.rstrip('/'))
    if not entries:
        die(f'only list holds no entries: {path}')
    return entries


def main() -> None:
    ap = argparse.ArgumentParser(description='Pack the 1.4.0 resources into one ux0-relative zip.')
    ap.add_argument('--source', required=True, help='the unpacked update directory holding exefs/ and romfs/')
    ap.add_argument('--out', required=True, help='directory for the bundle (must not exist yet)')
    ap.add_argument('--name', default='MHGU-resources-1.4.0.zip')
    ap.add_argument('--only', help='file of romfs/... prefixes: pack a subset (exefs always ships in full)')
    args = ap.parse_args()

    source = Path(args.source).resolve()
    out = Path(args.out).resolve()
    exefs, romfs = source / 'exefs', source / 'romfs'
    for d, what in ((source, 'source'), (exefs, 'exefs'), (romfs, 'romfs')):
        if not d.is_dir():
            die(f'{what} directory not found: {d}')
    if out.exists():
        die(f'refusing to reuse an output directory: {out}')
    try:
        out.mkdir(parents=True)
    except OSError as exc:
        io_die(f'cannot create {out}', exc)

    # 1. exefs identity: exact byte sizes first (cheap), hashes recorded for the manifest.
    exefs_rows = []
    for name, expected in EXEFS_SIZES:
        p = exefs / name
        if not p.is_file():
            die(f'exefs blob missing: {p}')
        size, digest = sha256_of(p)
        if size != expected:
            die(f'{name} is {size} bytes, the 1.4.0 dump needs {expected}')
        exefs_rows.append({'name': name, 'bytes': size, 'sha256': digest})

    # 2. romfs structure, then the tree itself.
    if not (romfs / 'nativeNX').is_dir():
        die(f'romfs root has no nativeNX directory: {romfs}')
    rels = check_tree(romfs)

    only: list[str] = []
    only_sha = ''
    if args.only:
        only_path = Path(args.only).resolve()
        if not only_path.is_file():
            die(f'only list not found: {only_path}')
        only = read_only(only_path)
        _only_bytes, only_sha = sha256_of(only_path)
        # The list is spelled the way the zip members are ('romfs/...'), while check_tree reports paths
        # relative to the romfs directory itself: one strip puts both in the same space.
        entries = [e[len('romfs/'):] for e in only]
        kept: list[tuple[str, int]] = []
        for rel, size in rels:
            for entry in entries:
                if rel == entry or rel.startswith(entry + '/'):
                    kept.append((rel, size))
                    break
        for entry in entries:  # a prefix that matched nothing is a typo in the list, not an empty subtree
            if not any(rel == entry or rel.startswith(entry + '/') for rel, _s in rels):
                die(f'only-list entry matches no file in the tree: romfs/{entry}')
        dropped = len(rels) - len(kept)
        dropped_bytes = sum(s for _r, s in rels) - sum(s for _r, s in kept)
        rels = kept
        print(f'make_resource_package: subset from {args.only}: {len(rels)} romfs files kept, '
              f'{dropped} files ({dropped_bytes} bytes) left out')

    bundle = out / args.name
    files = 0
    payload = 0
    manifest: dict = {}
    try:
        with zipfile.ZipFile(bundle, 'w', zipfile.ZIP_STORED, allowZip64=True) as zf:
            for row in exefs_rows:
                src = exefs / row['name']
                with src.open('rb') as fin, zf.open(ZIP_PREFIX + row['name'], 'w', force_zip64=True) as fout:
                    while True:
                        block = fin.read(CHUNK)
                        if not block:
                            break
                        fout.write(block)
                files += 1
                payload += row['bytes']
            for rel, _size in rels:
                src = romfs / rel
                with src.open('rb') as fin, zf.open(ZIP_PREFIX + 'romfs/' + rel, 'w', force_zip64=True) as fout:
                    written = 0
                    while True:
                        block = fin.read(CHUNK)
                        if not block:
                            break
                        fout.write(block)
                        written += len(block)
                if written != src.stat().st_size:
                    die(f'short copy while packing {rel}: {written} of {src.stat().st_size}')
                files += 1
                payload += written
            manifest = {
                'title': 'MHGU 1.4.0 Switch resources for the Vita port',
                'source': str(source),
                'extract_to': '<Vita3K>/Vita3K/ux0  (member names are ux0-relative, keep the tree as-is)',
                'root_in_zip': ZIP_PREFIX.rstrip('/'),
                'exefs': exefs_rows,
                'romfs_files': len(rels),
                'romfs_bytes': sum(size for _rel, size in rels),
                'subset': bool(only),
                'only_list': only,
                'only_list_sha256': only_sha,
                'subset_note': ('exefs is always complete (resource_check.c sizes); the romfs tree is '
                                'filtered, so a file outside this list fails at open with a real error'
                                if only else 'full 1.4.0 romfs'),
                'files_total': files + 1,
                'payload_bytes': payload,
                'runtime_checks': {'max_depth': MAX_DEPTH, 'max_component': MAX_COMPONENT,
                                   'max_host_path': MAX_HOST_PATH, 'stored_uncompressed': True},
            }
            zf.writestr(MANIFEST, json.dumps(manifest, indent=2, sort_keys=True) + '\n')
    except OSError as exc:
        io_die(f'cannot write {bundle}', exc)

    bundle_bytes, bundle_sha = sha256_of(bundle)
    with zipfile.ZipFile(bundle) as zf:
        bad = zf.testzip()
        if bad is not None:
            die(f'CRC check failed on {bad}')
        members = len(zf.namelist())
    report = dict(manifest)
    report.update({'bundle': str(bundle), 'bundle_bytes': bundle_bytes, 'bundle_sha256': bundle_sha,
                   'members': members, 'crc_verified': True})
    try:
        (out / 'report.json').write_text(json.dumps(report, indent=2, sort_keys=True) + '\n', 'utf-8')
    except OSError as exc:
        io_die('cannot write report.json', exc)
    print(json.dumps(report, indent=2, sort_keys=True))


if __name__ == '__main__':
    main()
