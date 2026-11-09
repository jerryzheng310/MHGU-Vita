#!/usr/bin/env python3
"""etc1_convert -- the offline texture converter: unpack to the finest member, tier, ETC1.

Per the accepted policy (docs/vita-texture-tiers.md): ui and the resident font cards cap at 960,
shell and everything else at 512; alpha becomes a second ETC1 image when the pixels really carry
alpha; mips are pregenerated.  The device decodes nothing.

For every TEX member of every arc given:
  1. parse the container (tools/mhxx/switch_tex.py),
  2. resolve the side from level-0 bytes / format bpp (the edge derivation vram_exact needed:
     isqrt(level0 / bpp), NOT 2^(levels-1)),
  3. decode level 0 (rgba8 direct; BC formats need --format-map, still open per the census),
  4. run tools/mhxx/etc1enc (compiled here, into the build tree, once) with the tier's --max-side,
  5. write blobs/<member-sha>.etc1 (+ .a.etc1) and one manifest row with the exact bytes.

The manifest is the build-time VRAM ledger's input: it carries the real byte count of every
converted texture, so the ledger never estimates what this tool measured.  Unresolved members
are reported, never guessed.
"""
import argparse
import hashlib
import json
import subprocess
import sys
from math import isqrt
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent


def _load_local():
    """Import the repo's own tools lazily (after extending sys.path inside main)."""
    sys.path.insert(0, str(ROOT / 'tools' / 'mhxx'))
    import arc as arcmod
    import switch_tex as stex
    return arcmod, stex

FMT_BY_ID = {0x07: 'rgba8'}     # attested: the resident font cards and the raw members
EXIT_REFUSED = 90


def die(msg: str) -> None:
    print(f'etc1_convert: {msg}', file=sys.stderr)
    raise SystemExit(EXIT_REFUSED)


def tier_of(arc_path: Path, member: str) -> int:
    """The accepted tier table: ui and the font cards 960, shell 512, everything else 512."""
    p = arc_path.as_posix()
    if '/arc/ui/' in p:
        return 960
    if p.endswith('/loc/arc/resident.arc') and ('font' in member.lower() or 'gui' in member.lower()):
        return 960
    return 512


def ensure_encoder(where: Path) -> Path:
    """Compile etc1enc.c once into the build tree; a stale binary is refreshed by the source's mtime."""
    src = ROOT / 'tools' / 'mhxx' / 'etc1enc.c'
    binary = where / 'etc1enc'
    if binary.is_file() and binary.stat().st_mtime >= src.stat().st_mtime:
        return binary
    where.mkdir(parents=True, exist_ok=True)
    r = subprocess.run(['clang', '-O2', '-Wall', '-Wextra', '-Werror',
                        '-ffreestanding', '-nostdinc', '-o', str(binary), str(src)],
                       capture_output=True, text=True)
    if r.returncode != 0:
        die(f'cannot compile etc1enc.c: {r.stderr.strip()[:400]}')
    return binary


def parse_stdout(text: str) -> dict:
    """'levels N bytes T alpha A alpha_bytes B side WxH tier T' -> {key: value}."""
    out = {}
    items = text.split()
    for i in range(0, len(items) - 1, 2):
        out[items[i]] = items[i + 1]
    return out


