"""Falsify the Switch MHGU MOD vertex -> model-space rule.

Header/section math: switch_mod.parse_switch_mod.  48-byte record: mod.PRIMITIVE.
Adds 144-byte transform blocks, candidate position rules, scoring, a verdict
and a reference PNG renderer.  Failures: one fd-2 line naming the step then
SystemExit(90); a selftest FAIL is the exception and exits 1.
"""
from __future__ import annotations

import argparse
import math
import os
import struct
import tempfile
from collections import Counter, namedtuple
from pathlib import Path
from statistics import median
from typing import NoReturn

import png
import switch_mod
from mod import PRIMITIVE, _strip_triangles

EXIT, BS, EPS, SLIVER = 90, 144, 1e-3, 1e-3
SEC = ('joints', 'materials', 'primitives+transforms', 'vertex_buffer', 'index_buffer', 'tail')
class DecodeError(Exception):
    def __init__(self, step, msg):
        super().__init__(msg)
        self.step, self.msg = step, msg
def fail(step: str, msg: str) -> NoReturn:
    raise DecodeError(step, msg)
def one_line(step, msg):
    os.write(2, f'mod_decode[{step}]: {msg}\n'.encode('utf-8', 'backslashreplace'))
def fmt(x, nd=3):
    if not isinstance(x, float):
        return str(x) if x is not None else '-'
    if math.isnan(x) or math.isinf(x):
        return 'nan' if math.isnan(x) else ('inf' if x > 0 else '-inf')
    return f'{x:.3e}' if abs(x) >= 1e5 or 0 < abs(x) < 10 ** -nd else f'{x:.{nd}f}'
def vfmt(v, nd=3):
    return 'None' if v is None else '(' + ','.join(fmt(x, nd) for x in v) + ')'
def bbox(points):
    lo, hi = [math.inf] * 3, [-math.inf] * 3
    for p in points:
        for k in range(3):
            lo[k], hi[k] = min(lo[k], p[k]), max(hi[k], p[k])
    return (None, None) if lo[0] == math.inf else (tuple(lo), tuple(hi))
def area(a, b, c):
    u = (b[0] - a[0], b[1] - a[1], b[2] - a[2])
    v = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
    x, y, z = u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]
    return 0.5 * math.sqrt(x * x + y * y + z * z)
Header = namedtuple('Header', 'version u06 nprim nmat nv ni npoly vbsize u1c nnodes nenv offs sizes')
Prim = namedtuple('Prim', 'i flags n matbits mat stride vtype vstart vboff u0 fstart fcount u1 mesh u2 u3')
Block = namedtuple('Block', 'i ident centre radius lo hi rot trans half')
Mod = namedtuple('Mod', 'path data sm h prims blocks tris estats blo bhi checks')
Cand = namedtuple('Cand', 'key label kind scale pair', defaults=(1.0, None))
PS = namedtuple('PS', 'i n finite distinct sliver outside')
Score = namedtuple('Score', 'key total finite refused vertices fvertices lo hi areas sliver outside distinct shared edges fitv scale per blo bhi')
def det(b):
    a, c, d = b.rot
    return (a[0] * (c[1] * d[2] - c[2] * d[1]) - a[1] * (c[0] * d[2] - c[2] * d[0])
            + a[2] * (c[0] * d[1] - c[1] * d[0]))
def contains(b, p, eps=EPS):
    return all(b.lo[k] - eps <= p[k] <= b.hi[k] + eps for k in range(3))
def layout_checks(h, prims, secs):
    sv, ss, sf = (sum(p.n for p in prims), sum(p.n * p.stride for p in prims), sum(p.fcount for p in prims))
    return [('sum(vertexCount)==totalVertex', sv == h.nv, f'{sv} vs {h.nv}'),
            ('sum(vertexCount*stride)==vertexBufferSize', ss == h.vbsize, f'{ss} vs {h.vbsize}'),
            ('sum(faceCount)==totalIndex-primitiveCount', sf == h.ni - h.nprim, f'{sf} vs {h.ni - h.nprim}'),
            ('indexBufferSize==2*(totalIndex+1)', secs[4].size == 2 * (h.ni + 1), f'{secs[4].size} vs {2 * (h.ni + 1)}')]
