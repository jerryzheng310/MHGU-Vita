#!/usr/bin/env python3
"""Exact per-texture ETC1 accounting for the Vita gate: real sides, real bits per pixel.

Sides come from the mip table (entries = (size - 24 - word[4]) / 4, levels = entries + 1, edge = 2^(levels-1))
and are cross-checked against bits-per-pixel implied by level 0 and against the format byte in word[3].
A texture where those two disagree is reported unresolved instead of guessed.
"""
import argparse, collections, glob, os, struct, sys

MB = 2 ** 20
MIP_SUM = 4.0 / 3.0
ETC1 = 0.5                       # ETC1 bytes per pixel, colour map
FMT_BPP = {0x17: 1.0, 0x19: 0.5, 0x13: 0.5, 0x1f: 1.0, 0x07: 4.0}   # middle byte of word[3]


def measure(path):
    """(edge, src_bpp, via) or (None, reason, None)."""
    size = os.path.getsize(path)
    with open(path, 'rb') as fh:
        head = fh.read(64)
    if len(head) < 24 or head[:4] != b'TEX\x00':
        return None, 'not-tex', None
    w = struct.unpack_from('<16I', head)
    excess = size - 24 - w[4]
    if excess <= 0:
        levels, edge = 1, None
    else:
        levels = excess // 4 + 1
        edge = 2 ** (levels - 1)
    fmt = (w[3] >> 8) & 0xFF
    fmt_bpp = FMT_BPP.get(fmt)
    if edge is None or fmt_bpp is None:
        return None, 'unresolved', fmt
    level0 = w[6] - (24 + excess) if excess > 0 else size - 24
    if level0 <= 0 or edge * edge > level0 * 8:
        return None, 'bad-level0', fmt
    raw = level0 / (edge * edge)
    near = min((0.25, 0.5, 1.0, 2.0, 4.0), key=lambda b: abs(raw - b))
    if abs(near - fmt_bpp) > 0.01:          # mip-derived and format-derived must agree
        return None, f'mismatch-{near}-{fmt_bpp}', fmt
    return edge, near, fmt


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument('--store', default='/root/MHGU-Vita/build/mhgu-assets/store-v1')
    ap.add_argument('--tier', action='append', default=[])
    ap.add_argument('--alpha-share', type=float, default=0.122)
    args = ap.parse_args(argv)
    tiers = {}
    for item in args.tier:
        k, _, v = item.partition('=')
        tiers[k] = int(v)
    default_side = tiers.pop('default', 512)

    arc_cat = collections.defaultdict(dict)      # arc -> {sha: payload}
    with open(os.path.join(args.store, 'members.tsv'), encoding='utf-8') as src:
        src.readline()
        for line in src:
            f = line.rstrip('\n').split('\t')
            if len(f) < 4 or f[1] != 'tex':
                continue
            arc_cat[f[3]][f[0]] = max(int(f[2]), arc_cat[f[3]].get(f[0], 0))

    def cat(arc):
        t = arc.split('/arc/')[-1] if '/arc/' in arc else arc
        return t.split('/')[0].replace('.arc', '')

    exact = {}                                   # sha -> (edge, bpp)
    stats = collections.Counter()
    for p in glob.iglob(os.path.join(args.store, 'blobs', '**', '*.bin'), recursive=True):
        sha = os.path.basename(p)[:-4]
        got = measure(p)
        if got[0] is None:
            stats[got[1] if isinstance(got[1], str) else 'odd'] += 1
            continue
        exact[sha] = (got[0], got[1])
        stats['measured'] += 1
    print('逐张实测：%d 张成功，未解决 %s' % (stats['measured'],
          {k: v for k, v in stats.items() if k != 'measured'}), file=sys.stderr)

    def side_of(c):
        return tiers.get(c, default_side)

    parts = [('stage', 1), ('ev', 1), ('shell', 1), ('ui', 1), ('player', 4), ('otomo', 4),
             ('weapon', 5), ('enemy', 5), ('npc', 5), ('quest', 5), ('facility', 1),
             ('resident', 1), ('title', 1), ('warning', 1), ('result', 1)]
    by_cat = collections.defaultdict(list)
    for arc in arc_cat:
        by_cat[cat(arc)].append(arc)

    def top(c, n):
        u = {}
        ranked = by_cat.get(c, []) or by_cat.get(c + '.arc', [])
        for a in sorted(ranked, key=lambda a: -sum(arc_cat[a].values()))[:n]:
            for s, v in arc_cat[a].items():
                u[s] = max(v, u.get(s, 0))
        return u

    chosen = {}                                  # sha -> best tier across components
    for c, n in parts:
        for s in top(c, n):
            chosen[s] = max(side_of(c), chosen.get(s, 0))
    rows = collections.Counter()
    miss = 0
    for s, side in chosen.items():
        if s not in exact:
            miss += 1
            continue
        edge, bpp = exact[s]
        out = min(edge, side) ** 2 * MIP_SUM * ETC1
        cat_for = None
        for c, _n in parts:                      # first component that pulls it in, for the share table
            if s in top(c, _n):
                cat_for = c
                break
        rows[cat_for] += out
    total = sum(rows.values())
    print('同场模型（实测字节，ETC1 全链，档位 %s default=%d）' % (tiers, default_side))
    for c, b in rows.most_common():
        print('   %-9s %6.2f MB  %5.1f%%' % (c, b / MB, 100 * b / total))
    print('   合计      %6.2f MB 着色图 | 含 alpha %.2f MB | 预算 96 MB => %s（未实测 %d 张）'
          % (total / MB, total * (1 + args.alpha_share) / MB,
             '通过' if total * (1 + args.alpha_share) <= 96 * MB else '超', miss))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