def main(argv: list) -> int:
    arcmod, stex = _load_local()
    ap = argparse.ArgumentParser()
    ap.add_argument('--arc', action='append', default=[], help='an .arc to convert (repeatable)')
    ap.add_argument('--out', required=True, help='output directory (must not exist)')
    ap.add_argument('--format-map', default='', help='id=fmt pairs, e.g. 0x19=bc1,0x17=bc3 (open mapping)')
    args = ap.parse_args(argv)
    if not args.arc:
        die('no --arc given')
    out = Path(args.out)
    if out.exists():
        die(f'refusing to reuse output directory: {out}')
    enc = ensure_encoder(ROOT / 'build' / 'mhgu-etc1')
    (out / 'blobs').mkdir(parents=True)
    fmap = {}
    for item in [x for x in args.format_map.split(',') if x]:
        k, _, v = item.partition('=')
        fmap[int(k, 0)] = v.strip()

    rows = []
    total_color = total_alpha = 0
    converted = unresolved = 0
    for arc_path_s in args.arc:
        arc_path = Path(arc_path_s)
        if not arc_path.is_file():
            die(f'arc not found: {arc_path}')
        arc = arcmod.Arc(arc_path)
        for entry in arc.entries:
            data = arc.member_data(entry)
            if data[:4] != b'TEX\x00':
                continue   # not a texture member: the finest granularity keeps it for other tools
            tex = stex.parse_switch_tex(data, entry.name)
            fmt_id = (tex.words[3] >> 8) & 0xFF
            fmt = FMT_BY_ID.get(fmt_id) or fmap.get(fmt_id)
            if fmt is None:
                unresolved += 1
                rows.append({'arc': arc_path.name, 'member': entry.name,
                             'sha256': hashlib.sha256(data).hexdigest(), 'status': 'unresolved-format',
                             'format_id': f'0x{fmt_id:02x}'})
                continue
            try:
                level0 = tex.level_data(0)
            except Exception as exc:   # noqa: BLE001 - reported, never guessed
                unresolved += 1
                rows.append({'arc': arc_path.name, 'member': entry.name, 'status': 'bad-mips',
                             'why': str(exc)[:120]})
                continue
            bpp = 4.0 if fmt == 'rgba8' else stex.FORMAT_DECODERS[fmt][1]
            area = len(level0) / bpp
            edge = isqrt(int(area))
            if edge * edge != int(area) or edge < 4:
                unresolved += 1
                rows.append({'arc': arc_path.name, 'member': entry.name, 'status': 'bad-side',
                             'level0': len(level0), 'bpp': bpp})
                continue
            if fmt == 'rgba8':
                rgba = level0
            else:
                rgba = stex.FORMAT_DECODERS[fmt][0](level0, edge, edge)
            sha = hashlib.sha256(data).hexdigest()
            tier = tier_of(arc_path, entry.name)
            stem = out / 'blobs' / f'{sha[:16]}'
            src = out / 'blobs' / f'{sha[:16]}.rgba'
            src.write_bytes(rgba)
            alpha_path = f'{stem}.a.etc1'
            cmd = [str(enc), str(edge), str(edge), str(src), f'{stem}.etc1',
                   alpha_path, '--max-side', str(tier)]
            r = subprocess.run(cmd, capture_output=True, text=True)
            src.unlink()
            if r.returncode != 0:
                die(f'etc1enc failed on {arc_path.name}:{entry.name}: {r.stderr.strip()}')
            parts = parse_stdout(r.stdout)
            color_bytes = int(parts['bytes'])
            alpha_bytes = int(parts['alpha_bytes'])
            alpha_actual = int(parts['alpha'])
            if not alpha_actual:
                Path(alpha_path).unlink()
                alpha_bytes = 0
            total_color += color_bytes
            total_alpha += alpha_bytes
            converted += 1
            rows.append({'arc': arc_path.name, 'member': entry.name, 'sha256': sha, 'status': 'ok',
                         'format': fmt, 'src_edge': edge, 'tier': tier, 'side': parts['side'],
                         'color_bytes': color_bytes, 'alpha_bytes': alpha_bytes,
                         'alpha': alpha_actual})
    with (out / 'manifest.jsonl').open('w', encoding='utf-8') as fh:
        for row in rows:
            fh.write(json.dumps(row, sort_keys=True) + '\n')
    report = {'arcs': len(args.arc), 'members_seen': len(rows), 'converted': converted,
              'unresolved': unresolved, 'color_bytes': total_color, 'alpha_bytes': total_alpha,
              'total_bytes': total_color + total_alpha}
    (out / 'report.json').write_text(json.dumps(report, indent=2, sort_keys=True) + '\n', 'utf-8')
    print(json.dumps(report, indent=2, sort_keys=True))
    return 0


if __name__ == '__main__':
    raise SystemExit(main(sys.argv[1:]))
