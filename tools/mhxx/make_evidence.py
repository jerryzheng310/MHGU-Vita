#!/usr/bin/env python3
"""Generate the P1B resource-viewer evidence bundle.

Writes docs/evidence/viewer-2026-10-27/:
  * TEX -> PNG for the golden samples
  * software-rendered MOD views (weapon, monster, monster tail, stage chunk)
  * tex-summary.json / mod-summary.json / lmt-summary.json / render-summary.json
  * README.md with the verification level and known limits

The renders are evidence that the parsed geometry and texture bindings produce
recognisable resources; they are not a PICA reproduction and not a PSV result.
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
from types import SimpleNamespace

import arc as arcmod
import lmt as lmtmod
import mod as modmod
import png
import viewer

PROJECT = Path(__file__).resolve().parents[2]
ROMFS = PROJECT / 'references/repacks/3ds_pack/romfs'
OUT = PROJECT / 'docs/evidence/viewer-2026-10-27'

SELECT_TEX = {
    'arc/weapon/w07/119.arc': [
        'weapon\\w07\\swo119\\swo119_BM',
        'weapon\\common\\env_w033_BM',
        'weapon\\common\\env_w028_BM',
        'weapon\\common\\env_w025_BM',
    ],
    'arc/enemy/em001_00.arc': [
        'enemy\\em001\\em001_00\\mod\\em001_00_BM',
        'enemy\\em001\\em001_00\\mod\\em001_00_NM_MIRROR',
    ],
    'arc/stage/m11d/m11d.arc': [
        'stage\\m11d\\m11a02d\\m11a02d-su00_BM',
        'stage\\m11d\\m11a04d\\m11a04d-rock04_BM',
        'stage\\m11d\\m11a07d\\m11a07d-k01\\m11a07d-rock31_BM',
    ],
}


def _members(rel: str):
    arc = arcmod.Arc(ROMFS / rel)
    return list(arc.iter_members())


def _mods(members, member=None, all_mods=False):
    args = SimpleNamespace(member=[member] if member else [], all=all_mods)
    return viewer._select_mods(members, args)


def _bounds(mod: modmod.Mod):
    lo, hi = mod.bounds()
    return [round(v, 4) for v in lo], [round(v, 4) for v in hi]


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    tex_rows = []
    mod_rows = []
    lmt_rows = []
    renders = []

    for rel, wanted in SELECT_TEX.items():
        members = _members(rel)
        texs = viewer._load_textures(members)
        for name in wanted:
            tex = texs.get(viewer._basename(name))
            if tex is None:
                tex_rows.append({'arc': rel, 'member': name, 'error': 'missing'})
                continue
            rgba = tex.decode_rgba()
            target = OUT / (viewer._basename(name) + '.png')
            png.write_rgba(target, tex.width, tex.height, rgba)
            tex_rows.append({
                'arc': rel, 'member': name, 'png': target.name,
                'width': tex.width, 'height': tex.height,
                'format': tex.format_name, 'mips': tex.mip_count,
                'bytes': target.stat().st_size,
                'rgba_sha256': hashlib.sha256(rgba).hexdigest(),
            })
            print(f'TEX {name} -> {target.name}')

    # MOD summaries + render views
    views = [
        ('arc/weapon/w07/119.arc', None, False, [30, 90], 18, 'weapon'),
        ('arc/enemy/em001_00.arc', None, False, [25, 95], 18, 'em001'),
        ('arc/enemy/em001_00.arc', 'tail', False, [25], 18, 'em001_tail'),
        ('arc/stage/m11d/m11d.arc', 'm11a02d-k01', False, [25], 20, 'm11d_chunk'),
    ]
    for rel, member, all_mods, yaws, pitch, label in views:
        members = _members(rel)
        mods = _mods(members, member=member, all_mods=all_mods)
        texs = viewer._load_textures(members)
        mrls = viewer._load_mrls(members)
        for name, mesh in mods:
            lo, hi = _bounds(mesh)
            mrl = viewer._pick_mrl(name, mesh, mrls)
            bindings = viewer.bind_textures(mesh.materials, mrl, texs)
            mod_rows.append({
                'arc': rel, 'member': name,
                'vertices': mesh.vertex_count, 'triangles': mesh.triangle_count,
                'primitives': len(mesh.primitives), 'materials': mesh.materials,
                'mrl': mrl.name if mrl else None, 'texture_bindings': bindings,
                'bounds_min': lo, 'bounds_max': hi,
                'header_total_vertices': mesh.total_vertex_count,
                'header_total_indices': mesh.total_index_count,
                'header_total_polygons': mesh.total_polygon_count,
                'unknown': mesh.unknown,
            })
        parts = viewer.build_parts(mods, mrls, texs, texs, {})
        for yaw in yaws:
            rgba, stats = viewer.render(parts, 900, 700, yaw, pitch)
            target = OUT / f'render_{label}_yaw{yaw:03d}.png'
            png.write_rgba(target, 900, 700, rgba)
            stats['png'] = target.name
            stats['label'] = label
            stats['mods'] = [name for name, _ in mods]
            renders.append(stats)
            print(f'RENDER {label} yaw={yaw}: {stats["triangles_drawn"]}/'
                  f'{stats["triangles_total"]} tris -> {target.name}')

    # MRL texture dependencies: which paths resolve inside the same ARC
    deps_rows = []
    for rel in SELECT_TEX:
        members = _members(rel)
        present = set(viewer._load_textures(members))
        for mrl in viewer._load_mrls(members):
            for path in mrl.texture_paths:
                base = viewer._basename(path)
                deps_rows.append({'arc': rel, 'mrl': mrl.name, 'path': path,
                                  'basename': base, 'present_in_arc': base in present})

    # LMT inventory (enemy motion container only; no track decode)
    members = _members('arc/enemy/em001_00.arc')
    for entry, data in members:
        if data[:4] != b'LMT\0':
            continue
        lmt = lmtmod.parse_lmt(data, entry.name)
        lmt_rows.append({
            'member': entry.name, 'bytes': len(data), 'version': lmt.version,
            'unknown': lmt.unknown, 'first_record': lmt.first_record,
            'records': len(lmt.records), 'last_record_end': lmt.last_record_end,
            'status': 'container_only; track/keyframe encoding not decoded',
        })

    for name, rows in (('tex-summary.json', tex_rows),
                       ('mod-summary.json', mod_rows),
                       ('lmt-summary.json', lmt_rows),
                       ('render-summary.json', renders),
                       ('deps-summary.json', deps_rows)):
        (OUT / name).write_text(json.dumps(rows, indent=2) + '\n')
        print(f'wrote {name} ({len(rows)} rows)')

    readme = f"""# P1B resource viewer evidence (2026-10-27)

