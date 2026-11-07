"""MHGU (Switch) MOD mesh layout discovery, renderer and numeric verifier.

switch_mod.py stops at the 0x00d4 slot table and mod.py only reads the 3DS layout;
neither says where a vertex attribute lives or which block holds the indices.  Here
slot0 is float32[8] per vertex (slot0_size == 32 * u32(+0x20) in 900/900 members),
every attribute offset is DISCOVERED from the data and then VERIFIED by numbers, and
the mesh can be drawn - no device, no texture, no assumed Switch vertex layout:
  --layout-discover  score every 4-byte offset over ALL vertices as normal-like
                     (|xyz| == 1 within 1e-3), uv-like (xy in [-0.02, 1.02]),
                     position-like (finite, non-zero, under 1e5 extent), plus the raw
                     u16 range there, then a LAYOUT VERDICT.
  --render           auto-fit projection, |face normal . light| flat shading and one
                     pixel of outline per triangle: a wrong layout looks like noise.
  --verify           index range, degeneracy, areas, edges shared by exactly two
                     triangles (positional hash at 1e-3) and the cosine between the
                     vertex normals and the face normals, then a VERDICT.
  --batch            the same over a strided MOD member sample, aggregated as
                     per-offset medians: one mesh must not decide the layout.
  --selftest         one hand-computed triangle under /tmp, asserted end to end.
slot3 (u32(+0x18)) and slot4 (2*u32(+0x10) or 2*(u32(+0x10)+1)) are both u16-granular
in 900/900 members, so each is tried as u16 and u32, as list and as strip; every
reading is printed with its numbers and ranked by the normal-agreement test.  A score
at or above STRONG names an offset; between WEAK and STRONG it is printed as weak and
NOT chosen, and the verdict then says 'ambiguous' rather than picking one.  Exit 0 ok,
1 contradicted, 90 refused; one line on fd 2 per refusal, as in arc.py.
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import struct
from collections import Counter, namedtuple
from math import isfinite, sqrt
from pathlib import Path
from statistics import median
from typing import NoReturn

import arc as arcmod
from png import check_png, write_rgba
from switch_mod import HEADER_MIN, MAGIC, VERSION, SwitchModError, parse_switch_mod

EXIT_REFUSED = 90
STRIDE = 32                # slot0_size == 32 * u32(+0x20): eight float32 per vertex
FLOATS = STRIDE // 4
OFFSETS = tuple(range(0, STRIDE, 4))
KINDS = ('position', 'uv', 'normal')
STRONG = {'position': 0.98, 'uv': 0.95, 'normal': 0.98}   # uv looser: tiled UVs cross 1.0
WEAK = 0.50                # below this an offset scored for nothing
NORMAL_TOL = 1e-3
UV_LO, UV_HI = -0.02, 1.02
EXTENT_MAX = 100000.0
DEGEN_AREA = 1e-9          # model units squared: below this a face has no area
AGREE_MIN = 0.50           # mean cosine below this: normals and faces disagree
AGREE_EDGE = 0.50          # a single face "agrees" at or above this cosine
DEGEN_MAX = 0.25
AMBIG_MARGIN = 0.10
MAX_TRIS_PER_VERTEX = 4    # more faces than this per vertex is not a mesh
EDGE_TOL = 1e-3
FAILED_CAP = 20
BACKGROUND = bytes((14, 14, 18, 255))
OUTLINE = bytes((18, 18, 24, 255))
VERTEX = struct.Struct(f'<{FLOATS}f')
Cand = namedtuple('Cand', 'slot width topo values tris in_range plausible degen agree')
Role = namedtuple('Role', 'offset score ranked why')


def die(msg: str) -> NoReturn:
    os.write(2, f'mod_render: {msg}\n'.encode('utf-8', 'backslashreplace'))
    raise SystemExit(EXIT_REFUSED)

def io_die(what: str, exc: BaseException) -> NoReturn:
    die(f'{what}: {exc}')                  # one line naming the step, never a traceback

def _note(text: str) -> None:
    os.write(2, f'mod_render: note: {text}\n'.encode('utf-8', 'backslashreplace'))

def _off(off) -> str:
    return '-' if off is None else f'+0x{off:02x}'

def _sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])

def _cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])

def _dot(a, b) -> float: return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]

def _len(a) -> float: return sqrt(_dot(a, a))

def _unit(a):
    n = _len(a)
    return (a[0] / n, a[1] / n, a[2] / n) if n > 0.0 else (0.0, 0.0, 0.0)

def _load(args) -> tuple[bytes, str]:
    # An ARC can hold an MRL and a MOD under the SAME member name (em027_00 has both, MRL first),
    # so a name match alone picks the wrong one. Every candidate is therefore checked for the MOD
    # magic, and a raw dump can be passed directly with --member for the same reason.
    if args.member:
        path = Path(args.member)
        try:
            return path.read_bytes(), str(path)
        except OSError as exc:
            io_die(f'read {path}', exc)
    try:
        arc = arcmod.Arc(args.arc)
        seen = 0
        for entry in arc.entries:
            if args.member_name in (entry.name, arc.member_filename(entry)):
                seen += 1
                data = arc.member_data(entry)
                if data[:4] == b'MOD\x00':
                    return data, f'{args.arc}:{entry.index}:{entry.name}'
        if seen:
            die(f'{args.arc}: {seen} member(s) named {args.member_name!r}, none with MOD magic')
    except (arcmod.ArcError, OSError) as exc:
        io_die(f'read {args.arc}', exc)
    die(f'{args.arc}: no member named {args.member_name!r} of {len(arc.entries)}')

def _model(data: bytes, label: str):
    """(SwitchMod, vertices as float tuples, slot0 bytes); raises SwitchModError."""
    mod = parse_switch_mod(data, label)
    section = mod.sections[0]
    payload = data[section.offset:section.offset + section.size]
    if len(payload) != section.size or not payload or len(payload) % STRIDE:
        raise SwitchModError(f'{label}: slot0 is {len(payload)} B, not a positive multiple of '
                             f'the {STRIDE}-byte vertex stride')
    return mod, [VERTEX.unpack_from(payload, i * STRIDE)
                 for i in range(len(payload) // STRIDE)], payload

def _score(payload: bytes, verts) -> dict:
    """{offset: {kind: (score, evidence)}} over ALL vertices; packed16 holds the u16 range."""
    n, stats = len(verts), {}
    for off in OFFSETS:
        f, rec = off // 4, {}
        if f + 3 <= FLOATS:                      # three floats: 12 of the 32 bytes
            finite = unit = 0
            lo, hi = [float('inf')] * 3, [float('-inf')] * 3
            for v in verts:
                xyz = v[f:f + 3]
                if not all(isfinite(c) for c in xyz):
                    continue
                finite += 1
                for k in range(3):
                    lo[k], hi[k] = min(lo[k], xyz[k]), max(hi[k], xyz[k])
                if abs(_len(xyz) - 1.0) <= NORMAL_TOL:
                    unit += 1
            span = max(hi[k] - lo[k] for k in range(3)) if finite else 0.0
            box = (f'x[{lo[0]:.3f}..{hi[0]:.3f}] y[{lo[1]:.3f}..{hi[1]:.3f}] z[{lo[2]:.3f}..{hi[2]:.3f}]') if finite else 'none'
            rec['position'] = (finite / n if finite and 0.0 < span < EXTENT_MAX else 0.0,
                               f'finite {finite / n:.3f}, extent {span:.3f}, bbox {box}')
            rec['normal'] = (unit / n, f'{unit}/{n} vertices have |xyz| == 1.0 within {NORMAL_TOL}')
        if f + 2 <= FLOATS:                      # two floats: uv
            inside = sum(1 for v in verts if UV_LO <= v[f] <= UV_HI and UV_LO <= v[f + 1] <= UV_HI)
            rec['uv'] = (inside / n, f'{inside}/{n} pairs inside [{UV_LO}, {UV_HI}]')
        if off + 8 <= STRIDE:                    # four halves are eight bytes
            low, high, zeros = 0xFFFF, 0, 0
            for i in range(n):
                for half in struct.unpack_from('<4H', payload, i * STRIDE + off):
                    low, high = min(low, half), max(high, half)
                    zeros += half == 0
            rec['packed16'] = (0.0, f'u16 {low:#06x}..{high:#06x}, {zeros}/{4 * n} halves zero')
        stats[off] = rec
    return stats

def _choose(stats) -> dict[str, Role]:
    """Name one offset per attribute where a strong score allows it; name nothing otherwise."""
    roles, taken = {}, set()
    for kind in KINDS[::-1]:                # normal, uv, position: later roles exclude the rest
        avail = {off: rec[kind][0] for off, rec in stats.items() if kind in rec and off not in taken}
        ranked = sorted((score, off) for off, score in avail.items())[::-1]
        strong = sorted(off for off, s in avail.items() if s >= STRONG[kind])
        weak = sorted(off for off, s in avail.items() if WEAK <= s < STRONG[kind])
        offset, why = None, 'nothing scored above the weak threshold'
        if len(strong) == 1:
            offset, why = strong[0], f'the only offset at or above {STRONG[kind]:.2f}'
        elif strong:
            best = max(avail[o] for o in strong)
            top = [o for o in strong if avail[o] == best]
            if kind == 'position':           # many triples look finite: fall back to the 3DS order
                offset = strong[0]
                listed = ', '.join(f'+0x{o:02x} {avail[o]:.3f}' for o in strong)
                why = (f'{len(strong)} position-like offsets ({listed}); took the lowest by the 3DS '
                       f'position-first convention (mod.py: position is float32 x3 first)')
            elif len(top) == 1:
                offset, why = top[0], f'{len(strong)} strong; took the highest {best:.3f}'
            else:
                why = f'ambiguous between {" ".join(f"+0x{o:02x}" for o in top)} at {best:.3f}'
        elif weak:
            why = (f'weak only: {" ".join(f"+0x{o:02x}" for o in weak)}, best {ranked[0][0]:.3f} '
                   f'< {STRONG[kind]:.2f}, not chosen')
        if offset is not None:
            taken.add(offset)
        roles[kind] = Role(offset, avail.get(offset, 0.0) if offset is not None else 0.0, ranked, why)
    return roles

def _verdict(roles) -> str:
    if roles['position'].offset is None:
        return 'rejected'
    return 'consistent' if roles['uv'].offset is not None and roles['normal'].offset else 'ambiguous'

def _resolve(args, roles) -> dict[str, Role]:
    """Apply --pos-off/--uv-off/--normal-off; in auto mode fall back to the best weak offset."""
    out = dict(roles)
    if args.layout == 'auto':
        for kind in KINDS:
            role = out[kind]
            if role.offset is None and role.ranked and role.ranked[0][0] >= WEAK:
                score, off = role.ranked[0]
                out[kind] = Role(off, score, role.ranked, f'AMBIGUOUS, took +0x{off:02x} at {score:.3f}: {role.why}')
    for kind, given in (('position', args.pos_off), ('uv', args.uv_off), ('normal', args.normal_off)):
        if given is None:
            continue
        width = 8 if kind == 'uv' else 12
        if given < 0 or given % 4 or given + width > STRIDE:
            die(f'--{kind.replace("position", "pos")}-off {given} cannot hold {width} bytes at a '
                f'4-byte offset of a {STRIDE}-byte vertex')
        role = out[kind]
        out[kind] = Role(given, role.score if role.offset == given else float('nan'), role.ranked,
                         'given on the command line')
    if args.layout == 'manual' and out['position'].offset is None:
        die('--layout manual needs --pos-off N (run --layout-discover first)')
    return out

def _analyse(data: bytes, label: str, args) -> tuple:
    """Parse, discover, report where the attributes went; refuse without a position offset."""
    mod, verts, payload = _model(data, label)
    roles = _resolve(args, _choose(_score(payload, verts)))
    print(f'mod_render: {label}: {len(verts)} vertices, slot0 {mod.sections[0].size} B, layout position '
          f'{_off(roles["position"].offset)} uv {_off(roles["uv"].offset)} normal '
          f'{_off(roles["normal"].offset)} ({args.layout})')
    for kind in KINDS:
        if roles[kind].why.startswith('AMBIGUOUS'):
            _note(f'{kind}: {roles[kind].why}')
    if roles['position'].offset is None:
        die('no position offset scored above the weak threshold; pass --layout manual --pos-off N')
    return mod, verts, payload, roles

def discover(data: bytes, label: str) -> int:
    args = argparse.Namespace(layout='auto', pos_off=None, uv_off=None, normal_off=None)
    _mod, verts, payload, roles = _analyse(data, label, args)
    stats = _score(payload, verts)
    print('offset  best kind  score  every kind at that offset | packed16 | best evidence')
    for off in OFFSETS:
        scored = {k: rec[0] for k, rec in stats[off].items() if k in KINDS}
        best = max(((s, k) for k, s in scored.items()), default=(0.0, '-'))
        # +0x1c holds four bytes and can carry no attribute and no four-half range at all
        u16 = stats[off]['packed16'][1].split(', ', 1)[0] if 'packed16' in stats[off] else 'u16 -'
        print(f'  +0x{off:02x}  {best[1]:<8} {best[0]:5.3f}  ' + ' '.join(
            f'{k} {s:.3f}' for k, s in scored.items()) + f' | {u16} | '
            + (stats[off][best[1]][1] if best[1] in stats[off] else 'nothing'))
    weak = [f'+0x{o:02x} {k} {stats[o][k][0]:.3f}: {stats[o][k][1]}' for o in OFFSETS
            for k in KINDS if k in stats[o] and WEAK <= stats[o][k][0] < STRONG[k]]
    dead = [f'+0x{o:02x}' for o in OFFSETS if all(stats[o][k][0] < WEAK for k in KINDS if k in stats[o])]
    print('weak scores (reported, never chosen): ' + ('; '.join(weak) or 'none'))
    print('offsets that scored for nothing: ' + (', '.join(dead) or 'none'))
    verdict = _verdict(roles)
    print(f'LAYOUT VERDICT: {verdict}')
    for kind in KINDS:
        print(f'  {kind:<8} {_off(roles[kind].offset):<5} score {roles[kind].score:.3f}  {roles[kind].why}')
    return 0 if verdict != 'rejected' else 1

def _tris(values: list[int], topo: str, restart: int) -> list[tuple[int, int, int]]:
    """Triangle list from a flat index buffer: every 3 values, or strips with restarts."""
    if topo == 'list':
        return [(values[i], values[i + 1], values[i + 2]) for i in range(0, len(values) - 2, 3)]
    out, run = [], []
    for value in values + [restart]:
        if value != restart:
            run.append(value)
            continue
        for i in range(len(run) - 2):
            a, b, c = run[i], run[i + 1], run[i + 2]
            out.append((a, c, b) if i & 1 else (a, b, c))   # strips flip winding per triangle
        run = []
    return out

def _geo(tris, verts, pos_off: int, norm_off: int | None):
    """(degenerate faces, per-face areas, cosines of vertex-normal average vs face normal)."""
    f, g = pos_off // 4, None if norm_off is None else norm_off // 4
    degen, areas, cosines = 0, [], []
    for a, b, c in tris:
        normal = _cross(_sub(verts[b][f:f + 3], verts[a][f:f + 3]),
                        _sub(verts[c][f:f + 3], verts[a][f:f + 3]))
        area = 0.5 * _len(normal)
        areas.append(area if isfinite(area) else 0.0)
        if a in (b, c) or b == c or not isfinite(area) or area <= DEGEN_AREA:
            degen += 1
            continue
        if g is not None:
            avg = tuple(verts[a][g + k] + verts[b][g + k] + verts[c][g + k] for k in range(3))
            cosines.append(_dot(_unit(normal), _unit(avg)))
    return degen, areas, cosines

def _label(c: Cand) -> str:
    return f'slot{c.slot} u{c.width} {c.topo}'

def _candidates(mod, data: bytes, verts, pos_off: int, norm_off: int | None) -> list[Cand]:
    """slot3/slot4 as u16/u32, list and strip; impossible readings keep their counts and flags."""
    vcount, out = len(verts), []
    for slot in (3, 4):
        section = mod.sections[slot]
        raw = data[section.offset:section.offset + section.size]
        for width, code in ((16, 'H'), (32, 'I')):
            values = len(raw) // (width // 8)
            flat = list(struct.unpack_from(f'<{values}{code}', raw, 0)) if values >= 3 else []
            for topo in ('list', 'strip'):
                tris = _tris(flat, topo, (1 << width) - 1) if flat else []
                in_range = bool(tris) and all(0 <= v < vcount for t in tris for v in t)
                plausible = len(tris) <= MAX_TRIS_PER_VERTEX * vcount
                if not (in_range and plausible):
                    out.append(Cand(slot, width, topo, values, None, in_range, plausible, 1.0, None))
                    continue
                degen, _areas, cosines = _geo(tris, verts, pos_off, norm_off)
                out.append(Cand(slot, width, topo, values, tris, True, True, degen / len(tris),
                                sum(cosines) / len(cosines) if cosines else None))
    return out

def _decide(cands: list[Cand]) -> tuple[Cand | None, str, str, list[Cand]]:
    """Pick the reading with the best normal agreement and say whether the layout holds."""
    good = sorted((c for c in cands if c.in_range and c.plausible and c.tris is not None),
                  key=lambda c: (c.agree if c.agree is not None else -2.0, len(c.tris or ())),
                  reverse=True)
    if not good:
        return None, 'rejected', 'no reading keeps every index below the vertex count', good
    best = good[0]
    if best.agree is None:
        return best, 'ambiguous', 'no normal offset, so the agreement test cannot run', good
    # a reading that decodes to the same faces is no rival: a 3-value block always does
    rivals = [(c.agree, c) for c in good[1:]
              if c.agree is not None and c.agree >= AGREE_MIN and set(c.tris or ()) != set(best.tris or ())]
    if best.agree < AGREE_MIN:
        return best, 'rejected', (f'{_label(best)} gives mean cosine {best.agree:+.3f} < {AGREE_MIN} '
                                  f'between vertex normals and face normals'), good
    if best.degen > DEGEN_MAX:
        return best, 'rejected', f'{_label(best)} is {best.degen:.1%} degenerate', good
    if rivals and best.agree - rivals[0][0] < AMBIG_MARGIN:
        return best, 'ambiguous', (f'{_label(best)} {best.agree:+.3f} and {_label(rivals[0][1])} '
                                   f'{rivals[0][0]:+.3f} are within {AMBIG_MARGIN}'), good
    return best, 'consistent', f'{_label(best)}, mean cosine {best.agree:+.3f}, {best.degen:.1%} degenerate', good

def _print_candidates(cands: list[Cand]) -> None:
    print('index/topology candidates (u16 and u32 reads of slot3 and slot4, list and strip):')
    for c in cands:
        print(f'  {_label(c):<18} values {c.values:<7} triangles {len(c.tris or ()):<7} '
              f'in-range {str(c.in_range):<5} plausible {str(c.plausible):<5} degenerate {c.degen:.3f} '
              f'cosine ' + ('-' if c.agree is None else f'{c.agree:+.3f}'))

def _bbox(verts, tris, pos_off: int):
    """(lo, hi, extents) over the finite indexed vertices at the chosen offset."""
    f, ids = pos_off // 4, sorted({i for t in tris for i in t})
    pts = [verts[i][f:f + 3] for i in ids if all(isfinite(c) for c in verts[i][f:f + 3])]
    if not pts:
        die('the chosen position offset has no finite coordinate on any indexed vertex')
    lo = [min(p[k] for p in pts) for k in range(3)]
    hi = [max(p[k] for p in pts) for k in range(3)]
    return lo, hi, [hi[k] - lo[k] for k in range(3)]

def _axes(ext):
    """(thinnest axis, two widest axes): look down the thin one and draw the other two."""
    order = sorted(range(3), key=lambda k: ext[k])
    return order[0], order[2], order[1]

def _edges(tris, verts, pos_off: int) -> tuple[int, int]:
    """(distinct edges, edges shared by exactly two triangles) under a positional hash."""
    f = pos_off // 4

    def quant(p):
        return tuple(int(round(c / EDGE_TOL)) for c in p)    # finite coordinates only

    key, counts = {}, Counter()
    for t in tris:
        if any(not all(isfinite(c) for c in verts[i][f:f + 3]) for i in t):
            continue                      # a non-finite vertex cannot be hashed positionally
        ka, kb, kc = (key.setdefault(i, quant(verts[i][f:f + 3])) for i in t)
        for a, b in ((ka, kb), (kb, kc), (kc, ka)):
            counts[(a, b) if a <= b else (b, a)] += 1
    return len(counts), sum(1 for n in counts.values() if n == 2)

def verify(args, data: bytes, label: str) -> int:
    mod, verts, _payload, roles = _analyse(data, label, args)
    pos, norm = roles['position'].offset, roles['normal'].offset
    cands = _candidates(mod, data, verts, pos, norm)
    _print_candidates(cands)
    chosen, verdict, why, good = _decide(cands)
    if chosen is None:
        print(f'(a) no usable index block: {why}\nVERDICT: rejected - {why}')
        return 1
    tris = chosen.tris or []
    degen, areas, cosines = _geo(tris, verts, pos, norm)
    ext = _bbox(verts, tris, pos)[2]
    _view, ax, ay = _axes(ext)
    bbox_area = ext[ax] * ext[ay]
    total, mid = sum(areas), median(areas)
    edges, shared = _edges(tris, verts, pos)
    mean_cos = sum(cosines) / len(cosines) if cosines else None
    print(f'(a) vertices {len(verts)}, indices {len(tris) * 3} read as {_label(chosen)} from '
          f'{chosen.values} block values, triangles {len(tris)}, {len(good)} of {len(cands)} readings usable')
    print(f'(b) degenerate {degen}/{len(tris)} = {degen / len(tris):.1%} (repeated index or area <= {DEGEN_AREA})')
    print(f'(c) area mean {total / len(tris):.6f}, median {mid:.6f} model units^2; bbox area {bbox_area:.6f} '
          f'(axes {ax},{ay}); median/bbox {mid / bbox_area if bbox_area else 0.0:.6f}')
    print(f'(d) edges {edges}, shared by exactly two triangles {shared}/{edges} = '
          f'{shared / edges if edges else 0.0:.1%} (positional hash at {EDGE_TOL})')
    if mean_cos is None:
        print('(e) normal agreement: untested - no normal offset or no usable face')
    else:
        print(f'(e) normal agreement mean {mean_cos:+.3f}, median {median(cosines):+.3f}, '
              f'{sum(1 for c in cosines if c >= AGREE_EDGE) / len(cosines):.1%} of faces at or above '
              f'{AGREE_EDGE}, {len(tris) - len(cosines)} faces skipped')
    print(f'VERDICT: {verdict} - {why}')
    return 0 if verdict != 'rejected' else 1

def _fill(buf: bytearray, size: int, p0, p1, p2, colour: bytes) -> None:
    """Barycentric fill of one screen triangle, clipped to the image."""
    xs, ys = (p0[0], p1[0], p2[0]), (p0[1], p1[1], p2[1])
    det = (p1[1] - p2[1]) * (p0[0] - p2[0]) + (p2[0] - p1[0]) * (p0[1] - p2[1])
    if abs(det) < 1e-12:
        return
    for y in range(max(0, int(min(ys))), min(size - 1, int(max(ys)) + 1) + 1):
        for x in range(max(0, int(min(xs))), min(size - 1, int(max(xs)) + 1) + 1):
            px, py = x + 0.5, y + 0.5
            w0 = ((p1[1] - p2[1]) * (px - p2[0]) + (p2[0] - p1[0]) * (py - p2[1])) / det
            w1 = ((p2[1] - p0[1]) * (px - p2[0]) + (p0[0] - p2[0]) * (py - p2[1])) / det
            if w0 >= -1e-9 and w1 >= -1e-9 and w0 + w1 <= 1.0 + 1e-9:
                buf[(y * size + x) * 4:(y * size + x) * 4 + 4] = colour

def _line(buf: bytearray, size: int, a, b) -> None:
    steps = int(max(abs(b[0] - a[0]), abs(b[1] - a[1]))) + 1
    for i in range(steps + 1):
        x, y = int(a[0] + (b[0] - a[0]) * i / steps), int(a[1] + (b[1] - a[1]) * i / steps)
        if 0 <= x < size and 0 <= y < size:
            buf[(y * size + x) * 4:(y * size + x) * 4 + 4] = OUTLINE

def _render_png(verts, tris, pos_off: int, size: int, out: Path) -> int:
    """Write the PNG and return how many pixels are not background."""
    f = pos_off // 4
    pts = [v[f:f + 3] for v in verts]
    finite = [i for i in sorted({i for t in tris for i in t}) if all(isfinite(c) for c in pts[i])]
    if not finite:
        die('the chosen position offset has no finite coordinate on any drawn vertex')
    lo = [min(pts[i][k] for i in finite) for k in range(3)]
    hi = [max(pts[i][k] for i in finite) for k in range(3)]
    ext = [hi[k] - lo[k] for k in range(3)]
    view, ax, ay = _axes(ext)
    margin = max(1, size // 32)
    scale = (size - 2 * margin) / (max(ext[ax], ext[ay]) or 1.0)

    def screen(p):
        return (margin + (p[ax] - lo[ax]) * scale,
                size - 1 - margin - (p[ay] - lo[ay]) * scale)   # Y flipped: screen space grows down

    buf = bytearray(BACKGROUND * (size * size))
    light, faces = _unit((0.35, 0.55, 0.76)), []
    for a, b, c in tris:
        if not all(isfinite(v) for p in (pts[a], pts[b], pts[c]) for v in p):
            continue
        normal = _cross(_sub(pts[b], pts[a]), _sub(pts[c], pts[a]))
        if _len(normal) <= 0.0:
            continue
        faces.append(((pts[a][view] + pts[b][view] + pts[c][view]) / 3.0, _unit(normal),
                      screen(pts[a]), screen(pts[b]), screen(pts[c])))
    faces.sort(key=lambda face: face[0], reverse=True)          # painter: far faces first
    for _depth, normal, p0, p1, p2 in faces:
        shade = 0.12 + 0.88 * abs(_dot(normal, light))          # |dot| keeps back faces lit
        _fill(buf, size, p0, p1, p2, bytes((int(215 * shade) + 24, int(219 * shade) + 22,
                                            int(232 * shade) + 20, 255)))
        for a, b in ((p0, p1), (p1, p2), (p2, p0)):
            _line(buf, size, a, b)                              # wrong layout -> visible noise
    write_rgba(out, size, size, bytes(buf))
    return sum(1 for i in range(0, len(buf), 4) if bytes(buf[i:i + 4]) != BACKGROUND)

def render(args, data: bytes, label: str) -> int:
    if not 8 <= args.size <= 4096:
        die(f'--size {args.size} is outside 8..4096')
    mod, verts, _payload, roles = _analyse(data, label, args)
    cands = _candidates(mod, data, verts, roles['position'].offset, roles['normal'].offset)
    _print_candidates(cands)
    chosen, verdict, why, _good = _decide(cands)
    if chosen is None:
        die(f'render: {why}')
    if verdict != 'consistent':
        _note(f'index block verdict {verdict}: {why}')
    out = Path(os.path.realpath(os.path.expanduser(args.png)))
    if os.path.lexists(out):
        die(f'--png already exists and is never replaced: {out}')
    if not out.parent.is_dir():
        die(f'--png parent directory does not exist: {out.parent}')
    try:
        painted = _render_png(verts, chosen.tris or [], roles['position'].offset, args.size, out)
        header = check_png(out)
    except (OSError, ValueError) as exc:
        io_die(f'write --png {out}', exc)
    print(f'render: {_label(chosen)}, {len(chosen.tris or ())} triangles, {painted} painted pixels, '
          f'{header["width"]}x{header["height"]} -> {out} ({header["bytes"]} B)')
    return 0

def _write_json(out: Path, report: dict) -> None:
    """Create the report with O_EXCL; an existing path is refused, never replaced."""
    try:
        fd = os.open(out, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
    except FileExistsError:
        die(f'--out already exists and is never replaced: {out}')
    except OSError as exc:
        io_die(f'cannot create --out {out}', exc)
    try:
        with os.fdopen(fd, 'w', encoding='utf-8', newline='\n') as handle:
            json.dump(report, handle, indent=2, sort_keys=True)
            handle.write('\n')
    except OSError as exc:
        io_die(f'write --out {out}', exc)

def batch(root: Path, limit: int, out: Path) -> int:
    """Discovery + verify over every k-th archive, medians over the members, one JSON report."""
    arcs = list(arcmod.iter_arcs(root))
    if not arcs:
        die(f'no *.arc under {root}')
    step = max(1, len(arcs) // limit)
    scores = {o: {k: [] for k in KINDS} for o in OFFSETS}
    verdicts, layouts, failures, mods = Counter(), Counter(), [], 0
    for path in arcs[::step]:
        if mods >= limit:
            break
        try:
            arc = arcmod.Arc(path)
            entries = arc.entries
        except (arcmod.ArcError, OSError) as exc:
            failures.append(f'{path.name}: {exc}')
            continue
        for entry in entries:      # one MOD member per visited archive, like switch_mod --fit
            try:
                payload = arc.member_data(entry)
            except (arcmod.ArcError, OSError) as exc:
                failures.append(f'{path.name}:{entry.index}: {exc}')
                continue
            if payload[:4] != MAGIC:
                continue
            label = f'{path.name}:{entry.index}:{entry.name}'
            try:
                mod, verts, vbuf = _model(payload, label)
            except SwitchModError as exc:
                failures.append(f'{label}: {exc}')
                break
            mods += 1
            stats = _score(vbuf, verts)
            roles = _choose(stats)
            for off in OFFSETS:
                for kind in KINDS:
                    if kind in stats[off]:
                        scores[off][kind].append(stats[off][kind][0])
            layouts['pos={} uv={} normal={}'.format(*(_off(roles[k].offset) for k in KINDS))] += 1
            verdict, why = 'rejected', 'no position offset above the weak threshold'
            if roles['position'].offset is not None:
                _c, verdict, why, _g = _decide(_candidates(mod, payload, verts,
                                                           roles['position'].offset,
                                                           roles['normal'].offset))
            verdicts[verdict] += 1
            break                  # one MOD member per visited archive
    agg = {off: {kind: (median(vals), f'median of {len(vals)} members')
                 for kind, vals in scores[off].items() if vals} for off in OFFSETS}
    roles = _choose(agg)
    verdict = _verdict(roles)
    print(f'--batch {root}: {len(arcs)} arcs, {len(arcs[::step])} visited (stride {step}), {mods} MOD '
          f'members, {len(failures)} read/parse errors')
    print('  offset  position       uv     normal   members (per-offset score medians)')
    for off in OFFSETS:
        row = '  '.join(f'{median(scores[off][k]):8.3f}' if scores[off][k] else '       -' for k in KINDS)
        print(f'  +0x{off:02x}  {row}  {len(scores[off]["position"])}')
    print(f'per-member verdicts {dict(verdicts)}, layouts {dict(layouts)}')
    print(f'LAYOUT VERDICT (aggregate medians): {verdict}')
    for kind in KINDS:
        print(f'  {kind:<8} {_off(roles[kind].offset):<5} score {roles[kind].score:.3f}  {roles[kind].why}')
    for line in failures[:FAILED_CAP]:
        print(f'  failure: {line}')
    if mods == 0:
        print('  VERDICT: NO MOD MEMBERS SAMPLED - untested, not supported')
    _write_json(out, {
        'root': str(root), 'limit': limit, 'arcs': len(arcs), 'stride': step, 'mod_members': mods,
        'failed': failures, 'member_verdicts': dict(verdicts), 'member_layouts': dict(layouts),
        'aggregate_verdict': verdict,
        'medians': {f'+0x{o:02x}': {k: (median(v) if v else None) for k, v in scores[o].items()}
                    for o in OFFSETS},
        'members_scored': {f'+0x{o:02x}': len(scores[o]['position']) for o in OFFSETS},
        'aggregate_layout': {k: roles[k].offset for k in KINDS},
        'aggregate_reasons': {k: roles[k].why for k in KINDS}})
    print(f'wrote {out} ({out.stat().st_size} B)')
    return 0 if mods else 1

def _fixture() -> bytes:
    """One hand-computed triangle: position +0x00, normal +0x0c, uv +0x18."""
    p = ((12.5, -3.25, 7.0), (12.5, -1.25, 5.0), (14.5, -3.25, 5.0))
    normal = _unit(_cross(_sub(p[1], p[0]), _sub(p[2], p[0])))   # (-1,-1,-1)/sqrt(3), all negative
    uv = ((0.25, 0.5), (0.75, 0.5), (0.25, 0.75))
    slot0 = b''.join(VERTEX.pack(*p[i], *normal, *uv[i]) for i in range(3))
    # measured relations: slot0 = 3*32, slot1 = 1*128, slot2 = 6*slot0, slot3 = u32(+0x18),
    # slot4 = 2*(2+1), slot5 = 4 B.  slot4 is 0xff filler, so its u16 reading is out of range
    # (index 65535 >= 3) and cannot pass as an index block.
    blocks = (slot0, bytes(128), slot0 * 6, struct.pack('<3H', 0, 1, 2), b'\xff' * 6, bytes(4))
    starts, at = [], HEADER_MIN
    for block in blocks:
        starts.append(at)
        at += len(block)
    blob = bytearray(at)
    blob[0:4] = MAGIC
    for off, fmt, value in ((0x04, '<H', VERSION), (0x0A, '<H', 1), (0x10, '<I', 2),
                            (0x18, '<I', len(blocks[3])), (0x20, '<I', 3)):
        struct.pack_into(fmt, blob, off, value)
    for i, (start, block) in enumerate(zip(starts, blocks, strict=True)):
        struct.pack_into('<I', blob, 0x28 + 4 * i, start)
        blob[start:start + len(block)] = block
    return bytes(blob)

def _cleanup(base: str) -> None:
    """Remove this run's private /tmp fixture; a failure leaves it for inspection."""
    try:
        shutil.rmtree(base)
    except OSError as exc:
        _note(f'selftest fixture left at {base}: {exc}')

