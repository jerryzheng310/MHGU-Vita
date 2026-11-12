#!/usr/bin/env python3
"""Read-only, header/table-only type inventory of the unpacked Switch RomFS.

This is not a converter and it does not build a package.  It walks the
development-machine input, writes one line per ARC table entry and one line per
loose file, and records the type_hash census so a later pass can see which
resource families exist before any of them can be called supported.

ARC files are opened for the 16-byte header and the 80-byte entry table only:
the Arc class (which reads a whole file) is not used.  A type gets at most one
small sample: for flags==2 (the only proved zlib flag) the first 4096
compressed bytes are offered to zlib.decompressobj(max_length=64).  That is a
bounded prefix probe, never a full decode, CRC check or length check.  If the
prefix does not yield a magic in asset_store.MAGIC_KIND the type stays unknown;
flags other than 2 are not guessed as another codec.  No member payload is
copied anywhere and no partial/full conversion output is produced.

Symlinks and non-regular files are never followed.  Every file-level error is
kept in inventory.json and makes complete=false; unknown types are not scan
errors, they are reported as unsupported/unknown so they cannot be mistaken for
converted resources.  The output directory must be new and outside the input;
failed output directories are left in place, not cleaned or retried.
"""
from __future__ import annotations

import argparse
import json
import os
import stat
import sys
import zlib
from dataclasses import dataclass
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from arc import ENTRY, HEADER, MAGIC, ArcError  # noqa: E402
from asset_store import MAGIC_KIND, kind_of  # noqa: E402

EXIT_REFUSED = 90
ARC_SUFFIX = '.arc'
ARC_PROBE_BYTES = 4096
ARC_PREFIX_BYTES = 64
LOOSE_PREFIX_BYTES = 64
MEDIA_CANDIDATE_CAP = 100

# Names seen in this RomFS or in docs/formats: candidates only, never codec claims.
MEDIA_EXTENSIONS = frozenset({
    '.mp4', '.moflex', '.opus', '.adpcm', '.stqr', '.brstm', '.bcstm',
    '.bfstm', '.bms', '.idsp', '.hca', '.wav', '.mp3', '.ogg', '.flac',
    '.webm', '.thp', '.bk2',
})
MEDIA_MAGICS = {
    b'OggS': 'ogg-container', b'RIFF': 'riff-container',
    b'fLaC': 'flac-stream', b'ID3': 'mpeg-audio-tag',
    b'\xff\xfb': 'mpeg-audio', b'FSTM': 'fstm-container',
    b'BFSAR': 'bfsar-container', b'HCA\0': 'hca-container',
    b'ADX\0': 'adx-stream', b'THP\0': 'thp-container',
}


class InventoryError(Exception):
    pass


@dataclass
class Entry:
    index: int
    name: str
    type_hash: int
    compressed_size: int
    declared_size: int
    flags: int
    offset: int
    bounds_ok: bool
    overlap: bool = False


def _error(errors: list, path: str, step: str, error: str, detail: object = '',
           member=None, index=None) -> None:
    rec = {'path': path, 'step': step, 'error': str(error),
           'detail': str(detail)[:300]}
    if member is not None:
        rec['member'] = member
    if index is not None:
        rec['index'] = index
    errors.append(rec)


def _prepare(raw_root: str, raw_out: str) -> tuple[Path, Path]:
    root = Path(raw_root)
    if root.is_symlink():
        raise InventoryError(f'--romfs must not be a symlink: {root}')
    try:
        root = root.resolve(strict=True)
    except OSError as exc:
        raise InventoryError(f'--romfs does not resolve: {exc}') from exc
    if not root.is_dir():
        raise InventoryError(f'--romfs is not a directory: {root}')
    out = Path(raw_out)
    if os.path.lexists(out):
        raise InventoryError(f'--out already exists (even empty): {out}')
    try:
        out = out.resolve(strict=False)
    except OSError as exc:
        raise InventoryError(f'cannot resolve --out: {exc}') from exc
    if out == root or out.is_relative_to(root):
        raise InventoryError(f'--out must not be inside --romfs: {out}')
    if root.is_relative_to(out):
        raise InventoryError(f'--out must not be an ancestor of --romfs: {out}')
    try:
        os.mkdir(out)
    except FileExistsError as exc:
        raise InventoryError(f'--out appeared during the check: {out}') from exc
    except OSError as exc:
        raise InventoryError(f'cannot create --out {out}: {exc}') from exc
    return root, out


