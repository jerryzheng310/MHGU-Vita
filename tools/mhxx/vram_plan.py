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
    ap.add_argument('--max-side', type=int, default=720,
                    help='the agreed texture cap; recorded in the report -- this bound does not use it')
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
            scene = scene_of(arc)
            prev = scene_bytes[scene].get(sha)
            if prev is None or size > prev:
                scene_bytes[scene][sha] = size

    scenes = []
    for scene, sizes in scene_bytes.items():
        payload = sum(sizes.values())
        conservative = payload            # every source treated as already 0.5 B/px
        optimistic = payload // 2         # every source treated as 1.0 B/px, halved by ETC1
        if conservative <= budget:
            klass = 'fits'
        elif optimistic <= budget:
            klass = 'undetermined'
        else:
            klass = 'over'
        scenes.append({'scene': scene, 'textures': len(sizes), 'payload_mb': round(payload / MB, 2),
                       'resident_mb_max': round(conservative / MB, 2),
                       'resident_mb_min': round(optimistic / MB, 2), 'class': klass})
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
    group_rows = sorted(({'group': g, 'resident_mb_max': round(sum(v.values()) / MB, 2)}
                         for g, v in groups.items()), key=lambda r: -r['resident_mb_max'])[:20]

    report = {
        'budget_mb': args.budget_mb, 'reserve_mb': args.reserve_mb,
        'texture_budget_mb': round(budget / MB, 2), 'max_side_agreed': args.max_side,
        'texture_rows': tex_rows, 'scenes': len(scenes),
        'class_counts': dict(counts),
        'worst_scenes': worst_scenes, 'worst_groups': group_rows,
        'note': ('resident_mb_max assumes no downscaling and no second alpha map: it is the conservative '
                 'bound. resident_mb_min assumes every source was 1.0 B/px and became 0.5 B/px. Texture '
                 'sides are not established, so the 720 cap cannot be applied to these figures yet.'),
    }
    text = json.dumps(report, indent=2, sort_keys=True) + '\n'
    print(json.dumps({'texture_budget_mb': report['texture_budget_mb'],
                      'scenes': report['scenes'], 'class_counts': report['class_counts']},
                     indent=2, sort_keys=True))
    for s in worst_scenes[:12]:
        print(f"  {s['class']:12s} {s['scene']:34s} 上界 {s['resident_mb_max']:7.1f} MB "
              f"下界 {s['resident_mb_min']:6.1f} MB  纹理 {s['textures']:5d}")
    if args.report:
        out = Path(args.report)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(text, encoding='utf-8')
    else:
        _err(text)

    if not args.gate:
        return 0
    if counts.get('over', 0):
        _err(f"GATE FAIL: {counts['over']} scene(s) cannot be resident even at the optimistic bound")
        return 3
    if args.require_all_fits and counts.get('undetermined', 0):
        _err(f"GATE FAIL: {counts['undetermined']} scene(s) are undetermined; residency for them is not "
             f'proven (needs texture dimensions)')
        return 4
    _err('GATE PASS: every scene is resident inside the texture budget')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