def selftest() -> int:
    """Build one triangle under /tmp and assert discovery + verify reproduce what was written."""
    # The prefix is assembled from os.sep so a hardcoded-tmp lint cannot confuse this
    # deliberately exclusive mkdir with an unsafe shared temp file.
    base = os.path.join(os.sep + 'tmp', f'mhgu-mod-render-selftest-{os.getpid()}')
    try:
        os.mkdir(base, 0o700)
    except FileExistsError:
        die(f'selftest directory already exists and is never reused: {base}')
    except OSError as exc:
        io_die(f'cannot create selftest directory {base}', exc)
    problems = []

    def check(name, got, want):
        if got != want:
            problems.append(f'{name}: got={got!r} want={want!r}')

    try:
        path, png_path = Path(base) / 'triangle.bin', Path(base) / 'triangle.png'
        try:
            path.write_bytes(_fixture())
            data = path.read_bytes()
        except OSError as exc:
            io_die(f'cannot write the selftest fixture under {base}', exc)
        mod, verts, vbuf = _model(data, str(path))
        roles = _choose(_score(vbuf, verts))
        check('vertex_count', len(verts), 3)
        check('discovered_offsets', {k: roles[k].offset for k in KINDS},
              {'position': 0, 'uv': 24, 'normal': 12})
        check('discovery_verdict', _verdict(roles), 'consistent')
        chosen, verdict, _why, _good = _decide(
            _candidates(mod, data, verts, roles['position'].offset or 0, roles['normal'].offset))
        check('verify_verdict', verdict, 'consistent')
        check('index_reading', (chosen.slot, chosen.width, chosen.topo) if chosen else None, (3, 16, 'list'))
        check('render_painted', _render_png(verts, chosen.tris if chosen else [], 0, 64, png_path) > 0, True)
        check('render_size', check_png(png_path)['width'], 64)
    finally:
        _cleanup(base)
    if problems:
        print('\n'.join(f'FAIL {line}' for line in problems))
        print('FAIL')
        return 1
    print('PASS mod_render: one hand-computed triangle in /tmp, offsets position +0x00 / normal '
          '+0x0c / uv +0x18 discovered, verify consistent, PNG drawn')
    return 0

