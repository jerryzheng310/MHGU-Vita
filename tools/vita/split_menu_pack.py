#!/usr/bin/env python3
"""Split a multi-screen MENU pack into one pack per screen, remapping texture indices.

Why this exists: the boot screens were shown through gxm_menu_show_ui_stage, a stage-window
path that draws a slice of one big pack.  That path is the only renderer variant never
accepted on the device -- every flow draw is refused 0x805b001f (a code absent from both the
VitaSDK and Vita3K error enums) while the full-show path draws the title menu 25/25.  Rather
than keep an unproven variant, each original screen becomes its own pack and is shown through
the one proven full-show renderer.  This also matches the original's structure: one GUI state
per screen.

The split is mechanical and lossless: quads are taken in authored order in groups of
--per-screen, each output pack carries only the textures its quads reference (indices
remapped to the new table), and every payload is copied byte for byte.  The caller verifies
the result with tools/vita/verify_menu_pack.py against the ORIGINAL sources, so a split can
never silently introduce the double-permutation defect that check was written to catch.

Fixed in a Git-tracked directory per AGENTS.md §3 (user decision 2026-11-19).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
from pathlib import Path

MAGIC = b'MENU'
HEADER_BYTES = 36
TEX_ENTRY_BYTES = 20
QUAD_ENTRY_BYTES = 48
NO_TEXTURE = 0xFFFFFFFF


class SplitError(Exception):
    """The pack cannot be split losslessly; refuse rather than emit a wrong pack."""


def split(pack: Path, summary: Path, out_dir: Path, per_screen: int) -> list[dict]:
    data = pack.read_bytes()
    if len(data) < HEADER_BYTES or data[:4] != MAGIC:
        raise SplitError(f'{pack}: not a MENU pack')
    _m, version, sw, sh, nt, nq, tt, qt, coord = struct.unpack_from('<4sIIIIIIII', data, 0)
    if version != 1 or coord != 0:
        raise SplitError(f'{pack}: version {version} coord {coord}, expected 1/0')
    if qt != tt + nt * TEX_ENTRY_BYTES:
        raise SplitError(f'{pack}: quad table offset {qt} inconsistent')
    if per_screen < 1 or nq % per_screen != 0:
        raise SplitError(f'{pack}: {nq} quads do not divide into screens of {per_screen}')
    try:
        sdoc = json.loads(summary.read_text())
    except (OSError, ValueError) as exc:
        raise SplitError(f'{summary}: cannot read the builder summary: {exc}') from exc
    entries = sdoc.get('textures') or []
    if len(entries) != nt:
        raise SplitError(f'{summary}: {len(entries)} textures, pack has {nt}')

    tex_rows = [struct.unpack_from('<IIIII', data, tt + i * TEX_ENTRY_BYTES) for i in range(nt)]
    quads = [data[qt + i * QUAD_ENTRY_BYTES: qt + (i + 1) * QUAD_ENTRY_BYTES] for i in range(nq)]
    if out_dir.exists():
        raise SplitError(f'{out_dir}: already exists (never replaced)')
    out_dir.mkdir(parents=True)

    made = []
    for s in range(nq // per_screen):
        group = quads[s * per_screen:(s + 1) * per_screen]
        # which original textures this screen references, in first-use order
        used: list[int] = []
        for q in group:
            ti = struct.unpack_from('<I', q, 36)[0]
            if ti != NO_TEXTURE:
                if ti >= nt:
                    raise SplitError(f'{pack}: quad texture index {ti} >= {nt}')
                if ti not in used:
                    used.append(ti)
        remap = {old: new for new, old in enumerate(used)}
        new_quads = []
        for q in group:
            ti = struct.unpack_from('<I', q, 36)[0]
            new_ti = NO_TEXTURE if ti == NO_TEXTURE else remap[ti]
            new_quads.append(q[:36] + struct.pack('<I', new_ti) + q[40:])
        # layout: header, texture table, quad table, 16-byte aligned payloads
        new_tt = HEADER_BYTES
        new_qt = new_tt + len(used) * TEX_ENTRY_BYTES
        pay = (new_qt + len(new_quads) * QUAD_ENTRY_BYTES + 15) & ~15
        rows = []
        payloads = []
        for old in used:
            w, h, fmt, nbytes, off = tex_rows[old]
            rows.append(struct.pack('<IIIII', w, h, fmt, nbytes, pay))
            payloads.append(data[off:off + nbytes])
            pay = (pay + nbytes + 15) & ~15
        head = struct.pack('<4sIIIIIIII', MAGIC, version, sw, sh, len(used), len(new_quads),
                           new_tt, new_qt, coord)
        body = bytearray(head)
        for r in rows:
            body += r
        for q in new_quads:
            body += q
        for k, blob in enumerate(payloads):
            off = struct.unpack_from('<I', rows[k], 16)[0]
            if len(body) < off:
                body += bytes(off - len(body))
            body += blob
        name = f'{pack.stem}_screen{s}.menupack'
        out = out_dir / name
        out.write_bytes(bytes(body))
        # A per-screen summary is REQUIRED, not optional: verify_menu_pack.py maps each
        # texture back to its original .tex through the summary and refuses a pack whose
        # summary lists a different texture count.  Emitting it here keeps every screen
        # independently verifiable against the SOURCE, not against the split.
        screen_summary = {
            'source_pack': str(pack), 'screen': s,
            'pack': {'path': str(out), 'bytes': len(body),
                     'sha256': hashlib.sha256(bytes(body)).hexdigest()},
            'screen_size': [sw, sh], 'tex_count': len(used), 'quad_count': len(new_quads),
            'textures': [dict(entries[o],
                              payload_off=struct.unpack_from('<I', rows[k], 16)[0],
                              payload_bytes=struct.unpack_from('<I', rows[k], 12)[0])
                         for k, o in enumerate(used)],
            'original_texture_indices': used,
        }
        (out_dir / f'{pack.stem}_screen{s}.summary.json').write_text(
            json.dumps(screen_summary, indent=1, ensure_ascii=False))
        made.append({'screen': s, 'path': str(out), 'bytes': len(body),
                     'quads': len(new_quads), 'textures': len(used),
                     'original_texture_indices': used,
                     'sha256': hashlib.sha256(bytes(body)).hexdigest(),
                     'source_resources': [entries[o]['resource'] for o in used]})
    return made


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--pack', type=Path, required=True)
    ap.add_argument('--summary', type=Path, required=True)
    ap.add_argument('--out-dir', type=Path, required=True)
    ap.add_argument('--per-screen', type=int, default=2,
                    help='quads per screen (the flow pack authors 2 per screen)')
    args = ap.parse_args(argv)
    try:
        made = split(args.pack, args.summary, args.out_dir, args.per_screen)
    except (SplitError, OSError, struct.error, ValueError) as exc:
        raise SystemExit(f'SPLIT REFUSED: {exc}') from exc
    for m in made:
        print(f'screen{m["screen"]}  {m["path"]}  {m["bytes"]} B  '
              f'quads={m["quads"]} tex={m["textures"]} orig={m["original_texture_indices"]}')
    print(f'{len(made)} screen packs written to {args.out_dir}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
