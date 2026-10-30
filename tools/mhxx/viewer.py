"""Offline MHXX 3DS resource viewer.

Usage:
  python3 viewer.py info   references/.../119.arc
  python3 viewer.py tex    references/.../119.arc /tmp/out
  python3 viewer.py render references/.../119.arc /tmp/out --yaw 30,90
  python3 viewer.py render references/.../em001_00.arc /tmp/out --all

The renderer is a dependency-free software rasterizer: it consumes the parsed
MOD vertex/index buffers, samples the TEX members bound through MRL section 1,
and writes PNG + a JSON report. It is evidence for P1B (resource visibility),
not a claim about the original PICA pipeline or PSV performance.
"""
from __future__ import annotations

import argparse
import json
import math
import re
import time
from dataclasses import dataclass
from pathlib import Path

import arc as arcmod
import mod as modmod
import mrl as mrlmod
import png
import tex as texmod


@dataclass
class Part:
    name: str
    positions: list[tuple[float, float, float]]
    uvs: list[tuple[float, float]]
    normals: list[tuple[float, float, float]]
    triangles: list[tuple[int, int, int]]
    material: str
    texture_name: str | None
    texture: texmod.Tex | None
    rgba: bytes | None


def load_members(path: str | Path) -> tuple[arcmod.Arc, list[tuple[arcmod.ArcEntry, bytes]]]:
    arc = arcmod.Arc(path)
    return arc, list(arc.iter_members())


def _basename(path: str) -> str:
    return path.replace('/', '\\').rsplit('\\', 1)[-1]


def _safe_material_color(name: str) -> tuple[int, int, int]:
    h = 2166136261
    for ch in name.encode('utf-8'):
        h = ((h ^ ch) * 16777619) & 0xffffffff
    return (70 + (h & 0x7f), 70 + ((h >> 8) & 0x7f), 70 + ((h >> 16) & 0x7f))


def bind_textures(materials: list[str], mrl: mrlmod.Mrl | None,
                  tex_by_base: dict[str, texmod.Tex]) -> list[str | None]:
    paths = mrl.texture_paths if mrl else []
    tex_paths = [p for p in paths if _basename(p) in tex_by_base]
    envs = [p for p in tex_paths if 'env' in _basename(p).lower()]
    diffs = [p for p in tex_paths if p not in envs]
    result: list[str | None] = []
    env_used = 0
    for material in materials:
        low = material.lower()
        pick: str | None = None
        if 'env' in low and envs:
            digits = re.findall(r'\d+', low)
            idx = int(digits[-1]) - 1 if digits else env_used
            pick = envs[min(max(idx, 0), len(envs) - 1)]
            env_used += 1
        elif diffs:
            pick = diffs[0]
        elif tex_paths:
            pick = tex_paths[0]
        result.append(_basename(pick) if pick else None)
    return result


def _smooth_normals(positions: list[tuple[float, float, float]],
                    triangles: list[tuple[int, int, int]]) -> list[tuple[float, float, float]]:
    acc = [[0.0, 0.0, 0.0] for _ in positions]
    for ia, ib, ic in triangles:
        ax, ay, az = positions[ia]
        bx, by, bz = positions[ib]
        cx, cy, cz = positions[ic]
        ux, uy, uz = bx - ax, by - ay, bz - az
        vx, vy, vz = cx - ax, cy - ay, cz - az
        nx, ny, nz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
        for i in (ia, ib, ic):
            acc[i][0] += nx
            acc[i][1] += ny
            acc[i][2] += nz
    out = []
    for nx, ny, nz in acc:
        ln = math.sqrt(nx * nx + ny * ny + nz * nz)
        if ln < 1e-9:
            out.append((0.0, 0.0, 1.0))
        else:
            out.append((nx / ln, ny / ln, nz / ln))
    return out


