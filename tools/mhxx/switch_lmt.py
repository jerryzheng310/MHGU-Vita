"""Switch MHGU LMT (motion) reader -- container + what is proven about tracks.

Status (2026-11, read-only reverse engineering of
references/repacks/switch_pack/updated/romfs/nativeNX/arc/enemy/em071_00.arc):

PROVEN by measurement, checked on all four em071_00 LMT members
(1,864,672 / 405,312 / 2,420,872 / 1,704,896 B, 63/14/49/44 motions):

  * header: 'LMT\\0', u16 format 0x43 at +04, u16 table_count at +06,
    u32 0 at +08, then table_count u32 record offsets starting at +08.
    The table ends exactly where the first record starts; zero entries mean
    "no motion in this slot".
  * record: 0x40-byte stride, only 0x3C bytes used (the last u32 is zero
    padding except for the final record, which is immediately followed by
    payload).  Fields below are raw u32; names are the measured roles.
        +00 u32 motion_data_offset  (+0x13C for the first motion == table end)
        +04 u32 69 in em071_00_0 (42 in the 3DS build) -- role not proven
        +08 u32 frame/key count     (33..499 in em071_00_0)
        +0C u32 loop frame or 0xFFFFFFFF
        +34 f32 1.0
        +38 u32 0x00800000
        +3C u32 motion_data_end     (next motion starts at end+0x140)
  * motion payload: 0x24-byte header, then one descriptor per animated node:
        u32 marker = type | (node_id << 24)
        f32 1.0
        u32 key_bytes
        u32 keys_offset      (absolute file offset)
        f32[4] default quaternion (|q| = 1.000)
        u32 rest_offset      (32-byte rest transform: 4 floats + quat)
  * the marker's high byte is a *sparse node id*, not 0..N.  In
    em071_00_0 it is one of
    0..3,6..10,12,14..21,40,50,60..80,90,100..102,130..133,140..143.
    The 20-entry MOD node table of the same monster is
    {0,1,2,3,6,7,8,9,10,12,13,14,15,16,100,101,102,103,104,105};
    16 of the 20 appear in the LMTs, 4 (13,103,104,105) never do.
  * track type byte (low byte of the marker) selects the key record size:
        0x06 -> 8 bytes/key, 4 x signed 14-bit quaternion + 8 flag bits
        0x0E -> 6 bytes/key, 3 x int16
        0x0B -> 4 bytes/key
        0x0C -> 4 bytes/key
        0x0F -> variable, not decoded
    Evidence: 0x0E key_bytes % 6 == 0 for 2058/2058 (em071_00_0) and
    5510/5510 across the four files; 0x0B/0x0C key_bytes % 4 == 0 for
    401/401; 0x06 key_bytes % 8 == 0 for 1059/1059.

  * 0x06 is fully decoded: each 8-byte key is four little-endian signed
    14-bit fields (w,x,y,z order, w is the largest component in 90.7% of
    164,857 samples) with scale 1/4096 and 8 trailing flag bits.  Measured
    |q|^2 - 1 over all four files: max 8.3e-4, mean 2.7e-4.  Key times are
    NOT stored; when key_bytes == 8*record.frame_count the track is one
    sample per frame (259/1059 tracks), otherwise the frame placement is
    not proven.

NOT proven (do not treat as animation playback):
  * 0x0E is 3 x int16 per key and every em071_00_0 motion gives it smooth
    curves, but neither Euler-angle nor 3-component-quaternion conventions
    reproduce the descriptor's default quaternion, so the semantic meaning
    of the three int16 is unresolved.  The 18 MOD nodes in em071_00_0 that
    carry tracks use 0x0E / 0x0B, so "rotation per joint per frame" for the
    20 skin joints is NOT claimed.
  * loop frame: the record +0x0C field is 0xFFFFFFFF or a value < frame_count
    for all 170 motions (15+4+15+10 non-loop sentinels), consistent with a
    loop frame, but the runtime use is unverified.
  * +0x04 (69 in Switch, 42 in 3DS) is not a frame rate: it does not match
    any measured count.

Run:
    python3 tools/mhxx/switch_lmt.py --selftest
    python3 tools/mhxx/switch_lmt.py --report
    python3 tools/mhxx/switch_lmt.py --evidence build/vita-lmt
"""
from __future__ import annotations

