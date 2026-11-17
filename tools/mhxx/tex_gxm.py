"""Tight row-major BC1/BC3 -> GXM swizzled block order, as a pure block permutation.

PSV refused the mapped white BC1 utility and first BC3 sheet via TextureInitLinear
(805b0009); remaining sheets were not reached.  GXM's compressed UBC formats are sampled from its
own swizzled block order, so the offline pack has to place each 4x4 BC block where the
sampler expects it.  This module does only that placement: every 8-byte BC1 block or
16-byte BC3 block is copied verbatim, never decoded and never re-encoded.

The layout is the independent block-grid formula below, not a copied third-party
implementation.  It was cross-checked against the public vitaGL `gpu_utils.c` Morton scan
(even Morton bits select the source row, odd bits the source column, and the rectangle's
scan skips out-of-range coordinates): for a power-of-two block grid with

    bw = max(1, width // 4)      bh = max(1, height // 4)
    s  = min(bw, bh)             n  = log2(s)
    x_low = bx & (s - 1)         y_low = by & (s - 1)
    morton = interleave(y_low at even bits, x_low at odd bits)
    band   = (bx >> n) if bw >= bh else (by >> n)
    dst_block = morton | (band << (2 * n))

the long rectangular axis is a contiguous sequence of square s x s bands and `dst_block` is
a permutation of `0 .. bw*bh-1`.  Blocks stay 8 B (BC1) or 16 B (BC3), so the output length
is exactly the tight row-major length; only the block order changes.

Only BC1/BC3 with power-of-two texel dimensions that are multiples of 4 and an exact
bw*bh*block_bytes source slice are accepted.  Anything else raises `TexGxmError`; there is
no guessed format and no guessed size.  `unswizzle_level()` is the strict inverse, and
`verify_roundtrip()` proves a permutation preserves every block before a pack is written.
This proves address algebra, not hardware sampling acceptance (that needs the PSV).
"""
from __future__ import annotations

LAYOUT_PROFILE = 'gxm-swizzled-bc-4x4-pow2-band-v1'
# Uncompressed RGBA8 rides the SAME Morton+bands permutation with a 1x1-texel "block" of 4 bytes.
# It gets its OWN profile id so a manifest can never confuse it with the hardware-accepted BC sheets,
# and so the BC profile string above stays byte-identical (ubc_pack.py exports it as TEX_LAYOUT_PROFILE).
LAYOUT_PROFILE_RGBA8 = 'gxm-swizzled-rgba8-1x1-pow2-band-v1'
BLOCK_BYTES = {'BC1': 8, 'BC3': 16, 'RGBA8': 4}
BLOCK_RASTER = 4
# Texels per block edge, per format: BC carries 4x4 texels in one block, RGBA8 carries one texel.
_TEXEL_RASTER = {'BC1': 4, 'BC3': 4, 'RGBA8': 1}


class TexGxmError(Exception):
    """Unsupported format, non-power-of-two dimensions or a source slice of the wrong size."""


def block_bytes(format_name: str) -> int:
    try:
        return BLOCK_BYTES[format_name]
    except KeyError as exc:
        raise TexGxmError(f'{format_name}: only BC1/BC3/RGBA8 have a GXM block layout') from exc


def texel_raster(format_name: str) -> int:
    """Texels per block edge: 4 for the BC formats, 1 for uncompressed RGBA8."""
    block_bytes(format_name)  # same unsupported-format refusal
    return _TEXEL_RASTER[format_name]


def _is_pot(value: int) -> bool:
    return value > 0 and (value & (value - 1)) == 0


def _log2(value: int) -> int:
    n = 0
    while (1 << n) < value:
        n += 1
    return n


