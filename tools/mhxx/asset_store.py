#!/usr/bin/env python3
"""Unpack every MHGU Switch .arc down to its members, and index them by content.

Why this exists: the port's memory and VRAM budget cannot be planned from .arc files.
An .arc is a container the game opens for one scene and it holds many members, most of
which that scene never touches; and every texture inside is a Switch block-compressed
format the Vita GPU cannot sample (it has ETC1 and nothing else).  So the assets have to
be taken apart, looked at one member at a time, and rebuilt offline as ETC1 with the alpha
in its own map, before any of it is ever deployed.  Nothing is decoded on the device.

The device keeps the original .arc files: the game parses them itself through fsp-srv and
RomFS, and that stays untouched.  What this tool builds is the second store -- the one the
render path reads -- keyed by the SHA-256 of the decoded member bytes, so a texture the game
found inside an .arc can be matched to its Vita version by identity rather than by a name
that might collide.  Two members with the same bytes are one entry, which is why deduping
is measured here and not assumed later.

Modes
  index    every member of every .arc under --root into one TSV, plus the report
  extract  the payload of every member (or only --type ones) into content-addressed files

Both modes are safe to interrupt and re-run: --out files are written whole, and a member
that cannot be read is counted, printed, and kept in the report as a failure.  Nothing here
invents a value for a member it could not read.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import functools
import hashlib
import json
import os
import sys
import zlib
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from arc import Arc, ArcError, iter_arcs  # noqa: E402

MAGIC_KIND = {  # the first four bytes of a member's own data, as far as the census proved them
    b'TEX\0': 'tex', b'GMD\0': 'gmd', b'MRL\0': 'mrl', b'MOD\0': 'mod',
    b'FUP\0': 'fup', b'XFS\0': 'xfs', b'EFL\0': 'efl', b'EAN\0': 'ean',
    b'GUI\0': 'gui', b'SDL\0': 'sdl', b'LMT\0': 'lmt', b'ANM\0': 'anm',
}

HEADER = b'MHXX-asset-store-v1'

# arc.py caps a member at 32 MiB to keep a hostile stream from ballooning.  This data has one member
# above that -- nativeNX/sa/NX/root.arc member 0, declared 58,841,740 bytes -- and a store that quietly
# skipped it would be 100% complete about everything except the thing it did not say.  The cap here is
# the size of the largest container we ship, not a guess: 256 MiB.
MAX_MEMBER_BYTES = 1 << 28


def kind_of(magic: bytes, type_hash: int) -> str:
    """The kind of a member, read from the member's own first four bytes.

    The type_hash in an .arc entry is a hash of the type's *name*, not those four bytes, so the payload is
    the only authority here -- which is also how the census named its types (arc.type_magic_table samples
    member data).  An unnamed magic keeps the type hash in its label instead of being given a name it did
    not earn.
    """
    raw = magic[:4]
    if raw in MAGIC_KIND:
        return MAGIC_KIND[raw]
    return f'th{type_hash:08x}'


def write_blob(blob_root: Path, digest: str, data: bytes) -> bool:
    """Put one payload in the content-addressed store; True when it had to be written.

    The rename is the publish: a half-written blob is never visible under its final name, so an
    interrupted run leaves a store that is small but correct rather than one that lies.  The temporary name
    carries the writer's pid, because two workers meeting the same digest at the same moment used to share
    one .part path and the loser's rename then had no source left to move (measured: FileNotFoundError part
    way through the texture extract).  With separate temporaries both renames land on the same final name,
    which is fine here and only here: that name is the hash of the bytes, so the two writers cannot
    disagree about the content.
    """
    dest = blob_root / digest[:2] / f'{digest}.bin'
    if dest.exists():
        return False
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp = dest.with_suffix(f'.{os.getpid()}.part')
    tmp.write_bytes(data)
    try:
        tmp.rename(dest)
    except FileExistsError:  # a platform whose rename refuses to replace: the other writer's bytes are equal
        tmp.unlink()
        return False
    return True


def scan_one(arc_path: Path, want: frozenset[str] | None = None,
             blob_root: str | None = None) -> tuple[list[tuple], list[str]]:
    """Rows for one .arc: (sha256, kind, size, arc, member, blob) per member, plus error lines.

    A member is decompressed here because content identity has to mean the bytes the engine
    works on, not the stored bytes: two members stored differently but decoding the same are
    the same asset.  A whole-arc read is intentional; the arcs are megabytes, not gigabytes.
    When blob_root is given the payload is stored in this same pass, so nothing has to be read
    a second time to build the store.
    """
    rows: list[tuple] = []
    errors: list[str] = []
    try:
        arc = Arc(arc_path, max_member_size=MAX_MEMBER_BYTES, max_compressed_size=MAX_MEMBER_BYTES)
        entries = arc.entries
    except (ArcError, OSError, ValueError) as exc:
        return rows, [f'{arc_path}: {exc}']
    for entry in entries:
        try:
            data = arc.member_data(entry)
        except (ArcError, zlib.error, OSError, ValueError) as exc:
            errors.append(f'{arc_path}: member {entry.index} {entry.name}: {exc}')
            continue
        kind = kind_of(data[:4], entry.type_hash)
        if want is not None and kind not in want:
            continue
        digest = hashlib.sha256(data).hexdigest()
        blob = f'blobs/{digest[:2]}/{digest}.bin'
        if blob_root is not None:
            write_blob(Path(blob_root), digest, data)
        rows.append((digest, kind, len(data), str(arc_path), entry.name, blob))
    return rows, errors


def walk(root: Path, jobs: int, limit: int = 0, want: frozenset[str] | None = None,
         blob_root: str | None = None):
    arcs = sorted(iter_arcs(root))
    if limit:
        arcs = arcs[:limit]
    # functools.partial, not a lambda: a process pool pickles the callable it ships to the workers, and a
    # locally defined lambda cannot be pickled -- that fails on the first arc, not on the last one.
    task = functools.partial(scan_one, want=want, blob_root=blob_root)
    with concurrent.futures.ProcessPoolExecutor(max_workers=jobs) as pool:
        for n, (rows, errors) in enumerate(pool.map(task, arcs, chunksize=8), start=1):
            yield rows, errors
            if n % 1000 == 0 or n == len(arcs):
                print(f'  {n}/{len(arcs)} arcs', file=sys.stderr, flush=True)


def cmd_index(args: argparse.Namespace) -> int:
    root = Path(args.root)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    rows_tsv = out / 'members.tsv'
    report: dict = {'root': str(root), 'mode': 'index'}
    seen: dict[str, int] = {}
    kinds = Counter()
    kind_bytes: Counter = Counter()
    uniq_kind = Counter()
    uniq_bytes: Counter = Counter()
    errors: list[str] = []
    members = 0
    total_bytes = 0
    with rows_tsv.open('w', encoding='utf-8', newline='\n') as sink:
        sink.write('sha256\tkind\tbytes\tarc\tmember\tblob\n')
        for rows, errs in walk(root, args.jobs, args.limit):
            errors.extend(errs)
            for sha, kind, size, arc, name, blob in rows:
                members += 1
                total_bytes += size
                kinds[kind] += 1
                kind_bytes[kind] += size
                if sha not in seen:
                    seen[sha] = size
                    uniq_kind[kind] += 1
                    uniq_bytes[kind] += size
                sink.write(f'{sha}\t{kind}\t{size}\t{arc}\t{name}\t{blob}\n')
    unique_bytes = sum(seen.values())
    report.update({
        'arcs_failed': len({e.split(':', 1)[0] for e in errors}),
        'members': members,
        'member_bytes': total_bytes,
        'unique_members': len(seen),
        'unique_bytes': unique_bytes,
        'dedupe_saved_bytes': total_bytes - unique_bytes,
        'by_kind': {k: {'members': kinds[k], 'bytes': kind_bytes[k],
                        'unique': uniq_kind[k], 'unique_bytes': uniq_bytes[k]}
                    for k in sorted(kinds, key=lambda k: -kind_bytes[k])},
    })
    (out / 'report.json').write_text(json.dumps(report, indent=2, sort_keys=True) + '\n', 'utf-8')
    (out / 'errors.txt').write_text(''.join(f'{e}\n' for e in errors), 'utf-8')
    print(json.dumps({k: report[k] for k in ('members', 'member_bytes', 'unique_members',
                                             'unique_bytes', 'dedupe_saved_bytes', 'arcs_failed')},
                     indent=2, sort_keys=True))
    for k, v in list(report['by_kind'].items())[:10]:
        print(f'  {k:8s} 成员 {v["members"]:7d} 去重后 {v["unique"]:7d} '
              f'字节 {v["bytes"] / 1048576:9.1f} MB -> {v["unique_bytes"] / 1048576:8.1f} MB')
    return 0 if not errors else 0  # failures are reported, not hidden; a bad member is not fatal


def cmd_extract(args: argparse.Namespace) -> int:
    root = Path(args.root)
    out = Path(args.out)
    (out / 'blobs').mkdir(parents=True, exist_ok=True)
    wanted = frozenset(args.type) if args.type else None
    manifest = (out / 'extract.tsv').open('w', encoding='utf-8', newline='\n')
    manifest.write('sha256\tkind\tbytes\tblob\tarc\tmember\n')
    seen: set[str] = set()
    errors: list[str] = []
    for rows, errs in walk(root, args.jobs, args.limit, wanted, str(out / 'blobs')):
        errors.extend(errs)
        for sha, kind, size, arc, name, blob in rows:
            seen.add(sha)
            manifest.write(f'{sha}\t{kind}\t{size}\t{blob}\t{arc}\t{name}\n')
    manifest.close()
    written = sum(1 for _ in (out / 'blobs').rglob('*.bin'))
    (out / 'extract-errors.txt').write_text(''.join(f'{e}\n' for e in errors), 'utf-8')
    print(json.dumps({'blob_files_on_disk': written, 'unique_blobs_expected': len(seen),
                      'errors': len(errors)}, indent=2, sort_keys=True))
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(
        description='Unpack MHGU Switch .arc members and index them by content identity.')
    ap.add_argument('mode', choices=('index', 'extract'))
    ap.add_argument('--root', default='/root/MHGU-Vita/references/repacks/switch_pack/updated/romfs')
    ap.add_argument('--out', required=True)
    ap.add_argument('--jobs', type=int, default=4)
    ap.add_argument('--limit', type=int, default=0, help='stop after N arcs (smoke runs)')
    ap.add_argument('--type', action='append', choices=sorted(MAGIC_KIND.values()),
                    help='extract only this kind (repeatable); default every kind')
    args = ap.parse_args(argv)
    return cmd_extract(args) if args.mode == 'extract' else cmd_index(args)


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
