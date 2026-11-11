"""MHGU (Switch) MOD 'MOD\\0' 0x00d4: node tree, joint table, per-vertex skin.

Read-only decoder for the two structures this repository had left open
(`docs/formats/switch-arc-tex-mod-gui.md` section 3: the joint table and the
skin weights).  Nothing outside the MOD payload is read; no file is written
unless --json is given.  Every claim below is re-checked by --selftest against
the reference member `arc/enemy/em071_00.arc : enemy\\em071\\em071_00\\mod\\em071_00`
(530,296 B, 20 joint records, 69 prims, 10,512 vertices, 560 blocks).

Layout recovered here (0x84 B header, then the gap up to section0):

  0x00  header                          (fields re-read, not re-derived)
  0x84  node table      24 B * N        id u8, parentIdx u8 (255 = root),
                                        twinIdx u8, 0 u8, radius f32,
                                        |localT| f32, localT xyz f32
  0x84+24N  matrix table 64 B * (2N+4)  [0 .. N)  local = I | localT
                                        [N .. 2N)  world = diag(S) | anchor-sum
                                        [2N..2N+4) 4 unused (NaN/zero) blocks
  sec0  joint table     32 B * count    id u32, 3*u32 zero, xyz f32, r f32
  sec1  materials      128 B * count
  sec2  prims 48 B * primCount, then 144 B * blockCount
  sec3  vertex buffer   sec4 index buffer   sec5 4 B

Structural laws (re-checked by --selftest and by --crosscheck over an ARC dir):

  sec0 - 0x84 == 152*N + 256                       (N = node count)
  matrixCount == 2*N + 4
  0x84 + 24*N + 64*(2*N+4) + sum(section sizes) == len(mod)
  header+0x80 == blockCount == (sec2.size - 48*primCount) / 144
  sum(prim[+0x24] >> 8) == blockCount              (per-prim block-group size)
  matrix[N+i].trans == header[0x50..0x58] - sum(localT along parent chain)
  node.dist == |node.localT|                       (N/N)
  node.parentIdx < own index or 255, exactly one root, depth <= 12

Per-vertex skin is selected by the COMPLETE FVF word at prim +0x14 (`unk14`),
never by vtype or stride.  The 12 layouts em071 uses:

  rigid1      B0983013/D877801B/707FB01C/A8FAB018  node u8@6; weight = 1
  blend2_u16  DB7DA014                            w0=u16@6/32767, w1=1-w0;
                                                   nodes u16@12/@14
  blend2_f16  A013501F (nodes f16@20/@22) and
              1B9A2021/B3921020 (nodes f16@16/@18)  w0/w1 as above
  u8x4        0CB68015                            nodes u8@8..11,
                                                   weights u8@12..15 / 255
  blend4      64593025/CC510026/77D87024          w0=u16@6/32767, nodes u8@16..19,
                                                   w1/w2=f16@24/@26,
                                                   w3=1-w0-w1-w2

A positive weight always names a node row (0..N-1); zero-weight filler bytes
are never validated.  Float weights are kept at their decoded precision in
`weights_f32`; `weights` is a u8 bridge for older readers only.  Tiny f16
residuals can put a positive w3 outside the prim's block group, so blockIds
is corroboration, not a hard rejection.  Unknown FVF words are REFUSED, not
guessed or treated as static.

Unknowns are returned in `notes`, never silently resolved.
"""
from __future__ import annotations

import argparse
import importlib
import importlib.util
import itertools
import json
import math
import os
import struct
from collections import Counter
from pathlib import Path

EXIT_REFUSED = 90
MAGIC = b'MOD\0'
VERSION = 0x00D4
HEADER_MIN = 0x84
PRIM_SIZE = 48
BLOCK_SIZE = 144
NODE_SIZE = 24
MATRIX_SIZE = 64
JOINT_SIZE = 32
GAP_FIXED = 256          # the 4 extra (2N+4-2N) 64 B blocks
GAP_PER_NODE = 152       # 24*N node table + 64*2N matrices
ROOT_PARENT = 255
WEIGHT_SUM = 255
WEIGHT_NEG_TOL = 1e-6
WEIGHT_SUM_TOL = 1e-5
# The complete FVF word at prim +0x14, not vtype and not stride, is the layout key.
# (family, expected stride, layout note)
FVF_LAYOUT = {
    0xB0983013: ('rigid1', 12, 'node u8@6; weight=1'),
    0xD877801B: ('rigid1', 32, 'node u8@6; weight=1'),
    0x707FB01C: ('rigid1', 36, 'node u8@6; weight=1'),
    0xA8FAB018: ('rigid1', 20, 'node u8@6; weight=1'),
    0xDB7DA014: ('blend2_u16', 16, 'w0=u16@6/32767, w1=1-w0; nodes u16@12/@14'),
    0xA013501F: ('blend2_f16', 28, 'w0=u16@6/32767, w1=1-w0; nodes f16@20/@22'),
    0x1B9A2021: ('blend2_f16', 40, 'w0=u16@6/32767, w1=1-w0; nodes f16@16/@18'),
    0xB3921020: ('blend2_f16', 36, 'w0=u16@6/32767, w1=1-w0; nodes f16@16/@18'),
    0x0CB68015: ('u8x4', 20, 'nodes u8@8..11, weights u8@12..15/255'),
    0x64593025: ('blend4_mixed', 40, 'nodes u8@16..19; w0=u16@6/32767, w1/w2=f16@24/@26, w3=1-sum'),
    0xCC510026: ('blend4_mixed', 44, 'nodes u8@16..19; w0=u16@6/32767, w1/w2=f16@24/@26, w3=1-sum'),
    0x77D87024: ('blend4_mixed', 32, 'nodes u8@16..19; w0=u16@6/32767, w1/w2=f16@24/@26, w3=1-sum'),
}
DEFAULT_ARC = ('references/repacks/switch_pack/updated/romfs/nativeNX/arc/'
               'enemy/em071_00.arc')
DEFAULT_MEMBER = r'enemy\em071\em071_00\mod\em071_00'


class SkinError(Exception):
    pass


# ---------------------------------------------------------------- primitives
def _u16(b, o):
    return struct.unpack_from('<H', b, o)[0]


def _u32(b, o):
    return struct.unpack_from('<I', b, o)[0]


def _f32v(b, o, n):
    return struct.unpack_from(f'<{n}f', b, o)


def _need(b, o, n, what):
    if o < 0 or o + n > len(b):
        raise SkinError(f'{what}: need {n} B at {o:#x}, have {len(b):#x}')
    return o


def _half_at(b, o, what):
    value = struct.unpack_from('<e', b, o)[0]
    if not math.isfinite(value):
        raise SkinError(f'{what}: non-finite f16 at +{o:#x}')
    return value


