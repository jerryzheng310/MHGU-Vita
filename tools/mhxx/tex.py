"""MHXX 3DS TEX decoder (MT Framework 3DS texture, version 0xA5/0xA6).

Header (16 bytes, little endian):
  +0x00 'TEX\\0'
  +0x04 u32: version[0:12], unknown[12:24], size_shift[24:28], cube[28:32]
  +0x08 u32: mip_count[0:6], width[6:19], height[19:32]
  +0x0C u8 texture_count, u8 color_type, u16 unknown
  +0x10 u32 mip_offsets[mip_count * texture_count] (relative to pixel data)
  pixel data starts at 0x10 + 4*mip_count*texture_count (+0x6C if cube == 6).

The first mip is decoded. Non-ETC formats use the PICA 8x8 tile deblock;
ETC1/ETC1A4 use the block order implemented by the reference MH4U converter
(n3ds/tex.py in svanheulen/mhff, consulted 2026-10-27).
"""
from __future__ import annotations

import struct
from dataclasses import dataclass, field
from pathlib import Path

MAGIC = b'TEX\0'
HEADER = struct.Struct('<4sIII')

MODIFIER_TABLES = (
    (2, 8, -2, -8),
    (5, 17, -5, -17),
    (9, 29, -9, -29),
    (13, 42, -13, -42),
    (18, 60, -18, -60),
    (24, 80, -24, -80),
    (33, 106, -33, -106),
    (47, 183, -47, -183),
)

COLOR_TYPES = {
    1: 'rgba4444_abgr',
    2: 'rgba5551_abgr',
    3: 'rgba8888_abgr',
    4: 'rgb565',
    5: 'l8',
    7: 'la8',
    11: 'etc1',
    12: 'etc1a4',
    14: 'l4',
    15: 'l4',
    16: 'l8',
    17: 'rgb888_bgr',
}


class TexError(Exception):
    pass


def _unpart1by1(n: int) -> int:
    n &= 0x55555555
    n = (n ^ (n >> 1)) & 0x33333333
    n = (n ^ (n >> 2)) & 0x0f0f0f0f
    n = (n ^ (n >> 4)) & 0x00ff00ff
    return (n ^ (n >> 8)) & 0x0000ffff