Inputs are read-only samples under `references/repacks/3ds_pack/romfs/`.
Generated by `tools/mhxx/make_evidence.py`; parser checks are in
`tools/mhxx/selftest.py` and `docs/evidence/resource-selftest.json`.

Scope: this is a **static viewer prototype**, not an acceptance record for TEX/MOD/MRL
semantics. `resource-selftest.json` reports 52 checks / 52 passed for the run dated
2026-10-27; that is a regression snapshot from that run (its P0 checks read manifest
flags instead of recomputing output hashes), not a fresh full re-run and not an
independent correctness proof.

## What is verified

- ARC0: all 12,255 archives / 211,943 entries / 271 type hashes / flags=2. Extraction
  is bounded (default 32 MiB cap on declared/compressed lengths, truncated streams and
  trailing bytes rejected) and names every member `<path>.<8-hex type hash>` with a
  disambiguating suffix on collisions; `test_arc.py` 17/17 passes — see
  `docs/evidence/arc-safety-test.txt`.
- TEX: MT Framework 3DS header, mip table, ETC1/ETC1A4 + 4444/1555/8888/565/L8/LA8
  decode, PICA deblock. {len([r for r in tex_rows if 'png' in r])} sample textures
  written as PNG; the golden RGBA hashes in selftest are regression values produced
  by this same decoder (no independent reference decoder, no PICA output capture).
- MOD: header, primitives, 28-byte vertex stride, u16 triangle strips with
  0xFFFF restart, materials. Triangle counts are strip candidates **including
  degenerate ones** (`mod.py` does not filter them): weapon (735 v / 1,419 candidates),
  em001 (6,877 v / 14,076 candidates), em001 tail, stage chunk all render. Measured
  non-degenerate counts match the header `totalPolygonCount` exactly: weapon `ken119`
  854 (565 degenerate), `em001_00` 6,194 (7,882 degenerate). Tail and stage were not
  split and are still recorded as counts including degenerate candidates.
- MRL: header + section 1 resource paths; material -> diffuse texture binding is
  a documented heuristic (section 2 inner layout not recovered).
- MRL dependencies: 119 and em001 resolve every referenced TEX inside the same
  ARC; m11d.arc references `system\\texture\\DefaultCube_CM`, which is not in
  this ARC (external dependency, not loaded).
- LMT: container inventory only (6 files). The record counts 30/26/18/26/17/1 are a
  heuristic inferred by probing for an arithmetic progression of 0x40 offsets; they are
  NOT a recovered record-table specification and NOT an animation pass.
  Track/keyframe playback is NOT done.

## What is not verified

- No original PICA shader/state, lighting, skinning, normal mapping or animation,
  and no real material parameters.
- Stage chunks render individually; merging all 14 MODs raw is invalid because
  per-chunk placement/joint transforms are not applied.
- MRL section 2 material records and LMT animation tracks remain unknown.
- No PSV device run, no game execution, no frame-time claim.
- No independent reference implementation was compared against these parses; the
  evidence supports "geometry and textures map to real assets", not semantic parity
  with the original game (animation and real material parameters are absent).

Visual review: weapon looks like a blade with handle; em001 shows a flying
wyvern with textured wings; the tail and one stage rock chunk render coherently.
"""
    (OUT / 'README.md').write_text(readme)
    print(f'wrote {OUT / "README.md"}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
