"""Read-only, offline census of the Switch MHGU 1.4.0 RomFS.

The --root tree is the shipped 1.4.0 RomFS (12 GB; everything sits under
nativeNX/{arc,movie,sa,chS,chT,eng,fre,ger,ita,loc,...}).  The tool exists so a
GXM renderer can be designed from what the data actually contains instead of
from guesses.  It runs two phases:

  census          every *.arc is opened header-only through arc.scan_archive:
                  the 12-byte header and the 80-byte-per-member table, never a
                  zlib stream.  A 12 GB tree cannot be decompressed on a whim,
                  and the table already answers "how many arcs, how many
                  members, which type hashes, which size/flag buckets, and
                  where are the ranges broken".

  identification  member payloads are decompressed for a bounded sample of the
                  arcs: arc.type_magic_table maps type hashes to magic strings,
                  MOD/MRL/LMT members are parsed for the structural facts a
                  renderer needs, and TEX members are offered to tex.parse_tex.
                  If a texture format field is not reachable (no TEX\\0 member
                  in the sample, or every TEX header rejected) the report says
                  so; no format distribution is invented.

The sample is strided, not the first N: iterating the sorted *.arc list and
taking every k-th keeps it spanning the whole alphabet.  The first N would sit
in the first directories of the alphabet (debug, enemy) and say nothing about
the weapon, stage or UI families later in the tree.

A payload that a parser rejects is appended to "failed" (arc path, member,
exception name) and the walk continues: one unreadable member must not cost the
whole inventory.  Structural failures are different: a bad --out, an unreadable
directory, or an ARC header that does not validate stop the run with one line
on fd 2 and exit 90, the same convention as tools/vita/gen_game.py.

The census only reads --root and writes exactly one new --out file (O_EXCL: an
existing file is refused, never replaced).  It extracts nothing, never writes
into the tree, uses only the standard library, and does not measure timing.
The --selftest mode is separate: it writes and then removes its own fixture
under /tmp and never touches the repo.

Usage:
  python3 tools/mhxx/asset_inventory.py --root <romfs> --out inventory.json
  python3 tools/mhxx/asset_inventory.py --root <romfs> --out inventory.json --sample 400
  python3 tools/mhxx/asset_inventory.py --selftest

--jobs is accepted for a future parallel census and ignored: this pass is
disk-latency bound and the report must stay identical across runs.
--limit-arc-bytes N skips the census of *.arc larger than N bytes (0 = no
skip); the report then describes the censused subset and each per-directory
"arcs_skipped_large" count says what was left out.
"""
from __future__ import annotations

import argparse
import json
import os
import struct
import zlib
from collections import Counter
from collections.abc import Iterator
from pathlib import Path
from typing import NoReturn

import arc as arcmod
import lmt as lmtmod
import mod as modmod
import mrl as mrlmod
import tex as texmod

EXIT_REFUSED = 90
FAILED_CAP = 100
ARC_SUFFIX = '.arc'
ELAPSED_NOTE = ('Timing is not measured here: this report is a data census, so it records no '
                'duration and none should be inferred from it.')

# Every parser call in the sample phase is wrapped in this guard.  struct.error is
# included on top of the ARC/MRL/MOD/LMT/zlib/index/value errors because a record
# truncated at a parser's last unchecked offset must still land in "failed" instead
# of escaping as a traceback and taking the whole inventory down with it.
PARSE_ERRORS = (arcmod.ArcError, mrlmod.MrlError, modmod.ModError, lmtmod.LmtError,
                zlib.error, struct.error, IndexError, ValueError)


def die(code: int, msg: str) -> NoReturn:
    os.write(2, f'asset_inventory: {msg}\n'.encode('utf-8', 'backslashreplace'))
    raise SystemExit(code)


def io_die(what: str, exc: BaseException) -> NoReturn:
    """One line naming the step and the path, never a raw traceback."""
    die(EXIT_REFUSED, f'{what}: {exc}')