import argparse
import itertools
import json
import math
import struct
from collections import Counter
from pathlib import Path
from sys import argv as _argv
from sys import path as _sys_path
from sys import stderr as _stderr

MAGIC = b'LMT\0'
HEADER = struct.Struct('<4sHHI')
TABLE_BASE = 8
RECORD_STRIDE = 0x40
RECORD_WORDS = 15              # 0x3C bytes used, 4 bytes padding
TRAILER_GAP = 0x140
FORMAT_TAG = 0x43

# type byte -> bytes per key (None = variable / not decoded)
KEY_SIZE = {0x06: 8, 0x0E: 6, 0x0B: 4, 0x0C: 4, 0x0F: None}
TYPE_NAMES = {
    0x06: 'quat14x4',          # proven
    0x0E: 'int16x3',           # proven sample shape, semantics unresolved
    0x0B: 'word4',             # shape proven, semantics unresolved
    0x0C: 'word4',             # shape proven, semantics unresolved
    0x0F: 'variable',          # not decoded
}

DEFAULT_ARC = ('references/repacks/switch_pack/updated/romfs/nativeNX/arc/'
               'enemy/em071_00.arc')
DEFAULT_MEMBERS = (14, 15, 16, 17)
MOD_NODE_IDS = (0, 1, 2, 3, 6, 7, 8, 9, 10, 12, 13, 14, 15, 16,
                100, 101, 102, 103, 104, 105)


class LmtError(Exception):
    pass


def _sx(value: int, bits: int) -> int:
    return value - (1 << bits) if value >= 1 << (bits - 1) else value


def decode_quat14(blob: bytes) -> tuple[float, float, float, float]:
    """8-byte 0x06 key -> (x,y,z,w). Field order is w,x,y,z; scale 1/4096."""
    word = int.from_bytes(blob[:8], 'little')
    w, x, y, z = (_sx((word >> (14 * k)) & 0x3fff, 14) for k in range(4))
    scale = 1.0 / 4096.0
    return (x * scale, y * scale, z * scale, w * scale)


def decode_int16x3(blob: bytes) -> tuple[int, int, int]:
    return struct.unpack_from('<3h', blob, 0)


def _parse_header(data: bytes) -> tuple[int, list[int]]:
    if len(data) < HEADER.size:
        raise LmtError('short LMT header')
    magic, fmt, count, reserved = HEADER.unpack_from(data, 0)
    if magic != MAGIC:
        raise LmtError(f'bad LMT magic {magic!r}')
    if fmt != FORMAT_TAG:
        raise LmtError(f'unexpected LMT format {fmt:#x}')
    if reserved != 0:
        raise LmtError(f'header +08 is {reserved:#x}, expected 0')
    end = TABLE_BASE + 4 * count
    if end > len(data):
        raise LmtError(f'table end {end:#x} beyond file')
    table = [struct.unpack_from('<I', data, TABLE_BASE + 4 * i)[0]
             for i in range(count)]
    return fmt, table


def _parse_records(data: bytes, table: list[int]) -> list[dict]:
    records = []
    for slot, offset in enumerate(table):
        if offset == 0:
            continue
        # records sit on a 0x40 stride from a per-file base (0x50/0x100/...),
        # so they are only required to be 4-byte aligned.
        if offset % 4:
            raise LmtError(f'slot {slot}: record {offset:#x} not 4-byte aligned')
        # the last record has no 4-byte pad: only 0x3C bytes are guaranteed
        if offset + RECORD_WORDS * 4 > len(data):
            raise LmtError(f'slot {slot}: record {offset:#x} beyond file')
        words = struct.unpack_from(f'<{RECORD_WORDS}I', data, offset)
        records.append({
            'slot': slot,
            'offset': offset,
            'data_offset': words[0],
            'fps_hint': words[1],
            'frame_count': words[2],
            'loop_raw': words[3],
            'raw_words': list(words),
            'data_end': words[13],
        })
    return records


