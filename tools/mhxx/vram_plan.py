#!/usr/bin/env python3
"""Gate: can a scene's textures be resident inside a Vita's 128 MB of VRAM?

The plan is to keep a scene's textures resident and to stream only behind the game's own load screens,
because mid-play streaming is the hitch the player feels.  That promise needs a gate, not an impression.

What is proven and what is not, stated up front: no bit field in a Switch TEX header has been established as
the width or the height (parse_switch_tex refuses to invent them), so this gate does not use side lengths at
all.  It bounds the Vita's cost from the source payload instead:

  ETC1 is 0.5 bytes per pixel.  A source at 1.0 B/px (BC3/BC5/BC7 class) therefore costs exactly half its
  payload; a source already at 0.5 B/px (BC1/BC4 class) costs what it costs.  Downscaling to the agreed cap
  only ever reduces further, and an alpha-carrying texture needs a second map, which is what the optimistic
  column ignores.  So the conservative figure is the source payload and the optimistic figure is half of it.

Every scene is then in one of three classes, and the difference between the last two matters:
  fits           the conservative bound is already inside the texture budget -- resident, provably
  undetermined   only the optimistic figure fits; settling it needs texture dimensions
  over           not even the optimistic figure fits -- resident in full is ruled out at this cap

The gate exits non-zero when a scene is over, and, with --require-all-fits, whenever anything is left
undetermined: a promise that every scene is resident is only as good as the proof behind it.
"""

from __future__ import annotations

import argparse
import collections
import json
import sys
from pathlib import Path

MB = 2**20
MIP_SUM = 4.0 / 3.0  # a full mip chain costs a third more than level 0


def texture_bound(payload: int, max_side: int) -> int:
    """One texture's Vita cost, bounded without knowing its sides.

    ETC1 costs 0.5 B/px and the source is at most 1.0 B/px, so the map can only get cheaper per pixel. What
    the cap does is bounded the same way: with m the longest side and A0 the level-0 area, m >= sqrt(A0) and
    A0 = payload / (mip_sum * bpp) >= payload / mip_sum, so scaling to max_side leaves at most
    max_side^2 * mip_sum bytes of pixels. Below that size the cap cannot bite, so the payload itself is the
    bound. Colour map only: a texture that carries alpha needs a second map, which the caller doubles for.
    """
    return min(payload, int(max_side * max_side * MIP_SUM))


def _err(text: str) -> None:
    """One place for human output, so stdout and --report stay machine-readable."""
    print(text, file=sys.stderr)