def _pick_mrl(mod_name: str, mesh: modmod.Mod,
              mrls: list[mrlmod.Mrl]) -> mrlmod.Mrl | None:
    candidates = [m for m in mrls if m.count2 == mesh.material_count]
    exact = [m for m in candidates if m.name == mod_name]
    if exact:
        return exact[0]
    directory = mod_name.rsplit('\\', 1)[0]
    same_dir = [m for m in candidates if m.name.rsplit('\\', 1)[0] == directory]
    if same_dir:
        return max(same_dir, key=lambda m: m.count1)
    if candidates:
        return max(candidates, key=lambda m: m.count1)
    return mrls[0] if mrls else None


def build_parts(mods: list[tuple[str, modmod.Mod]], mrls: list[mrlmod.Mrl],
                tex_by_base: dict[str, texmod.Tex], textures: dict[str, texmod.Tex],
                decode_cache: dict[str, bytes]) -> list[Part]:
    parts: list[Part] = []
    for mod_name, mesh in mods:
        mrl = _pick_mrl(mod_name, mesh, mrls)
        bindings = bind_textures(mesh.materials, mrl, tex_by_base)
        for prim in mesh.primitives:
            if not prim.triangles:
                continue
            material = (mesh.materials[prim.material_id]
                        if prim.material_id < len(mesh.materials) else f'mat{prim.material_id}')
            tex_name = bindings[prim.material_id] if prim.material_id < len(bindings) else None
            tex = textures.get(tex_name) if tex_name else None
            rgba = None
            if tex is not None and tex_name is not None:
                if tex_name not in decode_cache:
                    decode_cache[tex_name] = tex.decode_rgba()
                rgba = decode_cache[tex_name]
            parts.append(Part(
                name=f'{mod_name}:{prim.index}', positions=prim.positions,
                uvs=prim.uvs, normals=_smooth_normals(prim.positions, prim.triangles),
                triangles=prim.triangles, material=material,
                texture_name=tex_name, texture=tex, rgba=rgba))
    return parts


def _rotate(x: float, y: float, z: float, yaw: float, pitch: float):
    cy, sy = math.cos(yaw), math.sin(yaw)
    x, z = cy * x + sy * z, -sy * x + cy * z
    cp, sp = math.cos(pitch), math.sin(pitch)
    y, z = cp * y - sp * z, sp * y + cp * z
    return x, y, z