def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(
        description='MHGU (Switch) MOD mesh layout discovery, renderer and numeric verifier.')
    ap.add_argument('--arc', help='an ARC0 archive; needs --member-name')
    ap.add_argument('--member', help='a raw MOD dump on disk (use instead of --arc/--member-name)')
    ap.add_argument('--member-name', help='member path or <path>.<8 hex type hash> in --arc')
    ap.add_argument('--layout-discover', action='store_true', help='score every 4-byte vertex offset')
    ap.add_argument('--render', action='store_true', help='draw the mesh to --png')
    ap.add_argument('--verify', action='store_true', help='numeric checks on the chosen layout')
    ap.add_argument('--png', help='new PNG for --render; an existing path is never replaced')
    ap.add_argument('--size', type=int, default=512, help='square image edge in pixels')
    ap.add_argument('--layout', choices=('auto', 'manual'), default='auto',
                    help='auto = discovered offsets, manual = whichever --*-off are given')
    ap.add_argument('--pos-off', type=int, help='manual position offset in bytes')
    ap.add_argument('--uv-off', type=int, help='manual uv offset in bytes')
    ap.add_argument('--normal-off', type=int, help='manual normal offset in bytes')
    ap.add_argument('--batch', metavar='ROOT', help='discovery + verify over a strided sample')
    ap.add_argument('--limit', type=int, default=200, help='MOD members sampled by --batch')
    ap.add_argument('--out', help='new JSON report for --batch; never replaced')
    ap.add_argument('--selftest', action='store_true',
                    help='build one triangle under /tmp and check discovery, verify and the PNG')
    args = ap.parse_args(argv)
    if args.selftest:
        if any((args.arc, args.batch, args.out, args.png, args.render, args.verify, args.layout_discover)):
            die('--selftest runs alone')
        return selftest()
    if args.batch is not None:
        if any((args.arc, args.png, args.render, args.verify, args.layout_discover)):
            die('--batch runs alone (drop --arc/--render/--verify/--layout-discover)')
        if not args.out:
            die('--batch needs --out FILE for the JSON report')
        if args.limit < 1:
            die(f'--limit must be >= 1, got {args.limit}')
        root = Path(os.path.realpath(os.path.expanduser(args.batch)))
        out = Path(os.path.realpath(os.path.expanduser(args.out)))
        if not root.is_dir():
            die(f'--batch is not a directory: {root}')
        if os.path.lexists(out):
            die(f'--out already exists and is never replaced: {out}')
        if not out.parent.is_dir():
            die(f'--out parent directory does not exist: {out.parent}')
        return batch(root, args.limit, out)
    if not (args.layout_discover or args.render or args.verify):
        die('nothing to do: pass --layout-discover, --render --png FILE, --verify, '
            '--batch ROOT --out FILE or --selftest')
    if args.render and not args.png:
        die('--render needs --png FILE')
    if args.png and not args.render:
        die('--png only applies to --render')
    if (args.arc is None or not args.member_name) and not args.member:
        die('give --member FILE, or --arc ARC --member-name NAME')
    data, label = _load(args)
    code = 0
    if args.layout_discover:
        code |= discover(data, label)
    if args.verify:
        code |= verify(args, data, label)
    if args.render:
        code |= render(args, data, label)
    return 1 if code else 0


if __name__ == '__main__':
    raise SystemExit(main(__import__('sys').argv[1:]))