def block_grid(width: int, height: int, format_name: str) -> tuple[int, int, int]:
    """(block_width, block_height, block_bytes) for one level that GXM may swizzle.

    The TEX header stores one set bit per dimension, so the texel size is a power of two;
    requiring it here makes `min(bw, bh)` a power of two and the band shift exact.
    """
    e = block_bytes(format_name)
    raster = _TEXEL_RASTER[format_name]
    if width <= 0 or height <= 0:
        raise TexGxmError(f'{width}x{height}: dimensions must be positive')
    if width % raster or height % raster:
        raise TexGxmError(f'{width}x{height}: not a multiple of the {raster}x{raster} block')
    if not _is_pot(width) or not _is_pot(height):
        raise TexGxmError(f'{width}x{height}: GXM swizzled UBC needs power-of-two dimensions')
    bw = max(1, width // raster)
    bh = max(1, height // raster)
    if not _is_pot(bw) or not _is_pot(bh):
        raise TexGxmError(f'{width}x{height}: block grid {bw}x{bh} is not power-of-two')
    return bw, bh, e


def layout_profile(width: int, height: int, format_name: str) -> dict:
    """The manifest record for one sheet's final native layout."""
    bw, bh, e = block_grid(width, height, format_name)
    short = min(bw, bh)
    n = _log2(short)
    long_axis = 'x' if bw > bh else ('y' if bh > bw else 'square')
    rgba8 = format_name == 'RGBA8'
    return {
        'profile': LAYOUT_PROFILE_RGBA8 if rgba8 else LAYOUT_PROFILE,
        'source': 'tight row-major RGBA8 texels' if rgba8 else 'tight row-major BC blocks',
        'target': ('GXM swizzled texel order (sceGxmTextureInitSwizzled); address algebra proven, '
                   'hardware sampling NOT yet accepted' if rgba8 else
                   'GXM swizzled UBC block order (sceGxmTextureInitSwizzled)'),
        'formula': ('dst_block = interleave(y_low even bits, x_low odd bits) | '
                    '((long_axis >> n) << (2*n))'),
        'block_raster': '1x1 texels' if rgba8 else '4x4 texels',
        'format': format_name,
        'width': width,
        'height': height,
        'block_bytes': e,
        'block_width': bw,
        'block_height': bh,
        'short_edge_blocks': short,
        'n': n,
        'long_axis': long_axis,
        'long_axis_bands': max(bw, bh) // short,
        'bytes': bw * bh * e,
    }


def block_index(bx: int, by: int, width: int, height: int, format_name: str) -> int:
    """Final GXM block index for the source block at (bx, by) in tight row-major order."""
    bw, bh, _e = block_grid(width, height, format_name)
    if not (0 <= bx < bw and 0 <= by < bh):
        raise TexGxmError(f'block ({bx},{by}) is outside {bw}x{bh} blocks')
    short = min(bw, bh)
    n = _log2(short)
    low = short - 1
    morton = 0
    for bit in range(n):
        morton |= (((by & low) >> bit) & 1) << (2 * bit)
        morton |= (((bx & low) >> bit) & 1) << (2 * bit + 1)
    band = (bx >> n) if bw >= bh else (by >> n)
    dst = morton | (band << (2 * n))
    if dst >= bw * bh:
        raise TexGxmError(f'block ({bx},{by}) maps outside the {bw}x{bh} grid: {dst}')
    return dst


def swizzle_level(source: bytes | bytearray | memoryview, width: int, height: int,
                  format_name: str) -> bytes:
    """Copy every BC block from tight row-major into GXM's swizzled block order."""
    bw, bh, e = block_grid(width, height, format_name)
    expected = bw * bh * e
    if len(source) != expected:
        raise TexGxmError(
            f'{width}x{height} {format_name}: source slice is {len(source)} B, '
            f'the tight block stream is {expected} B')
    data = memoryview(source)
    out = bytearray(expected)
    seen = bytearray(bw * bh)
    for by in range(bh):
        for bx in range(bw):
            dst = block_index(bx, by, width, height, format_name)
            if seen[dst]:
                raise TexGxmError(f'block ({bx},{by}) repeats destination {dst}: the '
                                  f'mapping is not bijective')
            seen[dst] = 1
            src_off = (by * bw + bx) * e
            dst_off = dst * e
            out[dst_off:dst_off + e] = data[src_off:src_off + e]
    if sum(seen) != bw * bh:
        raise TexGxmError(f'{sum(seen)} placed blocks for {bw * bh}')
    return bytes(out)


def unswizzle_level(source: bytes | bytearray | memoryview, width: int, height: int,
                    format_name: str) -> bytes:
    """Strict inverse of `swizzle_level()`: GXM block order -> tight row-major."""
    bw, bh, e = block_grid(width, height, format_name)
    expected = bw * bh * e
    if len(source) != expected:
        raise TexGxmError(
            f'{width}x{height} {format_name}: swizzled slice is {len(source)} B, '
            f'the tight block stream is {expected} B')
    data = memoryview(source)
    out = bytearray(expected)
    seen = bytearray(bw * bh)
    for by in range(bh):
        for bx in range(bw):
            src = block_index(bx, by, width, height, format_name)
            if seen[src]:
                raise TexGxmError(f'block ({bx},{by}) reads destination {src} twice: the '
                                  f'mapping is not bijective')
            seen[src] = 1
            src_off = src * e
            dst_off = (by * bw + bx) * e
            out[dst_off:dst_off + e] = data[src_off:src_off + e]
    if sum(seen) != bw * bh:
        raise TexGxmError(f'{sum(seen)} restored blocks for {bw * bh}')
    return bytes(out)


def verify_roundtrip(source: bytes | bytearray | memoryview, width: int, height: int,
                     format_name: str) -> bytes:
    """Return the swizzled bytes only after swizzle -> unswizzle equals the source."""
    original = bytes(source)
    swizzled = swizzle_level(original, width, height, format_name)
    restored = unswizzle_level(swizzled, width, height, format_name)
    if restored != original:
        raise TexGxmError(f'{width}x{height} {format_name}: swizzle round-trip changed '
                          f'BC block bytes')
    return swizzled


__all__ = [
    'BLOCK_BYTES',
    'BLOCK_RASTER',
    'LAYOUT_PROFILE',
    'TexGxmError',
    'block_bytes',
    'block_grid',
    'block_index',
    'layout_profile',
    'swizzle_level',
    'unswizzle_level',
    'verify_roundtrip',
]
