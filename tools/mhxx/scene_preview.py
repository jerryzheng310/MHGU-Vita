#!/usr/bin/env python3
"""Draw what the Vita would draw, on the host, from the same numbers.

Why this exists: four device rounds were spent guessing whether the skeleton
looked wrong because of the pose math, the pivot table or the camera, and each
round cost an install and a log.  Everything needed to answer that is in the
pack -- vertex positions, the pivot table, the parent list, mesh 0's model
matrix -- so the picture can be rendered here, at 960x544, through the very same
view / projection / model chain the renderer uses (gs_camera_orbit,
gs_mat_perspective with the y flip, gs_mvp).

It draws two layers:
  * mesh 0's vertices as a dim point cloud (the dragon's silhouette),
  * the bone segments as bright lines, exactly the endpoints gs_skin_pose writes
    at t=0 (rest pose), with the segments the renderer would skip marked
    separately.

Output is a PNG (no third-party modules: zlib + struct only) so the result can
be looked at instead of argued about.

Usage:
  python3 tools/mhxx/scene_preview.py --out build/vita-preview/skeleton.png
"""
import argparse
import math
import re
import struct
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / 'src/platform/vita/scene_pack_data.h'
PACK = ROOT / 'build/vita-ubc-scene/pack-v1/pack.bin'
GS_W = 960
GS_H = 544
GS_ORBIT_RADIUS = 1.10
GS_NODES_PARENT = 255
GS_BONE_MIN_LEN2 = 0.0025  # must match gxm_scene.c


def header_text() -> str:
    return HEADER.read_text()


def parse_mesh0(text: str):
    """The first GxmSceneMesh record: 6 ints, centre[3], pad, model[16]."""
    start = text.index('scene_pack_meshes[')
    open_at = text.index('{', text.index('=', start))
    depth = 0
    record = ''
    for i in range(open_at, len(text)):
        if text[i] == '{':
            depth += 1
        elif text[i] == '}':
            depth -= 1
            if depth == 0:
                record = text[open_at + 1:i]
                break
    if not record:
        raise SystemExit('scene_preview: scene_pack_meshes[0] record is unterminated')
    ints = [int(x) for x in re.findall(r'(\d+)u', record)[:5]]
    floats = [float(x.rstrip('fF')) for x in
              re.findall(r'-?\d+\.\d+(?:e[-+]?\d+)?f?', record)]
    vertex_offset, vertex_count = ints[0], ints[1]
    centre = floats[0:3]
    model = floats[4:20]
    return vertex_offset, vertex_count, centre, model


def parse_floats(text: str, pattern: str):
    m = re.search(pattern, text, re.DOTALL)
    if not m:
        raise SystemExit(f'scene_preview: {pattern} not found in the header')
    return [float(x.rstrip('fF')) for x in
            re.findall(r'-?\d+(?:\.\d+)?(?:e[-+]?\d+)?', m.group(1))]


def parse_ints(text: str, pattern: str):
    m = re.search(pattern, text, re.DOTALL)
    if not m:
        raise SystemExit(f'scene_preview: {pattern} not found in the header')
    return [int(x) for x in re.findall(r'\d+', m.group(1))]


def mat_mul(a, b):
    out = [0.0] * 16
    for r in range(4):
        for c in range(4):
            out[r * 4 + c] = sum(a[r * 4 + k] * b[k * 4 + c] for k in range(4))
    return out


def mvp(proj, view, model):
    return mat_mul(proj, mat_mul(view, model))


def apply(m, v):
    return [sum(m[r * 4 + k] * v[k] for k in range(3)) + m[r * 4 + 3] for r in range(3)]


def perspective(fovy_rad, aspect, zn, zf):
    f = 1.0 / math.tan(fovy_rad * 0.5)
    m = [0.0] * 16
    m[0] = f / aspect
    m[5] = f
    m[10] = (zf + zn) / (zn - zf)
    m[11] = (2.0 * zf * zn) / (zn - zf)
    m[14] = -1.0
    return m