def _parse_rest(data: bytes, offset: int) -> dict | None:
    if not offset:
        return None
    if offset + 32 > len(data):
        raise LmtError(f'rest transform {offset:#x} beyond file')
    vec = struct.unpack_from('<4f', data, offset)
    quat = struct.unpack_from('<4f', data, offset + 16)
    norm = math.sqrt(sum(v * v for v in quat))
    return {
        'offset': offset,
        'translation': [round(v, 6) for v in vec[:3]],
        'scale_hint': vec[3],
        'quat_raw_wxyz': [round(v, 6) for v in quat],
        'quat_norm': round(norm, 6),
        'quat_is_unit': abs(norm - 1.0) < 0.01,
    }


def _decode_keys(data: bytes, ttype: int, key_bytes: int, key_off: int,
                 frame_count: int) -> dict:
    size = KEY_SIZE.get(ttype)
    if not size:
        return {'decoded': False, 'reason': f'type {ttype:#04x} not decoded',
                'raw_bytes': key_bytes, 'raw_offset': key_off}
    if key_bytes % size:
        raise LmtError(f'type {ttype:#04x}: {key_bytes} not divisible by {size}')
    count = key_bytes // size
    block = data[key_off:key_off + key_bytes]
    if len(block) != key_bytes:
        raise LmtError(f'track {key_off:#x}+{key_bytes} beyond file')
    keys = []
    if ttype == 0x06:
        for i in range(count):
            q = decode_quat14(block[i * 8:(i + 1) * 8])
            # frame placement: only exact one-per-frame is proven
            frame = i if key_bytes == 8 * frame_count else None
            keys.append({'index': i, 'frame': frame,
                         'rotation_xyzw': [round(v, 6) for v in q]})
        return {'decoded': True, 'semantic': 'quaternion',
                'key_size': 8, 'key_count': count,
                'time_basis': ('frame' if key_bytes == 8 * frame_count
                               else 'uniform_unproven'),
                'keys': keys}
    if ttype == 0x0E:
        samples = []
        for i in range(count):
            v = decode_int16x3(block[i * 6:(i + 1) * 6])
            samples.append({'index': i, 'int16': list(v),
                            'euler_deg_candidate': [round(x * 360.0 / 65536.0, 4)
                                                    for x in v]})
        return {'decoded': False, 'semantic': 'int16x3_unresolved',
                'key_size': 6, 'key_count': count,
                'time_basis': 'uniform_unproven', 'samples': samples,
                'reason': ('3 x int16 curves; Euler and 3-component '
                           'quaternion conventions do not reproduce the '
                           'descriptor default quaternion')}
    # 0x0B / 0x0C: 4-byte words
    words = list(struct.unpack_from(f'<{count}I', block, 0))
    return {'decoded': False, 'semantic': 'word4_unresolved',
            'key_size': 4, 'key_count': count,
            'time_basis': 'uniform_unproven',
            'words': [f'{w:#010x}' for w in words]}