def _new_type() -> dict:
    return {'arcs': 0, 'entries': 0, 'compressed_entries': 0,
            'compressed_bytes': 0, 'declared_bytes': 0,
            'max_compressed_bytes': 0, 'max_member': None, 'flags': {},
            'bad_entries': 0, 'sample': None}


def _probe(f, entry: Entry, rel: str, errors: list) -> dict:
    sample = {'arc': rel, 'entry': entry.name, 'index': entry.index,
              'flags': entry.flags, 'compressed_size': entry.compressed_size,
              'declared_size': entry.declared_size, 'compressed_bytes_read': 0,
              'prefix_bytes': 0, 'magic_hex': None, 'kind': None,
              'identified': False, 'reason': '', 'prefix_only': True,
              'full_decode_verified': False, 'crc_verified': False,
              'length_verified': False}
    if not entry.bounds_ok:
        sample['reason'] = 'entry outside file bounds; no probe'
        return sample
    if entry.flags != 2:
        sample['reason'] = (f'flags={entry.flags}; zlib is the only proved '
                            'decoder (flags=2), so no decode is inferred')
        return sample
    n = min(entry.compressed_size, ARC_PROBE_BYTES)
    if n <= 0:
        sample['reason'] = 'zero compressed bytes'
        return sample
    try:
        f.seek(entry.offset)
        raw = f.read(n)
    except OSError as exc:
        _error(errors, rel, 'arc-sample', type(exc).__name__, exc,
               f'{entry.index}:{entry.name}', entry.index)
        sample['reason'] = f'read failed: {type(exc).__name__}'
        return sample
    sample['compressed_bytes_read'] = len(raw)
    if len(raw) != n:
        _error(errors, rel, 'arc-sample', 'short-read',
               f'wanted {n} bytes, got {len(raw)}',
               f'{entry.index}:{entry.name}', entry.index)
    try:
        data = zlib.decompressobj().decompress(raw, max_length=ARC_PREFIX_BYTES)
    except zlib.error as exc:
        sample['reason'] = f'zlib prefix failed: {exc}'
        return sample
    sample['prefix_bytes'] = len(data)
    if len(data) < 4:
        sample['reason'] = (f'prefix yielded {len(data)} bytes; no trustworthy '
                            '4-byte magic')
        return sample
    magic = data[:4]
    sample['magic_hex'] = magic.hex()
    sample['kind'] = kind_of(magic, entry.type_hash)
    sample['identified'] = magic in MAGIC_KIND
    if sample['identified']:
        sample['reason'] = 'known magic in bounded prefix; not a full decode'
    else:
        sample['reason'] = ('magic not in MAGIC_KIND; type hash retained as '
                            'unknown')
    return sample


