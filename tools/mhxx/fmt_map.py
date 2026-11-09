#!/usr/bin/env python3
"""fmt_map -- decide the format-id -> decoder mapping by majority vote.

The Switch TEX word3 format ids 0x13/0x17/0x19/0x1f have no public table.  This tool samples
TEX members per id across arcs, scores every candidate decoder whose bpp fits level 0
(neighbour MAD, the same metric switch_tex._probe_candidates uses), and takes the per-id
majority winner.  The output is the --format-map string for etc1_convert.  Refusals and
non-majorities are reported, never guessed.
"""
import collections
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
sys.path.insert(0, str(ROOT / 'tools' / 'mhxx'))

import arc as arcmod       # noqa: E402
import switch_tex as stex  # noqa: E402

UNKNOWN = (0x13, 0x17, 0x19, 0x1f)


def score_one(tex: stex.SwitchTex) -> dict | None:
    """Best-scoring candidate for one member: {fmt: mad} plus the winner."""
    try:
        data = tex.level_data(0)
    except Exception:   # noqa: BLE001 - member skipped, reported as unusable
        return None
    out = {}
    for fmt in sorted(stex.FORMAT_DECODERS):
        bpp = stex.FORMAT_DECODERS[fmt][1]
        area = len(data) / bpp
        side = int(area ** 0.5 + 0.5)
        if side * side != int(area) or side < 4:
            continue
        try:
            rgba = stex.FORMAT_DECODERS[fmt][0](data, side, side)
        except Exception:   # noqa: BLE001 - candidate inapplicable; 'no-candidate' covers total failure
            continue
        h, v, _ = stex._neighbour_mad(rgba, side, side)
        out[fmt] = (h + v) / 2
    if not out:
        return None
    return out


def main(argv: list) -> int:
    arcs = [Path(a) for a in argv]
    if not arcs:
        print('usage: fmt_map.py ARC...', file=sys.stderr)
        return 2
    votes = {i: collections.Counter() for i in UNKNOWN}
    seen = dict.fromkeys(UNKNOWN, 0)
    per_member = []
    for arc_path in arcs:
        if not arc_path.is_file():
            print(f'fmt_map: missing {arc_path}', file=sys.stderr)
            return 2
        arc = arcmod.Arc(arc_path)
        for entry in arc.entries:
            data = arc.member_data(entry)
            if data[:4] != b'TEX\x00':
                continue
            tex = stex.parse_switch_tex(data, entry.name)
            fmt_id = (tex.words[3] >> 8) & 0xFF
            if fmt_id not in UNKNOWN:
                continue
            seen[fmt_id] += 1
            scores = score_one(tex)
            if not scores:
                per_member.append((arc_path.name, entry.name, fmt_id, 'no-candidate'))
                continue
            winner = min(scores, key=lambda k: scores[k])
            votes[fmt_id][winner] += 1
            per_member.append((arc_path.name, entry.name, fmt_id,
                               f'{winner} (mad {scores[winner]:.1f}; ' +
                               ', '.join(f'{k}={v:.1f}' for k, v in sorted(scores.items())) + ')'))
    print('\n'.join(f'{a}:{m} id=0x{i:02x} -> {w}' for a, m, i, w in per_member))
    print()
    mapping = {}
    for i in UNKNOWN:
        if not seen[i]:
            print(f'0x{i:02x}: not sampled')
            continue
        if not votes[i]:
            print(f'0x{i:02x}: {seen[i]} sampled, none scored')
            continue
        winner, n = votes[i].most_common(1)[0]
        total = sum(votes[i].values())
        print(f'0x{i:02x}: {winner} wins {n}/{total} of {seen[i]} sampled')
        if 2 * n > total:
            mapping[f'0x{i:02x}'] = winner
        else:
            print(f'  no majority -- refusing to map')
    print()
    print('--format-map ' + ','.join(f'{k}={v}' for k, v in sorted(mapping.items())) if mapping
          else '--format-map (empty: no majority anywhere)')
    return 0


if __name__ == '__main__':
    raise SystemExit(main(sys.argv[1:]))