def _parse_motion(data: bytes, record: dict) -> dict:
    start = record['data_offset']
    end = record['data_end']
    if not (0 < start <= end <= len(data)):
        raise LmtError(f'motion {record["slot"]}: bad range {start:#x}..{end:#x}')
    if start + 0x24 > end:
        raise LmtError(f'motion {record["slot"]}: short payload header')

    descriptors = []
    # the first descriptor is special: no type byte, node id at +0x24
    first_node = struct.unpack_from('<I', data, start + 0x24)[0]
    first_one = struct.unpack_from('<I', data, start + 0x28)[0]
    if first_one == 0x3F800000 and first_node < 256:
        descriptors.append({
            'marker_offset': start + 0x24,
            'type': 0x00, 'joint': first_node,
            'key_bytes': struct.unpack_from('<I', data, start + 0x2C)[0],
            'keys_offset': struct.unpack_from('<I', data, start + 0x30)[0],
            'default_quat': list(struct.unpack_from('<4f', data, start + 0x34)),
            'rest': _parse_rest(data, struct.unpack_from('<I', data,
                                                         start + 0x44)[0]),
        })

    off = start + 0x24
    while off + 0x24 <= end:
        marker = struct.unpack_from('<I', data, off)[0]
        ttype = marker & 0xFF
        joint = (marker >> 24) & 0xFF
        nxt = struct.unpack_from('<I', data, off + 4)[0]
        ok = (ttype in KEY_SIZE and nxt == 0x3F800000 and joint < 200 and
              marker & 0x00FFFF00 == 0)
        if ok:
            key_bytes = struct.unpack_from('<I', data, off + 8)[0]
            key_off = struct.unpack_from('<I', data, off + 12)[0]
            quat = list(struct.unpack_from('<4f', data, off + 16))
            rest_off = struct.unpack_from('<I', data, off + 32)[0]
            if key_bytes > 20 and start < key_off < end:
                descriptors.append({
                    'marker_offset': off, 'type': ttype, 'joint': joint,
                    'key_bytes': key_bytes, 'keys_offset': key_off,
                    'default_quat': quat, 'rest': _parse_rest(data, rest_off),
                })
        off += 4

    tracks = []
    for d in descriptors:
        if d['type'] == 0x00:
            track = {'decoded': False, 'reason': 'clip-entry descriptor'}
            track['key_bytes'] = d['key_bytes']
            track['keys_offset'] = d['keys_offset']
        else:
            track = _decode_keys(data, d['type'], d['key_bytes'],
                                 d['keys_offset'], record['frame_count'])
        dq = d['default_quat']
        track.update({
            'joint': d['joint'],
            'type': f'{d["type"]:#04x}',
            'type_name': TYPE_NAMES.get(d['type'], 'unknown'),
            'keys_offset': d['keys_offset'],
            'key_bytes': d['key_bytes'],
            'default_quat_xyzw': [round(v, 6) for v in dq],
            'default_quat_norm': round(math.sqrt(sum(v * v for v in dq)), 6),
            'rest': d['rest'],
        })
        tracks.append(track)

    return {
        'slot': record['slot'],
        'offset': start,
        'data_end': end,
        'frame_count': record['frame_count'],
        'loop_frame': (None if record['loop_raw'] == 0xFFFFFFFF
                       else record['loop_raw']),
        'fps_hint': record['fps_hint'],
        'filler': record['raw_words'][11:13],
        'joint_count': len(tracks),
        'tracks': tracks,
        'decoded_rotation_joints': [t['joint'] for t in tracks
                                    if t.get('decoded') and
                                    t.get('semantic') == 'quaternion'],
        'unresolved_joints': [t['joint'] for t in tracks
                              if not t.get('decoded')],
    }


def decode_lmt(data: bytes, name: str = '') -> dict:
    """Decode the container and every motion; track values only where proven."""
    fmt, table = _parse_header(data)
    records = _parse_records(data, table)
    clips = [_parse_motion(data, r) for r in records]
    return {
        'name': name,
        'format': fmt,
        'table_count': len(table),
        'table_nonzero': sum(1 for x in table if x),
        'size': len(data),
        'table': table,
        'records': records,
        'clips': clips,
        'loop_hint': [{'slot': c['slot'], 'loop_frame': c['loop_frame'],
                       'frame_count': c['frame_count']} for c in clips],
        'notes': [
            'container, record table and descriptor table are proven',
            'type 0x06 keys are proven 4x14-bit quaternions (w,x,y,z)/4096',
            'type 0x0E is 3xint16 per key; value semantics unresolved',
            'type 0x0B/0x0C are 4-byte words per key; semantics unresolved',
            'no per-joint per-frame rotation is claimed for 0x0E/0x0B tracks',
        ],
    }


# --------------------------------------------------------------------------
# evidence helpers
# --------------------------------------------------------------------------

def header_dump(data: bytes, size: int = 256) -> str:
    lines = []
    for off in range(0, min(size, len(data)), 16):
        chunk = data[off:off + 16]
        text = ''.join(chr(b) if 32 <= b < 127 else '.' for b in chunk)
        lines.append(f'{off:04x}  {chunk.hex(" "):<47}  |{text}|')
    return '\n'.join(lines)


def table_lines(table: list[int], limit: int = 32) -> list[str]:
    out = []
    for i, value in enumerate(table[:limit]):
        role = 'record' if value else 'empty'
        out.append(f'[{i:02d}] +{TABLE_BASE + 4 * i:#04x}  {value:#08x}  {role}')
    out.append(f'... {len(table)} entries, {sum(1 for v in table if v)} non-zero')
    return out


def _iter_arc_members(arc_path: str, indices: tuple[int, ...]):
    _sys_path.insert(0, str(Path(__file__).resolve().parent))
    from arc import Arc  # local import: tool works without the rest of mhxx
    arc = Arc(arc_path)
    for index in indices:
        entry = next(e for e in arc.entries if e.index == index)
        yield entry, arc.member_data(entry)