def _process_arc(path: Path, rel: str, size: int, members_fp, type_stats: dict,
                 stats: dict, errors: list, sampled: set) -> None:
    try:
        f = path.open('rb')
    except OSError as exc:
        _error(errors, rel, 'arc-table', type(exc).__name__, exc)
        return
    with f:
        try:
            head = f.read(HEADER.size)
            if len(head) != HEADER.size:
                raise ArcError(f'{rel}: short header')
            magic, version, count, _reserved = HEADER.unpack(head)
            if magic != MAGIC:
                raise ArcError(f'{rel}: bad magic {magic!r}')
            table_end = HEADER.size + count * ENTRY.size
            if table_end > size:
                raise ArcError(f'{rel}: table end {table_end:#x} > file {size:#x}')
            table = f.read(count * ENTRY.size)
            if len(table) != count * ENTRY.size:
                raise ArcError(f'{rel}: short table')
        except (ArcError, OSError) as exc:
            _error(errors, rel, 'arc-table', type(exc).__name__, exc)
            return
        entries = []
        for i in range(count):
            raw_name, type_hash, comp, size_flags, offset = ENTRY.unpack_from(
                table, i * ENTRY.size)
            declared = size_flags & 0x1fffffff
            flags = size_flags >> 29
            name = raw_name.split(b'\0', 1)[0].decode('ascii', 'replace')
            bounds_ok = offset >= table_end and offset + comp <= size
            entries.append(Entry(i, name, type_hash, comp, declared, flags,
                                 offset, bounds_ok))
        ranges = [(e.offset, e.offset + e.compressed_size, e.index)
                  for e in entries if e.bounds_ok and e.compressed_size]
        ranges.sort()
        overlap = set()
        max_end = -1
        max_index = None
        for start, end, index in ranges:
            if start < max_end:
                overlap.add(index)
                if max_index is not None:
                    overlap.add(max_index)
            if end > max_end:
                max_end, max_index = end, index
        for e in entries:
            e.overlap = e.index in overlap
        stats['arc_files_parsed'] += 1
        stats['arc_table_entries'] += count
        for e in entries:
            row = {'arc': rel, 'arc_version': version, 'arc_entries': count,
                   'index': e.index, 'entry': e.name,
                   'type_hash': f'{e.type_hash:08x}', 'offset': e.offset,
                   'compressed_bytes': e.compressed_size,
                   'declared_bytes': e.declared_size, 'flags': e.flags,
                   'bounds_ok': e.bounds_ok, 'overlap': e.overlap}
            members_fp.write(json.dumps(row, ensure_ascii=False,
                                        separators=(',', ':')) + '\n')
            stats['arc_members'] += 1
            rec = type_stats.setdefault(e.type_hash, _new_type())
            rec['entries'] += 1
            if e.compressed_size:
                rec['compressed_entries'] += 1
            rec['compressed_bytes'] += e.compressed_size
            rec['declared_bytes'] += e.declared_size
            rec['max_compressed_bytes'] = max(rec['max_compressed_bytes'],
                                              e.compressed_size)
            if rec['max_member'] is None or \
                    e.declared_size > rec['max_member']['declared_bytes']:
                rec['max_member'] = {
                    'index': e.index, 'entry': e.name,
                    'compressed_bytes': e.compressed_size,
                    'declared_bytes': e.declared_size}
            flag_key = str(e.flags)
            rec['flags'][flag_key] = rec['flags'].get(flag_key, 0) + 1
            if not e.bounds_ok:
                rec['bad_entries'] += 1
                stats['arc_bad_entries'] += 1
                _error(errors, rel, 'arc-entry', 'out-of-bounds',
                       f'offset {e.offset:#x} compressed {e.compressed_size:#x} '
                       f'table_end {table_end:#x} file {size:#x}',
                       f'{e.index}:{e.name}', e.index)
            elif e.overlap:
                rec['bad_entries'] += 1
                stats['arc_bad_entries'] += 1
                _error(errors, rel, 'arc-entry', 'overlapping-ranges',
                       'member range overlaps another member',
                       f'{e.index}:{e.name}', e.index)
            if e.type_hash not in sampled:
                sampled.add(e.type_hash)
                rec['sample'] = _probe(f, e, rel, errors)
        for type_hash in {e.type_hash for e in entries}:
            type_stats[type_hash]['arcs'] += 1


def _media_magic(data: bytes):
    if len(data) >= 4 and data[:4] in MEDIA_MAGICS:
        return MEDIA_MAGICS[data[:4]]
    if len(data) >= 8 and data[4:8] == b'ftyp':
        return 'iso-bmff'
    return None