def lookat(eye, at, up):
    def sub(a, b):
        return [a[i] - b[i] for i in range(3)]

    def dot(a, b):
        return sum(a[i] * b[i] for i in range(3))

    def cross(a, b):
        return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]

    def norm(a):
        n = math.sqrt(dot(a, a)) or 1.0
        return [x / n for x in a]

    f = norm(sub(at, eye))
    s = norm(cross(f, up))
    u = cross(s, f)
    m = [0.0] * 16
    m[0:3] = s
    m[3] = -dot(s, eye)
    m[4:7] = u
    m[7] = -dot(u, eye)
    m[8] = -f[0]
    m[9] = -f[1]
    m[10] = -f[2]
    m[11] = dot(f, eye)
    m[15] = 1.0
    return m


class Canvas:
    def __init__(self, w, h, bg=(16, 18, 22)):
        self.w = w
        self.h = h
        self.px = bytearray(bytes(bg) * (w * h))

    def plot(self, x, y, colour):
        if 0 <= x < self.w and 0 <= y < self.h:
            i = (y * self.w + x) * 3
            self.px[i:i + 3] = bytes(colour)

    def line(self, x0, y0, x1, y1, colour):
        dx = x1 - x0
        dy = y1 - y0
        n = max(abs(dx), abs(dy), 1)
        for k in range(n + 1):
            self.plot(int(x0 + dx * k / n + 0.5), int(y0 + dy * k / n + 0.5), colour)

    def disc(self, x, y, r, colour):
        for oy in range(-r, r + 1):
            for ox in range(-r, r + 1):
                if ox * ox + oy * oy <= r * r:
                    self.plot(x + ox, y + oy, colour)

    def png(self, path: Path):
        rows = bytearray()
        for y in range(self.h):
            rows.append(0)
            rows += self.px[y * self.w * 3:(y + 1) * self.w * 3]

        def chunk(tag, data):
            return (struct.pack('>I', len(data)) + tag + data +
                    struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF))

        png = b'\x89PNG\r\n\x1a\n'
        png += chunk(b'IHDR', struct.pack('>IIBBBBB', self.w, self.h, 8, 2, 0, 0, 0))
        png += chunk(b'IDAT', zlib.compress(bytes(rows), 9))
        png += chunk(b'IEND', b'')
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(png)


def project(m, v):
    x = m[0] * v[0] + m[1] * v[1] + m[2] * v[2] + m[3]
    y = m[4] * v[0] + m[5] * v[1] + m[6] * v[2] + m[7]
    z = m[8] * v[0] + m[9] * v[1] + m[10] * v[2] + m[11]
    w = m[12] * v[0] + m[13] * v[1] + m[14] * v[2] + m[15]
    if w <= 1e-6:
        return None
    return (x / w, y / w, z / w)