def collect_stats(arc_path: str, indices: tuple[int, ...]) -> dict:
    stats = {
        'members': [], 'types': Counter(), 'key_size_ok': Counter(),
        'key_size_bad': [], 'quat_samples': 0, 'quat_max_err': 0.0,
        'quat_mean_err': 0.0, 'loop_values': [], 'gap_ok': 0, 'gap_bad': [],
        'mod_track_joints': Counter(), 'mod_missing': [],
        'record_fields': Counter(),
    }
    err_sum = 0.0
    for entry, data in _iter_arc_members(arc_path, indices):
        doc = decode_lmt(data, entry.name)
        stats['members'].append({
            'index': entry.index, 'name': entry.name, 'size': len(data),
            'table_count': doc['table_count'],
            'motions': len(doc['clips']),
            'format': doc['format'],
        })
        stats['record_fields'][f'fps_hint={doc["clips"][0]["fps_hint"]}'] += 1
        for clip in doc['clips']:
            for track in clip['tracks']:
                ttype = int(track['type'], 16)
                size = KEY_SIZE.get(ttype)
                stats['types'][track['type']] += 1
                if size:
                    if track['key_bytes'] % size == 0:
                        stats['key_size_ok'][track['type']] += 1
                    else:
                        stats['key_size_bad'].append(
                            (entry.index, clip['slot'], track['joint'],
                             track['type'], track['key_bytes']))
                if track.get('decoded') and track.get('semantic') == 'quaternion':
                    for key in track['keys']:
                        x, y, z, w = key['rotation_xyzw']
                        err = abs((x * x + y * y + z * z + w * w) - 1.0)
                        stats['quat_samples'] += 1
                        err_sum += err
                        stats['quat_max_err'] = max(stats['quat_max_err'], err)
                if track['joint'] in MOD_NODE_IDS:
                    stats['mod_track_joints'][track['joint']] += 1
            if clip['loop_frame'] is not None:
                stats['loop_values'].append(clip['loop_frame'])
        # record gap identity within one file
        clips = doc['clips']
        for a, b in itertools.pairwise(clips):
            if b['offset'] - a['data_end'] == TRAILER_GAP:
                stats['gap_ok'] += 1
            else:
                stats['gap_bad'].append((entry.index, a['slot'],
                                         b['offset'] - a['data_end']))
        if clips and clips[-1]['data_end'] + TRAILER_GAP == len(data):
            stats['gap_ok'] += 1
        else:
            stats['gap_bad'].append((entry.index, clips[-1]['slot'],
                                     len(data) - clips[-1]['data_end']))
    if stats['quat_samples']:
        stats['quat_mean_err'] = err_sum / stats['quat_samples']
    stats['mod_missing'] = [j for j in MOD_NODE_IDS
                            if j not in stats['mod_track_joints']]
    stats['types'] = dict(stats['types'])
    stats['key_size_ok'] = dict(stats['key_size_ok'])
    stats['mod_track_joints'] = dict(sorted(stats['mod_track_joints'].items()))
    stats['record_fields'] = dict(stats['record_fields'])
    return stats