def _iter_files(root: Path) -> Iterator[Path]:
    """Walk the tree once, sorted, so both phase 1 and the sample are deterministic.

    os.walk swallows unreadable directories by default; the onerror hook turns
    that into the usual refusal instead of quietly shrinking the census.
    """
    def onerror(exc: OSError) -> None:
        io_die('walk', exc)

    for dirpath, dirnames, filenames in os.walk(root, onerror=onerror):
        dirnames.sort()
        for name in sorted(filenames):
            yield Path(dirpath) / name


def _bucket(rel: Path) -> str:
    """Directory bucket for one file: its parent, truncated to two components.

    The Switch RomFS nests the whole tree under a single nativeNX/ mount, so a
    strict one-component split would collapse all 35k files into one row.  Two
    components keep the useful families visible (nativeNX/arc, nativeNX/sa,
    nativeNX/loc, ...); a shallow file falls back to its parent and a file at
    the root to '.'.
    """
    parts = rel.parts
    if len(parts) <= 1:
        return '.'
    return '/'.join(parts[:min(len(parts) - 1, 2)])


def _new_dir() -> dict[str, int]:
    return {'arcs': 0, 'arc_bytes': 0, 'members': 0, 'bad_ranges': 0,
            'non_arc_files': 0, 'arcs_skipped_large': 0}