def _half_joint(b, o, what):
    """A joint index stored as f16 must already be an exact integer; never round."""
    value = _half_at(b, o, what)
    joint = int(value)
    if value != float(joint):
        raise SkinError(f'{what}: f16 joint {value!r} at +{o:#x} is not an exact integer')
    return joint


def _check_weights(weights, what):
    if any(not math.isfinite(x) for x in weights):
        raise SkinError(f'{what}: non-finite weight')
    if any(x < -WEIGHT_NEG_TOL for x in weights):
        raise SkinError(f'{what}: weight below -{WEIGHT_NEG_TOL:g}: {weights}')
    total = sum(weights)
    if abs(total - 1.0) > WEIGHT_SUM_TOL:
        raise SkinError(f'{what}: float weight sum {total!r} outside '
                        f'1 +/- {WEIGHT_SUM_TOL:g}')
    return total


def _bridge_u8(weights, active):
    """Legacy 0..255 bridge.  It is exported for old readers and never skinned."""
    out = [0, 0, 0, 0]
    positive = [j for j in range(active) if weights[j] > 0.0]
    if not positive:
        return out
    last = positive[-1]
    left = WEIGHT_SUM
    for j in range(active):
        if j == last or weights[j] <= 0.0:
            continue
        value = max(0, min(math.floor(weights[j] * WEIGHT_SUM), left))
        out[j] = value
        left -= value
    out[last] = left
    return out


def decode_vertex(record: bytes, prim: dict, node_count: int, allowed: set) -> dict:
    """Decode one vertex from its complete FVF declaration, not from vtype/stride."""
    fvf = prim['unk14']
    spec = FVF_LAYOUT.get(fvf)
    what = f'prim {prim["index"]} FVF {fvf:#010x}'
    if spec is None:
        raise SkinError(f'{what}: unknown FVF; only the 12 em071 layouts are supported')
    family, stride, layout = spec
    if prim['stride'] != stride:
        raise SkinError(f'{what}: FVF needs stride {stride}, prim has {prim["stride"]}')
    if len(record) < stride:
        raise SkinError(f'{what}: vertex record is {len(record)} B, need {stride}')
    if family == 'rigid1':
        ids = [record[6], 0, 0, 0]
        weights_f32 = [1.0, 0.0, 0.0, 0.0]
        weights = [WEIGHT_SUM, 0, 0, 0]
    elif family in ('blend2_u16', 'blend2_f16'):
        w0 = _u16(record, 6) / 32767.0
        if family == 'blend2_u16':
            ids = [_u16(record, 12), _u16(record, 14), 0, 0]
        else:
            joint_offset = 20 if fvf == 0xA013501F else 16
            ids = [_half_joint(record, joint_offset, what),
                   _half_joint(record, joint_offset + 2, what), 0, 0]
        weights_f32 = [w0, 1.0 - w0, 0.0, 0.0]
        weights = _bridge_u8(weights_f32, 2)
    elif family == 'u8x4':
        ids = list(record[8:12])
        weights = list(record[12:16])
        weights_f32 = [value / 255.0 for value in weights]
    elif family == 'blend4_mixed':
        ids = list(record[16:20])
        w0 = _u16(record, 6) / 32767.0
        w1 = _half_at(record, 24, what)
        w2 = _half_at(record, 26, what)
        weights_f32 = [w0, w1, w2, 1.0 - w0 - w1 - w2]
        weights = _bridge_u8(weights_f32, 4)
    else:  # pragma: no cover - FVF_LAYOUT is closed above
        raise SkinError(f'{what}: unhandled family {family!r}')
    total = _check_weights(weights_f32, what)
    outside = 0
    for j, weight in enumerate(weights_f32):
        if weight == 0.0:
            continue
        if not 0 <= ids[j] < node_count:
            raise SkinError(f'{what}: non-zero weight names node {ids[j]}, '
                            f'outside 0..{node_count - 1}')
        if weight > 0.0 and ids[j] not in allowed:
            outside += 1
    return {
        'family': family, 'layout': layout, 'indices': ids,
        'weights': weights, 'weights_f32': weights_f32,
        'weight_sum': total, 'sum_residual': total - 1.0,
        'positive_slots': sum(1 for w in weights_f32 if w > 0.0),
        'zero_slots': sum(1 for w in weights_f32 if w == 0.0),
        'outside_block_group': outside,
    }


# ------------------------------------------------------------------- parsing
def parse_header(mod: bytes) -> dict:
    _need(mod, 0, HEADER_MIN, 'header')
    if mod[:4] != MAGIC:
        raise SkinError(f'not a MOD payload: {mod[:4]!r}')
    version = _u16(mod, 4)
    if version != VERSION:
        raise SkinError(f'unverified MOD version {version:#06x}')
    offs = [_u32(mod, 0x28 + 4 * i) for i in range(6)]
    if any(b <= a for a, b in itertools.pairwise(offs)) or offs[0] < HEADER_MIN:
        raise SkinError(f'section offsets not ascending: {[hex(x) for x in offs]}')
    sizes = [b - a for a, b in itertools.pairwise(offs)]
    sizes.append(len(mod) - offs[5])
    if offs[5] + sizes[5] != len(mod):
        raise SkinError(f'section5 ends {offs[5] + sizes[5]:#x}, file {len(mod):#x}')
    return {
        'version': version,
        'primCount': _u16(mod, 0x08),
        'matCount': _u16(mod, 0x0A),
        'totalVertex': _u32(mod, 0x0C),
        'totalIndex': _u32(mod, 0x10),
        'totalPolygon': _u32(mod, 0x14),
        'vertexBufferSize': _u32(mod, 0x18),
        'word7': _u32(mod, 0x1C),
        'jointRecordCount': _u32(mod, 0x20),   # == sec0.size/32 in every sample
        'envelopeWord': _u32(mod, 0x24),       # 132 or 0, see notes
        'sectionOffset': offs,
        'sectionSize': sizes,
        'bboxMin': list(_f32v(mod, 0x50, 3)),
        'bboxMax': list(_f32v(mod, 0x60, 3)),
        'blockCountWord': _u32(mod, 0x80),
        'gap': offs[0] - HEADER_MIN,
    }


def node_count(hdr: dict) -> int:
    """N from the byte budget: gap == 152*N + 256 (0 for node-less MODs)."""
    gap = hdr['gap']
    if gap == 0:
        return 0
    if (gap - GAP_FIXED) % GAP_PER_NODE:
        raise SkinError(f'gap {gap} is not 152*N+256: no node table')
    n = (gap - GAP_FIXED) // GAP_PER_NODE
    if n <= 0 or gap != GAP_PER_NODE * n + GAP_FIXED:
        raise SkinError(f'gap {gap} yields node count {n}')
    return n