def render(parts: list[Part], width: int, height: int, yaw_deg: float,
           pitch_deg: float, ss: int = 1, fov_deg: float = 35.0) -> tuple[bytes, dict]:
    t0 = time.time()
    yaw = math.radians(yaw_deg)
    pitch = math.radians(pitch_deg)
    lo = [float('inf')] * 3
    hi = [float('-inf')] * 3
    for part in parts:
        for p in part.positions:
            for i in range(3):
                lo[i] = min(lo[i], p[i])
                hi[i] = max(hi[i], p[i])
    center = tuple((lo[i] + hi[i]) * 0.5 for i in range(3))
    radius = 0.5 * math.sqrt(sum((hi[i] - lo[i]) ** 2 for i in range(3)))
    if radius < 1e-6:
        radius = 1.0
    dist = 2.6 * radius
    W, H = width * ss, height * ss
    focal = 0.5 * H / math.tan(math.radians(fov_deg) * 0.5)
    rgb = bytearray(W * H * 3)
    for y in range(H):
        shade = 18 + int(26 * y / max(1, H - 1))
        row = bytearray((shade, shade + 6, shade + 14)) * W
        rgb[y * W * 3:(y + 1) * W * 3] = row
    zbuf = [float('inf')] * (W * H)
    light = (-0.45, 0.75, -0.58)
    ln = math.sqrt(sum(v * v for v in light))
    light = tuple(v / ln for v in light)
    drawn = 0
    total = 0

    for part in parts:
        sx, sy, depth, nrm, uv = [], [], [], [], []
        for p, n, t in zip(part.positions, part.normals, part.uvs, strict=True):
            x, y, z = _rotate(p[0] - center[0], p[1] - center[1], p[2] - center[2],
                              yaw, pitch)
            d = z + dist
            depth.append(d)
            if d < 0.05:
                sx.append(0.0)
                sy.append(0.0)
            else:
                sx.append(W * 0.5 + focal * x / d)
                sy.append(H * 0.5 - focal * y / d)
            xn, yn, zn = _rotate(n[0], n[1], n[2], yaw, pitch)
            nrm.append((xn, yn, zn))
            uv.append(t)
        tex = part.texture
        tw = tex.width if tex else 0
        th = tex.height if tex else 0
        rgba = part.rgba
        base = _safe_material_color(part.material)
        for tri in part.triangles:
            total += 1
            ia, ib, ic = tri
            x0, y0, d0 = sx[ia], sy[ia], depth[ia]
            x1, y1, d1 = sx[ib], sy[ib], depth[ib]
            x2, y2, d2 = sx[ic], sy[ic], depth[ic]
            if d0 < 0.05 or d1 < 0.05 or d2 < 0.05:
                continue
            area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)
            if abs(area) < 1e-7:
                continue
            inv_area = 1.0 / area
            minx = max(0, int(min(x0, x1, x2)))
            maxx = min(W - 1, int(max(x0, x1, x2)) + 1)
            miny = max(0, int(min(y0, y1, y2)))
            maxy = min(H - 1, int(max(y0, y1, y2)) + 1)
            if minx > maxx or miny > maxy:
                continue
            u0, v0 = uv[ia]
            u1, v1 = uv[ib]
            u2, v2 = uv[ic]
            n0, n1, n2 = nrm[ia], nrm[ib], nrm[ic]
            iz0, iz1, iz2 = 1.0 / d0, 1.0 / d1, 1.0 / d2
            drew = False
            for py in range(miny, maxy + 1):
                fy = py + 0.5
                for px in range(minx, maxx + 1):
                    fx = px + 0.5
                    w0 = ((x1 - fx) * (y2 - fy) - (x2 - fx) * (y1 - fy)) * inv_area
                    if w0 < 0.0:
                        continue
                    w1 = ((x2 - fx) * (y0 - fy) - (x0 - fx) * (y2 - fy)) * inv_area
                    if w1 < 0.0:
                        continue
                    w2 = 1.0 - w0 - w1
                    if w2 < 0.0:
                        continue
                    iz = w0 * iz0 + w1 * iz1 + w2 * iz2
                    z = 1.0 / iz
                    o = py * W + px
                    if z >= zbuf[o]:
                        continue
                    nx = w0 * n0[0] + w1 * n1[0] + w2 * n2[0]
                    ny = w0 * n0[1] + w1 * n1[1] + w2 * n2[1]
                    nz = w0 * n0[2] + w1 * n1[2] + w2 * n2[2]
                    nl = math.sqrt(nx * nx + ny * ny + nz * nz)
                    if nl > 1e-9:
                        nx, ny, nz = nx / nl, ny / nl, nz / nl
                    diffuse = abs(nx * light[0] + ny * light[1] + nz * light[2])
                    intensity = 0.32 + 0.78 * diffuse
                    if rgba is not None and tw and th:
                        tu = (w0 * u0 * iz0 + w1 * u1 * iz1 + w2 * u2 * iz2) / iz
                        tv = (w0 * v0 * iz0 + w1 * v1 * iz1 + w2 * v2 * iz2) / iz
                        tx = int((tu - math.floor(tu)) * tw)
                        ty = int((tv - math.floor(tv)) * th)
                        tx = 0 if tx < 0 else (tw - 1 if tx >= tw else tx)
                        ty = 0 if ty < 0 else (th - 1 if ty >= th else ty)
                        to = (ty * tw + tx) * 4
                        cr, cg, cb = rgba[to], rgba[to + 1], rgba[to + 2]
                        spec = 0.0
                    else:
                        cr, cg, cb = base
                        spec = 0.0
                    if spec > 0.0:
                        cr = min(255, int(cr * intensity + 255 * spec))
                        cg = min(255, int(cg * intensity + 255 * spec))
                        cb = min(255, int(cb * intensity + 255 * spec))
                    else:
                        cr = min(255, int(cr * intensity))
                        cg = min(255, int(cg * intensity))
                        cb = min(255, int(cb * intensity))
                    zbuf[o] = z
                    ro = o * 3
                    rgb[ro] = cr
                    rgb[ro + 1] = cg
                    rgb[ro + 2] = cb
                    drew = True
            if drew:
                drawn += 1

    # downsample and add alpha
    out = bytearray(width * height * 4)
    for y in range(height):
        for x in range(width):
            r = g = b = 0
            for dy in range(ss):
                base_idx = ((y * ss + dy) * W + x * ss) * 3
                for dx in range(ss):
                    o = base_idx + dx * 3
                    r += rgb[o]
                    g += rgb[o + 1]
                    b += rgb[o + 2]
            n = ss * ss
            o = (y * width + x) * 4
            out[o:o + 4] = bytes((r // n, g // n, b // n, 255))
    stats = {
        'width': width, 'height': height, 'ss': ss,
        'yaw_deg': yaw_deg, 'pitch_deg': pitch_deg,
        'triangles_total': total, 'triangles_drawn': drawn,
        'center': [round(v, 4) for v in center],
        'radius': round(radius, 4),
        'textures': sorted({p.texture_name for p in parts if p.texture_name}),
        'parts': len(parts),
        'ms': round((time.time() - t0) * 1000.0, 1),
    }
    return bytes(out), stats


def _select_mods(members, args) -> list[tuple[str, modmod.Mod]]:
    mods = []
    for entry, data in members:
        if data[:4] != b'MOD\0':
            continue
        name = entry.name
        if args.member and not any(s.lower() in name.lower() for s in args.member):
            continue
        try:
            mods.append((name, modmod.parse_mod(data, name)))
        except modmod.ModError as exc:
            print(f'skip MOD {name}: {exc}')
    if not mods:
        raise SystemExit('no matching MOD member')
    if not args.member and not args.all:
        mods.sort(key=lambda item: item[1].triangle_count, reverse=True)
        mods = mods[:1]
    return mods


def _load_textures(members) -> dict[str, texmod.Tex]:
    tex_by_base: dict[str, texmod.Tex] = {}
    for entry, data in members:
        if data[:4] != b'TEX\0':
            continue
        try:
            tex = texmod.parse_tex(data, entry.name)
        except texmod.TexError as exc:
            print(f'skip TEX {entry.name}: {exc}')
            continue
        tex_by_base.setdefault(_basename(entry.name), tex)
    return tex_by_base


def _load_mrls(members) -> list[mrlmod.Mrl]:
    out = []
    for entry, data in members:
        if data[:4] != b'MRL\0':
            continue
        try:
            out.append(mrlmod.parse_mrl(data, entry.name))
        except mrlmod.MrlError as exc:
            print(f'skip MRL {entry.name}: {exc}')
    return out


def cmd_info(args) -> int:
    arc, members = load_members(args.arc)
    print(f'{args.arc}: {len(arc.entries)} members')
    counts: dict[str, int] = {}
    for entry, data in members:
        magic = data[:4].decode('latin-1') if len(data) >= 4 else ''
        counts[magic] = counts.get(magic, 0) + 1
        if magic in ('MOD\0', 'MRL\0', 'LMT\0'):
            print(f'  {magic[:3]} {entry.declared_size:9d} {entry.name}')
    print('magic counts:', dict(sorted(counts.items(), key=lambda kv: -kv[1])))
    for name, mesh in _select_mods(members, args):
        lo, hi = mesh.bounds()
        print(f'MOD {name}: {mesh.vertex_count} verts {mesh.triangle_count} tris '
              f'{len(mesh.primitives)} prims materials={mesh.materials}')
        print(f'  bounds {[round(v, 2) for v in lo]} .. {[round(v, 2) for v in hi]}')
    return 0


def cmd_tex(args) -> int:
    _, members = load_members(args.arc)
    outdir = Path(args.outdir)
    outdir.mkdir(parents=True, exist_ok=True)
    records = []
    for entry, data in members:
        if data[:4] != b'TEX\0':
            continue
        try:
            tex = texmod.parse_tex(data, entry.name)
            t0 = time.time()
            rgba = tex.decode_rgba()
            ms = (time.time() - t0) * 1000.0
            target = outdir / (_basename(entry.name) + '.png')
            png.write_rgba(target, tex.width, tex.height, rgba)
            rec = {'member': entry.name, 'png': str(target), 'width': tex.width,
                   'height': tex.height, 'format': tex.format_name,
                   'mips': tex.mip_count, 'ms': round(ms, 2)}
            records.append(rec)
            print(f'{entry.name}: {tex.width}x{tex.height} {tex.format_name} -> {target}')
        except texmod.TexError as exc:
            records.append({'member': entry.name, 'error': str(exc)})
            print(f'{entry.name}: ERROR {exc}')
    report = outdir / 'tex-report.json'
    report.write_text(json.dumps(records, indent=2) + '\n')
    print(f'wrote {report}')
    return 0


def cmd_deps(args) -> int:
    _, members = load_members(args.arc)
    tex_bases = {_basename(e.name) for e, d in members if d[:4] == b'TEX\0'}
    rows = []
    for mrl in _load_mrls(members):
        for path in mrl.texture_paths:
            base = _basename(path)
            rows.append({'mrl': mrl.name, 'path': path, 'basename': base,
                         'present_in_arc': base in tex_bases})
            print(f'{"OK " if base in tex_bases else "MISS"} {mrl.name} -> {path}')
    missing = [r for r in rows if not r['present_in_arc']]
    print(f'{len(rows)} texture references, {len(missing)} missing from this ARC')
    if args.out:
        Path(args.out).write_text(json.dumps(rows, indent=2) + '\n')
    return 0


def cmd_render(args) -> int:
    _, members = load_members(args.arc)
    mods = _select_mods(members, args)
    tex_by_base = _load_textures(members)
    mrls = _load_mrls(members)
    cache: dict[str, bytes] = {}
    parts = build_parts(mods, mrls, tex_by_base, tex_by_base, cache)
    if not parts:
        raise SystemExit('no renderable primitives')
    outdir = Path(args.outdir)
    outdir.mkdir(parents=True, exist_ok=True)
    yaws = [float(v) for v in args.yaw.split(',')]
    report = {'arc': str(args.arc), 'mods': [name for name, _ in mods],
              'materials': sorted({p.material for p in parts}),
              'textures': sorted({p.texture_name for p in parts if p.texture_name}),
              'views': []}
    for yaw in yaws:
        rgba, stats = render(parts, args.width, args.height, yaw, args.pitch, args.ss)
        target = outdir / f'view_yaw{int(yaw):03d}_pitch{int(args.pitch):03d}.png'
        png.write_rgba(target, args.width, args.height, rgba)
        stats['png'] = str(target)
        report['views'].append(stats)
        print(f'yaw={yaw:g} pitch={args.pitch:g}: {stats["triangles_drawn"]}/'
              f'{stats["triangles_total"]} tris, {stats["ms"]} ms -> {target}')
    (outdir / 'render-report.json').write_text(json.dumps(report, indent=2) + '\n')
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description='MHXX 3DS resource viewer')
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('info')
    p.add_argument('arc')
    p.add_argument('--member', action='append', default=[])
    p.add_argument('--all', action='store_true')
    p.set_defaults(func=cmd_info)
    p = sub.add_parser('tex')
    p.add_argument('arc')
    p.add_argument('outdir')
    p.set_defaults(func=cmd_tex)
    p = sub.add_parser('deps')
    p.add_argument('arc')
    p.add_argument('--out', default='')
    p.set_defaults(func=cmd_deps)
    p = sub.add_parser('render')
    p.add_argument('arc')
    p.add_argument('outdir')
    p.add_argument('--member', action='append', default=[])
    p.add_argument('--all', action='store_true')
    p.add_argument('--yaw', default='30,90')
    p.add_argument('--pitch', type=float, default=18.0)
    p.add_argument('--width', type=int, default=900)
    p.add_argument('--height', type=int, default=700)
    p.add_argument('--ss', type=int, default=1)
    p.set_defaults(func=cmd_render)
    args = ap.parse_args(argv)
    return args.func(args)


if __name__ == '__main__':
    raise SystemExit(main(__import__('sys').argv[1:]))
