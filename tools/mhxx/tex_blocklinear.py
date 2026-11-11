#!/usr/bin/env python3
"""Tegra/NVN block-linear -> tight row-major BC1/BC3, as a pure block copy.

MHGU's Switch TEX payload is stored in the Tegra block-linear layout, not as the tight
row-major block stream GXM expects for `sceGxmTextureInitLinear`.  This module moves each
compressed 4x4 block to its row-major place byte for byte: no BC decode, no re-encode, no
colour change.  The layout is the one proved on 178 BC1/BC3 sheets (1,845 mips) of six arcs:

  * 512-byte GOBs: 64 bytes of a block row x 8 block rows;
  * the 16-byte sector order inside a GOB is the NVIDIA SwizzleTable;
  * GOBs are grouped by a power-of-two block height H = min(4, floor(log2(ceil(bh/8))))
    (base 4), GOB x fastest inside a group, then group y, then block row inside the GOB;
  * a level's stored size is 512 * ceil(bw*E/64) * ceil(bh/8), where E is 8 (BC1) or
    16 (BC3) bytes and bw/bh are the block counts.  Rows outside the image and the unused
    16-byte sectors are padding, never image data.

Only the two formats and the container header this project has proved are accepted:
BC1 (0x13) and BC3 (0x17) with TEX word1 == 0x200080a0.  Anything else is refused here;
there is no guessed layout, no Morton fallback and no direct "hand the Switch bytes to
GXM Tiled/Swizzled" path.

The functions are small on purpose:

  level_source_size(w, h, fmt)   stored (padded) bytes of one level
  level_source_offsets(...)      every mip level's stored offset and size
  block_offset(bx, by, ...)      byte offset of one block in the stored level
  linearize_level(data, ...)     tight row-major bytes for GXM linear
  tight_size(w, h, fmt)          bw*bh*E bytes of the linear result
"""
from __future__ import annotations

# NVIDIA's 32-entry 16-byte sector order (block_linear_unswizzle_2d.comp in yuzu/suyu).
SWIZZLE_TABLE = bytes((
    0, 2, 16, 18, 1, 3, 17, 19, 4, 6, 20, 22, 5, 7, 21, 23,
    8, 10, 24, 26, 9, 11, 25, 27, 12, 14, 28, 30, 13, 15, 29, 31,
))

BLOCK_BYTES = {'BC1': 8, 'BC3': 16}
TEX_HEADER_WORD1 = 0x200080A0
GOB_BYTES = 512
SECTOR_BYTES = 16
BLOCK_RASTER = 4          # a BC block covers 4x4 texels
MAX_BLOCK_HEIGHT = 4      # measured base; each mip shrinks it


class TexLayoutError(Exception):
    """Unknown format, malformed dimensions or a source slice that is not the layout."""


def block_bytes(format_name: str) -> int:
    try:
        return BLOCK_BYTES[format_name]
    except KeyError as exc:
        raise TexLayoutError(f'{format_name}: only BC1/BC3 have a proved block-linear '
                             f'layout') from exc


def _blocks(width: int, height: int, format_name: str) -> tuple[int, int, int]:
    if width <= 0 or height <= 0:
        raise TexLayoutError(f'{width}x{height}: dimensions must be positive')
    e = block_bytes(format_name)
    return (width + BLOCK_RASTER - 1) // BLOCK_RASTER, \
           (height + BLOCK_RASTER - 1) // BLOCK_RASTER, e


def tight_size(width: int, height: int, format_name: str) -> int:
    """Bytes of the tight row-major result (what GXM linear is given)."""
    bw, bh, e = _blocks(width, height, format_name)
    return bw * bh * e


def level_source_size(width: int, height: int, format_name: str) -> int:
    """Bytes one mip level occupies in the Switch/Tegra block-linear payload."""
    bw, bh, e = _blocks(width, height, format_name)
    gob_rows = (bh + 7) // 8
    gob_cols = (bw * e + 63) // 64
    return GOB_BYTES * gob_cols * gob_rows