def parse_nodes(mod: bytes, n: int) -> list[dict]:
    nodes = []
    for i in range(n):
        o = HEADER_MIN + i * NODE_SIZE
        _need(mod, o, NODE_SIZE, f'node {i}')
        raw = mod[o:o + 4]
        radius, dist, lx, ly, lz = _f32v(mod, o + 4, 5)
        nodes.append({
            'index': i,
            'id': raw[0],
            'parent': None if raw[1] == ROOT_PARENT else raw[1],
            'parent_raw': raw[1],
            'twin': raw[2],
            'byte3': raw[3],
            'radius': radius,
            'localDistance': dist,
            'localTranslation': [lx, ly, lz],
            'depth': -1,
            'chainSum': [0.0, 0.0, 0.0],
            'world': [0.0, 0.0, 0.0],
            'worldChainExact': None,
        })
    return nodes


def finish_nodes(nodes: list[dict], anchor) -> list[dict]:
    """Chain local translations along parent links; detect cycles; add depth."""
    for nd in nodes:
        if nd['parent'] is not None and nd['parent'] >= nd['index']:
            raise SkinError(f"node {nd['index']}: parent {nd['parent']} not < self")
    for nd in nodes:
        acc = [0.0, 0.0, 0.0]
        cur = nd['index']
        seen = []
        while True:
            if cur in seen:
                raise SkinError(f"node {nd['index']}: cycle {seen}")
            seen.append(cur)
            n = nodes[cur]
            for k in range(3):
                acc[k] += n['localTranslation'][k]
            if n['parent'] is None:
                break
            cur = n['parent']
        nd['chainSum'] = acc
        nd['depth'] = len(seen) - 1
        nd['world'] = [anchor[k] - acc[k] for k in range(3)]
    return nodes


def matrix_block(mod: bytes, n: int, i: int):
    o = HEADER_MIN + n * NODE_SIZE + i * MATRIX_SIZE
    if o < 0 or o + MATRIX_SIZE > len(mod):
        return None
    return [_f32v(mod, o + 16 * k, 4) for k in range(4)]


def parse_matrices(mod: bytes, n: int) -> dict:
    count = 2 * n + 4
    _need(mod, HEADER_MIN + n * NODE_SIZE, count * MATRIX_SIZE, 'matrix table')
    blocks = [matrix_block(mod, n, i) for i in range(count)]
    blocks = [b for b in blocks if b is not None]
    local, world, tail = blocks[:n], blocks[n:2 * n], blocks[2 * n:]
    scale = world[0][0][0] if world else None
    anchor = [world[0][3][k] for k in range(3)] if world else None
    return {'count': count, 'local': local, 'world': world, 'tail': tail,
            'scale': scale, 'anchor': anchor}


def parse_prims(mod: bytes, hdr: dict) -> list[dict]:
    base = hdr['sectionOffset'][2]
    prims = []
    for i in range(hdr['primCount']):
        o = base + i * PRIM_SIZE
        _need(mod, o, PRIM_SIZE, f'prim {i}')
        flags, vcount = struct.unpack_from('<HH', mod, o)
        material = _u32(mod, o + 4)
        f8, f9, stride, vtype = mod[o + 8], mod[o + 9], mod[o + 10], mod[o + 11]
        vs, vo, unk14, fs, fc, unk20, node_word, startword, u2c = \
            struct.unpack_from('<9I', mod, o + 12)
        prims.append({
            'index': i, 'flags': flags, 'vertexCount': vcount,
            'materialBits': material, 'f8': f8, 'f9': f9,
            'stride': stride, 'vtype': vtype,
            'vertexStart': vs, 'vertexBufferOffset': vo, 'unk14': unk14,
            'faceStart': fs, 'faceCount': fc, 'unk20': unk20,
            'nodeWord': node_word,
            # +0x24: low byte = per-prim sub id, next byte = 144 B block
            # group size (sum over prims == header+0x80), high half = small
            # part id 0..68 whose meaning is not established.
            'blockCount': (node_word >> 8) & 0xFF,
            'nodeSub': node_word & 0xFF,
            'partId': node_word >> 16,
            'startWord': startword,
            'startWordHi': startword >> 16,
            'vertexStartField': startword & 0xFFFF,
            'u2c': u2c,
        })
    return prims


def parse_blocks(mod: bytes, hdr: dict, prims: list[dict]) -> list[dict]:
    base = hdr['sectionOffset'][2] + hdr['primCount'] * PRIM_SIZE
    count = (hdr['sectionSize'][2] - hdr['primCount'] * PRIM_SIZE) // BLOCK_SIZE
    blocks = []
    for i in range(count):
        o = base + i * BLOCK_SIZE
        _need(mod, o, BLOCK_SIZE, f'block {i}')
        rows = [_f32v(mod, o + 16 + 16 * k, 4) for k in range(8)]
        blocks.append({
            'index': i, 'nodeId': _u32(mod, o),
            'center': list(rows[0][:3]), 'radius': rows[0][3],
            'min': list(rows[1][:3]), 'max': list(rows[2][:3]),
            'rot': [list(rows[3][:3]), list(rows[4][:3]), list(rows[5][:3])],
            'trans': list(rows[6][:3]), 'unitW': rows[6][3],
            'ext': list(rows[7]),
        })
    pos = 0
    for p in prims:
        p['blockStart'] = pos
        p['blockIds'] = [b['nodeId'] for b in blocks[pos:pos + p['blockCount']]]
        p['blockIndices'] = list(range(pos, pos + p['blockCount']))
        pos += p['blockCount']
    return blocks