def load(path, require=True):
    path = Path(path)
    try:
        data = path.read_bytes()
    except OSError as exc:
        fail('read', f'{path}: {exc}')
    try:
        sm = switch_mod.parse_switch_mod(data, str(path))
    except switch_mod.SwitchModError as exc:
        fail('header', str(exc))
    w, secs = sm.raw_words, sm.sections
    h = Header(w[1] & 0xffff, (w[1] >> 16) & 0xffff, w[2] & 0xffff, (w[2] >> 16) & 0xffff,
               w[3], w[4], w[5], w[6], w[7], w[8], w[9], tuple(w[10:16]), tuple(s.size for s in secs))
    need = h.nprim * PRIMITIVE.size
    if len(secs) != 6 or need > secs[2].size:
        fail('sections', f'{path}: six sections and a fitting primitive table are required')
    prims = []
    for i in range(h.nprim):
        try:
            flags, n, mb, _uh, stride, vtype, vs, vb, u0, fs, fc, u1, mesh, u2, u3 = \
                PRIMITIVE.unpack_from(data, secs[2].offset + i * PRIMITIVE.size)
        except struct.error as exc:
            fail('primitive', f'{path}: primitive {i}: {exc}')
        if not 6 <= stride <= 256 or (secs[3].offset + vs * stride + vb + n * stride >
                                      secs[3].offset + secs[3].size) or fs * 2 + fc * 2 + 2 > secs[4].size:
            fail('primitive', f'{path}: primitive {i}: stride/vertex/index range')
        prims.append(Prim(i, flags, n, mb, (mb >> 12) & 0xfff, stride, vtype, vs, vb, u0, fs, fc, u1, mesh & 0xffff, u2, u3))
    checks = layout_checks(h, prims, secs)
    bad = [f'{name} ({detail})' for name, ok, detail in checks if not ok]
    if require and bad:
        fail('identities', f'{path}: ' + '; '.join(bad))
    tris, estats = [], []
    for p in prims:
        raw = data[secs[4].offset + p.fstart * 2:secs[4].offset + p.fstart * 2 + p.fcount * 2 + 2]
        if len(raw) < p.fcount * 2:
            fail('index', f'{path}: primitive {p.i}: short index range')
        try:
            t = _strip_triangles(raw, p.vstart, p.n)
        except Exception as exc:
            fail('index', f'{path}: primitive {p.i}: {type(exc).__name__}: {exc}')
        tris.append(t)
        ec = Counter()
        for tri in t:
            for a, b in ((tri[0], tri[1]), (tri[1], tri[2]), (tri[2], tri[0])):
                if a != b:
                    ec[(min(a, b), max(a, b))] += 1
        estats.append((sum(1 for v in ec.values() if v >= 2), len(ec)))
    tail = secs[2].size - need
    if tail < 0 or tail % BS:
        fail('blocks', f'{path}: slot2 tail {tail} is not a multiple of {BS}')
    blocks = []
    for i in range(tail // BS):
        off = secs[2].offset + need + i * BS
        ident, z0, z1, z2, *f = struct.unpack_from('<4I32f', data, off)
        if z0 or z1 or z2 or not all(math.isfinite(x) for x in f):
            fail('blocks', f'{path}: block {i}: bad pad or non-finite float')
        centre, lo, hi = tuple(f[0:3]), tuple(f[4:7]), tuple(f[8:11])
        if any(lo[k] > hi[k] + EPS for k in range(3)):
            fail('blocks', f'{path}: block {i}: bbox invariant broken')
        blocks.append(Block(i, ident, centre, f[3], lo, hi, (tuple(f[12:15]), tuple(f[16:19]), tuple(f[20:23])), tuple(f[24:27]), tuple(f[28:31])))
    blo, bhi = ((tuple(min(b.lo[k] for b in blocks) for k in range(3)), tuple(max(b.hi[k] for b in blocks) for k in range(3))) if blocks else (None, None))
    return Mod(str(path), data, sm, h, prims, blocks, tris, estats, blo, bhi, checks)
CANDS = (
    Cand('a_f32', 'float32 xyz at +0', 'f32'),
    Cand('b_s16_256', 's16 xyz * 1/256', 's16', 1 / 256),
    Cand('b_s16_64', 's16 xyz * 1/64', 's16', 1 / 64),
    Cand('b_s16_512', 's16 xyz * 1/512', 's16', 1 / 512),
    Cand('c_u16norm_prop', 'u16 xyz -> block min..max, prop pair', 'u16norm', 1.0, 'prop'),
    Cand('c_u16norm_pmod', 'u16 xyz -> block min..max, i%blocks', 'u16norm', 1.0, 'pmod'),
    Cand('c_u16norm_prev', 'u16 xyz -> block min..max, prev pair', 'u16norm', 1.0, 'prev'),
    Cand('d_s16rt_256_prop', 's16/256 with block R,T, prop pair', 's16rt', 1 / 256, 'prop'),
    Cand('d_s16rt_256_pmod', 's16/256 with block R,T, i%blocks', 's16rt', 1 / 256, 'pmod'),
)
def base_of(m, p):
    return m.sm.sections[3].offset + p.vstart * p.stride + p.vboff
def raw_u16(m, p):
    if p.stride < 6:
        return None
    b = base_of(m, p)
    try:
        return [tuple(x / 256 for x in struct.unpack_from('<3H', m.data, b + j * p.stride)) for j in range(p.n)]
    except struct.error:
        return None
def contain_frac(b, pts):
    return sum(1 for p in pts if contains(b, p)) / len(pts) if pts else 0.0
def diag(b):
    return math.sqrt(sum((b.hi[k] - b.lo[k]) ** 2 for k in range(3)))
def pairs(m, rule):
    n, np = len(m.blocks), len(m.prims)
    if rule is None or n == 0:
        return [None] * np
    if rule == 'prop':
        return [min(n - 1, i * n // max(1, np)) for i in range(np)]
    if rule == 'pmod':
        return [i % n for i in range(np)]
    out = [0]
    for i in range(1, np):
        pts = raw_u16(m, m.prims[i - 1])
        out.append(0 if pts is None else max(range(n), key=lambda b: (contain_frac(m.blocks[b], pts), -diag(m.blocks[b]), -b)))
    return out
def decode(m, p, c, b):
    if p.stride < 6:
        return None
    o, s = base_of(m, p), m.sm.sections[3]
    if o < s.offset or o + p.n * p.stride > s.offset + s.size:
        return None
    try:
        if c.kind == 'f32':
            return None if p.stride < 12 else [struct.unpack_from('<3f', m.data, o + j * p.stride) for j in range(p.n)]
        if c.kind == 's16':
            return [tuple(v * c.scale for v in struct.unpack_from('<3h', m.data, o + j * p.stride)) for j in range(p.n)]
        if c.kind == 'u16norm':
            if b is None:
                return None
            ext = [b.hi[k] - b.lo[k] for k in range(3)]
            return [tuple((b.lo[k] + (u[k] / 65535) * ext[k]) if ext[k] > 0 else b.lo[k] for k in range(3))
                    for u in (struct.unpack_from('<3H', m.data, o + j * p.stride) for j in range(p.n))]
        if c.kind == 's16rt':
            if b is None:
                return None
            out = []
            for j in range(p.n):
                x, y, z = (v * c.scale for v in struct.unpack_from('<3h', m.data, o + j * p.stride))
                r, t = b.rot, b.trans
                out.append((r[0][0] * x + r[0][1] * y + r[0][2] * z + t[0],
                            r[1][0] * x + r[1][1] * y + r[1][2] * z + t[1],
                            r[2][0] * x + r[2][1] * y + r[2][2] * z + t[2]))
            return out
    except struct.error:
        return None
    return None
def axis_fit(lo, hi, blo, bhi):
    ext = hi - lo
    return 1.0 if ext <= EPS else min(1.0, max(0.0, min(hi, bhi) - max(lo, blo)) / ext)
def bfit(lo, hi, blo, bhi):
    return 0.0 if lo is None or blo is None else sum(axis_fit(lo[k], hi[k], blo[k], bhi[k]) for k in range(3)) / 3
def sratio(lo, hi, blo, bhi):
    if lo is None or blo is None:
        return 0.0
    d, b = max(hi[k] - lo[k] for k in range(3)), max(bhi[k] - blo[k] for k in range(3))
    return (1.0 if d <= EPS else math.inf) if b <= EPS else d / b
def score(m):
    out, total = {}, sum(p.n for p in m.prims)
    for c in CANDS:
        prs, per, allp, areas = pairs(m, c.pair), [], [], []
        fv = fp = ref = sl = outn = sh = ed = 0
        dset = set()
        for p in m.prims:
            bi = prs[p.i]
            b = m.blocks[bi] if bi is not None else None
            pts = decode(m, p, c, b)
            sh, ed = sh + m.estats[p.i][0], ed + m.estats[p.i][1]
            if pts is None:
                ref += 1
                per.append(PS(p.i, p.n, 0, 0, 0.0, 0.0))
                continue
            fin = [q for q in pts if all(math.isfinite(x) for x in q)]
            fv, fp, allp = fv + len(fin), fp + (len(fin) == len(pts)), allp + fin
            pset, po = set(), 0
            for q in fin:
                key = (round(q[0], 6), round(q[1], 6), round(q[2], 6))
                pset.add(key)
                dset.add(key)
                if not any(contains(bb, q) for bb in m.blocks):
                    outn, po = outn + 1, po + 1
            pa = [area(q[0], q[1], q[2]) for q in ([pts[t[k]] for k in range(3)] for t in m.tris[p.i])
                  if all(all(math.isfinite(x) for x in r) for r in q)]
            areas += pa
            psl = sum(1 for a in pa if a < SLIVER)
            sl += psl
            per.append(PS(p.i, p.n, len(fin), len(pset), psl / len(pa) if pa else 0.0,
                          po / len(fin) if fin else 0.0))
        lo, hi = bbox(allp)
        out[c.key] = Score(c.key, len(m.prims), fp, ref, total, fv, lo, hi, areas, sl, outn,
                           len(dset), sh, ed, bfit(lo, hi, m.blo, m.bhi), sratio(lo, hi, m.blo, m.bhi),
                           per, m.blo, m.bhi)
    return out
def marea(s): return median(s.areas) if s.areas else None
def sfrac(s): return s.sliver / len(s.areas) if s.areas else 0.0
def ofrac(s): return s.outside / s.fvertices if s.fvertices else 1.0
def dratio(s): return s.distinct / max(1, s.fvertices)
def eshare(s): return s.shared / s.edges if s.edges else 0.0
def refs(s):
    r = []
    if s.refused:
        r.append(f'{s.refused}/{s.total} primitives unreadable (stride/range/pairing)')
    if s.finite < s.total:
        r.append(f'non-finite values in {s.total - s.finite}/{s.total} primitives')
    if s.fvertices == 0:
        r.append('no finite vertices')
    elif dratio(s) < 0.05:
        r.append(f'collapse: only {s.distinct}/{s.fvertices} distinct positions')
    if not s.areas:
        r.append('no valid triangles')
    elif sfrac(s) > 0.5:
        r.append(f'degenerate: {sfrac(s):.3f} of triangles area<{SLIVER:g}')
    if ofrac(s) > 0.5:
        r.append(f'outside every block bbox: {ofrac(s):.3f}')
    if s.fitv < 0.5:
        r.append(f'bbox only {s.fitv:.3f} inside the block union')
    if not 0.02 <= s.scale <= 50.0:
        r.append(f'implausible bbox scale ratio {fmt(s.scale)}')
    return r
def comps(s):
    c = {'solid': 0.0 if not s.areas else 1.0 - sfrac(s), 'distinct': min(1.0, dratio(s) / 0.95),
         'scale': math.exp(-abs(math.log(s.scale))) if s.scale and math.isfinite(s.scale) else 0.0}
    if not s.key.startswith('c_'):
        c['contain'], c['fit'] = 1.0 - ofrac(s), s.fitv
    return c
def composite(s):
    c = comps(s)
    return sum(c.values()) / len(c)
def choose(sc):
    alive = [(c, composite(sc[c.key])) for c in CANDS if not refs(sc[c.key])]
    alive.sort(key=lambda x: -x[1])
    if not alive:
        return None
    if len(alive) == 1:
        return alive[0][0].key
    return alive[0][0].key if (alive[0][1] - alive[1][1]) / max(alive[0][1], 1e-9) > 0.10 else None
def extra(a, b):
    if 'a_f32' in {a.key, b.key}:
        return 'capture one vertex in RenderDoc and compare it with --inspect; f32 and integer rules differ by orders of magnitude'
    return 'capture the model matrix in RenderDoc: b predicts p=s16/256, d predicts R*(s16/256)+T; one matrix entry settles it (R=I,T=0 makes them equivalent)'
def print_pairs(m):
    print('  pairing: prop=floor(i*blocks/prim_count) (assumes blocks are ordered with primitives and partitions them evenly); pmod=i%blocks; '
          'prev=block containing most u16/256 points of primitive i-1 (i=0 -> block 0)')
    for rule in ('prop', 'pmod', 'prev'):
        print(f'  pairing {rule}: ' + ' '.join(f'{i}->{b}' for i, b in enumerate(pairs(m, rule))))
def print_scores(sc, label, per_prim=False):
    print(label)
    print(f'  {"candidate":<22} {"finite":>9} {"area_med":>10} {"sliver":>8} {"outside":>8} {"distinct":>13} {"edge":>6}  verdict')
    for c in CANDS:
        s, r = sc[c.key], refs(sc[c.key])
        print(f'  {c.key:<22} {s.finite:>3}/{s.total:<5} {fmt(marea(s)):>10} {sfrac(s):>8.3f} '
              f'{ofrac(s):>8.3f} {s.distinct:>5}/{s.fvertices:<7} {eshare(s):>6.3f}  '
              + ('ok' if not r else 'REFUTED: ' + '; '.join(r)))
        print('      ' + ('bbox=empty' if s.lo is None else
                          f'bbox min={vfmt(s.lo)} max={vfmt(s.hi)} dims={vfmt(tuple(s.hi[k] - s.lo[k] for k in range(3)))}') + f' block_fit={s.fitv:.3f} scale={fmt(s.scale)}')
    if per_prim:
        print('  per-primitive (n,finite,distinct,sliver,outside):')
        for c in CANDS:
            print(f'    {c.key}: ' + ' | '.join(f'p{x.i}:{x.n},{x.finite},{x.distinct},{x.sliver:.2f},{x.outside:.2f}' for x in sc[c.key].per))
def print_control(sc):
    a, b = sc['a_f32'], sc['b_s16_256']
    print(f'  control: edge-sharing is index topology only; this file a_f32={eshare(a):.3f}, b_s16_256={eshare(b):.3f} (delta {abs(eshare(a) - eshare(b)):.3f}).  Measured baseline 0.510 vs 0.496 (delta 0.014) shows the metric cannot choose a position rule.')
def print_verdict(sc, label):
    print(f'VERDICT {label}:')
    refuted, alive = [], []
    for c in CANDS:
        r = refs(sc[c.key])
        refuted.append((c, r)) if r else alive.append((c, sc[c.key], comps(sc[c.key]), composite(sc[c.key])))
    print('  refuted:')
    for c, r in refuted:
        print(f'    {c.key}: ' + '; '.join(r))
    print('  survivors:')
    if not alive:
        print('    none')
        print('  RESULT: UNRESOLVED (every candidate refuted; no winner)')
        return
    alive.sort(key=lambda x: -x[3])
    for c, _s, cp, v in alive:
        print(f'    {c.key}: composite={v:.4f} [{len(cp)} metrics] ' + ' '.join(f'{k}={x:.3f}' for k, x in cp.items()))
    top = alive[0]
    if len(alive) == 1:
        print(f'  RESULT: {top[0].key} is the only non-refuted candidate (composite {top[3]:.4f}); '
              'falsification, not proof of the format.')
        return
    sec = alive[1]
    margin = (top[3] - sec[3]) / max(top[3], 1e-9)
    if margin <= 0.10:
        print(f'  RESULT: UNRESOLVED (tie: {top[0].key}={top[3]:.4f}, {sec[0].key}={sec[3]:.4f}; '
              f'margin {margin:.1%} <= 10%)')
        print('  single extra measurement to settle: ' + extra(top[0], sec[0]))
        return
    print(f'  RESULT: {top[0].key} best supported (composite {top[3]:.4f} vs {sec[0].key} {sec[3]:.4f}, margin {margin:.1%}).')
def inspect(spec):
    h = (m := load(spec, require=False)).h
    print(f'{m.path}: MOD 0x{h.version:04x}, {len(m.data)} bytes; header: version=0x{h.version:04x} u16@06={h.u06} primitives={h.nprim} materials={h.nmat} vertices={h.nv} indices={h.ni} polygons={h.npoly} vertexBuffer={h.vbsize} u32@1c={h.u1c} nodes={h.nnodes} envelopes={h.nenv}')
    for s in m.sm.sections:
        print(f'  section {s.slot} {SEC[s.slot]:<20} off=0x{s.offset:06x} size={s.size}')
    for name, ok, detail in m.checks:
        print(f'  {"ok  " if ok else "FAIL"} {name}: {detail}')
    print(f'  primitives ({len(m.prims)}):')
    for p in m.prims:
        print(f'    prim {p.i}: vcount={p.n} stride={p.stride} vtype={p.vtype} vertexStart={p.vstart} vertexBufferOffset={p.vboff} faceStart={p.fstart} faceCount={p.fcount} materialBits={p.matbits:#010x} mat={p.mat} mesh={p.mesh} flags={p.flags}')
    print(f'  transform blocks ({len(m.blocks)}, {BS} B each):')
    for b in m.blocks:
        print(f'    block {b.i}: id={b.ident} centre={vfmt(b.centre)} radius={fmt(b.radius)} min={vfmt(b.lo)} max={vfmt(b.hi)} det={fmt(det(b), 6)} trans={vfmt(b.trans)} half={vfmt(b.half)}')
    print_pairs(m)
    print('  first four vertices under every candidate:')
    for p in m.prims:
        print(f'    prim {p.i} (vcount={p.n}, stride={p.stride}, vtype={p.vtype}):')
        for c in CANDS:
            bi = pairs(m, c.pair)[p.i]
            pts = decode(m, p, c, m.blocks[bi] if bi is not None else None)
            print(f'      {c.key:<22}{f" block={bi}" if c.pair else ""}: ' + ('UNREADABLE' if pts is None else ' '.join(vfmt(q) for q in pts[:4])))
    return 0
def load_any(spec):
    p = Path(spec)
    if p.is_dir():
        files = [f for f in sorted(p.rglob('*')) if f.is_file()]
        mods, skipped = [], 0
        for f in files:
            try:
                mods.append(load(f))
            except DecodeError:
                skipped += 1
        if not mods:
            fail('enumerate', f'{p}: no MOD 0xd4 member among {len(files)} file(s)')
        return mods, len(files), skipped
    if not p.is_file():
        fail('read', f'{p}: not a file or directory')
    return [load(p)], 1, 0
def label(m):
    return (f'{m.path}: {len(m.prims)} prims, {len(m.blocks)} blocks, '
            f'strides={dict(Counter(p.stride for p in m.prims))}, vtypes={dict(Counter(p.vtype for p in m.prims))}')
def report(spec, verdict):
    mods, scanned, skipped = load_any(spec)
    print(f'--{"verdict" if verdict else "fit-decoding"} {spec}: {len(mods)} MOD 0xd4 member(s), '
          f'{scanned} file(s) scanned, {skipped} skipped')
    for m in mods:
        sc = score(m)
        print_scores(sc, label(m), per_prim=not verdict)
        if verdict:
            print_control(sc)
            print_verdict(sc, m.path)
        else:
            print_pairs(m)
    return 0
def dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def norm(a):
    n = math.sqrt(dot(a, a))
    return (0.0, 0.0, 0.0) if n < 1e-12 else (a[0] / n, a[1] / n, a[2] / n)
def render(spec, out_spec):
    m, out = load(spec), Path(out_spec)
    if os.path.lexists(out):
        fail('render', f'{out}: refusing to overwrite an existing path')
    c, tris = next(x for x in CANDS if x.key == 'a_f32'), []
    for p in m.prims:
        pts = decode(m, p, c, None)
        if pts is None:
            fail('render', f'primitive {p.i}: unreadable under f32')
        for t in m.tris[p.i]:
            q = [pts[t[k]] for k in range(3)]
            if all(all(math.isfinite(x) for x in r) for r in q):
                tris.append(tuple(q))
    if not tris:
        fail('render', 'no finite triangles under f32')
    lo, hi = bbox([q for t in tris for q in t])
    if lo is None or hi is None:
        fail('render', 'empty decoded bbox')
    centre = tuple((lo[k] + hi[k]) / 2 for k in range(3))
    eye = norm((1.0, 0.75, 1.0))
    right = norm(cross((-eye[0], -eye[1], -eye[2]), (0.0, 1.0, 0.0)))
    up = norm(cross(right, (-eye[0], -eye[1], -eye[2])))
    proj = [tuple((dot((q[0] - centre[0], q[1] - centre[1], q[2] - centre[2]), right),
                   dot((q[0] - centre[0], q[1] - centre[1], q[2] - centre[2]), up),
                   dot((q[0] - centre[0], q[1] - centre[1], q[2] - centre[2]), eye)) for q in t) for t in tris]
    ex, ey = max(abs(q[0]) for t in proj for q in t), max(abs(q[1]) for t in proj for q in t)
    W = H = 800
    scale = 0.45 * min(W, H) / max(ex, ey, 1e-9)
    buf = bytearray([12, 14, 18, 255]) * (W * H)
    light, base = norm((0.35, 0.8, 0.45)), (105, 165, 215)
    proj.sort(key=lambda t: sum(q[2] for q in t) / 3)
    for t in proj:
        (x0, y0, z0), (x1, y1, z1), (x2, y2, z2) = t
        sx = [W / 2 + x0 * scale, W / 2 + x1 * scale, W / 2 + x2 * scale]
        sy = [H / 2 - y0 * scale, H / 2 - y1 * scale, H / 2 - y2 * scale]
        a2 = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0])
        if abs(a2) < 1e-9:
            continue
        minx, maxx = max(0, int(math.floor(min(sx)))), min(W - 1, int(math.ceil(max(sx))))
        miny, maxy = max(0, int(math.floor(min(sy)))), min(H - 1, int(math.ceil(max(sy))))
        n = norm(cross((x1 - x0, y1 - y0, z1 - z0), (x2 - x0, y2 - y0, z2 - z0)))
        col = bytes(min(255, max(0, int(v * (0.22 + 0.78 * abs(dot(n, light)))))) for v in base)
        for py in range(miny, maxy + 1):
            for px in range(minx, maxx + 1):
                xx, yy = px + 0.5, py + 0.5
                b0 = ((sx[1] - xx) * (sy[2] - yy) - (sx[2] - xx) * (sy[1] - yy)) / a2
                b1 = ((sx[2] - xx) * (sy[0] - yy) - (sx[0] - xx) * (sy[2] - yy)) / a2
                if b0 >= -1e-9 and b1 >= -1e-9 and 1.0 - b0 - b1 >= -1e-9:
                    ix = py * W + px
                    buf[ix * 4:ix * 4 + 3] = col
    try:
        png.write_rgba(out, W, H, bytes(buf))
        info = png.check_png(out)
    except Exception as exc:
        fail('render', f'{out}: {type(exc).__name__}: {exc}')
    print(f'wrote {out}: {info["width"]}x{info["height"]}, {len(tris)} triangles, f32 rule, flat shaded')
    return 0
def fixture():
    starts = [0x84, 0xA4, 0x124, 0x1E4, 0x254, 0x260]
    blob = bytearray(0x264)
    blob[0:4] = b'MOD\0'
    struct.pack_into('<H', blob, 0x04, 0x00d4)
    struct.pack_into('<HHH7I', blob, 0x06, 0, 1, 1, 4, 5, 2, 112, 0, 1, 0)
    for i, off in enumerate(starts):
        struct.pack_into('<I', blob, 0x28 + 4 * i, off)
    struct.pack_into('<I', blob, starts[0], 0)
    struct.pack_into('<3f', blob, starts[0] + 16, 0.0, 0.0, 0.0)
    struct.pack_into('<f', blob, starts[0] + 28, 1.0)
    blob[starts[1]:starts[1] + 5] = b'MAT0\0'
    struct.pack_into('<HHIHBB9I', blob, starts[2], 0, 4, 0, 0, 28, 1, 0, 0, 0, 0, 4, 0, 0, 0, 0)
    struct.pack_into('<4I', blob, starts[2] + 48, 0, 0, 0, 0)
    struct.pack_into('<32f', blob, starts[2] + 64, 0.5, 0.5, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0, 0.0,
                     1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0,
                     0.0, 0.0, 0.0, 1.0, 0.5, 0.5, 0.0, 0.0)
    for j, p in enumerate(((0.0, 0.0, 0.0), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (1.0, 1.0, 0.0))):
        struct.pack_into('<3fII2f', blob, starts[3] + j * 28, *p, 0, 0, 0.0, 0.0)
    struct.pack_into('<6H', blob, starts[4], 0, 1, 2, 3, 0xffff, 0)
    return bytes(blob), starts
def selftest():
    base = Path(tempfile.gettempdir()) / f'mod_decode_selftest.{os.getpid()}'
    try:
        os.mkdir(base, 0o700)
    except FileExistsError:
        fail('selftest', f'{base}: exclusive directory already exists, refusing to reuse')
    except OSError as exc:
        fail('selftest', f'{base}: cannot create exclusive directory: {exc}')
    path = base / 'fixture.bin'
    try:
        blob, starts = fixture()
        path.write_bytes(blob)
        m = load(path)
        assert [s.size for s in m.sm.sections] == [32, 128, 192, 112, 12, 4]
        assert len(m.prims) == 1 and len(m.blocks) == 1
        b = m.blocks[0]
        assert (b.ident, tuple(round(x, 6) for x in b.centre), round(det(b), 6)) == (0, (0.5, 0.5, 0.0), 1.0)
        pts = decode(m, m.prims[0], CANDS[0], None)
        assert [tuple(round(x, 6) for x in p) for p in (pts or [])] == [(0.0, 0.0, 0.0), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (1.0, 1.0, 0.0)]
        assert choose(score(m)) == 'a_f32'
    except Exception as exc:
        print('FAIL')
        print(f'  {type(exc).__name__}: {exc}')
        return 1
    print(f'PASS: {path} (1 primitive, 1 block, verdict=a_f32)')
    return 0
class ArgParser(argparse.ArgumentParser):
    def error(self, message): fail('args', message)
def parse_args(argv):
    ap = ArgParser(description='Falsify Switch MHGU MOD vertex decoding')
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument('--inspect', metavar='FILE')
    g.add_argument('--fit-decoding', metavar='FILE_OR_DIR')
    g.add_argument('--verdict', metavar='FILE_OR_DIR')
    g.add_argument('--render-mod1', metavar='FILE')
    g.add_argument('--selftest', action='store_true')
    ap.add_argument('--png', metavar='OUT.png')
    args = ap.parse_args(argv)
    if args.render_mod1 and not args.png:
        fail('args', '--render-mod1 requires --png OUT.png')
    if args.png and not args.render_mod1:
        fail('args', '--png is only valid with --render-mod1')
    return args
def main(argv=None):
    try:
        args = parse_args(argv)
        if args.inspect:
            return inspect(args.inspect)
        if args.fit_decoding:
            return report(args.fit_decoding, False)
        if args.verdict:
            return report(args.verdict, True)
        if args.render_mod1:
            return render(args.render_mod1, args.png)
        return selftest()
    except DecodeError as exc:
        one_line(exc.step, exc.msg)
        return EXIT
    except SystemExit:
        raise
    except Exception as exc:
        one_line('internal', f'{type(exc).__name__}: {exc}')
        return EXIT
if __name__ == '__main__':
    raise SystemExit(main())