def _gob_height(bh: int) -> int:
    gob_rows = (bh + 7) // 8
    height = 0
    while (1 << (height + 1)) <= gob_rows and height < MAX_BLOCK_HEIGHT:
        height += 1
    return 1 << height


def block_offset(bx: int, by: int, width: int, height: int, format_name: str) -> int:
    """Byte offset of block (bx, by) inside the stored, still block-linear level."""
    bw, bh, e = _blocks(width, height, format_name)
    if not (0 <= bx < bw and 0 <= by < bh):
        raise TexLayoutError(f'block ({bx},{by}) is outside {bw}x{bh} blocks')
    gh = _gob_height(bh)
    x = bx * e
    gx = x >> 6
    lx = x & 63
    gy = by >> 3
    ly = by & 7
    gob_cols = (bw * e + 63) // 64
    rank = ((gy >> _log2(gh)) * gob_cols + gx) * gh + (gy & (gh - 1))
    sector = SWIZZLE_TABLE[(ly << 2) | (lx >> 4)]
    return rank * GOB_BYTES + sector * SECTOR_BYTES + (lx & 15)


def _log2(value: int) -> int:
    n = 0
    while (1 << n) < value:
        n += 1
    return n


def level_source_offsets(width: int, height: int, levels: int,
                         format_name: str) -> list[tuple[int, int]]:
    """[(stored_offset, stored_bytes)] for every mip level, from the level sizes.

    The TEX mip table holds these offsets; `parse_tex` compares its u32 entries with this
    list instead of assuming a tight w*h*bpp level 0.
    """
    if levels < 1:
        raise TexLayoutError(f'mip count {levels} is not positive')
    out = []
    offset = 0
    for level in range(levels):
        w = max(1, width >> level)
        h = max(1, height >> level)
        size = level_source_size(w, h, format_name)
        out.append((offset, size))
        offset += size
    return out


def linearize_level(source: bytes | bytearray | memoryview, width: int, height: int,
                    format_name: str) -> bytes:
    """Move every BC block from the stored block-linear level into tight row-major order.

    The source slice must be exactly `level_source_size()`.  Every block offset is checked
    to be inside the slice, E-byte aligned and unique; padding sectors are never read as
    image data.
    """
    bw, bh, e = _blocks(width, height, format_name)
    expected = level_source_size(width, height, format_name)
    if len(source) != expected:
        raise TexLayoutError(
            f'{width}x{height} {format_name}: source slice is {len(source)} B, the '
            f'block-linear layout stores {expected} B')
    data = memoryview(source)
    out = bytearray(bw * bh * e)
    seen: set[int] = set()
    for by in range(bh):
        for bx in range(bw):
            off = block_offset(bx, by, width, height, format_name)
            if off % e or off + e > expected:
                raise TexLayoutError(
                    f'block ({bx},{by}) maps to {off}..{off + e}, outside the {expected} B '
                    f'level or not {e}-byte aligned')
            if off in seen:
                raise TexLayoutError(f'block ({bx},{by}) repeats offset {off}: the mapping '
                                     f'is not bijective')
            seen.add(off)
            dst = (by * bw + bx) * e
            out[dst:dst + e] = data[off:off + e]
    if len(seen) != bw * bh:
        raise TexLayoutError(f'{len(seen)} mapped blocks for {bw * bh} blocks')
    return bytes(out)


def header_word1_ok(word1: int) -> bool:
    return word1 == TEX_HEADER_WORD1


__all__ = [
    'BLOCK_BYTES',
    'GOB_BYTES',
    'SECTOR_BYTES',
    'SWIZZLE_TABLE',
    'TEX_HEADER_WORD1',
    'TexLayoutError',
    'block_bytes',
    'block_offset',
    'header_word1_ok',
    'level_source_offsets',
    'level_source_size',
    'linearize_level',
    'tight_size',
]