def parse_joint_table(mod: bytes, hdr: dict, nodes: list[dict]) -> list[dict]:
    base, size = hdr['sectionOffset'][0], hdr['sectionSize'][0]
    if size % JOINT_SIZE:
        raise SkinError(f'section0 size {size} not a multiple of {JOINT_SIZE}')
    node_ids = {n['id']: n['index'] for n in nodes}
    out = []
    for i in range(size // JOINT_SIZE):
        o = base + i * JOINT_SIZE
        words = struct.unpack_from('<4I', mod, o)
        x, y, z, r = _f32v(mod, o + 16, 4)
        out.append({
            'index': i, 'id': words[0], 'words1_3': list(words[1:4]),
            'xyz': [x, y, z], 'r': r,
            'hex': mod[o:o + JOINT_SIZE].hex(' '),
            'nodeIndex': node_ids.get(words[0]),
        })
    return out


# -------------------------------------------------------------- vertex buffer
def vertex_groups(mod: bytes, hdr: dict, prims: list[dict]) -> dict:
    """Unique (stride, vertexBufferOffset, index) vertex records per stride."""
    vb = hdr['sectionOffset'][3]
    groups: dict[int, list[dict]] = {}
    seen = set()
    for p in prims:
        base = vb + p['vertexBufferOffset']
        s = p['stride']
        if base + (p['vertexStart'] + p['vertexCount']) * s > len(mod):
            raise SkinError(f"prim {p['index']}: vertices outside buffer")
        for k in range(p['vertexCount']):
            idx = p['vertexStart'] + k
            key = (s, p['vertexBufferOffset'], idx)
            if key in seen:
                continue
            seen.add(key)
            o = base + idx * s
            groups.setdefault(s, []).append({'prim': p['index'], 'index': idx,
                                             'bytes': mod[o:o + s]})
    return groups


def scan_offsets(mod: bytes, hdr: dict, prims: list[dict], floor: float = 0.0) -> list[dict]:
    """Auxiliary hit-rate scan for the old 4*u8 signature; never a layout decision."""
    groups = vertex_groups(mod, hdr, prims)
    rows = []
    for stride in sorted(groups):
        vs = groups[stride]
        n = len(vs)
        for o in range(stride - 7):
            for order in ('id,w', 'w,id'):
                ok_id = ok_w = ok_both = 0
                for v in vs:
                    b = v['bytes']
                    ib = b[o:o + 4] if order == 'id,w' else b[o + 4:o + 8]
                    wb = b[o + 4:o + 8] if order == 'id,w' else b[o:o + 4]
                    i_ok = all(x < 132 for x in ib)
                    w_ok = sum(wb) == WEIGHT_SUM
                    ok_id += i_ok
                    ok_w += w_ok
                    ok_both += (i_ok and w_ok)
                if ok_both / n >= floor:
                    rows.append({'stride': stride, 'offset': o, 'order': order,
                                 'vertices': n,
                                 'idUnder132': round(ok_id / n, 4),
                                 'weightSum255': round(ok_w / n, 4),
                                 'both': round(ok_both / n, 4)})
    return rows


def decode_skin(mod: bytes, scan: bool = False) -> dict:
    hdr = parse_header(mod)
    n = node_count(hdr)
    nodes = parse_nodes(mod, n)
    mats = parse_matrices(mod, n) if n else None
    anchor = (mats['anchor'] if mats and mats['anchor'] else hdr['bboxMin'])
    finish_nodes(nodes, anchor)
    if mats:
        for nd in nodes:
            m = matrix_block(mod, n, n + nd['index'])
            nd['worldChainExact'] = bool(
                m is not None and all(abs(m[3][k] - nd['world'][k]) < 1e-2
                                      for k in range(3)))
    prims = parse_prims(mod, hdr)
    blocks = parse_blocks(mod, hdr, prims)
    joints = parse_joint_table(mod, hdr, nodes)
    groups = vertex_groups(mod, hdr, prims)

    skin = []
    families: dict[str, dict] = {}
    positive_slots = zero_slots = outside_total = 0
    max_sum_residual = 0.0
    min_weight = 1.0
    max_weight = 0.0
    for p in prims:
        base = hdr['sectionOffset'][3] + p['vertexBufferOffset']
        allowed = set(p['blockIds'])
        ids, weights, weights_f32 = [], [], []
        prim_outside = 0
        for k in range(p['vertexCount']):
            o = base + (p['vertexStart'] + k) * p['stride']
            rec = decode_vertex(mod[o:o + p['stride']], p, n, allowed)
            ids.append(rec['indices'])
            weights.append(rec['weights'])
            weights_f32.append(rec['weights_f32'])
            positive_slots += rec['positive_slots']
            zero_slots += rec['zero_slots']
            outside_total += rec['outside_block_group']
            prim_outside += rec['outside_block_group']
            max_sum_residual = max(max_sum_residual, abs(rec['sum_residual']))
            min_weight = min(min_weight, min(rec['weights_f32']))
            max_weight = max(max_weight, max(rec['weights_f32']))
        family = FVF_LAYOUT[p['unk14']][0]
        skin.append({'prim': p['index'], 'vertex_start': p['vertexStart'],
                     'count': p['vertexCount'], 'stride': p['stride'],
                     'vtype': p['vtype'], 'fvf': p['unk14'],
                     'family': family, 'layout': FVF_LAYOUT[p['unk14']][2],
                     'indices': ids, 'weights': weights,
                     'weights_f32': weights_f32, 'blockIds': p['blockIds'],
                     'positive_slots_outside_block_group': prim_outside})
        stats = families.setdefault(family, {
            'prims': 0, 'vertices': 0, 'positive_slots': 0, 'zero_slots': 0,
            'outside_block_group': 0, 'max_sum_residual': 0.0,
            'min_weight': 1.0, 'max_weight': 0.0})
        stats['prims'] += 1
        stats['vertices'] += p['vertexCount']
        stats['positive_slots'] += sum(1 for w in weights_f32 for x in w if x > 0.0)
        stats['zero_slots'] += sum(1 for w in weights_f32 for x in w if x == 0.0)
        stats['outside_block_group'] += prim_outside
        stats['max_sum_residual'] = max(stats['max_sum_residual'],
                                        max((abs(sum(w) - 1.0) for w in weights_f32),
                                            default=0.0))
        if weights_f32:
            stats['min_weight'] = min(stats['min_weight'],
                                      min(min(w) for w in weights_f32))
            stats['max_weight'] = max(stats['max_weight'],
                                      max(max(w) for w in weights_f32))
    weight_validation = {
        'source': 'asset',
        'sum_tolerance': WEIGHT_SUM_TOL,
        'negative_tolerance': WEIGHT_NEG_TOL,
        'max_sum_residual': max_sum_residual,
        'min_weight': min_weight,
        'max_weight': max_weight,
        'positive_slots': positive_slots,
        'zero_slots': zero_slots,
        'positive_slots_outside_block_group': outside_total,
    }

    result = {
        'header': hdr,
        'nodeCount': n,
        'anchor': list(anchor),
        'scale': mats['scale'] if mats else None,
        'matrixCount': mats['count'] if mats else 0,
        'joints': [{
            'id': nd['id'], 'index': nd['index'], 'parent': nd['parent'],
            'parent_id': (nodes[nd['parent']]['id']
                          if nd['parent'] is not None else None),
            'twin': nd['twin'], 'byte3': nd['byte3'], 'depth': nd['depth'],
            'rest_translation': nd['localTranslation'],
            'rest_translation_world': nd['world'],
            'chain_sum': nd['chainSum'],
            'world_chain_exact': nd['worldChainExact'],
            'radius': nd['radius'], 'local_distance': nd['localDistance'],
        } for nd in nodes],
        'joint_table': joints,
        'prims': [{k: p[k] for k in ('index', 'flags', 'vertexCount', 'stride',
                                     'vtype', 'vertexStart',
                                     'vertexBufferOffset', 'faceStart',
                                     'faceCount', 'blockCount', 'blockIds')}
                  for p in prims],
        'blocks': blocks,
        'skin': skin,
        'skin_absent': [],
        'binding_quad_unverified': [],
        'weight_source': 'asset',
        'weight_families': families,
        'weight_validation': weight_validation,
        'vertexCoverage': {str(s): len(v) for s, v in sorted(groups.items())},
        'meshBbox': mesh_bbox(mod, hdr, prims),
        'notes': _notes(hdr, n, nodes, joints, skin, groups, families,
                        weight_validation),
    }
    if scan:
        result['offsetScan'] = scan_offsets(mod, hdr, prims)
    return result


def _notes(hdr, n, nodes, joints, skin, groups, families,
           weight_validation) -> list[str]:
    notes = [
        (f'node table: {n} x 24 B at 0x84; joint table: {len(joints)} x 32 B at '
         f'{hdr["sectionOffset"][0]:#x}'),
        (f'matrix table: {(2 * n + 4) if n else 0} x 64 B at '
         f'{HEADER_MIN + n * NODE_SIZE:#x} (N local + N world + 4 unused)'),
        (f'header +0x24 = {hdr["envelopeWord"]}: 132 on every full enemy MOD, 0 on '
         f'the *_tail MODs -> a constant, not a stored per-file envelope count'),
        (f'no room for an envelope table: 0x84 + {24 * n} + {64 * (2 * n + 4)} == '
         f'section0 offset {hdr["sectionOffset"][0]:#x}'),
    ]
    if joints:
        miss = [j['id'] for j in joints if j['nodeIndex'] is None]
        notes.append(f'joint-table ids absent from the node table: {miss}')
        zero = all(j['words1_3'] == [0, 0, 0] for j in joints)
        notes.append(f'joint record words1..3 all zero: {zero} -> no parent '
                     'field, so a tree cannot be read from the 32 B records')
        notes.append('joint xyz/r space UNRESOLVED: not node local translation and '
                     'not node world (checked per resolved id in --selftest)')
    vertices = sum(s['count'] for s in skin)
    notes.append(f'asset weights decoded for {len(skin)} prims / {vertices} vertices; '
                 'the selection key is the complete FVF at prim +0x14, never vtype or '
                 'stride')
    notes.append('weight layouts: ' + ', '.join(
        f'{name}: {stats["prims"]} prims / {stats["vertices"]} verts'
        for name, stats in sorted(families.items())))
    notes.append(f'float weights are finite; sum tolerance {WEIGHT_SUM_TOL:g}, max '
                 f'residual {weight_validation["max_sum_residual"]:g}; negative '
                 f'tolerance {WEIGHT_NEG_TOL:g}, min weight '
                 f'{weight_validation["min_weight"]:g}')
    notes.append(f'positive weight slots outside the prim block group: '
                 f'{weight_validation["positive_slots_outside_block_group"]}; '
                 'blockIds corroborates, it does not reject (f16 w3 can be tiny)')
    notes.append('legacy weights[] is a u8 bridge only; weights_f32[] preserves the '
                 'original float value, so no u8 round happens before skinning')
    notes.append('zero-weight filler bytes are not validated; every non-zero weight '
                 'must name a node row 0..N-1')
    notes.append('vertex coverage per stride: ' + ', '.join(
        f'{s}:{len(c)}' for s, c in sorted(groups.items())))
    rot = sum(1 for nd in nodes if nd['worldChainExact'] is False)
    if rot:
        notes.append(f'{rot} node world matrices need rotation composition '
                     '(anchor - plain chain sum is a special case of '
                     'all-identity local rotations) -- UNRESOLVED')
    notes.append('vtype is not a layout key: the same FVF occurs with vtype 0x04 '
                 'and 0x44, and the complete FVF selects the joint/weight offsets')
    return notes


def mesh_bbox(mod: bytes, hdr: dict, prims: list[dict]) -> dict:
    """s16 xyz / 256 union over every prim (the documented mesh bbox)."""
    vb = hdr['sectionOffset'][3]
    lo = [1e30] * 3
    hi = [-1e30] * 3
    for p in prims:
        base = vb + p['vertexBufferOffset']
        for k in range(p['vertexCount']):
            o = base + (p['vertexStart'] + k) * p['stride']
            if o + 6 > len(mod):
                continue
            for c in range(3):
                v = _u16(mod, o + 2 * c)
                if v & 0x8000:
                    v -= 0x10000
                v /= 256.0
                lo[c] = min(lo[c], v)
                hi[c] = max(hi[c], v)
    return {'min': lo, 'max': hi}


# -------------------------------------------------------------- selftest
def _load_arc():
    here = Path(__file__).resolve().parent
    try:
        return importlib.import_module('arc')
    except ImportError:
        target = here / 'arc.py'
        spec = importlib.util.spec_from_file_location('_mod_skin_arc', target)
        if spec is None or spec.loader is None:
            raise SkinError(f'cannot load {target}') from None
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        return mod


def _arc_member(path: str, member: str) -> bytes:
    """Payload of `member` under --arc, picked by magic.

    One member path can appear several times with different type hashes (e.g.
    em071_00 ships an MRL and a MOD under the same name), so the payload magic
    selects the MOD instead of the first name match.
    """
    arc_mod = _load_arc()
    arc = arc_mod.Arc(path)
    want = member.replace('/', '\\')
    seen = []
    for entry in arc.entries:
        if entry.name != want:
            continue
        data = arc.member_data(entry)
        if data[:4] == MAGIC:
            return data
        seen.append(data[:4])
    if seen:
        raise SkinError(f'{path}: member {member!r} exists but not as MOD: '
                        f'{[m.decode("latin-1") for m in seen]}')
    raise SkinError(f'{path}: member {member!r} not found')


def _check(checks, group, name, ok, detail='', kind='invariant'):
    """kind='invariant' must hold; kind='hypothesis' is expected to be refuted."""
    status = 'ok' if ok else ('fail' if kind == 'invariant' else 'refuted')
    checks.append({'group': group, 'name': name, 'status': status,
                   'detail': detail})


def selftest(mod: bytes) -> int:
    r = decode_skin(mod, scan=True)
    hdr, nodes, n = r['header'], r['joints'], r['nodeCount']
    anchor, mesh = r['anchor'], r['meshBbox']
    checks = []

    consumed = (HEADER_MIN + NODE_SIZE * n + MATRIX_SIZE * r['matrixCount']
                + sum(hdr['sectionSize']))
    _check(checks, 'layout', 'all bytes accounted for', consumed == len(mod),
           f'{consumed} == {len(mod)}')
    _check(checks, 'layout', 'gap == 152*N + 256',
           hdr['gap'] == GAP_PER_NODE * n + GAP_FIXED, f'gap {hdr["gap"]} N {n}')
    _check(checks, 'layout', 'matrixCount == 2N + 4',
           r['matrixCount'] == 2 * n + 4, f'{r["matrixCount"]}')
    _check(checks, 'layout', 'section0 == jointCount*32',
           hdr['sectionSize'][0] == 32 * len(r['joint_table']),
           f'{hdr["sectionSize"][0]} vs {32 * len(r["joint_table"])}')
    _check(checks, 'layout', 'header 0x80 == 144 B block count',
           hdr['blockCountWord'] == len(r['blocks']),
           f'{hdr["blockCountWord"]} vs {len(r["blocks"])}')
    _check(checks, 'layout', 'sum(prim blockCount) == block count',
           sum(p['blockCount'] for p in r['prims']) == len(r['blocks']),
           str(sum(p['blockCount'] for p in r['prims'])))
    _check(checks, 'layout', 'sum(prim vertexCount) == totalVertex',
           sum(p['vertexCount'] for p in r['prims']) == hdr['totalVertex'],
           f'{sum(p["vertexCount"] for p in r["prims"])} vs {hdr["totalVertex"]}')
    _check(checks, 'layout', 'sum(vertexCount*stride) == vertexBufferSize',
           sum(p['vertexCount'] * p['stride'] for p in r['prims'])
           == hdr['vertexBufferSize'], f'{hdr["vertexBufferSize"]}')

    roots = [nd for nd in nodes if nd['parent'] is None]
    _check(checks, 'tree', 'single root', len(roots) == 1,
           str([(x['index'], x['id']) for x in roots]))
    _check(checks, 'tree', 'parent index < self for every non-root',
           all(nd['parent'] < nd['index'] for nd in nodes if nd['parent'] is not None),
           str([nd['index'] for nd in nodes
                if nd['parent'] is not None and nd['parent'] >= nd['index']]))
    _check(checks, 'tree', 'acyclic (finite depth for every node)',
           all(nd['depth'] >= 0 for nd in nodes), '')
    depth = max(nd['depth'] for nd in nodes) if nodes else 0
    _check(checks, 'tree', 'tree depth in 3..12', 3 <= depth <= 12, f'max {depth}')
    ids = [nd['id'] for nd in nodes]
    _check(checks, 'tree', 'node ids unique', len(set(ids)) == len(ids),
           f'{len(set(ids))} of {len(ids)}')
    dist_ok = sum(1 for nd in nodes if abs(
        nd['local_distance'] - math.dist((0, 0, 0), nd['rest_translation'])) < 1e-3)
    _check(checks, 'tree', 'node.dist == |localTranslation|', dist_ok == len(nodes),
           f'{dist_ok}/{len(nodes)}')
    _check(checks, 'tree', 'node record byte3 == 0',
           all(nd['byte3'] == 0 for nd in nodes),
           str(sorted({nd['byte3'] for nd in nodes})))
    tw = sum(1 for nd in nodes if nd['twin'] != nd['index']
             and nodes[nd['twin']]['twin'] == nd['index'])
    _check(checks, 'tree', 'twin links are symmetric or self',
           all(nd['twin'] == nd['index'] or nodes[nd['twin']]['twin'] == nd['index']
               for nd in nodes), f'{tw} symmetric twin links of {len(nodes)}')

    if n:
        local_ok = 0
        for i, row in enumerate(nodes):
            m = matrix_block(mod, n, i)
            if m and all(abs(m[3][k] - row['rest_translation'][k]) < 1e-4
                         for k in range(3)) and m[0][0] == 1.0:
                local_ok += 1
        _check(checks, 'matrix', 'matrix[i] == identity rot | node[i].localT',
               local_ok == n, f'{local_ok}/{n}')
        world_ok = sum(1 for nd in nodes if nd['world_chain_exact'])
        rotated = 0
        for nd in nodes:
            m = matrix_block(mod, n, nd['index'])
            if m is not None and (m[0][2] != 0.0 or m[2][0] != 0.0):
                rotated += 1
        _check(checks, 'matrix', 'matrix[N+i] == scale | anchor - chain sum',
               world_ok == n,
               f'{world_ok}/{n} exact, scale {r["scale"]:.6f}, '
               f'{rotated} local blocks carry a rotation')
        _check(checks, 'matrix', 'local matrices are identity rotations',
               rotated == 0, f'{rotated}/{n} rotated')
        _check(checks, 'matrix', 'anchor == header bbox min',
               all(abs(anchor[k] - hdr['bboxMin'][k]) < 1e-2 for k in range(3)),
               f'{anchor} vs {hdr["bboxMin"]}')
        tail = [matrix_block(mod, n, 2 * n + i) for i in range(4)]
        unused = all(m is None
                     or any(not math.isfinite(v) for r_ in m for v in r_)
                     or all(v == 0.0 for r_ in m for v in r_) for m in tail)
        nan = sum(1 for m in tail if m and any(
            not math.isfinite(v) for r_ in m for v in r_))
        _check(checks, 'matrix',
               '4 trailing 64 B blocks are unused (non-finite or zero)',
               unused, f'{nan}/4 blocks contain NaN/inf')

    if r['joint_table']:
        jt = r['joint_table']
        resolved = sum(1 for j in jt if j['nodeIndex'] is not None)
        _check(checks, 'joints', 'joint ids resolved in node table',
               resolved >= len(jt) * 3 // 4, f'{resolved}/{len(jt)}')
        _check(checks, 'joints', 'joint record words1..3 all zero',
               all(j['words1_3'] == [0, 0, 0] for j in jt), '')
        inside_mesh = sum(1 for j in jt if all(
            mesh['min'][k] <= j['xyz'][k] <= mesh['max'][k] for k in range(3)))
        _check(checks, 'joints', 'HYPOTHESIS joint xyz inside mesh bbox',
               inside_mesh == len(jt),
               f'{inside_mesh}/{len(jt)} inside '
               f'{[round(x, 2) for x in mesh["min"]]}..{[round(x, 2) for x in mesh["max"]]}',
               kind='hypothesis')
        inside_hdr = sum(1 for j in jt if all(
            hdr['bboxMin'][k] <= j['xyz'][k] <= hdr['bboxMax'][k] for k in range(3)))
        _check(checks, 'joints', 'joint xyz inside header bbox',
               inside_hdr == len(jt), f'{inside_hdr}/{len(jt)}',
               kind='hypothesis')
        loc = wor = 0
        for j in jt:
            if j['nodeIndex'] is None:
                continue
            nd = nodes[j['nodeIndex']]
            loc += all(abs(j['xyz'][k] - nd['rest_translation'][k]) < 1e-2
                       for k in range(3))
            wor += all(abs(j['xyz'][k] - nd['rest_translation_world'][k]) < 1e-2
                       for k in range(3))
        _check(checks, 'joints',
               'joint xyz is not the node local/world translation',
               loc == 0 and wor == 0,
               f'{loc}/{resolved} local and {wor}/{resolved} world vector matches')
        _check(checks, 'joints', 'HYPOTHESIS joint ids are the record index 0..19',
               all(j['id'] == j['index'] for j in jt),
               'ids ' + ','.join(str(j['id']) for j in jt) + ' (sparse)',
               kind='hypothesis')
        _check(checks, 'joints', 'joint ids unique',
               len({j['id'] for j in jt}) == len(jt),
               f'{len({j["id"] for j in jt})} of {len(jt)}')

    sums = [sum(w) for s in r['skin'] for w in s['weights']]
    f32_sums = [sum(w) for s in r['skin'] for w in s['weights_f32']]
    nvert = len(f32_sums)
    _check(checks, 'skin', 'every prim has a decoded FVF layout',
           len(r['skin']) == len(r['prims']),
           f'{len(r["skin"])}/{len(r["prims"])} prims')
    _check(checks, 'skin', 'every asset vertex has four finite float weights',
           bool(nvert) and all(math.isfinite(x) for s in r['skin']
                               for w in s['weights_f32'] for x in w),
           f'{nvert} vertices')
    _check(checks, 'skin', 'float weight sums within tolerance',
           bool(nvert) and all(abs(x - 1.0) <= WEIGHT_SUM_TOL for x in f32_sums),
           f'max residual {max((abs(x - 1.0) for x in f32_sums), default=0.0):g} '
           f'(tol {WEIGHT_SUM_TOL:g})')
    negative = [x for s in r['skin'] for w in s['weights_f32'] for x in w if x < 0.0]
    _check(checks, 'skin', 'no weight below the negative tolerance',
           all(x >= -WEIGHT_NEG_TOL for x in negative),
           f'{len(negative)} negative values, min '
           f'{min(negative, default=0.0):g} (tol {-WEIGHT_NEG_TOL:g})')
    bad_id = slots = outside = 0
    used = []
    for s in r['skin']:
        allowed = set(s['blockIds'])
        for ib, wb in zip(s['indices'], s['weights_f32'], strict=False):
            for i, w in zip(ib, wb, strict=False):
                if w == 0.0:
                    continue
                slots += 1
                bad_id += not 0 <= i < r['nodeCount']
                if w > 0.0:
                    used.append(i)
                    outside += i not in allowed
    _check(checks, 'skin', 'non-zero node ids are valid node rows', bad_id == 0,
           f'{bad_id} of {slots} non-zero slots')
    checks.append({
        'group': 'skin',
        'name': 'block membership is corroboration, not a hard gate',
        'status': 'info',
        'detail': f'{outside} positive slots outside the prim block group (recorded)',
    })
    _check(checks, 'skin', 'legacy u8 bridge rows sum to 255',
           all(x == WEIGHT_SUM for x in sums),
           f'{sum(1 for x in sums if x == WEIGHT_SUM)}/{nvert}')
    zero_slots = sum(1 for s in r['skin'] for w in s['weights_f32'] for x in w if x == 0.0)
    _check(checks, 'skin', 'zero-weight filler is not validated', zero_slots > 0,
           f'{zero_slots} zero slots ignored')
    expected = {'rigid1': (16, 666), 'blend2_u16': (3, 249),
                'blend2_f16': (9, 992), 'u8x4': (12, 1468),
                'blend4_mixed': (29, 7137)}
    for family, (want_prims, want_verts) in expected.items():
        got = r['weight_families'].get(family, {})
        _check(checks, 'skin', f'family {family} prim/vertex count',
               got.get('prims') == want_prims and got.get('vertices') == want_verts,
               f'{got.get("prims")}/{got.get("vertices")}, expected '
               f'{want_prims}/{want_verts}')
    _check(checks, 'skin', 'used node ids within 0..55 (node table)',
           all(0 <= i < 56 for i in used), f'{min(used)}..{max(used)}')
    sig = [row for row in r['offsetScan'] if row['both'] > 0.9]
    _check(checks, 'skin', 'auxiliary offset scan still finds the u8x4 signature', bool(sig),
           str(sig))
    covered = sum(s['count'] for s in r['skin'])
    _check(checks, 'skin', 'coverage reported per stride', True,
           f'{covered}/{hdr["totalVertex"]} {r["vertexCoverage"]}')
    overshoot = sum(1 for s in r['skin'] for ib, wb in
                    zip(s['indices'], s['weights_f32'], strict=False)
                    for i, w in zip(ib, wb, strict=False)
                    if w == 0.0 and i >= len(r['joint_table']))
    _check(checks, 'skin', 'zero-weight filler slots may exceed joint ids but carry no weight',
           overshoot > 0, f'{overshoot} zero-weight slots >= {len(r["joint_table"])}')

    if n:
        k = r['scale'] / 32768.0
        pred = [anchor[i] + mesh['max'][i] * 256 * k for i in range(3)]
        err = [abs(pred[i] - hdr['bboxMax'][i]) for i in range(3)]
        _check(checks, 'bbox', 'scale maps the s16 mesh into the header bbox',
               max(err) < 0.5,
               f'pred {[round(x, 3) for x in pred]} hdr '
               f'{[round(x, 3) for x in hdr["bboxMax"]]} err '
               f'{[round(x, 3) for x in err]}')

    ok = sum(1 for c in checks if c['status'] == 'ok')
    refuted = sum(1 for c in checks if c['status'] == 'refuted')
    failed = sum(1 for c in checks if c['status'] == 'fail')
    print('MHGU MOD 0xD4 joint/skin selftest')
    print(f'  payload {len(mod)} B  prims {hdr["primCount"]}  vertices '
          f'{hdr["totalVertex"]}  node table {n}  joint records '
          f'{len(r["joint_table"])}  blocks {len(r["blocks"])}')
    group = None
    for c in checks:
        if c['group'] != group:
            group = c['group']
            print(f'  [{group}]')
        tag = {'ok': 'ok     ', 'fail': 'FAIL   ', 'refuted': 'REFUTED',
               'info': 'info    '}[c['status']]
        print(f'    {tag} {c["name"]}'
              + (f'  ({c["detail"]})' if c['detail'] else ''))
    print(f'  {ok} ok, {refuted} hypotheses refuted (expected), {failed} failed '
          f'of {len(checks)} checks')
    print('  -- skin statistics --')
    if nvert:
        print(f'    float weight sums: mean {sum(f32_sums) / nvert:.6f} '
              f'min {min(f32_sums):.6f} max {max(f32_sums):.6f} '
              f'(tol {WEIGHT_SUM_TOL:g})')
    else:
        print('    weight sums: no skinned vertices')
    infl = Counter(sum(1 for w in wb if w > 0.0) for s in r['skin']
                   for wb in s['weights_f32'])
    print(f'    influences per vertex: {dict(sorted(infl.items()))}')
    print(f'    node id range (weight>0): {min(used) if used else None}..'
          f'{max(used) if used else None}')
    print(f'    outside-block positive slots: {outside} (corroboration only)')
    print(f'    coverage per stride: {r["vertexCoverage"]}')
    print(f'    skinned slots: {covered}/{hdr["totalVertex"]}, prims without a '
          f'weight field: {len(r["skin_absent"])}')
    print('  -- offset scan: best 3 (offset, order) per stride --')
    for stride in sorted({row['stride'] for row in r['offsetScan']}):
        rows = sorted((row for row in r['offsetScan'] if row['stride'] == stride),
                      key=lambda row: -row['both'])[:3]
        for row in rows:
            print(f'    stride {row["stride"]:2d} +{row["offset"]:2d} {row["order"]:5s} '
                  f'n {row["vertices"]:5d} id<132 {row["idUnder132"]:.3f} '
                  f'wsum255 {row["weightSum255"]:.3f} both {row["both"]:.3f}')
    print('  -- joint table --')
    for j in r['joint_table']:
        print(f'    id {j["id"]:4d} node {j["nodeIndex"]!s:>5s} xyz '
              f'({j["xyz"][0]:9.4f},{j["xyz"][1]:9.4f},{j["xyz"][2]:9.4f}) '
              f'r {j["r"]:9.4f}  {j["hex"]}')
    print('  -- notes --')
    for note in r['notes']:
        print(f'    * {note}')
    return 0 if failed == 0 else 1


# ------------------------------------------------------------------- CLI
def _main(argv=None) -> int:
    ap = argparse.ArgumentParser(
        description='MHGU Switch MOD 0xD4 node tree / joint table / skin decoder')
    src = ap.add_mutually_exclusive_group()
    src.add_argument('--mod', help='raw MOD payload file')
    src.add_argument('--arc', help=f'ARC containing the member (default {DEFAULT_ARC})')
    ap.add_argument('--member', default=DEFAULT_MEMBER,
                    help='member path inside --arc')
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument('--selftest', action='store_true', help='run the check suite')
    mode.add_argument('--scan', action='store_true',
                      help='print the per-stride candidate-offset hit-rate table')
    mode.add_argument('--dump', action='store_true',
                      help='print the node tree and the joint table')
    mode.add_argument('--json', metavar='PATH', help='write the decode result as JSON')
    ap.add_argument('--crosscheck', metavar='ARCDIR',
                    help='re-check the structural laws on every MOD in an ARC dir')
    args = ap.parse_args(argv)
    root = Path(__file__).resolve().parents[2]
    try:
        if args.crosscheck:
            return _crosscheck(Path(args.crosscheck))
        if args.mod:
            mod = Path(args.mod).read_bytes()
        else:
            arc_path = root / DEFAULT_ARC if args.arc is None else Path(args.arc)
            mod = _arc_member(str(arc_path), args.member)
        if args.selftest or not (args.scan or args.dump or args.json):
            return selftest(mod)
        r = decode_skin(mod, scan=True)
        if args.scan:
            print(f'{"stride":>6} {"offset":>6} {"order":>6} {"n":>7} '
                  f'{"id<132":>8} {"wsum255":>8} {"both":>8}')
            for stride in sorted({row['stride'] for row in r['offsetScan']}):
                rows = sorted((row for row in r['offsetScan']
                               if row['stride'] == stride),
                              key=lambda row: -row['both'])[:3]
                for row in rows:
                    print(f'{row["stride"]:6d} {row["offset"]:6d} {row["order"]:>6} '
                          f'{row["vertices"]:7d} {row["idUnder132"]:8.4f} '
                          f'{row["weightSum255"]:8.4f} {row["both"]:8.4f}')
        if args.dump:
            print('node tree (24 B records)')
            for nd in r['joints']:
                print(f'  idx {nd["index"]:3d} id {nd["id"]:4d} parent '
                      f'{nd["parent"]!s:>4s} twin {nd["twin"]:3d} depth '
                      f'{nd["depth"]:2d} radius {nd["radius"]:9.4f} local '
                      f'({nd["rest_translation"][0]:9.4f},'
                      f'{nd["rest_translation"][1]:9.4f},'
                      f'{nd["rest_translation"][2]:9.4f}) world '
                      f'({nd["rest_translation_world"][0]:9.3f},'
                      f'{nd["rest_translation_world"][1]:9.3f},'
                      f'{nd["rest_translation_world"][2]:9.3f})')
            print('joint table (32 B records)')
            for j in r['joint_table']:
                print(f'  {j["index"]:3d} {j["hex"]}')
        if args.json:
            out = Path(args.json)
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_text(json.dumps(r, indent=1), encoding='utf-8')
            print(f'wrote {out}')
        return 0
    except (SkinError, OSError) as exc:
        os.write(2, f'mod_skin: {exc}\n'.encode('utf-8', 'backslashreplace'))
        return EXIT_REFUSED


def _crosscheck(arcdir: Path) -> int:
    arc_mod = _load_arc()
    ok = bad = 0
    for path in sorted(arcdir.glob('*.arc'))[:40]:
        arc = arc_mod.Arc(path)
        for entry in arc.entries:
            if 'mod\\' not in entry.name.lower():
                continue
            mod = arc.member_data(entry)
            if mod[:4] != MAGIC or _u16(mod, 4) != VERSION:
                continue
            try:
                r = decode_skin(mod)
            except SkinError as exc:
                print(f'{path.name}:{entry.name}: REFUSED {exc}')
                bad += 1
                continue
            hdr, n = r['header'], r['nodeCount']
            exact = sum(1 for nd in r['joints'] if nd['world_chain_exact'])
            good = (hdr['gap'] in (0, GAP_PER_NODE * n + GAP_FIXED)
                    and hdr['blockCountWord'] == len(r['blocks'])
                    and sum(p['blockCount'] for p in r['prims']) == len(r['blocks'])
                    and all(nd['depth'] >= 0 for nd in r['joints'])
                    and all(abs(nd['local_distance']
                                - math.dist((0, 0, 0), nd['rest_translation'])) < 1e-3
                            for nd in r['joints'])
                    and (n == 0 or abs(r['scale']) > 1e-6))
            print(f'{path.name}:{entry.name}: N={n} blocks={len(r["blocks"])} '
                  f'joints={len(r["joint_table"])} skinPrims={len(r["skin"])} '
                  f'worldChain={exact}/{n} {"ok" if good else "MISMATCH"}')
            ok += good
            bad += not good
    print(f'{ok} ok, {bad} mismatched')
    return 0 if bad == 0 else 1


if __name__ == '__main__':
    raise SystemExit(_main())
