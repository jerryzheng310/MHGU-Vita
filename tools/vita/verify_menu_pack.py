#!/usr/bin/env python3
"""Verify an offline MENU pack against its ORIGINAL sources, not against itself.

Written 2026-11-19 after `build/menu-pack-v1/verify_pack.py` was lost with `build/`.  Fixed in
a normally Git-tracked directory per AGENTS.md §3 (user decision 2026-11-19).

Why this verifier is different from the lost one, and why that matters:
the old check was `unswizzle_level(swizzled) == level0`.  That only proves the swizzle is a
BIJECTION on whatever bytes it was handed -- it never proves those bytes were row-major.  The
pack builder was feeding RAW Tegra block-linear level0 straight into the swizzle, so every
payload was permuted twice, the check stayed green through three delivered resource packs,
and the device showed the menu in bands with the correct colours.  A self-consistency check
cannot catch a wrong input.

So the decisive check here is against the SOURCE: for every texture the pack must equal
    swizzle_level(linearize_level(source_level0))
which is the device-accepted pipeline (tools/mhxx/vita_assets.py -> ubc_pack.parse_tex ->
ubc_pack.py:561).  A doubly-permuted payload fails this immediately.

Everything else is structural: header identities, table bounds, quad visibility/UV closure
against the descriptor dimensions, and payload lengths.  Any failure refuses the pack.
"""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import struct
from pathlib import Path

_HERE = Path(__file__).resolve()
ROOT = _HERE.parents[2]
ROMFS = ROOT / 'references/repacks/switch_pack/updated/romfs/nativeNX'

MAGIC = b'MENU'
HEADER_BYTES = 36
# Taken from the builder's own documented layout (tools/vita/make_menu_pack.py:11-21), not
# assumed: texture entry 20 B = u32 width, height, format_code, payload_bytes, payload_off;
# quad entry 48 B = f32 x,y,w,h / f32 u0,v0,u1,v1 / u32 rgba, tex_index, flags, reserved.
TEX_ENTRY_BYTES = 20
QUAD_ENTRY_BYTES = 48
NO_TEXTURE = 0xFFFFFFFF
FLAG_VISIBLE = 1
TEX_FMT_NAME = {0x13: 'BC1', 0x17: 'BC3'}
PACK_FORMAT_CODE = {'BC1': 0, 'BC3': 1, 'RGBA8': 2}


class VerifyError(Exception):
    """The pack does not close against its sources; it must not be delivered."""


def _load_sibling(name: str):
    path = ROOT / 'tools' / 'mhxx' / (name + '.py')
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise VerifyError(f'{path}: cannot load the {name} module')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


tex_blocklinear = _load_sibling('tex_blocklinear')
tex_gxm = _load_sibling('tex_gxm')


def source_pipeline(path: Path) -> tuple[int, int, str, bytes]:
    """(width, height, format, correctly-swizzled level0) straight from the original .tex."""
    raw = path.read_bytes()
    if len(raw) < 24 or raw[:4] != b'TEX\x00':
        raise VerifyError(f'{path}: not a TEX file')
    w08, w0c, payload = struct.unpack_from('<III', raw, 8)
    n = w08 & 0x1F
    if n < 1:
        raise VerifyError(f'{path}: mip count {n}')

    def one(value: int, lo: int, hi: int) -> int:
        bits = [k for k in range(lo, hi + 1) if (value >> k) & 1]
        if len(bits) != 1:
            raise VerifyError(f'{path}: header bits {lo}..{hi} are not single-set')
        return bits[0] - lo

    width, height = 1 << one(w08, 6, 18), 1 << one(w08, 19, 31)
    fmt = TEX_FMT_NAME.get((w0c >> 8) & 0xFF)
    if fmt is None:
        raise VerifyError(f'{path}: format id {(w0c >> 8) & 0xFF:#04x} is not BC1/BC3')
    header = 20 + 4 * n
    offs = [struct.unpack_from('<I', raw, 20 + 4 * i)[0] for i in range(n)]
    if offs[0] != 0:
        raise VerifyError(f'{path}: level0 does not start at 0')
    level0 = (offs[1] if n > 1 else payload) - offs[0]
    body = raw[header:header + level0]
    # THE decisive stage: block-linear -> row-major -> GXM swizzled.
    row_major = tex_blocklinear.linearize_level(body, width, height, fmt)
    return width, height, fmt, tex_gxm.swizzle_level(row_major, width, height, fmt)