def selftest(arc_path: str, indices: tuple[int, ...]) -> int:
    checks = []

    def check(name, ok, detail):
        checks.append((name, bool(ok), detail))
        print(f'{"PASS" if ok else "FAIL"} {name}: {detail}')

    docs = []
    for entry, data in _iter_arc_members(arc_path, indices):
        docs.append((entry, data, decode_lmt(data, entry.name)))

    _main_entry, main_data, doc = next(d for d in docs if d[0].index == indices[0])
    check('header.magic', main_data[:4] == MAGIC, repr(main_data[:4]))
    check('header.format', doc['format'] == FORMAT_TAG, hex(doc['format']))
    check('header.table_count', doc['table_count'] == 94,
          f'{doc["table_count"]} entries, {doc["table_nonzero"]} records')
    offsets = [r['offset'] for r in doc['records']]
    check('table.consecutive',
          offsets == [0x180 + RECORD_STRIDE * i for i in range(len(offsets))],
          f'first {offsets[0]:#x} last {offsets[-1]:#x} step {RECORD_STRIDE:#x}')
    check('record.count', len(doc['clips']) == 63, str(len(doc['clips'])))
    check('record.data_ranges',
          all(c['offset'] < c['data_end'] for c in doc['clips']),
          'all data_offset < data_end')
    check('record.trailer_gap',
          all(b['offset'] - a['data_end'] == TRAILER_GAP
              for a, b in zip(doc['clips'], doc['clips'][1:], strict=False)) and
          doc['clips'][-1]['data_end'] + TRAILER_GAP == len(main_data),
          f'every motion is followed by {TRAILER_GAP:#x} bytes')
    loops = [c['loop_frame'] for c in doc['clips'] if c['loop_frame'] is not None]
    check('record.loop_frame',
          all(0 <= v < c['frame_count'] for c in doc['clips']
              if (v := c['loop_frame']) is not None),
          f'{len(loops)} loop frames, all < frame_count')
    stats = collect_stats(arc_path, indices)
    check('track.0x0e_mod6', not stats['key_size_bad'],
          f'0x0E key_bytes %6==0, 0x0B/0x0C %4==0: '
          f'{stats["key_size_ok"]}, bad {len(stats["key_size_bad"])}')
    check('track.0x06_quat_norm',
          0 < stats['quat_max_err'] < 2e-3,
          f'{stats["quat_samples"]} samples, max |q|^2-1 = '
          f'{stats["quat_max_err"]:.3g}, mean {stats["quat_mean_err"]:.3g}')
    check('nodes.mod_subset',
          stats['mod_missing'] == [13, 103, 104, 105],
          f'16/20 MOD ids carry LMT tracks; missing {stats["mod_missing"]} '
          f'(expected [13, 103, 104, 105])')

    # the four header/table dumps are the evidence the task asks for
    print('--- header[0x000:0x100] ---')
    print(header_dump(main_data, 256))
    print('--- offset table first 32 ---')
    print('\n'.join(table_lines(doc['table'], 32)))

    failed = [name for name, ok, _ in checks if not ok]
    print(f'{len(checks) - len(failed)}/{len(checks)} checks passed')
    return 0 if not failed else 1


def report(arc_path: str, indices: tuple[int, ...]) -> int:
    stats = collect_stats(arc_path, indices)
    entry, data = next(iter(_iter_arc_members(arc_path, (indices[0],))))
    doc = decode_lmt(data, entry.name)
    print('=== em071_00 LMT report (read-only) ===')
    print(f'arc: {arc_path}')
    print(f'member {entry.index}: {entry.name}  {len(data)} B')
    print('\n--- header 256 B ---')
    print(header_dump(data, 256))
    print('\n--- offset table, first 32 of 94 ---')
    print('\n'.join(table_lines(doc['table'], 32)))
    print('\n--- records ---')
    print(f'63 motions, data offsets {doc["clips"][0]["offset"]:#x}..'
          f'{doc["clips"][-1]["data_end"]:#x}, each followed by '
          f'{TRAILER_GAP:#x} bytes')
    print(f'frame_count range {min(c["frame_count"] for c in doc["clips"])}..'
          f'{max(c["frame_count"] for c in doc["clips"])}; '
          f'fps_hint values {sorted({c["fps_hint"] for c in doc["clips"]})}')
    print('\n--- PROVEN ---')
    print(f'* 0x06 = 4 x signed 14-bit (w,x,y,z)/4096 + 8 flag bits; '
          f'{stats["quat_samples"]} samples, max |q|^2-1 = '
          f'{stats["quat_max_err"]:.3g}')
    print(f'* 0x0E key_bytes % 6 == 0 for {stats["key_size_ok"].get("0x0e", 0)} '
          f'tracks; 0x0B/0x0C % 4 == 0 for '
          f'{stats["key_size_ok"].get("0x0b", 0) + stats["key_size_ok"].get("0x0c", 0)}')
    print(f'* record +0x0C is 0xFFFFFFFF or < frame_count for all motions '
          f'({len(stats["loop_values"])} loop frames observed)')
    print(f'* MOD ids carrying LMT tracks: {len(stats["mod_track_joints"])}/20; '
          f'missing {stats["mod_missing"]}')
    print('\n--- NOT PROVEN ---')
    print('* 0x0E 3 x int16 semantics: Euler (360/65536 deg) and 3-component '
          'quaternion (/65536) both fail to reproduce the descriptor default '
          'quaternion (median q-distance 0.37-0.99 over 87 tracks).')
    print('* per-key times: not stored in 0x06/0x0E blocks; only 0x06 tracks '
          'with key_bytes == 8*frame_count are proven one-key-per-frame '
          f'({sum(1 for c in doc["clips"] for t in c["tracks"] if t.get("time_basis") == "frame")}'
          f'/{sum(1 for c in doc["clips"] for t in c["tracks"])} in member 14).')
    print('* loop frame is a measured invariant, not a playback test.')
    print('\n--- next minimum experiments ---')
    print('1) dump 0x0E keys for one MOD joint across two clips with a known '
          'pose change and fit the 3 int16 against the MOD rest quat;')
    print('2) find the reader in the game binary and confirm the 0x0E value '
          'convention (Euler order vs quat-with-derived-w);')
    print('3) if keys are sparse, locate the time array: no candidate field '
          'inside 0x06 (flags 0/1) or 0x0E (3 int16) is monotone.')
    print('\n--- per-file stats ---')
    for m in stats['members']:
        print(f'  member {m["index"]}: {m["size"]} B, table {m["table_count"]}, '
              f'motions {m["motions"]}')
    print(f'  types: {stats["types"]}')
    print(f'  gap checks: {stats["gap_ok"]} ok, {len(stats["gap_bad"])} bad')
    return 0