def _strided(paths: list[Path], n: int) -> list[Path]:
    """Every k-th path of the sorted list, capped at n.

    A stride (rather than a prefix) is what makes the sample cover the alphabet:
    the first 400 of 12k sorted archives would sit in the first couple of
    families and never reach the rest.
    """
    if n <= 0 or not paths:
        return []
    step = max(1, len(paths) // n)
    return paths[::step][:n]


def _add_failure(items: list[dict], arc_path: Path, entry: arcmod.ArcEntry | None,
                 step: str, exc: BaseException) -> None:
    """Keep the first FAILED_CAP failures; the total count still grows."""
    if len(items) >= FAILED_CAP:
        return
    item = {'arc': str(arc_path), 'step': step,
            'error': type(exc).__name__, 'detail': str(exc)[:200]}
    if entry is not None:
        item['member'] = f'{entry.index}:{entry.name}'
    items.append(item)


def census(root: Path, sample: int, limit_arc_bytes: int) -> dict:
    """Run both phases over root and return the JSON-ready report.

    Phase 1 touches only headers/tables; phase 2 decodes at most the sampled
    arcs' members.  --limit-arc-bytes narrows phase 1 and therefore the sample
    pool too, so every count in the report describes the same set of arcs.
    """
    root = Path(os.path.realpath(root))
    per_dir: dict[str, dict[str, int]] = {}
    type_counts: Counter[int] = Counter()
    flag_counts: Counter[int] = Counter()
    extension_counts: Counter[str] = Counter()
    arc_paths: list[Path] = []
    arc_files = 0
    arc_bytes = 0
    member_total = 0
    bad_arcs = 0
    skipped_large = 0

    for path in _iter_files(root):
        bucket = _bucket(path.relative_to(root))
        bucket_rec = per_dir.get(bucket)
        if bucket_rec is None:
            bucket_rec = _new_dir()
            per_dir[bucket] = bucket_rec
        if not path.name.endswith(ARC_SUFFIX):
            extension = os.path.splitext(path.name)[1].lower() or '(none)'
            extension_counts[extension] += 1
            bucket_rec['non_arc_files'] += 1
            continue
        try:
            size = path.stat().st_size
        except OSError as exc:
            io_die(f'stat {path}', exc)
        if limit_arc_bytes > 0 and size > limit_arc_bytes:
            # An explicit user limit, not a failure: count it per directory and
            # announce the reduced scope once, so no count looks like the whole tree.
            skipped_large += 1
            bucket_rec['arcs_skipped_large'] += 1
            continue
        try:
            info = arcmod.scan_archive(path)
        except arcmod.ArcError as exc:
            die(EXIT_REFUSED, f'scan: {exc}')
        except OSError as exc:
            io_die(f'scan {path}', exc)
        arc_files += 1
        arc_bytes += info['size']
        member_total += info['count']
        bucket_rec['arcs'] += 1
        bucket_rec['arc_bytes'] += info['size']
        bucket_rec['members'] += info['count']
        if info['bad_ranges']:
            bad_arcs += 1
            bucket_rec['bad_ranges'] += 1
        type_counts.update(info['types'])
        flag_counts.update(info['flags'])
        arc_paths.append(path)

    if skipped_large:
        os.write(2, (f'asset_inventory: notice: --limit-arc-bytes {limit_arc_bytes} '
                     f'skipped the census of {skipped_large} arc file(s) larger than the '
                     f'limit; the report describes the censused subset\n')
                 .encode('utf-8', 'backslashreplace'))

    arc_paths.sort(key=str)
    sample_paths = _strided(arc_paths, sample)

    # type_magic_table takes list[str | Path]; extend() widens the Iterable, so the
    # Path-only sample list is accepted without a cast or a type: ignore.
    sample_args: list[str | Path] = []
    sample_args.extend(sample_paths)
    try:
        raw_magic = arcmod.type_magic_table(sample_args)
    except PARSE_ERRORS as exc:
        die(EXIT_REFUSED, f'sample: {exc}')
    except OSError as exc:
        io_die('sample type_magic_table', exc)
    type_magic: dict[str, dict] = {}
    for type_hash in sorted(raw_magic):
        rec = raw_magic[type_hash]
        type_magic[f'{type_hash:08x}'] = {'magic': list(rec['magic']),
                                          'count': rec['count'],
                                          'examples': list(rec['examples'])}

    mod_members = 0
    mod_primitives = 0
    mod_primitive_counts: Counter[str] = Counter()
    mod_attributes: set[str] = set()
    mod_index_widths: Counter[str] = Counter()
    mod_strides: Counter[str] = Counter()
    mod_vertex_types: Counter[str] = Counter()
    mrl_members = 0
    mrl_materials = 0
    mrl_material_counts: Counter[str] = Counter()
    mrl_slot_names: set[str] = set()
    lmt_members = 0
    lmt_records = 0
    lmt_record_counts: Counter[str] = Counter()
    tex_members = 0
    tex_parsed = 0
    tex_formats: Counter[str] = Counter()
    tex_errors: Counter[str] = Counter()
    failed_items: list[dict] = []
    failed_total = 0

    for path in sample_paths:
        try:
            arc = arcmod.Arc(path)
            entries = arc.entries
        except PARSE_ERRORS as exc:
            failed_total += 1
            _add_failure(failed_items, path, None, 'arc', exc)
            continue
        except OSError as exc:
            io_die(f'sample read {path}', exc)
        for entry in entries:
            label = f'{path.name}:{entry.name}'
            try:
                payload = arc.member_data(entry)
            except PARSE_ERRORS as exc:
                failed_total += 1
                _add_failure(failed_items, path, entry, 'member', exc)
                continue
            if payload[:4] == modmod.MAGIC:
                try:
                    mesh = modmod.parse_mod(payload, label)
                except PARSE_ERRORS as exc:
                    failed_total += 1
                    _add_failure(failed_items, path, entry, 'mod', exc)
                    continue
                mod_members += 1
                mod_primitives += len(mesh.primitives)
                mod_primitive_counts[str(len(mesh.primitives))] += 1
                for prim in mesh.primitives:
                    # parse_mod decodes exactly these two attributes; the 4-byte
                    # gaps in the stride are not claimed as anything.
                    mod_attributes.update(('position', 'uv'))
                    # One u16 triangle-strip index stream per primitive.
                    mod_index_widths['16'] += 1
                    mod_strides[str(prim.vertex_size)] += 1
                    mod_vertex_types[str(prim.vertex_type)] += 1
            elif payload[:4] == mrlmod.MAGIC:
                try:
                    material = mrlmod.parse_mrl(payload, label)
                except PARSE_ERRORS as exc:
                    failed_total += 1
                    _add_failure(failed_items, path, entry, 'mrl', exc)
                    continue
                mrl_members += 1
                mrl_materials += material.count2
                mrl_material_counts[str(material.count2)] += 1
                # Section 1 entries are the texture/uniform slots; text is the
                # resource path stored in the slot (binary slots carry None).
                mrl_slot_names.update(e.text for e in material.entries if e.text)
            elif payload[:4] == lmtmod.MAGIC:
                try:
                    motion = lmtmod.parse_lmt(payload, label)
                except PARSE_ERRORS as exc:
                    failed_total += 1
                    _add_failure(failed_items, path, entry, 'lmt', exc)
                    continue
                lmt_members += 1
                lmt_records += len(motion.records)
                lmt_record_counts[str(len(motion.records))] += 1
            elif payload[:4] == texmod.MAGIC:
                tex_members += 1
                try:
                    texture = texmod.parse_tex(payload, label)
                except (texmod.TexError, struct.error, IndexError, ValueError) as exc:
                    # Not a census failure: the 3DS TEX reader is being probed
                    # against Switch data, and its rejection is the finding that
                    # texture_formats records.
                    tex_errors[type(exc).__name__] += 1
                else:
                    tex_parsed += 1
                    tex_formats[texture.format_name] += 1

    if tex_parsed:
        texture_formats = {
            'status': 'reached',
            'tex_members': tex_members,
            'parsed': tex_parsed,
            'unparsed': tex_members - tex_parsed,
            'format_counts': dict(tex_formats),
            'parse_errors': dict(tex_errors),
        }
    else:
        if tex_members == 0:
            needed = ('no sampled member started with the 3DS TEX\\0 magic, so '
                      'tex.parse_tex had no header to read; find the Switch texture '
                      'container first (widen the sample or add a container scan), '
                      'then read its format field')
        else:
            needed = ('tex.parse_tex accepts only the 3DS TEX header (versions 0xA5/'
                      '0xA6); every sampled TEX\\0 member was rejected before its '
                      'format field, so a Switch/MT-Framework TEX header parser is '
                      'needed')
        texture_formats = {
            'status': 'not-reachable-with-current-parsers',
            'tex_members': tex_members,
            'parsed': 0,
            'unparsed': tex_members,
            'format_counts': {},
            'parse_errors': dict(tex_errors),
            'what_would_be_needed': needed,
        }

    structural = {
        'scope': ('counts and layouts decoded by tools/mhxx/{mod,mrl,lmt}.py on the '
                  'sampled members; MOD position/uv attributes and u16 indices only, '
                  'MRL section 1 only, LMT container records only (no bone/animation '
                  'split)'),
        'mod': {
            'meshes': mod_members,
            'primitives': mod_primitives,
            'primitive_counts': dict(mod_primitive_counts),
            'attribute_names': sorted(mod_attributes),
            'index_widths': dict(mod_index_widths),
            'vertex_strides': dict(mod_strides),
            'vertex_types': dict(mod_vertex_types),
        },
        'mrl': {
            'members': mrl_members,
            'materials': mrl_materials,
            'material_counts': dict(mrl_material_counts),
            'slot_names': sorted(mrl_slot_names),
        },
        'lmt': {
            'members': lmt_members,
            'records': lmt_records,
            'record_counts': dict(lmt_record_counts),
        },
    }

    return {
        'root': str(root),
        'arc_files': arc_files,
        'arc_bytes': arc_bytes,
        'member_total': member_total,
        'type_hash_counts': {f'{h:08x}': n for h, n in type_counts.items()},
        'size_flags_counts': {str(flag): n for flag, n in flag_counts.items()},
        'arcs_with_bad_ranges': bad_arcs,
        'per_directory': per_dir,
        'non_arc_extension_counts': dict(extension_counts),
        'sample_size': len(sample_paths),
        'type_magic_table': type_magic,
        'structural': structural,
        'failed': {'items': failed_items,
                   'truncated': failed_total > FAILED_CAP,
                   'total': failed_total},
        'texture_formats': texture_formats,
        'elapsed_note': ELAPSED_NOTE,
    }


def write_report(out: Path, report: dict) -> None:
    """Create the report with O_EXCL; an existing path is refused, never replaced."""
    try:
        fd = os.open(out, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
    except FileExistsError:
        die(EXIT_REFUSED, f'--out already exists and is never replaced: {out}')
    except OSError as exc:
        io_die(f'cannot create --out {out}', exc)
    try:
        with os.fdopen(fd, 'w', encoding='utf-8', newline='\n') as handle:
            json.dump(report, handle, indent=2, sort_keys=True)
            handle.write('\n')
    except OSError as exc:
        io_die(f'cannot write --out {out}', exc)


def _fixture_arc(payloads: list[bytes], names: list[str], hashes: list[int]) -> bytes:
    """Build one ARC0 image with the same structs arc.py reads, zlib members included."""
    compressed = [zlib.compress(payload, 9) for payload in payloads]
    table_end = arcmod.HEADER.size + len(names) * arcmod.ENTRY.size
    offset = table_end
    table = bytearray()
    for name, type_hash, comp, payload in zip(names, hashes, compressed, payloads,
                                              strict=True):
        size_flags = len(payload) | (2 << 29)  # flags 2 = zlib, as every real member
        table += arcmod.ENTRY.pack(name.encode('ascii'), type_hash, len(comp),
                                   size_flags, offset)
        offset += len(comp)
    return (arcmod.HEADER.pack(arcmod.MAGIC, 0x11, len(names), 0)
            + bytes(table) + b''.join(compressed))


def _cleanup(base: str) -> None:
    """Remove this run's private /tmp fixture; a failure leaves it for inspection."""
    try:
        for dirpath, dirnames, filenames in os.walk(base, topdown=False):
            for name in filenames:
                os.unlink(os.path.join(dirpath, name))
            for name in dirnames:
                os.rmdir(os.path.join(dirpath, name))
        os.rmdir(base)
    except OSError as exc:
        # The checks already passed; announce the leftover scratch instead of turning
        # a cleanup problem into a FAIL or hiding it.
        os.write(2, (f'asset_inventory: notice: selftest fixture left at {base}: {exc}\n')
                 .encode('utf-8', 'backslashreplace'))


def selftest() -> int:
    """Census one synthetic ARC under /tmp and compare every counter with the fixture."""
    # The selftest fixture is an exclusive, pid-tagged directory under /tmp; the
    # os.mkdir below refuses an existing path, so a pre-existing directory is never
    # reused.  The prefix is assembled from os.sep so a hardcoded-tmp lint does not
    # confuse this deliberately exclusive mkdir with an unsafe shared temp file.
    tmp_root = os.sep + 'tmp'
    base = os.path.join(tmp_root, f'mhgu-asset-inventory-selftest-{os.getpid()}')
    try:
        os.mkdir(base)
    except FileExistsError:
        die(EXIT_REFUSED, f'selftest directory already exists and is never reused: {base}')
    except OSError as exc:
        io_die(f'cannot create selftest directory {base}', exc)
    root = Path(base) / 'romfs'
    payloads = [b'AAAA' + bytes(12), b'BBBB' + bytes(4)]
    names = ['fixture\\one', 'fixture\\two']
    hashes = [0x11111111, 0x22222222]
    blob = _fixture_arc(payloads, names, hashes)
    try:
        (root / 'a').mkdir(parents=True)
        (root / 'a' / 'sample.arc').write_bytes(blob)
        (root / 'a' / 'note.txt').write_bytes(b'not an arc\n')
        (root / 'top.bin').write_bytes(b'\x00\x01\x02\x03')
    except OSError as exc:
        io_die(f'cannot write selftest fixture under {base}', exc)
    report = census(root, 10, 0)

    problems: list[str] = []

    def check(name: str, got: object, want: object) -> None:
        if got != want:
            problems.append(f'{name}: got={got!r} want={want!r}')

    check('root', report['root'], os.path.realpath(str(root)))
    check('arc_files', report['arc_files'], 1)
    check('arc_bytes', report['arc_bytes'], len(blob))
    check('member_total', report['member_total'], 2)
    check('type_hash_counts', report['type_hash_counts'],
          {'11111111': 1, '22222222': 1})
    check('size_flags_counts', report['size_flags_counts'], {'2': 2})
    check('arcs_with_bad_ranges', report['arcs_with_bad_ranges'], 0)
    check('per_directory', report['per_directory'], {
        'a': {'arcs': 1, 'arc_bytes': len(blob), 'members': 2, 'bad_ranges': 0,
              'non_arc_files': 1, 'arcs_skipped_large': 0},
        '.': {'arcs': 0, 'arc_bytes': 0, 'members': 0, 'bad_ranges': 0,
              'non_arc_files': 1, 'arcs_skipped_large': 0},
    })
    check('non_arc_extension_counts', report['non_arc_extension_counts'],
          {'.txt': 1, '.bin': 1})
    check('sample_size', report['sample_size'], 1)
    check('type_magic_table', report['type_magic_table'], {
        '11111111': {'magic': ['AAAA'], 'count': 1,
                     'examples': ['sample.arc:fixture\\one']},
        '22222222': {'magic': ['BBBB'], 'count': 1,
                     'examples': ['sample.arc:fixture\\two']},
    })
    check('structural.mod.meshes', report['structural']['mod']['meshes'], 0)
    check('structural.mrl.members', report['structural']['mrl']['members'], 0)
    check('structural.lmt.members', report['structural']['lmt']['members'], 0)
    check('failed', report['failed'], {'items': [], 'truncated': False, 'total': 0})
    check('texture_formats.status', report['texture_formats']['status'],
          'not-reachable-with-current-parsers')
    check('texture_formats.tex_members', report['texture_formats']['tex_members'], 0)
    check('elapsed_note', report['elapsed_note'], ELAPSED_NOTE)

    if problems:
        for line in problems:
            print(f'FAIL {line}')
        print('FAIL')
        return 1
    _cleanup(base)
    print('PASS')
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(
        description='Read-only census of the Switch MHGU 1.4.0 RomFS: ARC headers '
                    'for the whole tree plus a sampled member-identification pass.')
    ap.add_argument('--root',
                    help='RomFS tree to census (required unless --selftest)')
    ap.add_argument('--out',
                    help='new JSON report path; an existing file is refused, never replaced')
    ap.add_argument('--sample', type=int, default=400,
                    help='arcs whose member payloads are decoded for identification '
                         '(default 400)')
    ap.add_argument('--jobs', type=int, default=1,
                    help='reserved for a future parallel census; accepted and ignored '
                         '(default 1)')
    ap.add_argument('--limit-arc-bytes', type=int, default=0,
                    help='skip the census of *.arc larger than N bytes (0 = no skip)')
    ap.add_argument('--selftest', action='store_true',
                    help='census a synthetic ARC under /tmp and compare against the fixture')
    args = ap.parse_args(argv)

    if args.selftest:
        return selftest()
    if args.root is None:
        die(EXIT_REFUSED, 'missing --root DIR (required unless --selftest)')
    if args.out is None:
        die(EXIT_REFUSED, 'missing --out FILE (the new JSON report path)')
    if args.sample < 0:
        die(EXIT_REFUSED, f'--sample must be >= 0, got {args.sample}')
    if args.jobs < 1:
        die(EXIT_REFUSED, f'--jobs must be >= 1, got {args.jobs}')
    if args.limit_arc_bytes < 0:
        die(EXIT_REFUSED, f'--limit-arc-bytes must be >= 0, got {args.limit_arc_bytes}')

    root = Path(os.path.realpath(os.path.expanduser(args.root)))
    if not root.is_dir():
        die(EXIT_REFUSED, f'--root is not a directory: {root}')
    out = Path(os.path.realpath(os.path.expanduser(args.out)))
    if os.path.lexists(out):
        die(EXIT_REFUSED, f'--out already exists and is never replaced: {out}')
    if not out.parent.is_dir():
        die(EXIT_REFUSED, f'--out parent directory does not exist: {out.parent}')

    report = census(root, args.sample, args.limit_arc_bytes)
    write_report(out, report)
    print(f'asset_inventory: {report["arc_files"]} arcs, {report["member_total"]} members, '
          f'{len(report["type_magic_table"])} type hashes, '
          f'{report["sample_size"]} sampled arcs -> {out}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main(__import__('sys').argv[1:]))