def _process_loose(path: Path, rel: str, size: int, loose_fp, ext_stats: dict,
                   examples: dict, media: list, stats: dict, errors: list) -> None:
    ext = path.suffix.lower() or '(none)'
    bucket = ext_stats.setdefault(ext, {'count': 0, 'bytes': 0})
    bucket['count'] += 1
    bucket['bytes'] += size
    data = None
    try:
        with path.open('rb') as f:
            data = f.read(LOOSE_PREFIX_BYTES)
    except OSError as exc:
        _error(errors, rel, 'loose-read', type(exc).__name__, exc)
    if data is not None and ext not in examples:
        examples[ext] = {'path': rel, 'bytes': size,
                         'prefix_hex': data.hex(),
                         'prefix_bytes': len(data)}
    why = []
    if ext in MEDIA_EXTENSIONS:
        why.append(f'extension:{ext}')
    magic_kind = _media_magic(data or b'')
    if magic_kind:
        why.append(f'magic:{magic_kind}')
    if why:
        stats['media_candidates_total'] += 1
        if len(media) < MEDIA_CANDIDATE_CAP:
            media.append({'path': rel, 'bytes': size, 'extension': ext,
                          'why': why, 'magic_kind': magic_kind,
                          'codec': None})
    loose_fp.write(json.dumps({'path': rel, 'bytes': size, 'extension': ext},
                              ensure_ascii=False,
                              separators=(',', ':')) + '\n')


def _walk(root: Path, members_fp, loose_fp, type_stats: dict, stats: dict,
          errors: list, sampled: set, ext_stats: dict, examples: dict,
          media: list) -> None:
    stack = [(root, '')]
    while stack:
        dir_abs, dir_rel = stack.pop()
        try:
            names = sorted(os.listdir(dir_abs))
        except OSError as exc:
            _error(errors, dir_rel or '.', 'walk', type(exc).__name__, exc)
            continue
        child_dirs = []
        for name in names:
            rel = f'{dir_rel}/{name}' if dir_rel else name
            path = dir_abs / name
            try:
                st = os.lstat(path)
            except OSError as exc:
                _error(errors, rel, 'lstat', type(exc).__name__, exc)
                continue
            mode = st.st_mode
            if stat.S_ISLNK(mode):
                stats['excluded_symlinks'] += 1
                _error(errors, rel, 'excluded', 'symlink', 'not followed')
            elif stat.S_ISDIR(mode):
                child_dirs.append((path, rel))
            elif stat.S_ISREG(mode):
                stats['regular_files'] += 1
                if name.lower().endswith(ARC_SUFFIX):
                    stats['arc_files'] += 1
                    stats['arc_bytes'] += st.st_size
                    _process_arc(path, rel, st.st_size, members_fp, type_stats,
                                 stats, errors, sampled)
                else:
                    stats['loose_files'] += 1
                    stats['loose_bytes'] += st.st_size
                    _process_loose(path, rel, st.st_size, loose_fp, ext_stats,
                                   examples, media, stats, errors)
            else:
                stats['excluded_non_regular'] += 1
                _error(errors, rel, 'excluded', 'non-regular',
                       'not a regular file; not opened')
        stack.extend(reversed(child_dirs))