def write_evidence(outdir: str, arc_path: str,
                   indices: tuple[int, ...]) -> int:
    out = Path(outdir)
    out.mkdir(parents=True, exist_ok=True)
    entry, data = next(iter(_iter_arc_members(arc_path, (indices[0],))))
    doc = decode_lmt(data, entry.name)
    (out / 'em071_00_0.header.hex').write_text(header_dump(data, 256) + '\n')
    (out / 'em071_00_0.table.txt').write_text(
        '\n'.join(table_lines(doc['table'], len(doc['table']))) + '\n')
    stats = collect_stats(arc_path, indices)
    (out / 'stats.json').write_text(json.dumps(stats, indent=2) + '\n')
    summary = {
        'member': entry.name,
        'size': len(data),
        'table_count': doc['table_count'],
        'motions': len(doc['clips']),
        'proven': ['container', 'record table', 'descriptor node ids',
                   '0x06 quaternions (4x14-bit /4096)',
                   'loop field invariant 0xFFFFFFFF or < frame_count'],
        'unproven': ['0x0E 3xint16 semantics', '0x0B/0x0C word4 semantics',
                     'key times for sparse tracks', '0x0F variable blocks'],
        'first_clip': {
            'offset': doc['clips'][0]['offset'],
            'frame_count': doc['clips'][0]['frame_count'],
            'loop_frame': doc['clips'][0]['loop_frame'],
            'joints': doc['clips'][0]['joint_count'],
            'decoded_rotation_joints':
                doc['clips'][0]['decoded_rotation_joints'],
            'unresolved_joints': doc['clips'][0]['unresolved_joints'],
        },
    }
    (out / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
    print(f'wrote {out}/em071_00_0.header.hex, table.txt, stats.json, '
          f'summary.json')
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description='Switch MHGU LMT reader')
    ap.add_argument('--arc', default=DEFAULT_ARC)
    ap.add_argument('--members', default=','.join(map(str, DEFAULT_MEMBERS)))
    ap.add_argument('--selftest', action='store_true')
    ap.add_argument('--report', action='store_true')
    ap.add_argument('--evidence', metavar='DIR')
    args = ap.parse_args(argv)
    try:
        indices = tuple(int(x) for x in args.members.split(','))
    except ValueError:
        print(f'bad --members: {args.members!r}', file=_stderr)
        return 2
    if not Path(args.arc).is_file():
        print(f'missing arc: {args.arc}', file=_stderr)
        return 2
    if args.selftest:
        return selftest(args.arc, indices)
    if args.report:
        return report(args.arc, indices)
    if args.evidence:
        return write_evidence(args.evidence, args.arc, indices)
    ap.print_help()
    return 0


if __name__ == '__main__':
    raise SystemExit(main(_argv[1:]))