def posed_vertices(text, blob, vertex_offset, vertex_count, piv, parents, t):
    """The renderer's pose, in Python: node frames, skin matrices, weighted sum per vertex.

    Kept identical to gs_skin_pose in gxm_scene.c (angles, phase, weights, residual form), so a
    disagreement between this picture and the device is a real difference and not a re-derivation.
    """
    rows = parse_ints(text, r'scene_pack_skin\[\d+\]\[8\]\s*=\s*\{(.*?)\n\};')
    nodes = len(piv)
    depth = []
    for i in range(nodes):
        pa = parents[i]
        depth.append(0 if pa == GS_NODES_PARENT else depth[pa] + 1)
    pose = [[0.0] * 16 for _ in range(nodes)]
    for i in range(nodes):
        pa = parents[i]
        phase = 0.6 * depth[i] + 0.25 * (i & 7)
        ang = 0.12 * (math.sin(t * 1.7 + phase) - math.sin(phase))
        c, sn = math.cos(ang), math.sin(ang)
        # The node's own frame origin is its pivot RELATIVE to the parent; using the absolute
        # pivot here is exactly the v44 double-count that twisted the skinning (it adds every
        # level's offset twice).  First run of this function did that and reported the rest pose
        # moving 1433 vertices by up to 860 units, which is how the bug looks in data.
        if pa == GS_NODES_PARENT:
            origin = piv[i]
        else:
            origin = [piv[i][k] - piv[pa][k] for k in range(3)]
        local = [c, -sn, 0.0, origin[0],
                 sn, c, 0.0, origin[1],
                 0.0, 0.0, 1.0, origin[2],
                 0.0, 0.0, 0.0, 1.0]
        if pa == GS_NODES_PARENT:
            pose[i] = local
        else:
            pose[i] = mat_mul(pose[pa], local)
    skin = []
    for i in range(nodes):
        pv = piv[i]
        m = [0.0] * 16
        for r in range(3):
            row = pose[i][r * 4:r * 4 + 4]
            m[r * 4 + 0] = row[0]
            m[r * 4 + 1] = row[1]
            m[r * 4 + 2] = row[2]
            m[r * 4 + 3] = row[3] - (row[0] * pv[0] + row[1] * pv[1] + row[2] * pv[2])
        m[15] = 1.0
        skin.append(m)
    verts = struct.unpack_from(f'<{vertex_count * 6:d}f', blob, vertex_offset)
    dst = []
    moved = []
    max_delta = 0.0
    moved_count = 0
    skinned = 0
    for i in range(vertex_count):
        src = list(verts[i * 6:i * 6 + 3])
        row = rows[i * 8:(i + 1) * 8]
        if not any(row[4:8]):
            dst.append(src)
            moved.append(False)
            continue
        skinned += 1
        d = [0.0, 0.0, 0.0]
        for slot in range(4):
            w = row[4 + slot]
            if w == 0:
                continue
            mtx = skin[row[slot]]
            wt = w / 255.0
            for k in range(3):
                d[k] += wt * (sum(mtx[k * 4 + a] * src[a] for a in range(3)) + mtx[k * 4 + 3]
                              - src[k])
        out = [src[k] + d[k] for k in range(3)]
        delta = math.sqrt(sum(x * x for x in d))
        max_delta = max(max_delta, delta)
        if delta > 0.05:
            moved_count += 1
        dst.append(out)
        moved.append(delta > 0.05)
    return dst, {'skinned': skinned, 'moved_count': moved_count, 'max_delta': max_delta,
                 'moved': moved}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', default='build/vita-preview/skeleton.png')
    ap.add_argument('--yaw', type=float, default=0.0)
    ap.add_argument('--pitch', type=float, default=0.35)
    ap.add_argument('--report', action='store_true', help='print the geometry summary only')
    ap.add_argument('--source', choices=('own', 'chain'), default='own',
                    help='pivot table: per-node vertex centroids, or the box-fitted rest chain')
    ap.add_argument('--variant', type=int, default=7,
                    help='axis-sign bitmask for --source chain (bit k negates axis k), 0..7')
    ap.add_argument('--pose', type=float, default=None,
                    help='apply the renderer pose at this time and draw the POSED vertex cloud '
                         '(the binding), instead of the rest cloud')
    args = ap.parse_args()

    text = header_text()
    vertex_offset, vertex_count, centre, model = parse_mesh0(text)
    pivots = parse_floats(text, r'scene_pack_pivots\[\d+\](?:\[\d+\])?\s*=\s*\{(.*?)\n\};')
    parents = parse_ints(text, r'scene_pack_node_parent\[\d+\]\s*=\s*\{(.*?)\};')
    measured = parse_ints(text, r'scene_pack_pivot_measured\[\d+\]\s*=\s*\{(.*?)\};')
    nodes = len(pivots) // 3
    piv = [pivots[i * 3:i * 3 + 3] for i in range(nodes)]

    if args.source == 'chain':
        chain = parse_floats(text, r'scene_pack_chain\[\d+\]\[3\]\s*=\s*\{(.*?)\n\};')
        bbox = parse_floats(text, r'scene_pack_mesh0_bbox\[6\]\s*=\s*\{(.*?)\};')
        c = [chain[i * 3:i * 3 + 3] for i in range(nodes)]
        for k in range(3):
            v = [(-p[k]) if (args.variant >> k) & 1 else p[k] for p in c]
            lo, hi = min(v), max(v)
            span = hi - lo
            mlo, mhi = bbox[k], bbox[3 + k]
            for i in range(nodes):
                piv[i][k] = 0.5 * (mlo + mhi) if span <= 0.0 else \
                    mlo + (v[i] - lo) * ((mhi - mlo) / span)

    blob = PACK.read_bytes()
    verts = struct.unpack_from(f'<{vertex_count * 6:d}f', blob, vertex_offset)

    proj = perspective(45.0 * math.pi / 180.0, GS_W / GS_H, 0.02, 100.0)
    proj[5] = -proj[5]
    eye = [centre[0] + GS_ORBIT_RADIUS * math.cos(args.pitch) * math.sin(args.yaw),
           centre[1] + GS_ORBIT_RADIUS * math.sin(args.pitch),
           centre[2] + GS_ORBIT_RADIUS * math.cos(args.pitch) * math.cos(args.yaw)]
    view = lookat(eye, centre, [0.0, 1.0, 0.0])
    m = mvp(proj, view, model)

    segs = 0
    skipped = 0
    lengths = []
    for i in range(nodes):
        p = parents[i]
        if p == GS_NODES_PARENT:
            continue
        d = [piv[i][k] - piv[p][k] for k in range(3)]
        l2 = sum(x * x for x in d)
        lengths.append(math.sqrt(l2))
        if measured[i] and measured[p] and l2 >= GS_BONE_MIN_LEN2:
            segs += 1
        else:
            skipped += 1
    drawn = [x for x in lengths if x > 0.0]
    drawn.sort()
    lo = [round(min(p[k] for p in piv), 2) for k in range(3)]
    hi = [round(max(p[k] for p in piv), 2) for k in range(3)]
    print(f'nodes {nodes}, pivots bbox {lo} .. {hi}')
    print(f'edge length median {drawn[len(drawn) // 2]:.3f}  '
          f'p90 {drawn[int(len(drawn) * 0.9)]:.3f}  max {drawn[-1]:.3f}')
    print(f'segments the renderer draws: {segs}, skips: {skipped}')
    if args.report:
        return 0

    canvas = Canvas(GS_W, GS_H)
    for i in range(vertex_count):
        v = verts[i * 6:i * 6 + 3]
        p = project(m, v)
        if p is None:
            continue
        canvas.plot(int((p[0] * 0.5 + 0.5) * GS_W), int((1.0 - (p[1] * 0.5 + 0.5)) * GS_H),
                    (58, 62, 70))
    if args.pose is not None:
        dst, stats = posed_vertices(text, blob, vertex_offset, vertex_count, piv, parents,
                                    args.pose)
        canvas = Canvas(GS_W, GS_H)
        for i in range(vertex_count):
            q = project(m, dst[i])
            if q is None:
                continue
            canvas.plot(int((q[0] * 0.5 + 0.5) * GS_W), int((1.0 - (q[1] * 0.5 + 0.5)) * GS_H),
                        (200, 210, 230) if stats['moved'][i] else (70, 74, 84))
        print(f'posed at t={args.pose}: {stats["skinned"]} vertices carry weights, '
              f'{stats["moved_count"]} moved by more than 0.05, max |delta| '
              f'{stats["max_delta"]:.3f} raw units')

    for i in range(nodes):
        p = parents[i]
        if p == GS_NODES_PARENT:
            continue
        a = project(m, piv[p])
        b = project(m, piv[i])
        if a is None or b is None:
            continue
        d = [piv[i][k] - piv[p][k] for k in range(3)]
        ok = measured[i] and measured[p] and sum(x * x for x in d) >= GS_BONE_MIN_LEN2
        colour = (255, 214, 64) if ok else (120, 60, 60)
        canvas.line(int((a[0] * 0.5 + 0.5) * GS_W), int((1.0 - (a[1] * 0.5 + 0.5)) * GS_H),
                    int((b[0] * 0.5 + 0.5) * GS_W), int((1.0 - (b[1] * 0.5 + 0.5)) * GS_H),
                    colour)
    for i in range(nodes):
        q = project(m, piv[i])
        if q is None:
            continue
        canvas.disc(int((q[0] * 0.5 + 0.5) * GS_W), int((1.0 - (q[1] * 0.5 + 0.5)) * GS_H),
                    2, (90, 200, 255) if measured[i] else (150, 90, 200))
    out = Path(args.out)
    canvas.png(out)
    print(f'wrote {out} ({GS_W}x{GS_H})')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