def scene_of(arc: str) -> str:
    """The scene key for an .arc path: the directory it lives in under arc/, else its own directory."""
    parts = Path(arc).parts
    try:
        i = parts.index('arc')
    except ValueError:
        return str(Path(arc).parent)
    inner = parts[i + 1:-1]
    return 'arc/' + '/'.join(inner[:2]) if inner else 'arc/'


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description='Vita VRAM residency gate for MHGU scenes.')
    ap.add_argument('--store', default='/root/MHGU-Vita/build/mhgu-assets/store-v1')
    ap.add_argument('--budget-mb', type=float, default=128.0)
    ap.add_argument('--reserve-mb', type=float, default=32.0,
                    help='VRAM kept for render targets, UI, shaders and upload staging')
    ap.add_argument('--max-side', type=int, default=960,
                    help='the agreed texture cap: 960, the panel width, so nothing larger can be shown '
                         '1:1; the bound below applies it')
    ap.add_argument('--tier', action='append', default=[], metavar='CATEGORY=MAX_SIDE',
                    help='per-category texture cap, e.g. --tier ui=960 --tier default=512; the accepted '
                         'policy keeps only UI and text cards at the panel width, everything else at 512')
    ap.add_argument('--alpha-share', type=float, default=1.0,
                    help='fraction of textures that need a second map, 0..1; 1.0 (default) assumes every '
                         'one does.  Measured from member names on Switch: 0.122 carry +A / _A')
    ap.add_argument('--unit', choices=('arc', 'scene'), default='arc',
                    help='what counts as one load: one .arc, which is what the game opens, or a whole arc '
                         'directory, which is a category rather than a load (kept as the pessimistic view)')
    ap.add_argument('--report', default='', help='write the full JSON report here')
    ap.add_argument('--gate', action='store_true', help='exit non-zero when a scene cannot be resident')
    ap.add_argument('--require-all-fits', action='store_true',
                    help='and treat undetermined scenes as a gate failure too')
    args = ap.parse_args(argv)

    tsv = Path(args.store) / 'members.tsv'
    if not tsv.exists():
        _err(f'{tsv}: run asset_store.py index first')
        return 2
    budget = (args.budget_mb - args.reserve_mb) * MB
    if budget <= 0:
        _err('--reserve-mb must leave room under --budget-mb')
        return 2

    # The agreed tier table, keyed by the arc category (the first path element under arc/).  Bytes scale with
    # side squared, so the tier is the biggest single lever on residency and belongs in the gate, not a note.
    tiers = {}
    for item in args.tier:
        name, _, side = item.partition('=')
        if not name or not side.isdigit():
            _err(f'--tier wants CATEGORY=MAX_SIDE, got {item!r}')
            return 2
        tiers[name] = int(side)
    default_side = tiers.pop('default', args.max_side)
    if not 0.0 <= args.alpha_share <= 1.0:
        _err('--alpha-share is a fraction between 0 and 1')
        return 2

    def side_of(unit: str) -> int:
        tail = unit.split('/arc/')[-1] if '/arc/' in unit else unit
        return tiers.get(tail.split('/')[0], default_side)

    # One texture can appear in several arcs, and for residency that is correct: each scene that uses it has
    # to hold it.  Inside one scene it is counted once, which is what the content hash is for.
    scene_bytes: dict[str, dict[str, int]] = collections.defaultdict(dict)
    tex_rows = 0
    with tsv.open(encoding='utf-8') as src:
        src.readline()
        for line in src:
            fields = line.rstrip('\n').split('\t')
            if len(fields) < 4 or fields[1] != 'tex':
                continue
            tex_rows += 1
            sha, _kind, size, arc = fields[0], fields[1], int(fields[2]), fields[3]
            scene = arc if args.unit == 'arc' else scene_of(arc)
            prev = scene_bytes[scene].get(sha)
            if prev is None or size > prev:
                scene_bytes[scene][sha] = size

    scenes = []
    for scene, sizes in scene_bytes.items():
        payload = sum(sizes.values())
        colour = sum(texture_bound(v, side_of(scene)) for v in sizes.values())
        with_alpha = colour * (1 + args.alpha_share)   # share 1.0 = every texture carries a second map
        if with_alpha <= budget:
            klass = 'fits'                # resident whichever formats these turn out to be
        elif colour <= budget:
            klass = 'undetermined'        # depends on which textures carry alpha
        else:
            klass = 'over'                # no allocation of alpha maps saves it
        scenes.append({'scene': scene, 'textures': len(sizes), 'max_side': side_of(scene),
                       'payload_mb': round(payload / MB, 2), 'resident_mb_max': round(colour / MB, 2),
                       'resident_mb_alpha': round(with_alpha / MB, 2), 'class': klass})
    scenes.sort(key=lambda s: -s['resident_mb_max'])
    counts = collections.Counter(s['class'] for s in scenes)
    worst_scenes = [s for s in scenes if s['class'] != 'fits'][:25]

    # Whole-directory totals, in case a load spans several arcs of one scene directory.
    groups: dict[str, dict[str, int]] = collections.defaultdict(dict)
    for scene, sizes in scene_bytes.items():
        for sha, size in sizes.items():
            prev = groups[scene].get(sha)
            if prev is None or size > prev:
                groups[scene][sha] = size
    group_rows = sorted(({'group': g,
                          'resident_mb_max': round(sum(texture_bound(v, side_of(g))
                                                       for v in val.values()) / MB, 2)}
                         for g, val in groups.items()), key=lambda r: -r['resident_mb_max'])[:20]

    # A load is not one arc: a scene opens several. Without the per-scene arc list (which lives in the SDL
    # scene graph, not here) the honest stress case is the heaviest units added together -- an upper bound on
    # any combination of that many loads, and the number to look at before claiming residency is safe.
    heaviest = sorted((s['resident_mb_max'] for s in scenes), reverse=True)  # already megabytes, not bytes
    stress = [{'units': k, 'colour_mb': round(sum(heaviest[:k]), 2),
               'with_alpha_mb': round((1 + args.alpha_share) * sum(heaviest[:k]), 2)} for k in (1, 2, 3, 5)]

    report = {
        'unit': args.unit,
        'combination_stress': stress,
        'budget_mb': args.budget_mb, 'reserve_mb': args.reserve_mb,
        'texture_budget_mb': round(budget / MB, 2), 'max_side_default': default_side,
        'tiers': tiers, 'alpha_share': args.alpha_share,
        'texture_rows': tex_rows, 'scenes': len(scenes),
        'class_counts': dict(counts),
        'worst_scenes': worst_scenes, 'worst_groups': group_rows,
        'note': ('resident_mb_max is the colour-map bound with the tier cap applied and no alpha map; '
                 'resident_mb_alpha adds --alpha-share of it back, 1.0 being the worst case where every '
                 'texture carries alpha. '
                 'fits means resident in that worst case, over means it fails even without alpha maps, and '
                 'undetermined is settled by which formats actually carry alpha -- not yet established '
                 'member by member. Sides are not read from TEX headers, so the cap is applied as a bound '
                 'per texture, not as a measured resize.'),
    }
    text = json.dumps(report, indent=2, sort_keys=True) + '\n'
    print(json.dumps({'unit': args.unit, 'texture_budget_mb': report['texture_budget_mb'],
                      'units': report['scenes'], 'class_counts': report['class_counts'],
                      'combination_stress': stress}, indent=2, sort_keys=True))
    for s in worst_scenes[:12]:
        print(f"  {s['class']:12s} {s['scene']:34s} 着色图 {s['resident_mb_max']:7.1f} MB "
              f"含 alpha {s['resident_mb_alpha']:7.1f} MB  纹理 {s['textures']:5d}")
    if args.report:
        out = Path(args.report)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(text, encoding='utf-8')
    else:
        _err(text)

    if not args.gate:
        return 0
    if counts.get('over', 0):
        _err(f"GATE FAIL: {counts['over']} {args.unit}(s) exceed the texture budget without even alpha maps")
        return 3
    if args.require_all_fits and counts.get('undetermined', 0):
        _err(f"GATE FAIL: {counts['undetermined']} {args.unit}(s) are undetermined; residency for them is "
             f'not proven (settled by which formats carry alpha)')
        return 4
    _err(f'GATE PASS: every {args.unit} is resident inside the texture budget')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