def _type_rows(type_stats: dict) -> list:
    rows = []
    for type_hash in sorted(type_stats):
        rec = type_stats[type_hash]
        sample = rec['sample']
        rows.append({
            'type_hash': f'{type_hash:08x}', 'arcs': rec['arcs'],
            'entries': rec['entries'],
            'compressed_entries': rec['compressed_entries'],
            'compressed_bytes': rec['compressed_bytes'],
            'declared_bytes': rec['declared_bytes'],
            'max_compressed_bytes': rec['max_compressed_bytes'],
            'max_member': rec['max_member'], 'flags': rec['flags'],
            'bad_entries': rec['bad_entries'],
            'identified': bool(sample and sample['identified']),
            'sample': sample})
    return rows


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(
        description='Read-only ARC-table/loose-file type inventory; no conversion.')
    ap.add_argument('--romfs', required=True, help='unpacked original RomFS directory')
    ap.add_argument('--out', required=True, help='new output directory')
    args = ap.parse_args(argv)
    try:
        root, out = _prepare(args.romfs, args.out)
    except InventoryError as exc:
        print(f'vita_asset_inventory: {exc}', file=sys.stderr)
        return EXIT_REFUSED
    stats = {'regular_files': 0, 'arc_files': 0, 'arc_bytes': 0,
             'arc_files_parsed': 0, 'arc_table_entries': 0,
             'arc_members': 0, 'arc_bad_entries': 0, 'loose_files': 0,
             'loose_bytes': 0, 'excluded_symlinks': 0,
             'excluded_non_regular': 0, 'media_candidates_total': 0}
    type_stats: dict = {}
    errors: list = []
    sampled: set = set()
    ext_stats: dict = {}
    examples: dict = {}
    media: list = []
    try:
        with (out / 'arc-members.jsonl').open('x', encoding='utf-8',
                                              buffering=1) as members_fp, \
             (out / 'loose-files.jsonl').open('x', encoding='utf-8',
                                              buffering=1) as loose_fp:
            _walk(root, members_fp, loose_fp, type_stats, stats, errors,
                  sampled, ext_stats, examples, media)
    except OSError as exc:
        print(f'vita_asset_inventory: output write failed: {exc}', file=sys.stderr)
        return 3
    rows = _type_rows(type_stats)
    unknown = [r['type_hash'] for r in rows if not r['identified']]
    stats['type_hashes'] = len(rows)
    stats['unknown_type_hashes'] = len(unknown)
    stats['errors'] = len(errors)
    report = {
        'schema': 'mhgu-vita-asset-inventory/1',
        'root': str(root),
        'complete': not errors,
        'status': 'complete' if not errors else 'incomplete',
        'declarations': {
            'read_only_input': True, 'inventory_only': True,
            'not_conversion': True, 'not_game_ready': True,
            'game_ready': False, 'converted_outputs': False,
            'zip_created': False, 'romfs_mounted': False,
            'virtual_romfs_constructed': False,
            'full_member_decompression': False, 'prefix_probe_only': True,
            'completeness_scope': ('file walk and ARC table read; unknown '
                                   'types are unsupported, not scan errors')},
        'stats': stats, 'types': rows, 'unknown_types': unknown,
        'loose_extensions': ext_stats, 'loose_examples': examples,
        'media_candidates': media,
        'media_candidates_total': stats['media_candidates_total'],
        'media_candidates_truncated': stats['media_candidates_total'] > len(media),
        'errors': errors,
        'limits': {'arc_prefix_probe_bytes': ARC_PROBE_BYTES,
                   'arc_prefix_output_bytes': ARC_PREFIX_BYTES,
                   'loose_prefix_bytes': LOOSE_PREFIX_BYTES,
                   'media_candidate_cap': MEDIA_CANDIDATE_CAP}}
    try:
        with (out / 'inventory.json').open('x', encoding='utf-8') as f:
            json.dump(report, f, ensure_ascii=False, indent=2, sort_keys=True)
            f.write('\n')
    except OSError as exc:
        print(f'vita_asset_inventory: cannot write inventory.json: {exc}',
              file=sys.stderr)
        return 3
    print(json.dumps({'out': str(out), 'complete': report['complete'],
                      'arc_files': stats['arc_files'],
                      'arc_members': stats['arc_members'],
                      'loose_files': stats['loose_files'],
                      'unknown_types': len(unknown),
                      'media_candidates': len(media), 'errors': len(errors),
                      'notConversion': True, 'notGameReady': True},
                     ensure_ascii=False, sort_keys=True))
    return 0 if report['complete'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
