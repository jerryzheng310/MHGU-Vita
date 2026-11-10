"""Switch MHGU LMT (motion) reader -- container + what is proven about tracks.

Status (2026-11, read-only reverse engineering of
references/repacks/switch_pack/updated/romfs/nativeNX/arc/enemy/em071_00.arc):

PROVEN by measurement, checked on all four em071_00 LMT members
(1,864,672 / 405,312 / 2,420,872 / 1,704,896 B, 63/14/49/44 motions):

  * header: 'LMT\\0', u16 format 0x43 at +04, u16 table_count at +06,
    u32 0 at +08, then table_count u32 record offsets starting at +08.
    The table is followed by 0..12 bytes of alignment padding, then the
    first record (measured pad 0/12/8/0 for the four members); zero entries
    mean "no motion in this slot".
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
    Evidence: 0x0E key_bytes % 6 == 0 for 2049/2049 (em071_00_0) and
    5491/5491 parsed across the four files; 0x0B/0x0C key_bytes % 4 == 0
    for 401/401 (em071_00_0) and 1117/1117 across four; 0x06 % 8 == 0 for
    1054/1054 parsed across four.  Type 0x07 also occurs (60 tracks: 24 in
    em071_00_0) but its key size is not recovered.

  * 0x06 is fully decoded: each 8-byte key is four little-endian signed
    14-bit fields (w,x,y,z order, w is the largest component in 90.69% of
    164,152 parsed samples) with scale 1/4096 and 8 trailing flag bits.
    Measured |q|^2 - 1 over all four files: max 8.26e-4, mean 2.68e-4.  Key times are
    NOT stored; when key_bytes == 8*record.frame_count the track is one
    sample per frame (259/1059 tracks), otherwise the frame placement is
    not proven.

NOT proven (do not treat as animation playback):
  * 0x0E is 3 x int16 per key and every em071_00_0 motion gives a smooth
    modular curve (adjacent |diff| mod 2^16 p50 543 vs 6,770 after shuffling;
    5,490/5,491 tracks pass through the +-32768 boundary), but the value
    semantics are REJECTED for every convention tried:
      - 3-component quaternion with w derived, scales 1/4096 .. 1/65536
        (including a per-axis least-squares scale fit): frame-0 quat distance
        median 0.53..0.83, frac<0.05 <= 0.002
      - 3 half floats + derived w (4,208/5,491 keys decode): median 0.31,
        which is no better than the "joint does not rotate" control (0.287)
      - axis-angle at 1/32768 and 1/16384 rad/count: median 0.52 / 0.86
      - Euler in all 6 Tait-Bryan orders, both composition directions, at
        2pi/65536 and 2pi/131072 rad/count: median 0.70..1.11
      - per-axis least-squares scale fit: the best fit that still decodes a
        key for every track collapses onto the no-rotation control (0.29).
    Controls: a shuffled pairing of decode and default gives median 0.525 /
    frac<0.05 0.0004; "no rotation at all" gives 0.287 / 0.0395.  None of the
    candidates is a decode.
    The descriptor default quaternion cannot be the anchor: it is not the
    frame-0 pose even for the proven 0x06 type (257 one-key-per-frame tracks:
    median distance 0.432, only 6.2% within 0.05).
  * the 3DS build of the same monster is the calibrated reference: 618-member
    archive with the same 170 clips and identical frame counts, where the
    same joints decode as absolute 0x06 quaternions.  7 joint tracks that are
    0x06 in both builds are bit-identical (max distance 0.0 over 285 frames),
    which proves the pairing and the decode.  Against that reference, 18 dense
    0x0E<->0x06 joint tracks (1,036 frames) reject every candidate even with a
    FREE base rotation: the best "the implied base rotation is constant"
    concentration is 0.926, i.e. no better than assuming the track does not
    rotate at all (0.974); the 0x06 keys that both builds share agree to
    distance 0.0 (concentration 0.9996).
  * 0x0E values are a function of (joint, descriptor default quaternion, local
    rotation): 1,179 same-clip and 739 cross-clip frame pairs whose 0x06
    reference rotations agree within 2 degrees have identical triples (1
    exception), while 4/6 pairs that differ only in the descriptor default
    quaternion disagree -- so the code depends on the per-clip default too.
  * the measured local Jacobian of the triple -> pose map is 1.1e-5..3.3e-5
    rad/count per axis while two components sweep +-32768 across a +-20 degree
    pose excursion, i.e. a singular (gimbal-like) map, not a linear one.
  * the 20-entry MOD node table maps to 16 nodes that carry LMT tracks, but
    across em071_00_0 only 38 joint-track instances (19/63 motions, at most 4
    joints per motion) use the decoded 0x06 layout; the rest use 0x0E (1479
    instances), 0x0B (354) and 0x0F (226).  "Rotation for every joint of every
    frame" is therefore NOT claimed; only the 0x06 instances are proven.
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
from collections.abc import Callable
from pathlib import Path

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

# The 3DS build of the same monster carries the same 170 clips with the same
# frame counts, decodes every joint rotation as the proven 0x06 quaternion
# type, and its 0x06 keys are bit-identical to the Switch 0x06 keys.  It is
# therefore the calibration reference the 0x0E semantics are tested against.
DEFAULT_ARC_3DS = ('references/repacks/3ds_pack/romfs/arc/enemy/'
                   'em071_00.arc')
DEFAULT_MEMBERS_3DS = (13, 14, 15, 16)

# 0x0E candidate conventions.  Every one of them is REJECTED by measurement
# (see conventions_0e / report); they are kept because the rejection table is
# the evidence, and because the selftest re-derives it on every run.
QUAT3_SCALES = (1 / 32768, 1 / 4096, 1 / 16384, 1 / 65536)
AXISANGLE_SCALES = (1 / 32768, 1 / 16384)
EULER_ORDERS = ('xyz', 'xzy', 'yxz', 'yzx', 'zxy', 'zyx')
EULER_SCALES = (2 * math.pi / 65536, 2 * math.pi / 131072)
ACCEPT_DIST = 0.05          # task threshold for "frame 0 reproduced"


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


def decode_quat3(values, scale: float, w_sign: float = 1.0):
    """(x,y,z) fixed point + w derived from the unit norm, or None."""
    x, y, z = (v * scale for v in values)
    rest = x * x + y * y + z * z
    if rest > 1.0:
        return None
    return (x, y, z, w_sign * math.sqrt(1.0 - rest))


def decode_half3(values):
    """The same 6 bytes read as 3 IEEE half floats instead of 3 int16."""
    out = []
    for value in values:
        try:
            half = struct.unpack('<e', struct.pack('<H', value & 0xFFFF))[0]
        except (OverflowError, struct.error):
            return None
        if not math.isfinite(half):
            return None
        out.append(half)
    return out


def decode_axisangle(values, scale: float):
    """(x,y,z) = axis * angle in radians -> quaternion."""
    r = [v * scale for v in values]
    norm = math.sqrt(sum(c * c for c in r))
    if norm < 1e-12:
        return (0.0, 0.0, 0.0, 1.0)
    s = math.sin(norm / 2)
    return (r[0] / norm * s, r[1] / norm * s, r[2] / norm * s,
            math.cos(norm / 2))


def euler_quat(values, axes, scale: float, reverse: bool = False):
    """Compose one axis rotation per component, in the given axis order."""
    q = (0.0, 0.0, 0.0, 1.0)
    for value, axis in zip(values, axes, strict=True):
        angle = value * scale
        vec = [0.0, 0.0, 0.0]
        vec[axis] = math.sin(angle / 2)
        step = (vec[0], vec[1], vec[2], math.cos(angle / 2))
        q = _quat_mul(step, q) if reverse else _quat_mul(q, step)
    return q


def candidate_decoders() -> list[tuple[str, Callable]]:
    """Every 0x0E convention that was measured and rejected, in report order."""
    out = []
    for scale in QUAT3_SCALES:
        for sign in (1.0, -1.0):
            out.append((f'quat3 {scale:.7f} w={sign:+.0f}',
                        lambda v, s=scale, w=sign: decode_quat3(v, s, w)))
    out.append(('half3 + derived w',
                lambda v: (None if (h := decode_half3(v)) is None
                           else decode_quat3(h, 1 / 32768))))
    for scale in AXISANGLE_SCALES:
        out.append((f'axis-angle {scale:.7f} rad/count',
                    lambda v, s=scale: decode_axisangle(v, s)))
    for order in EULER_ORDERS:
        axes = tuple('xyz'.index(c) for c in order)
        for reverse in (False, True):
            for scale in EULER_SCALES:
                name = (f'euler {order} {"rev" if reverse else "fwd"} '
                        f'{scale:.7f}')
                out.append((name, lambda v, a=axes, r=reverse, s=scale:
                            euler_quat(v, a, s, r)))
    return out


def _quat_mul(a, b):
    x1, y1, z1, w1 = a
    x2, y2, z2, w2 = b
    return (w1 * x2 + x1 * w2 + y1 * z2 - z1 * y2,
            w1 * y2 - x1 * z2 + y1 * w2 + z1 * x2,
            w1 * z2 + x1 * y2 - y1 * x2 + z1 * w2,
            w1 * w2 - x1 * x2 - y1 * y2 - z1 * z2)


def _euler_quat(v, turn_scale: float, order: str):
    x, y, z = (c * turn_scale for c in v)
    qx = (math.sin(x / 2), 0.0, 0.0, math.cos(x / 2))
    qy = (0.0, math.sin(y / 2), 0.0, math.cos(y / 2))
    qz = (0.0, 0.0, math.sin(z / 2), math.cos(z / 2))
    if order == 'xyz':
        return _quat_mul(_quat_mul(qx, qy), qz)
    return _quat_mul(_quat_mul(qz, qy), qx)


def _quat_dist(a, b) -> float:
    direct = math.sqrt(sum((a[i] - b[i]) ** 2 for i in range(4)))
    flipped = math.sqrt(sum((a[i] + b[i]) ** 2 for i in range(4)))
    return min(direct, flipped)


def _median(values):
    ordered = sorted(values)
    return ordered[len(ordered) // 2] if ordered else 0.0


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
    first = next((value for value in table if value), None)
    table_end = TABLE_BASE + 4 * len(table)
    if first is not None and not (table_end <= first < table_end + 16):
        raise LmtError(f'first record {first:#x} is not within 16 B of '
                       f'table end {table_end:#x}')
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
    # every descriptor, including the first one at clip+0x24, carries the
    # same marker word (type | node_id << 24), so one scan covers them all.
    off = start + 0x24
    while off + 0x24 <= end:
        marker = struct.unpack_from('<I', data, off)[0]
        ttype = marker & 0xFF
        joint = (marker >> 24) & 0xFF
        nxt = struct.unpack_from('<I', data, off + 4)[0]
        if (marker & 0x00FFFF00) == 0 and nxt == 0x3F800000 and joint < 200:
            key_bytes = struct.unpack_from('<I', data, off + 8)[0]
            key_off = struct.unpack_from('<I', data, off + 12)[0]
            quat = list(struct.unpack_from('<4f', data, off + 16))
            rest_off = struct.unpack_from('<I', data, off + 32)[0]
            if (key_bytes > 20 and start < key_off < end and
                    key_off + key_bytes <= end):
                descriptors.append({
                    'marker_offset': off, 'type': ttype, 'joint': joint,
                    'key_bytes': key_bytes, 'keys_offset': key_off,
                    'default_quat': quat, 'rest': _parse_rest(data, rest_off),
                })
        off += 4

    tracks = []
    for d in descriptors:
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

    first_key = min((d['keys_offset'] for d in descriptors), default=end)
    last_marker = max((d['marker_offset'] for d in descriptors), default=start)
    keys = []
    for track in tracks:
        if track.get('semantic') != 'quaternion':
            continue
        for key in track['keys']:
            keys.append({'joint': track['joint'], 'index': key['index'],
                         'time': key['frame'],
                         'rotation_xyzw': key['rotation_xyzw']})

    return {
        'slot': record['slot'],
        'name': f'motion_{record["slot"]:03d}',
        'offset': start,
        'data_end': end,
        'frame_count': record['frame_count'],
        'loop_frame': (None if record['loop_raw'] == 0xFFFFFFFF
                       else record['loop_raw']),
        'fps_hint': record['fps_hint'],
        'filler': record['raw_words'][11:13],
        'joint_count': len(tracks),
        'last_descriptor': last_marker,
        'first_key_offset': first_key,
        'tracks': tracks,
        'keys': keys,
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
# type 0x0E: measured rejection of every candidate convention
# --------------------------------------------------------------------------

def _percentiles(values: list[float]) -> dict:
    if not values:
        return {'n': 0, 'median': None, 'p10': None, 'p90': None,
                'frac_accept': 0.0}
    ordered = sorted(values)
    n = len(ordered)
    return {
        'n': n,
        'median': round(ordered[n // 2], 4),
        'p10': round(ordered[int(0.1 * (n - 1))], 4),
        'p90': round(ordered[int(0.9 * (n - 1))], 4),
        'frac_accept': round(sum(1 for x in ordered
                                 if x < ACCEPT_DIST) / n, 4),
    }


def _tracks_0e(clips: list[dict]) -> list[dict]:
    return [t for clip in clips for t in clip['tracks'] if t['type'] == '0x0e']


def conventions_0e(doc: dict) -> dict:
    """Frame-0 decode of every 0x0E track vs the descriptor default quaternion."""
    tracks = _tracks_0e(doc['clips'])
    first = [(t['samples'][0]['int16'], t['default_quat_xyzw']) for t in tracks
             if t.get('samples')]
    table = []
    for name, fn in candidate_decoders():
        dists = []
        invalid = 0
        for values, default in first:
            quat = fn(values)
            if quat is None:
                invalid += 1
                continue
            dists.append(_quat_dist(quat, tuple(default)))
        row = {'convention': name, 'invalid': invalid}
        row.update(_percentiles(dists))
        table.append(row)
    # control: pair every frame-0 decode with the *next* track's default quat
    # (deterministic offset) -- the "no relationship" baseline the candidate
    # rows have to beat.
    offset = max(1, len(first) // 3)
    baseline = []
    for i, (values, _default) in enumerate(first):
        quat = decode_quat3(values, 1 / 65536)
        if quat is None:
            continue
        baseline.append(_quat_dist(quat, tuple(first[(i + offset) % len(first)][1])))
    # control: "the track does not rotate at all".  Any candidate that cannot
    # beat this is degenerate (it is just producing near-identity quaternions).
    identity = _percentiles([_quat_dist((0.0, 0.0, 0.0, 1.0), tuple(default))
                             for _values, default in first])
    return {
        'tracks': len(tracks),
        'frame0_nonzero': sum(1 for values, _d in first if values != (0, 0, 0)),
        'table': sorted(table, key=lambda r: (r['median'] is None,
                                              r['median'] or 9)),
        'baseline_shuffled': _percentiles(baseline),
        'control_identity': identity,
    }


def fit_peraxis_0e(doc: dict) -> dict:
    """Fit one scale per axis (task step 1.7): minimise the median distance.

    A candidate is only accepted while it still decodes every track, otherwise
    the search degenerates onto the handful of near-zero keys (which decode to
    the identity quaternion and "fit" the default for the wrong reason).
    """
    first = [(t['samples'][0]['int16'], t['default_quat_xyzw'])
             for t in _tracks_0e(doc['clips']) if t.get('samples')]
    budget = int(0.05 * len(first))
    exps = [15, 15, 15]           # value / 2**exp, i.e. 1/32768 to start

    def evaluate(candidate):
        dists = []
        invalid = 0
        for values, default in first:
            scaled = [v / 2 ** e for v, e in zip(values, candidate, strict=True)]
            quat = decode_quat3(scaled, 1.0)
            if quat is None:
                invalid += 1
                continue
            dists.append(_quat_dist(quat, tuple(default)))
        return dists, invalid

    def score(candidate):
        dists, invalid = evaluate(candidate)
        if not dists or invalid > budget:
            return 9.0
        return _median(dists)

    best = score(exps)
    for _round in range(3):
        for axis in range(3):
            for exp in range(6, 21):
                trial = list(exps)
                trial[axis] = exp
                value = score(trial)
                if value < best:
                    best, exps = value, trial
    dists, invalid = evaluate(exps)
    return {'exponents': exps,
            'per_axis_scales': [round(1 / 2 ** e, 9) for e in exps],
            'invalid': invalid,
            **_percentiles(dists)}


def _permutation(n: int, seed: int) -> list[int]:
    """Deterministic Fisher-Yates over range(n) (no RNG dependency)."""
    order = list(range(n))
    state = seed & 0xFFFFFFFF
    for i in range(n - 1, 0, -1):
        state = (1664525 * state + 1013904223) & 0xFFFFFFFF
        j = state % (i + 1)
        order[i], order[j] = order[j], order[i]
    return order


def continuity_0e(doc: dict) -> dict:
    """Adjacent-key differences vs a shuffled re-ordering of the same keys."""
    adjacent, shuffled = [], []
    wraps = 0
    tracks = 0
    for track in _tracks_0e(doc['clips']):
        values = [tuple(s['int16']) for s in track['samples']]
        if len(values) < 4:
            continue
        tracks += 1
        wrapped_any = False
        for axis in range(3):
            column = [v[axis] for v in values]
            for a, b in itertools.pairwise(column):
                delta = _wrap16(b - a)
                adjacent.append(abs(delta))
                wrapped_any = wrapped_any or abs(b - a) > 30000
            order = _permutation(len(column), seed=len(column) * 31 + axis)
            permuted = [column[i] for i in order]
            for a, b in itertools.pairwise(permuted):
                shuffled.append(abs(_wrap16(b - a)))
        wraps += wrapped_any
    def pct(values, q):
        ordered = sorted(values)
        return ordered[int(q * (len(ordered) - 1))] if ordered else 0
    return {
        'tracks': tracks,
        'tracks_with_wrap': wraps,
        'adjacent': {'n': len(adjacent),
                     'p50': pct(adjacent, 0.5),
                     'p90': pct(adjacent, 0.9),
                     'p99': pct(adjacent, 0.99)},
        'shuffled': {'n': len(shuffled),
                     'p50': pct(shuffled, 0.5),
                     'p90': pct(shuffled, 0.9),
                     'p99': pct(shuffled, 0.99)},
        'adjacent_p50_deg_at_2pi_65536': round(pct(adjacent, 0.5) * 360.0 / 65536.0, 3),
        'adjacent_p99_deg_at_2pi_65536': round(pct(adjacent, 0.99) * 360.0 / 65536.0, 3),
    }


def _wrap16(delta: int) -> int:
    return (delta + 32768) % 65536 - 32768


def _align(qs: list[tuple]) -> float:
    """|mean R0| after sign alignment: 1.0 == one constant base rotation."""
    if not qs:
        return 0.0
    ref = qs[0]
    acc = [0.0, 0.0, 0.0, 0.0]
    for q in qs:
        sign = 1.0 if sum(ref[i] * q[i] for i in range(4)) >= 0 else -1.0
        for i in range(4):
            acc[i] += sign * q[i]
    return round(math.sqrt(sum(c * c for c in acc)) / len(qs), 4)


def crossref_0e(arc_path: str, indices: tuple[int, ...],
                switch_docs: list[dict]) -> dict | None:
    """Test 0x0E against the 3DS build, where the same joints decode as 0x06.

    The two builds hold the same 170 clips in the same member order, so the
    members are paired by position and the clips by slot/frame_count.
    """
    if not Path(arc_path).is_file():
        return None
    switch_clips = []
    for doc in switch_docs:
        switch_clips.append({c['name']: c for c in doc['clips']})
    pairs = []
    control = []
    for position, (_entry, data) in enumerate(_iter_arc_members(arc_path, indices)):
        if position >= len(switch_clips):
            break
        by_name = switch_clips[position]
        doc = decode_lmt(data)
        for clip in doc['clips']:
            other = by_name.get(clip['name'])
            if other is None or other['frame_count'] != clip['frame_count']:
                continue
            ours = {t['joint']: t for t in other['tracks']}
            theirs = {t['joint']: t for t in clip['tracks']}
            dense = (other['frame_count'], clip['frame_count'])
            for joint, track in ours.items():
                mate = theirs.get(joint)
                if mate is None:
                    continue
                if (track['type'] == '0x0e' and mate['type'] == '0x06' and
                        track['key_count'] == dense[0] and
                        mate['key_count'] == dense[1]):
                    pairs.append((track, mate))
                if (track['type'] == '0x06' and mate['type'] == '0x06' and
                        track['key_count'] == dense[0] and
                        mate['key_count'] == dense[1]):
                    control.append(max(
                        _quat_dist(tuple(a['rotation_xyzw']),
                                   tuple(b['rotation_xyzw']))
                        for a, b in zip(track['keys'], mate['keys'],
                                        strict=True)))
    if not pairs:
        return {'pairs': 0}
    rows = []
    for name, fn in candidate_decoders():
        aligns = []
        for track, mate in pairs:
            implied = []
            for key, sample in zip(mate['keys'], track['samples'], strict=True):
                quat = fn(sample['int16'])
                if quat is None:
                    continue
                # R0 = q_reference * conj(F(v)): constant iff F is the codec
                implied.append(_quat_mul(tuple(key['rotation_xyzw']),
                                         _quat_conj(quat)))
            if len(implied) >= 8:
                aligns.append(_align(implied))
        rows.append({'convention': name,
                     'median_align': round(_median(aligns), 4) if aligns else None,
                     'pairs': len(aligns)})
    identity = [_align([tuple(k['rotation_xyzw']) for k in mate['keys']])
                for _track, mate in pairs]
    return {
        'pairs': len(pairs),
        'frames': sum(len(t['samples']) for t, _m in pairs),
        'control_0x06_max_dist': round(max(control), 6) if control else None,
        'control_0x06_pairs': len(control),
        'identity_baseline_align': round(_median(identity), 4),
        'table': sorted(rows, key=lambda r: -(r['median_align'] or 0)),
    }


def _quat_conj(q):
    return (-q[0], -q[1], -q[2], q[3])


def anchor_0x06(doc: dict) -> dict:
    """Calibrate 'default quat == frame 0' on the type where it can be checked.

    0x06 keys are proven absolute quaternions, so if the descriptor default
    quaternion were the frame-0 pose every 0x06 track with one key per frame
    would sit at distance ~0 from it.
    """
    dists = []
    for clip in doc['clips']:
        for track in clip['tracks']:
            if (track['type'] != '0x06' or
                    track['key_bytes'] != 8 * clip['frame_count']):
                continue
            dists.append(_quat_dist(tuple(track['keys'][0]['rotation_xyzw']),
                                    tuple(track['default_quat_xyzw'])))
    return _percentiles(dists)


def analyse_0e(arc_path: str, indices: tuple[int, ...],
               arc_3ds: str | None = None,
               members_3ds: tuple[int, ...] = DEFAULT_MEMBERS_3DS) -> dict:
    """All 0x0E evidence: anchor calibration, candidates, continuity, 3DS ref."""
    clips = []
    docs = []
    for entry, data in _iter_arc_members(arc_path, indices):
        doc = decode_lmt(data, entry.name)
        docs.append(doc)
        clips.extend(doc['clips'])
    if not docs:
        raise LmtError(f'{arc_path}: no member decoded')
    combined = {'clips': clips}
    conventions = conventions_0e(combined)
    best = conventions['table'][0]
    anchor = anchor_0x06(combined)
    out = {
        'tracks': conventions['tracks'],
        'frame0_nonzero': conventions['frame0_nonzero'],
        'anchor_0x06': anchor,
        'rest_presence': dict(Counter(
            (t['type'], 'rest' if t['rest'] else 'no_rest')
            for clip in clips for t in clip['tracks'])),
        'conventions': conventions,
        'per_axis_fit': fit_peraxis_0e(combined),
        'continuity': continuity_0e(combined),
        'best_convention': best['convention'],
    }
    out['rest_presence'] = {f'{k[0]}/{k[1]}': v
                           for k, v in sorted(out['rest_presence'].items())}
    if arc_3ds:
        out['crossref'] = crossref_0e(arc_3ds, members_3ds, docs)
    return out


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
    from arc import Arc  # local import: tool works without the rest of mhxx
    arc = Arc(arc_path)
    by_index = {e.index: e for e in arc.entries}
    for index in indices:
        entry = by_index.get(index)
        if entry is None:
            raise LmtError(f'{arc_path}: no member with index {index}')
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


def selftest(arc_path: str, indices: tuple[int, ...],
             arc_3ds: str | None = None,
             members_3ds: tuple[int, ...] = DEFAULT_MEMBERS_3DS) -> int:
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
    # 0x140 trailer: 4 x (1, pointer) at +0x40/+0x88/+0xD0/+0x118, each
    # pointer targets a (0, frame_count) pair inside the same trailer.
    trailer_ok = 0
    trailer_bad = []
    for clip in doc['clips']:
        if clip['data_end'] + TRAILER_GAP > len(main_data):
            trailer_bad.append(clip['slot'])
            continue
        words = struct.unpack_from('<80I', main_data, clip['data_end'])
        good = True
        for j in range(4):
            ptr = words[17 + 18 * j]
            if words[16 + 18 * j] != 1 or not (
                    clip['data_end'] <= ptr < clip['data_end'] + TRAILER_GAP):
                good = False
                break
            if struct.unpack_from('<2I', main_data, ptr) != (0, clip['frame_count']):
                good = False
                break
        if good:
            trailer_ok += 1
        else:
            trailer_bad.append(clip['slot'])
    check('record.trailer_shape', trailer_ok == len(doc['clips']),
          f'{trailer_ok}/{len(doc["clips"])} trailers have the 4x(1,ptr) shape, '
          f'bad {trailer_bad}')
    loops = [c['loop_frame'] for c in doc['clips'] if c['loop_frame'] is not None]
    check('track.table_before_keys',
          all(c['last_descriptor'] < c['first_key_offset'] for c in doc['clips']),
          f'{len(doc["clips"])}/{len(doc["clips"])} motions keep every '
          f'descriptor before the first key block')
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

    # ---- type 0x0E: the anchor premise and every candidate convention ----
    ev = analyse_0e(arc_path, indices, arc_3ds, members_3ds)
    anchor = ev['anchor_0x06']
    check('track.0x0e_anchor_premise',
          anchor['n'] > 100 and (anchor['median'] or 0) > 0.25 and
          anchor['frac_accept'] < 0.2,
          f'the proven 0x06 type puts frame 0 at quat distance '
          f'{anchor["median"]} (median) from the descriptor default quat, '
          f'only {anchor["frac_accept"]:.3f} of {anchor["n"]} one-key-per-frame '
          f'tracks land within {ACCEPT_DIST}; the default quat is NOT the '
          f'frame-0 pose')
    best = ev['conventions']['table'][0]
    base = ev['conventions']['baseline_shuffled']
    ident = ev['conventions']['control_identity']
    check('track.0x0e_no_convention',
          all(row['median'] is None or
              row['median'] >= ident['median'] - 0.02
              for row in ev['conventions']['table']) and
          all(row['frac_accept'] <= ident['frac_accept'] + 0.01
              for row in ev['conventions']['table']),
          f'{len(ev["conventions"]["table"])} conventions over '
          f'{ev["tracks"]} tracks: best median {best["median"]} '
          f'({best["convention"]}); controls: "no rotation" '
          f'{ident["median"]}/{ident["frac_accept"]}, shuffled pairing '
          f'{base["median"]}/{base["frac_accept"]} (median/frac<{ACCEPT_DIST}). '
          f'No convention beats a track that does not rotate at all.')
    cont = ev['continuity']
    check('track.0x0e_continuity',
          cont['tracks'] > 0 and
          cont['adjacent']['p50'] * 5 < cont['shuffled']['p50'] and
          cont['tracks_with_wrap'] >= 0.99 * cont['tracks'],
          f'adjacent |diff| mod 2^16 p50 {cont["adjacent"]["p50"]} '
          f'({cont["adjacent_p50_deg_at_2pi_65536"]} deg at 2pi/65536), p99 '
          f'{cont["adjacent"]["p99"]}, shuffled p50 {cont["shuffled"]["p50"]} '
          f'(ratio {cont["adjacent"]["p50"] / max(1, cont["shuffled"]["p50"]):.3f}); '
          f'{cont["tracks_with_wrap"]}/{cont["tracks"]} tracks pass through the '
          f'+-32768 boundary')
    check('track.0x0e_no_zero_first_key',
          ev['frame0_nonzero'] == ev['tracks'],
          f'{ev["frame0_nonzero"]}/{ev["tracks"]} first keys are not (0,0,0): '
          f'no track starts at the rest pose')
    check('track.rest_only_on_delta_types',
          ev['rest_presence'].get('0x06/rest', 0) == 0 and
          ev['rest_presence'].get('0x0e/no_rest', 0) == 0,
          f'rest transform presence {ev["rest_presence"]}')
    cross = ev.get('crossref')
    if cross is None:
        print(f'SKIP crossref.0x0e: no 3DS reference at {arc_3ds}')
    else:
        top = cross['table'][0]
        check('crossref.0x06_identical',
              cross['control_0x06_max_dist'] is not None and
              cross['control_0x06_max_dist'] < 1e-6,
              f'{cross["control_0x06_pairs"]} joint tracks that are 0x06 on both '
              f'builds decode to the same quaternions, max distance '
              f'{cross["control_0x06_max_dist"]}')
        check('crossref.0x0e_rejected',
              cross['pairs'] > 0 and
              (top['median_align'] or 0) <= cross['identity_baseline_align'] + 0.02,
              f'{cross["pairs"]} dense 0x0E<->0x06 pairs ({cross["frames"]} frames) '
              f'against the 3DS reference: best free-base concentration '
              f'{top["median_align"]} ({top["convention"]}), '
              f'"no rotation at all" baseline '
              f'{cross["identity_baseline_align"]}')

    # the four header/table dumps are the evidence the task asks for
    print('--- header[0x000:0x100] ---')
    print(header_dump(main_data, 256))
    print('--- offset table first 32 ---')
    print('\n'.join(table_lines(doc['table'], 32)))

    failed = [name for name, ok, _ in checks if not ok]
    print(f'{len(checks) - len(failed)}/{len(checks)} checks passed')
    return 0 if not failed else 1


def report(arc_path: str, indices: tuple[int, ...],
           arc_3ds: str | None = None,
           members_3ds: tuple[int, ...] = DEFAULT_MEMBERS_3DS) -> int:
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
    trailer_ok = 0
    for clip in doc['clips']:
        words = struct.unpack_from('<80I', data, clip['data_end'])
        if all(words[16 + 18 * j] == 1 and
               struct.unpack_from('<2I', data, words[17 + 18 * j]) ==
               (0, clip['frame_count']) for j in range(4)):
            trailer_ok += 1
    print(f'* every motion is followed by a 0x140 trailer with four '
          f'(1, pointer) entries whose targets are (0, frame_count): '
          f'{trailer_ok}/{len(doc["clips"])}')
    print(f'* MOD ids carrying LMT tracks: {len(stats["mod_track_joints"])}/20; '
          f'missing {stats["mod_missing"]}')
    mod06 = [t for c in doc['clips'] for t in c['tracks']
             if t['type'] == '0x06' and t['joint'] in MOD_NODE_IDS]
    clips06 = sum(1 for c in doc['clips']
                  if any(t['type'] == '0x06' and t['joint'] in MOD_NODE_IDS
                         for t in c['tracks']))
    print(f'* 0x06 (decoded rotation) reaches {len({t["joint"] for t in mod06})}'
          f'/20 MOD ids: {len(mod06)} track instances in {clips06}/'
          f'{len(doc["clips"])} motions of member 14; the other joints use '
          f'unresolved 0x0E/0x0B/0x0F')
    print('\n--- NOT PROVEN ---')
    print('* 0x0E 3 x int16 semantics: Euler and 3-component-quaternion '
          'conventions both fail to reproduce the descriptor default quaternion '
          '(see the rejection statistics below).')
    print('* per-key times: not stored in 0x06/0x0E blocks; only 0x06 tracks '
          'with key_bytes == 8*frame_count are proven one-key-per-frame '
          f'({sum(1 for c in doc["clips"] for t in c["tracks"] if t.get("time_basis") == "frame")}'
          f'/{sum(1 for c in doc["clips"] for t in c["tracks"])} in member 14).')
    print('* loop frame is a measured invariant, not a playback test.')
    # live statistics for the rejected 0x0E / 0x0B candidates
    tracks0e = [t for c in doc['clips'] for t in c['tracks']
                if t['type'] == '0x0e' and t.get('samples')]
    e_dist, q_dist = [], []
    for t in tracks0e:
        v = t['samples'][0]['int16']
        qd = tuple(t['default_quat_xyzw'])
        for order in ('xyz',):
            e_dist.append(_quat_dist(_euler_quat(v, 2 * math.pi / 65536, order), qd))
        x, y, z = (c / 65536.0 for c in v)
        if x * x + y * y + z * z <= 1.0:
            q_dist.append(_quat_dist((x, y, z, math.sqrt(1 - x * x - y * y - z * z)), qd))
    if e_dist:
        print(f'* 0x0E rejected candidate A (Euler 2pi/65536, xyz): first-key '
              f'quat distance median {_median(e_dist):.3f} over {len(e_dist)} tracks')
    if q_dist:
        print(f'* 0x0E rejected candidate B (x,y,z /65536, w=sqrt(1-r^2)): '
              f'first-key quat distance median {_median(q_dist):.3f} over '
              f'{len(q_dist)} valid tracks')
    print('\n--- 0x0E candidate table (all rejected) ---')
    ev = analyse_0e(arc_path, indices, arc_3ds, members_3ds)
    anchor = ev['anchor_0x06']
    print(f'* reference calibration, proven 0x06 type: frame 0 sits at quat '
          f'distance {anchor["median"]} (median, p10 {anchor["p10"]}, '
          f'p90 {anchor["p90"]}) from the descriptor default quaternion; only '
          f'{anchor["frac_accept"]:.3f} of {anchor["n"]} one-key-per-frame '
          f'0x06 tracks are within {ACCEPT_DIST}.  The descriptor default '
          f'quaternion is NOT the frame-0 pose, so "frame 0 == default" '
          f'cannot be the acceptance test for any 0x0E convention.')
    base = ev['conventions']['baseline_shuffled']
    print(f'  {"convention":<34}{"valid":>6}{"median":>8}{"p10":>8}'
          f'{"p90":>8}{"frac<.05":>10}')
    for row in ev['conventions']['table']:
        print(f'  {row["convention"]:<34}{row["n"]:>6}'
              f'{row["median"] if row["median"] is not None else -1:>8}'
              f'{row["p10"] if row["p10"] is not None else -1:>8}'
              f'{row["p90"] if row["p90"] is not None else -1:>8}'
              f'{row["frac_accept"]:>10}')
    print(f'  {"CONTROL shuffled pairing":<34}{base["n"]:>6}{base["median"]:>8}'
          f'{base["p10"]:>8}{base["p90"]:>8}{base["frac_accept"]:>10}')
    ident = ev['conventions']['control_identity']
    print(f'  {"CONTROL no rotation at all":<34}{ident["n"]:>6}{ident["median"]:>8}'
          f'{ident["p10"]:>8}{ident["p90"]:>8}{ident["frac_accept"]:>10}')
    fit = ev['per_axis_fit']
    print(f'* per-axis least-squares scale fit (value / 2**[{fit["exponents"][0]}, '
          f'{fit["exponents"][1]}, {fit["exponents"][2]}], invalid '
          f'{fit["invalid"]}/{ev["tracks"]}): median distance '
          f'{fit["median"]}, frac<{ACCEPT_DIST} {fit["frac_accept"]} -- the best '
          f'per-axis fit that still decodes every track collapses onto the '
          f'"no rotation" control, it does not rescue the quaternion '
          f'hypothesis.')
    cont = ev['continuity']
    print(f'* continuity: {cont["tracks"]} tracks, {cont["tracks_with_wrap"]} '
          f'pass through the +-32768 boundary; adjacent |diff| mod 2^16 p50 '
          f'{cont["adjacent"]["p50"]} ({cont["adjacent_p50_deg_at_2pi_65536"]} '
          f'deg at 2pi/65536), p99 {cont["adjacent"]["p99"]} '
          f'({cont["adjacent_p99_deg_at_2pi_65536"]} deg); a shuffled key order '
          f'gives p50 {cont["shuffled"]["p50"]}.  So the keys are a smooth, '
          f'modular (mod 2^16) curve, not noise.')
    cross = ev.get('crossref')
    if cross and cross.get('pairs'):
        top = cross['table'][0]
        print(f'* 3DS reference ({cross["pairs"]} dense 0x0E<->0x06 joint '
              f'tracks, {cross["frames"]} frames; the same clips exist in the '
              f'3DS build with identical frame counts): best free-base '
              f'concentration {top["median_align"]} for {top["convention"]} '
              f'vs {cross["identity_baseline_align"]} for "no rotation at all"; '
              f'control {cross["control_0x06_pairs"]} 0x06 tracks that exist in '
              f'both builds agree to {cross["control_0x06_max_dist"]}.  No '
              f'candidate decodes the 3DS rotation.')
    elif cross is not None:
        print(f'* 3DS reference: {arc_3ds} has no dense 0x0E<->0x06 pair.')
    else:
        print('* 3DS reference: skipped (no --arc-3ds given or file missing).')
    bad10 = total10 = 0
    dots10 = []
    for c in doc['clips']:
        for t in c['tracks']:
            if t['type'] != '0x0b' or not t.get('words'):
                continue
            prev = None
            for text in t['words']:
                word = int(text, 16)
                fields = [_sx((word >> (10 * k)) & 0x3ff, 10) for k in range(3)]
                total10 += 1
                norm2 = sum(f * f for f in fields) / 512.0 ** 2
                if norm2 > 1.0:
                    bad10 += 1
                    continue
                quat = tuple(f / 512.0 for f in fields) + (math.sqrt(1 - norm2),)
                if prev is not None:
                    dots10.append(sum(prev[i] * quat[i] for i in range(4)))
                prev = quat
    if total10:
        print(f'* 0x0B rejected candidate (3x10-bit + 2-bit quat): '
              f'{bad10}/{total10} keys violate |q|<=1, median adjacent dot '
              f'{_median(dots10):.3f} over {len(dots10)} pairs')
    print('\n--- next minimum experiments ---')
    print('1) the 3DS build decodes every one of these joints as an absolute 0x06 '
          'quaternion, so treat it as the reference and solve for the map: for '
          'the 18 dense pairs, fit q_ref = B * F(v) with B free and report the '
          'residual per convention (done above); the remaining open question is '
          'whether the port re-baked the 0x0E channels or kept the same curves.')
    print('2) decide that by matching a 0x0E clip against its 3DS twin over the '
          'whole clip instead of frame 0: the two builds share frame counts, so '
          'a cross-correlation of the 0x0E angle stream with the 3DS rotation '
          'vector stream would show zero lag if the motion is the same.')
    print('3) if the motion IS the same, the 3 int16 must be a modular code with a '
          'per-frame singular (gimbal-like) map: the measured local Jacobian is '
          '1.1e-5..3.3e-5 rad/count, 3-8x below the 2pi/65536 Euler scale, and '
          'two components sweep +-32768 while the pose moves +-20 deg.')
    print('4) find the reader in the game binary and confirm the convention; no '
          'field inside 0x06 (flags 0/1) or 0x0E (3 int16) is monotone, so key '
          'times for sparse tracks are still unknown.')
    print('\n--- per-file stats ---')
    for m in stats['members']:
        print(f'  member {m["index"]}: {m["size"]} B, table {m["table_count"]}, '
              f'motions {m["motions"]}')
    print(f'  types: {stats["types"]}')
    print(f'  gap checks: {stats["gap_ok"]} ok, {len(stats["gap_bad"])} bad')
    return 0


def write_evidence(outdir: str, arc_path: str,
                   indices: tuple[int, ...],
                   arc_3ds: str | None = None,
                   members_3ds: tuple[int, ...] = DEFAULT_MEMBERS_3DS) -> int:
    out = Path(outdir).resolve()
    if out.exists() and not out.is_dir():
        print(f'error: --evidence target is not a directory: {out}')
        return 2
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
        'proven': ['container and offset table',
                   'record fields: data start/end, frame count, loop field',
                   'descriptor marker = type | node_id<<24',
                   '0x06 quaternions (4x14-bit /4096)',
                   '0x140 trailer shape 4x(1,ptr)->(0,frame_count)',
                   'loop field is 0xFFFFFFFF or < frame_count',
                   '0x0E keys are a smooth modular (mod 2^16) curve per component',
                   'descriptor default quaternion is not the frame-0 pose '
                   '(measured on 0x06)'],
        'unproven': ['0x0E 3xint16 semantics', '0x0B/0x0C word4 semantics',
                     '0x07/0x0D/0x0F key sizes', 'key times for sparse tracks'],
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
    ev = analyse_0e(arc_path, indices, arc_3ds, members_3ds)
    summary['type_0x0e'] = {
        'tracks': ev['tracks'],
        'best_convention': ev['best_convention'],
        'best_median_dist_to_default': ev['conventions']['table'][0]['median'],
        'control_shuffled_median': ev['conventions']['baseline_shuffled']['median'],
        'anchor_0x06_frame0_vs_default': ev['anchor_0x06'],
        'per_axis_fit': ev['per_axis_fit'],
        'continuity': ev['continuity'],
        'crossref_3ds': ({k: v for k, v in ev['crossref'].items()
                          if k != 'table'}
                         if ev.get('crossref') else None),
        'verdict': 'rejected: no convention reproduces the descriptor default '
                   'quaternion, the 3DS quaternion reference, or any constant '
                   'base rotation; see 0e-conventions.json',
    }
    (out / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
    (out / '0e-conventions.json').write_text(json.dumps(ev, indent=2) + '\n')
    lines = ['0x0E (3 x int16 per key) -- measured rejection table',
             f'arc: {arc_path}',
             f'members: {indices}',
             f'tracks: {ev["tracks"]}   first key != (0,0,0): '
             f'{ev["frame0_nonzero"]}',
             '',
             'A. the anchor premise is wrong (calibrated on proven 0x06)',
             f'   0x06 one-key-per-frame frame 0 vs descriptor default quat: '
             f'median {ev["anchor_0x06"]["median"]}, '
             f'p10 {ev["anchor_0x06"]["p10"]}, p90 {ev["anchor_0x06"]["p90"]}, '
             f'frac<{ACCEPT_DIST} {ev["anchor_0x06"]["frac_accept"]} '
             f'(n={ev["anchor_0x06"]["n"]})',
             '',
             'B. candidate conventions, frame 0 vs descriptor default quat',
             f'   {"convention":<34}{"valid":>6}{"median":>8}{"p10":>8}'
             f'{"p90":>8}{"frac<.05":>10}']
    for row in ev['conventions']['table']:
        lines.append(f'   {row["convention"]:<34}{row["n"]:>6}{row["median"]:>8}'
                     f'{row["p10"]:>8}{row["p90"]:>8}{row["frac_accept"]:>10}')
    base = ev['conventions']['baseline_shuffled']
    lines.append(f'   {"CONTROL shuffled pairing":<34}{base["n"]:>6}'
                 f'{base["median"]:>8}{base["p10"]:>8}{base["p90"]:>8}'
                 f'{base["frac_accept"]:>10}')
    ident = ev['conventions']['control_identity']
    lines.append(f'   {"CONTROL no rotation at all":<34}{ident["n"]:>6}'
                 f'{ident["median"]:>8}{ident["p10"]:>8}{ident["p90"]:>8}'
                 f'{ident["frac_accept"]:>10}')
    lines += ['',
              'C. per-axis least-squares scale fit',
              f'   value / 2**{ev["per_axis_fit"]["exponents"]}: '
              f'median {ev["per_axis_fit"]["median"]}, '
              f'frac<{ACCEPT_DIST} {ev["per_axis_fit"]["frac_accept"]}',
              '',
              'D. continuity (mod 2^16)',
              f'   adjacent p50 {ev["continuity"]["adjacent"]["p50"]} '
              f'({ev["continuity"]["adjacent_p50_deg_at_2pi_65536"]} deg at '
              f'2pi/65536), p99 {ev["continuity"]["adjacent"]["p99"]}; '
              f'shuffled p50 {ev["continuity"]["shuffled"]["p50"]}',
              f'   tracks passing through +-32768: '
              f'{ev["continuity"]["tracks_with_wrap"]}/'
              f'{ev["continuity"]["tracks"]}',
              '']
    cross = ev.get('crossref')
    if cross and cross.get('pairs'):
        lines += ['E. 3DS reference (same clips, decoded 0x06 quaternions)',
                  f'   dense 0x0E<->0x06 pairs {cross["pairs"]} '
                  f'({cross["frames"]} frames); control 0x06<->0x06 agreement '
                  f'{cross["control_0x06_max_dist"]} over '
                  f'{cross["control_0x06_pairs"]} tracks; '
                  f'"no rotation" baseline align '
                  f'{cross["identity_baseline_align"]}']
        for row in cross['table'][:10]:
            lines.append(f'   {row["convention"]:<34} align '
                         f'{row["median_align"]}  pairs {row["pairs"]}')
        lines.append('')
    (out / '0e-refutation.txt').write_text('\n'.join(lines) + '\n')
    print(f'wrote {out}/em071_00_0.header.hex, table.txt, stats.json, '
          f'summary.json, 0e-conventions.json, 0e-refutation.txt')
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description='Switch MHGU LMT reader')
    ap.add_argument('--arc', default=DEFAULT_ARC)
    ap.add_argument('--members', default=','.join(map(str, DEFAULT_MEMBERS)))
    ap.add_argument('--arc-3ds', default=DEFAULT_ARC_3DS,
                    help='3DS build of the same monster, used as the 0x0E '
                         'reference (empty string to skip)')
    ap.add_argument('--members-3ds',
                    default=','.join(map(str, DEFAULT_MEMBERS_3DS)))
    ap.add_argument('--selftest', action='store_true')
    ap.add_argument('--report', action='store_true')
    ap.add_argument('--evidence', metavar='DIR')
    args = ap.parse_args(argv)
    try:
        indices = tuple(int(x) for x in args.members.split(','))
        members_3ds = tuple(int(x) for x in args.members_3ds.split(','))
    except ValueError:
        print(f'error: bad --members: {args.members!r}')
        return 2
    arc_3ds = args.arc_3ds or None
    if not Path(args.arc).is_file():
        print(f'error: missing arc: {args.arc}')
        return 2
    if args.selftest:
        return selftest(args.arc, indices, arc_3ds, members_3ds)
    if args.report:
        return report(args.arc, indices, arc_3ds, members_3ds)
    if args.evidence:
        return write_evidence(args.evidence, args.arc, indices, arc_3ds,
                              members_3ds)
    ap.print_help()
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