def _deblock(width: int, size: int, data: bytes) -> bytearray:
    out = bytearray(len(data))
    count = len(data) // size
    for i in range(count):
        offset = i % 128
        block = i // 128
        x = _unpart1by1(offset)
        y = _unpart1by1(offset >> 1)
        if width >= 16:
            x += 16 * (block % (width // 16))
            y += 8 * (block // (width // 16))
        src = i * size
        dst = (x + y * width) * size
        if dst + size > len(out):
            raise TexError(f'deblock out of range at block {i}')
        out[dst:dst + size] = data[src:src + size]
    return out


def _clamp8(v: int) -> int:
    return 0 if v < 0 else (255 if v > 255 else v)


def _expand4(v: int) -> int:
    return v * 17


def _expand5(v: int) -> int:
    return (v << 3) | (v >> 2)


def _scale(v: int, bits: int) -> int:
    return (v * 255 + ((1 << bits) - 1) // 2) // ((1 << bits) - 1)


def decode_etc1(data: bytes, width: int, height: int, alpha: bool) -> bytes:
    """Decode the first ETC1 / ETC1A4 block payload into RGBA8."""
    if width % 4 or height % 4:
        raise TexError(f'ETC size {width}x{height} not multiple of 4')
    block_count = (width // 4) * (height // 4)
    words = struct.unpack_from(f'<{len(data) // 4}I', data)
    if alpha:
        need = block_count * 4
    else:
        need = block_count * 2
    if len(words) < need:
        raise TexError(f'ETC payload {len(data)} bytes < {need * 4}')
    out = bytearray(width * height * 4)
    w = 0
    groups = width // 2
    for k in range(block_count):
        if alpha:
            a1 = words[w]
            a2 = words[w + 1]
            w += 2
        else:
            a1 = a2 = 0xffffffff
        idx = words[w]
        info = words[w + 1]
        w += 2

        if info & 2 == 0:
            r1 = _expand4((info >> 28) & 15)
            g1 = _expand4((info >> 20) & 15)
            b1 = _expand4((info >> 12) & 15)
            r2 = _expand4((info >> 24) & 15)
            g2 = _expand4((info >> 16) & 15)
            b2 = _expand4((info >> 8) & 15)
        else:
            r1 = (info >> 27) & 31
            g1 = (info >> 19) & 31
            b1 = (info >> 11) & 31
            d2 = (info >> 24) & 7
            d3 = (info >> 16) & 7
            d4 = (info >> 8) & 7
            r2 = r1 + (d2 - 8 if d2 > 3 else d2)
            g2 = g1 + (d3 - 8 if d3 > 3 else d3)
            b2 = b1 + (d4 - 8 if d4 > 3 else d4)
            r1, g1, b1 = _expand5(r1), _expand5(g1), _expand5(b1)
            r2 = _clamp8(_expand5(max(0, min(31, r2))))
            g2 = _clamp8(_expand5(max(0, min(31, g2))))
            b2 = _clamp8(_expand5(max(0, min(31, b2))))

        flip = info & 1
        tcw1 = (info >> 5) & 7
        tcw2 = (info >> 2) & 7
        off = k & 3
        x0 = ((k - off) % groups) * 2
        y0 = ((k - off) // groups) * 8
        if off & 1:
            x0 += 4
        if off & 2:
            y0 += 4
        for i in range(16):
            mi = ((idx >> i) & 1) + ((idx >> (i + 15)) & 2)
            use1 = (flip == 0 and i < 8) or (flip != 0 and (i // 2) % 2 == 0)
            if use1:
                m = MODIFIER_TABLES[tcw1][mi]
                r, g, b = _clamp8(r1 + m), _clamp8(g1 + m), _clamp8(b1 + m)
            else:
                m = MODIFIER_TABLES[tcw2][mi]
                r, g, b = _clamp8(r2 + m), _clamp8(g2 + m), _clamp8(b2 + m)
            a = (((a1 >> (i * 4)) & 15) if i < 8
                 else ((a2 >> ((i - 8) * 4)) & 15)) * 17
            x = x0 + (i >> 2)
            y = y0 + (i & 3)
            o = (y * width + x) * 4
            out[o:o + 4] = bytes((r, g, b, a))
    return bytes(out)


def _pixels_to_rgba(color_type: int, raw: bytes | bytearray,
                    width: int, height: int) -> bytes:
    n = width * height
    out = bytearray(n * 4)
    if color_type in (1, 2):
        vals = struct.unpack_from(f'<{n}H', raw)
        for i, v in enumerate(vals):
            if color_type == 1:
                a, b, g, r = (v & 15), (v >> 4) & 15, (v >> 8) & 15, (v >> 12) & 15
                px = (r * 17, g * 17, b * 17, a * 17)
            else:
                a = (v & 1) * 255
                b, g, r = _scale((v >> 1) & 31, 5), _scale((v >> 6) & 31, 5), \
                    _scale((v >> 11) & 31, 5)
                px = (r, g, b, a)
            out[i * 4:i * 4 + 4] = bytes(px)
    elif color_type == 3:
        if len(raw) < n * 4:
            raise TexError('short RGBA8888 payload')
        for i in range(n):
            a, b, g, r = raw[i * 4:i * 4 + 4]
            out[i * 4:i * 4 + 4] = bytes((r, g, b, a))
    elif color_type == 4:
        vals = struct.unpack_from(f'<{n}H', raw)
        for i, v in enumerate(vals):
            b, g, r = _scale(v & 31, 5), _scale((v >> 5) & 63, 6), _scale(v >> 11, 5)
            out[i * 4:i * 4 + 4] = bytes((r, g, b, 255))
    elif color_type in (5, 16):
        if len(raw) < n:
            raise TexError('short L8 payload')
        for i in range(n):
            v = raw[i]
            out[i * 4:i * 4 + 4] = bytes((v, v, v, 255))
    elif color_type == 7:
        vals = struct.unpack_from(f'<{n}H', raw)
        for i, v in enumerate(vals):
            lum, alpha = (v >> 8) & 0xff, v & 0xff
            out[i * 4:i * 4 + 4] = bytes((lum, lum, lum, alpha))
    elif color_type == 17:
        if len(raw) < n * 3:
            raise TexError('short BGR888 payload')
        for i in range(n):
            b, g, r = raw[i * 3:i * 3 + 3]
            out[i * 4:i * 4 + 4] = bytes((r, g, b, 255))
    else:
        raise TexError(f'unsupported color type {color_type}')
    return bytes(out)


def _rgba_to_rgba(color_type: int, raw: bytes | bytearray,
                  width: int, height: int) -> bytes:
    return _pixels_to_rgba(color_type, raw, width, height)


@dataclass
class Tex:
    width: int
    height: int
    mip_count: int
    texture_count: int
    color_type: int
    version: int
    cube: int
    offsets: list[int]
    data_start: int
    data: bytes = field(repr=False)
    path: str = ''

    @property
    def format_name(self) -> str:
        return COLOR_TYPES.get(self.color_type, f'unknown_{self.color_type}')

    def mip0_bytes(self) -> bytes:
        if self.mip_count > 1:
            size = self.offsets[1] - self.offsets[0]
        else:
            size = len(self.data) - self.data_start
        if size <= 0:
            raise TexError('empty mip 0')
        end = self.data_start + size
        if end > len(self.data):
            raise TexError(f'mip 0 ends {end:#x} beyond file {len(self.data):#x}')
        return self.data[self.data_start:end]

    def decode_rgba(self) -> bytes:
        raw = self.mip0_bytes()
        if self.color_type in (11, 12):
            return decode_etc1(raw, self.width, self.height, self.color_type == 12)
        if self.color_type in (14, 15):
            raise TexError('L4 formats not validated on real samples')
        bpp = self._bpp()
        if bpp == 0:
            raise TexError(f'unsupported color type {self.color_type}')
        deblocked = _deblock(self.width, bpp, raw)
        return _pixels_to_rgba(self.color_type, deblocked, self.width, self.height)

    def _bpp(self) -> int:
        return {1: 2, 2: 2, 3: 4, 4: 2, 5: 1, 7: 2, 17: 3}.get(self.color_type, 0)


def parse_tex(data: bytes, path: str = '') -> Tex:
    if len(data) < HEADER.size:
        raise TexError('short TEX header')
    magic, t0, t1, t2 = HEADER.unpack_from(data, 0)
    if magic != MAGIC:
        raise TexError(f'bad TEX magic {magic!r}')
    version = t0 & 0xfff
    cube = (t0 >> 28) & 0xf
    mip_count = t1 & 0x3f
    width = (t1 >> 6) & 0x1fff
    height = (t1 >> 19) & 0x1fff
    texture_count = t2 & 0xff
    color_type = (t2 >> 8) & 0xff
    if version not in (0xa5, 0xa6):
        raise TexError(f'unsupported TEX version {version:#x}')
    if width == 0 or height == 0:
        raise TexError('zero width/height')
    prefix = 0x6c if cube == 6 else 0
    if cube == 6:
        height *= 6
    table = 16 + prefix + 4 * mip_count * texture_count
    if table > len(data):
        raise TexError('mip table beyond file')
    offsets = list(struct.unpack_from(f'<{mip_count * texture_count}I', data,
                                      16 + prefix)) if mip_count * texture_count else []
    if offsets and offsets != sorted(offsets):
        raise TexError('mip offsets not increasing')
    if offsets and table + offsets[-1] > len(data):
        raise TexError('last mip offset beyond file')
    tex = Tex(width, height, mip_count, texture_count, color_type, version,
              cube, offsets, table, data, path)
    # Validate decode size early so callers get a clear error.
    tex.mip0_bytes()
    return tex


def tex_from_arc_member(data: bytes, path: str = '') -> Tex:
    return parse_tex(data, path)


def write_png(tex: Tex, out: str | Path) -> dict:
    from png import check_png, write_rgba
    rgba = tex.decode_rgba()
    write_rgba(out, tex.width, tex.height, rgba)
    rec = check_png(out)
    rec.update(width=tex.width, height=tex.height, format=tex.format_name,
               mips=tex.mip_count)
    return rec


def _main(argv: list[str]) -> int:
    import argparse
    ap = argparse.ArgumentParser(description='MHXX 3DS TEX -> PNG')
    ap.add_argument('tex')
    ap.add_argument('png')
    args = ap.parse_args(argv)
    data = Path(args.tex).read_bytes()
    tex = parse_tex(data, args.tex)
    info = write_png(tex, args.png)
    print(f'{args.tex}: {tex.width}x{tex.height} {tex.format_name} '
          f'mips={tex.mip_count} -> {args.png} ({info["bytes"]} B)')
    return 0


if __name__ == '__main__':
    import sys
    raise SystemExit(_main(sys.argv[1:]))