def verify(pack: Path, summary: Path | None) -> dict:
    data = pack.read_bytes()
    if len(data) < HEADER_BYTES or data[:4] != MAGIC:
        raise VerifyError(f'{pack}: not a MENU pack (magic {data[:4]!r})')
    _magic, version, sw, sh, nt, nq, tt, qt, coord = struct.unpack_from('<4sIIIIIIII', data, 0)
    if version != 1:
        raise VerifyError(f'{pack}: version {version} != 1')
    if tt != HEADER_BYTES:
        raise VerifyError(f'{pack}: texture table offset {tt} != {HEADER_BYTES}')
    if qt != tt + nt * TEX_ENTRY_BYTES:
        raise VerifyError(f'{pack}: quad table offset {qt} != {tt} + {nt}*{TEX_ENTRY_BYTES}')
    if qt + nq * QUAD_ENTRY_BYTES > len(data):
        raise VerifyError(f'{pack}: quad table runs past the file')
    if coord != 0:
        raise VerifyError(f'{pack}: coord_mode {coord} != 0 (absolute)')

    # --- textures: against the ORIGINAL source, which is the check that matters ---------
    tex_rows = []
    for i in range(nt):
        b = tt + i * TEX_ENTRY_BYTES
        w, h, fmt_code, nbytes, off = struct.unpack_from('<IIIII', data, b)
        if off + nbytes > len(data):
            raise VerifyError(f'{pack}: tex{i} payload [{off},{off + nbytes}) past the file')
        tex_rows.append({'w': w, 'h': h, 'fmt': fmt_code, 'bytes': nbytes, 'off': off})
    if summary is None:
        raise VerifyError(f'{pack}: a --summary is required to know which source each '
                          f'texture came from; refusing a self-only check')
    try:
        raw_summary = summary.read_text()
    except OSError as exc:
        raise VerifyError(f'{summary}: cannot read the builder summary: {exc}') from exc
    try:
        sdoc = json.loads(raw_summary)
    except ValueError as exc:
        raise VerifyError(f'{summary}: not valid JSON: {exc}') from exc
    if not isinstance(sdoc, dict):
        raise VerifyError(f'{summary}: builder summary is not an object')
    entries = sdoc.get('textures') or []
    if len(entries) != nt:
        raise VerifyError(f'{pack}: summary lists {len(entries)} textures, pack has {nt}')
    checked = 0
    for i, (row, entry) in enumerate(zip(tex_rows, entries, strict=True)):
        res = entry['resource']
        src = ROMFS / res
        if not src.is_file():
            raise VerifyError(f'{pack}: tex{i} source {src} is missing')
        w, h, src_fmt, expect = source_pipeline(src)
        if (row['w'], row['h']) != (w, h):
            raise VerifyError(f'{pack}: tex{i} {res} declares {row["w"]}x{row["h"]}, '
                              f'source is {w}x{h}')
        if row['fmt'] != PACK_FORMAT_CODE[src_fmt]:
            raise VerifyError(f'{pack}: tex{i} {res} declares format code {row["fmt"]}, '
                              f'source is {src_fmt} (code {PACK_FORMAT_CODE[src_fmt]})')
        if row['bytes'] != len(expect):
            raise VerifyError(f'{pack}: tex{i} {res} payload {row["bytes"]} B != '
                              f'expected {len(expect)} B')
        actual = data[row['off']:row['off'] + row['bytes']]
        if actual != expect:
            raise VerifyError(
                f'{pack}: tex{i} {res} payload is NOT swizzle(linearize(source)). '
                f'pack sha {hashlib.sha256(actual).hexdigest()[:16]} != '
                f'expected {hashlib.sha256(expect).hexdigest()[:16]} -- this is the '
                f'double-permutation defect the old bijection-only check could not see')
        checked += 1

    # --- quads: bounds, visibility and UV closure --------------------------------------
    drawn = 0
    for i in range(nq):
        b = qt + i * QUAD_ENTRY_BYTES
        _x, _y, w, h = struct.unpack_from('<4f', data, b)
        u0, v0, u1, v1 = struct.unpack_from('<4f', data, b + 16)
        tex_index, flags = struct.unpack_from('<II', data, b + 36)
        if w <= 0.0 or h <= 0.0:
            raise VerifyError(f'{pack}: quad{i} has non-positive size {w}x{h}')
        if tex_index != NO_TEXTURE:
            if tex_index >= nt:
                raise VerifyError(f'{pack}: quad{i} texture index {tex_index} >= {nt}')
            for name, val in (('u0', u0), ('v0', v0), ('u1', u1), ('v1', v1)):
                if not 0.0 <= val <= 1.0:
                    raise VerifyError(f'{pack}: quad{i} {name}={val} outside 0..1')
        if flags & FLAG_VISIBLE:
            drawn += 1
    return {'pack': str(pack), 'bytes': len(data), 'screen': [sw, sh],
            'textures': nt, 'textures_verified_against_source': checked,
            'quads': nq, 'visible_quads': drawn,
            'sha256': hashlib.sha256(data).hexdigest()}


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--pack', type=Path, required=True)
    ap.add_argument('--summary', type=Path, required=True,
                    help='the builder summary, needed to map each texture to its source')
    args = ap.parse_args(argv)
    try:
        result = verify(args.pack, args.summary)
    except (VerifyError, OSError, struct.error, ValueError) as exc:
        raise SystemExit(f'VERIFY REFUSED: {exc}') from exc
    print(f'pack     {result["pack"]}')
    print(f'bytes    {result["bytes"]}  sha256 {result["sha256"]}')
    print(f'screen   {result["screen"][0]}x{result["screen"][1]}')
    print(f'textures {result["textures"]} verified against source: '
          f'{result["textures_verified_against_source"]}')
    print(f'quads    {result["quads"]} (visible {result["visible_quads"]})')
    print('RESULT PASS  (payloads equal swizzle(linearize(original level0)))')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
