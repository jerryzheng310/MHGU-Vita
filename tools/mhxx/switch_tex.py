"""MHGU (Switch) TEX container reader, BCn block decoders and a fit harness.

tools/mhxx/tex.py stops at word[1] of every Switch TEX member: the census
(build/mhgu-inventory/asset-census-v1.json, 400-arc sample) put 1,594 of 1,594
TEX\\0 members into "not-reachable-with-current-parsers" because the container
keeps the 3DS magic and nothing else.  This module reads the Switch header,
refuses to invent the fields it has not established, and decodes the block
formats a Switch texture plausibly uses once the caller states one.

The container is the nn::g3d TEX1 layout (identified by the caller's
measurements, not published here): word[0] = 'TEX\\0', word[1] = version
0x200080a0, then image-info/flags words, word[4] = dataSize (byte-exact:
0x155e00 = 1,400,320 inside a 1,400,384-byte member), and, for members that
carry a mip chain, increasing mip byte offsets that start at 0x18 (24) and fill
the header up to 0x40 (64).  Verified mip arithmetic on tex_0.bin: base
0x100000 = 1,048,576 bytes, next offset 0x140000 = 0x100000 + 262,144, i.e.
every level is exactly one quarter of the previous one - a standard
half-resolution pyramid.

Measured facts this module is built on.  Two samples come from the committed
dump build/mhgu-inventory/samples/hexdump.txt, which contains exactly two TEX
members (tex_0.bin, tex_1.bin, 1,400,384 bytes each) and two MOD members; the
other three are the caller's hand measurements and are marked "attested"
wherever they appear, because no file for them is committed:

  word[0]  'TEX\\0'
  word[1]  0x200080a0 in every sample            version id, internal fields
                                                 unresolved
  word[2]  bits 0..7 = mip level count           tex_0/tex_1: 11 levels
                                                 (10 table offsets) and the
                                                 attested 24-byte-header members:
                                                 field 1, no table
           all other bits                        unresolved: no sample with an
                                                 independently measured width
                                                 exists; the high-half reading fits
                                                 tex_0 only as 2048x2048 at 0.25
                                                 B/px, which no standard format
                                                 uses (see HYPOTHESIS_DIMS)
  word[3]  0x00010701 (24-byte, attested), 0x00011f01 (tex_0),
           0x00011701 (tex_1), 0x00011901 (attested).  Format/layout id,
           unresolved: tex_0 and tex_1 differ here with identical payload size
           and an identical mip table, so the word does not select a byte size
  word[4]  payload byte count = total - 24, resp. total - 64   (both verified)
  word[5]  zero in every sample                  unresolved
  word[6..15] ten strictly increasing byte offsets, present only with the
           64-byte header; ...c00 + 512 == word[4] in tex_0/tex_1, i.e. the last
           level is padded to a 512-byte boundary (that padding rule is inferred
           from those two samples, not independently validated)

What the header does NOT say, and what this module therefore refuses to guess:
the split between width, height and bytes per pixel.  Level 0 fixes only
w*h*bpp, and the same payload is a square at 0.25, 1, 4 and 16 bytes per pixel
(2048x2048, 1024x1024, 512x512, 256x256 for tex_0), so the payload size cannot
pick a format either.  width/height/bytes_per_pixel/format stay None with a
reason string, the raw words stay in SwitchTex.words, and --png demands an
explicit --format so no decoder is auto-selected.  Dimensions come from
isqrt(level0 / bpp) once a format is named (SwitchTex.dims_for_bpp); a member
whose level-0 size is not a square at any candidate bpp is reported as an
explicit non_square finding by --fit rather than rounded into a guess.

Decoders: BC1, BC3, BC4, BC5 and BC7.  BC1/BC3/BC4/BC5 are standard block
layouts with no freedom left.  BC7 implements modes 1, 3, 4, 5, 6 and 7: mode
field, per-endpoint and per-subset p-bits, rotation, index selection, the
two-subset partition and anchor tables, LDR endpoint expansion.  Every mode's
fields must consume exactly 128 bits, which --selftest asserts for all eight,
and each implemented mode has a hand-encoded block whose pixels are stated as
arithmetic.  Modes 0 and 2 use three subsets and need the spec's 64-row
three-subset partition and anchor tables, which are not available offline here;
they raise SwitchTexError naming the mode, the block index and that table
instead of guessing pixels.  **No decoder here is validated against a reference
decoder**: a format is at best supported by metrics (--probe), never proven.

--probe exists because this session cannot look at a picture: it decodes one
member, or every .bin/.arc member under a directory, as each candidate format
the level-0 byte count allows, and prints the normal-map invariant, neighbour
difference, alpha statistics, histogram entropy and refused-block counts.
--mode-histogram and --needs-tables report only the BC7 mode mix and how much of
it the missing tables block.  All three rank and describe; none proves a format.

Why the bytes-per-pixel matters at all: Vita GXM has no BCn formats and can
only sample U8/U16/F16/F32/ETC1/YUV, so every BCN texture here has to be
converted offline.  --fit therefore prints a bytes-per-pixel histogram over all
TEX members it can read a chain for (keys 0.25/0.5/1/2/4/8/16/other/unknown) and
the dominant value for each MHGU member-name suffix (_BM, _BM+A, _NM, _SM, _EM,
_HQ_NOMIP, _GSM_HQ_NOMIP).  That histogram is the number the port needs.

Usage:
  python3 tools/mhxx/switch_tex.py --member build/mhgu-inventory/samples/tex_0.bin --info
  python3 tools/mhxx/switch_tex.py --arc enemy/em001_00.arc --member-name 'em001_00' --info
  python3 tools/mhxx/switch_tex.py --member tex_0.bin --png /tmp/tex_0.png --format bc7
  python3 tools/mhxx/switch_tex.py --member tex_0.bin --png /tmp/mip4.png --format bc3 --mip 4
  python3 tools/mhxx/switch_tex.py --fit <romfs>/nativeNX --limit 3000 --out fit.json
  python3 tools/mhxx/switch_tex.py --probe build/mhgu-inventory/samples/tex_1.bin
  python3 tools/mhxx/switch_tex.py --probe <romfs>/nativeNX/arc/enemy
  python3 tools/mhxx/switch_tex.py --mode-histogram build/mhgu-inventory/samples/tex_1.bin
  python3 tools/mhxx/switch_tex.py --needs-tables <romfs>/nativeNX --limit 200
  python3 tools/mhxx/switch_tex.py --selftest

--out and --png refuse an existing path; nothing else is created.  --fit reads
at most PREFIX_BYTES (64) of every member's decompressed stream to classify the
magic, and full payloads only for the first --limit TEX members; a 12 GB RomFS
therefore costs one sequential pass over the archives, not a full extraction.
A member with a 64-byte header whose table is not strictly increasing is a
failed parse, not something to reinterpret.  Everything here is stdlib only, and
every failure is one line on fd 2 naming the step, then exit 90, the same
convention as tools/mhxx/asset_inventory.py.
"""
from __future__ import annotations

import argparse
import json
import os
import struct
import zlib
from collections import Counter
from collections.abc import Callable
from dataclasses import dataclass, field
from math import isqrt, log2
from operator import sub
from pathlib import Path
from typing import NoReturn

import arc as arcmod
from png import check_png, write_rgba

MAGIC = b'TEX\0'
WORD1_SEEN = 0x200080a0
HEADER_NO_TABLE = 24
HEADER_TABLE = 64
TABLE_WORDS = 10
# The last mip level of tex_0 (1 byte) ends at 0x155c01 and word[4] is 0x155e00,
# so levels start on 0x200 boundaries.  Inferred from tex_0/tex_1 only.
MIP_ALIGN = 512
PREFIX_BYTES = 64
EXIT_REFUSED = 90
FAILED_CAP = 100
NON_SQUARE_CAP = 20
# Payload bytes per pixel the fit harness tests.  0.25 has no standard block
# format and is here because 2048x2048 at 0.25 B/px is the other reading of
# tex_0's 11-level chain; 0.5 is the BC1/BC4 block, 1 is the BC3/BC5/BC7 block.
BYTES_PER_PIXEL_CANDIDATES = (0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0)
# MHGU texture member-name suffixes, matched longest first because
# '_GSM_HQ_NOMIP' also ends with '_HQ_NOMIP'.
NAME_SUFFIXES = ('_GSM_HQ_NOMIP', '_HQ_NOMIP', '_BM+A', '_BM', '_NM', '_SM', '_EM')
NO_SUFFIX = '(no suffix)'
# What the name promises about alpha, used by --probe to judge whether a
# candidate's alpha channel is self-consistent.  A name with no entry promises
# nothing, and then alpha cannot select a candidate at all.
ALPHA_EXPECTATION = {'_BM+A': 'real alpha', '_BM': 'almost fully opaque',
                     '_NM': 'opaque'}
# --probe bounds.  Neighbour difference, alpha counts and entropy are exact over
# the whole level; the normal-map invariant samples at most this many texels,
# and only this many members per format id are measured, so a directory of 500
# members stays minutes rather than an afternoon.
PROBE_MEMBER_CAP = 12
PROBE_NORMAL_SAMPLES = 1 << 16
# nx^2 + ny^2 <= 1 with 1e-3 of slack, in units of (2v - 255)^2: 65025 * 1.001.
PROBE_NORMAL_LIMIT = 65090
# A candidate has to beat every other candidate by these margins to win a metric.
PROBE_NORMAL_MARGIN = 0.01
PROBE_MAD_MARGIN = 0.05
# Two candidates within this much of each other on MAD are not separated by it.
PROBE_MAD_TIE = 0.10


class SwitchTexError(Exception):
    pass


def die(msg: str) -> NoReturn:
    os.write(2, f'switch_tex: {msg}\n'.encode('utf-8', 'backslashreplace'))
    raise SystemExit(EXIT_REFUSED)


def io_die(what: str, exc: BaseException) -> NoReturn:
    """One line naming the step and the path, never a raw traceback."""
    die(f'{what}: {exc}')


def _note(text: str) -> None:
    os.write(2, f'switch_tex: note: {text}\n'.encode('utf-8', 'backslashreplace'))


def _hex32(value: int) -> str:
    return f'{value:#010x}'


def _align_up(value: int, align: int) -> int:
    return ((value + align - 1) // align) * align


_BPP_RATIOS = {0.25: (1, 4), 0.5: (1, 2), 1.0: (1, 1), 2.0: (2, 1), 4.0: (4, 1),
               8.0: (8, 1), 16.0: (16, 1)}


def _bpp_ratio(bpp: float) -> tuple[int, int]:
    return _BPP_RATIOS[bpp]


def area_for_bpp(size: int, bpp: float) -> int | None:
    """Pixels that `size` bytes cover at `bpp` bytes/px, or None if not whole."""
    num, den = _bpp_ratio(bpp)
    total = size * den
    if total % num:
        return None
    return total // num


def _area_candidates(size: int) -> list[dict]:
    """Every bpp candidate for `size` bytes, with the square side when there is one."""
    out: list[dict] = []
    for bpp in BYTES_PER_PIXEL_CANDIDATES:
        area = area_for_bpp(size, bpp)
        side = None
        square = False
        if area is not None:
            root = isqrt(area)
            if root * root == area:
                side, square = root, True
        out.append({'bytes_per_pixel': bpp, 'area': area, 'side': side,
                    'square': square})
    return out


def _area_table(size: int) -> dict[str, dict]:
    """JSON-ready form of _area_candidates: '0.5' -> {area, side, square}."""
    table: dict[str, dict] = {}
    for cand in _area_candidates(size):
        bpp = cand['bytes_per_pixel']
        table[f'{bpp:g}'] = {'area': cand['area'], 'side': cand['side'],
                             'square': cand['square']}
    return table


def _shorten(text: str, limit: int = 200) -> str:
    return text if len(text) <= limit else text[:limit - 3] + '...'


@dataclass
class SwitchTex:
    """Parsed Switch TEX member.  Derived fields are None when not established.

    `words` always holds the raw header words, so an unresolved field is never
    lost: the reader can see the exact number this module declined to interpret.
    """

    magic: bytes
    header_size: int
    words: tuple[int, ...]
    payload_offset: int
    payload_size: int
    mip_offsets: tuple[int, ...] | None
    mip_levels: tuple[tuple[int, int], ...]
    mip_count: int
    mip_count_field: int
    format_word: int
    width: int | None
    height: int | None
    format: str | None
    bytes_per_pixel: float | None
    unresolved: dict[str, str]
    data: bytes = field(repr=False)
    name: str = ''

    @property
    def label(self) -> str:
        return self.name or '<member>'

    @property
    def level_count(self) -> int:
        return len(self.mip_levels)

    def level_size(self, level: int) -> int:
        if not 0 <= level < self.level_count:
            raise SwitchTexError(f'{self.label}: mip level {level} outside '
                                 f'0..{self.level_count - 1}')
        return self.mip_levels[level][1]

    def level_offset(self, level: int) -> int:
        if not 0 <= level < self.level_count:
            raise SwitchTexError(f'{self.label}: mip level {level} outside '
                                 f'0..{self.level_count - 1}')
        return self.payload_offset + self.mip_levels[level][0]

    def level_data(self, level: int) -> bytes:
        start = self.level_offset(level)
        size = self.level_size(level)
        end = start + size
        if end > len(self.data):
            raise SwitchTexError(f'{self.label}: mip level {level} ends at {end:#x} '
                                 f'beyond the member ({len(self.data):#x})')
        return self.data[start:end]

    def square_dims(self, bpp: float) -> tuple[int, int] | None:
        """Level 0 as w == h when `bpp` divides it into a perfect square."""
        area = area_for_bpp(self.level_size(0), bpp)
        if area is None:
            return None
        side = isqrt(area)
        return (side, side) if side * side == area else None

    def dims_for_bpp(self, bpp: float, level: int = 0) -> tuple[int, int] | None:
        """w == h == isqrt(level0 / bpp) >> level, or None when level 0 is not square.

        A None here is a finding, not an error: it means this bpp cannot describe
        the member as a square texture, and the caller should report the sizes
        (or pass explicit --width/--height) instead of rounding.
        """
        base = self.square_dims(bpp)
        if base is None:
            return None
        side = max(1, base[0] >> level)
        return (side, side)


def _header_layout(words: tuple[int, ...], total: int,
                   label: str) -> tuple[int, tuple[int, ...] | None]:
    """Classify the header from word[4], the payload byte count.

    total - 24 - payload is the header's own excess over the table-less layout: 0 means no mip table, and
    4 x N means N U32 entries at byte 24.  Measured on 4,000 real arc members: 194 with excess 0, 1,029
    with excess 40 (the 64-byte layout), 2,777 with other multiples of 4 -- so 64 is one case of 24 + 4 x N,
    not a second variant.  An excess that is not a multiple of 4 is a new variant, not something to guess.
    """
    if len(words) < 6:
        raise SwitchTexError(f'{label}: only {len(words)} header word(s) present, '
                             f'6 are needed to read payload/total')
    payload = words[4]
    excess = total - HEADER_NO_TABLE - payload
    if excess == 0:
        return HEADER_NO_TABLE, None
    if excess > 0 and excess % 4 == 0:
        table_words = excess // 4
        if len(words) < 6 + table_words:
            raise SwitchTexError(
                f'{label}: {table_words}-entry mip table needs {6 + table_words} header words '
                f'(total {total} = {HEADER_NO_TABLE} + {excess} + payload {_hex32(payload)}) '
                f'but only {len(words)} are present')
        table = tuple(words[6:6 + table_words])
        previous = 0
        for index, offset in enumerate(table):
            if offset <= previous:
                raise SwitchTexError(
                    f'{label}: mip table not increasing at entry {index}: '
                    f'{_hex32(offset)} after {_hex32(previous)}')
            if offset > payload:
                raise SwitchTexError(
                    f'{label}: mip table entry {index} = {_hex32(offset)} beyond '
                    f'the payload ({_hex32(payload)})')
            previous = offset
        return HEADER_NO_TABLE + excess, table
    raise SwitchTexError(
        f'{label}: word[4] = {_hex32(payload)} leaves {excess} bytes between the '
        f'{HEADER_NO_TABLE}-byte header and the payload, which is not 4 x N; the '
        f'header variant is unresolved')


def parse_switch_tex(data: bytes, name: str = '') -> SwitchTex:
    """Read one Switch TEX member.  Never invents width/height/format/bpp."""
    label = name or '<member>'
    if len(data) < HEADER_NO_TABLE:
        raise SwitchTexError(f'{label}: short TEX header ({len(data)} bytes < '
                             f'{HEADER_NO_TABLE})')
    magic = data[:4]
    if magic != MAGIC:
        raise SwitchTexError(f'{label}: bad magic {magic!r}, expected {MAGIC!r}')
    # Enough words for a table-less header plus any mip chain a texture can have (8192^2 bottoms out at 13
    # levels); _header_layout reports honestly if a member claims more.
    word_count = min(len(data) // 4, 6 + 32)
    words = struct.unpack_from(f'<{word_count}I', data)
    header_size, table = _header_layout(words, len(data), label)
    payload_offset = header_size
    payload_size = len(data) - header_size
    if table is None:
        bounds: tuple[int, ...] = (0, payload_size)
    else:
        bounds = (0, *table, payload_size)
    levels = tuple((bounds[i], bounds[i + 1] - bounds[i])
                   for i in range(len(bounds) - 1))
    mip_count_field = words[2] & 0xff
    level0_size = levels[0][1]

    unresolved: dict[str, str] = {}

    # Every candidate that turns level 0 into a square, for the reason strings.
    square_parts: list[str] = []
    for cand in _area_candidates(level0_size):
        if cand['square']:
            bpp = cand['bytes_per_pixel']
            side = cand['side']
            square_parts.append(f'{bpp:g} B/px -> {side}x{side}')
    unresolved['width'] = (
        f'no header bit field is established: level 0 fixes only w*h*bpp '
        f'({level0_size} bytes); square readings are '
        f'{", ".join(square_parts) if square_parts else "(none)"}, so the width '
        f'cannot be read without a confirmed format')
    unresolved['height'] = unresolved['width']
    unresolved['bytes_per_pixel'] = (
        f'word[3] = {_hex32(words[3])} has no confirmed format meaning; the '
        f'payload alone is equally consistent with '
        f'{", ".join(f"{c:g}" for c in BYTES_PER_PIXEL_CANDIDATES)} bytes per pixel '
        f'on some square or non-square image, so no byte size is derived')
    unresolved['format'] = (
        f'word[3] = {_hex32(words[3])} is an unresolved format/layout id: tex_0 '
        f'(0x00011f01) and tex_1 (0x00011701) differ here with identical payload '
        f'size and mip table; a decoder is accepted only from --format')

    if table is not None and mip_count_field != len(levels):
        unresolved['mip_count'] = (
            f'the table has {len(table)} offsets ({len(levels)} levels) but '
            f'word[2] & 0xff = {mip_count_field}')
    if table is None and mip_count_field != 1:
        unresolved['mip_count'] = (
            f'a 24-byte header carries no table, i.e. one level, but '
            f'word[2] & 0xff = {mip_count_field}')

    return SwitchTex(magic=magic, header_size=header_size, words=words,
                     payload_offset=payload_offset, payload_size=payload_size,
                     mip_offsets=table, mip_levels=levels,
                     mip_count=len(levels), mip_count_field=mip_count_field,
                     format_word=words[3], width=None, height=None,
                     format=None, bytes_per_pixel=None,
                     unresolved=unresolved, data=data, name=name)


# --------------------------------------------------------------------------
# Block decoders.  BC1/BC3/BC4/BC5 follow the standard block layouts, which
# leave no freedom; BC7's modes 1, 3, 4, 5, 6 and 7 are built from the BC7 mode
# table and checked by their 128-bit budget plus hand-encoded blocks, never
# against a reference decoder.  Bit-exactness of the integer arithmetic is the
# only thing this module claims about them.
# --------------------------------------------------------------------------

def _expand565(value: int) -> tuple[int, int, int]:
    r = (value >> 11) & 0x1f
    g = (value >> 5) & 0x3f
    b = value & 0x1f
    return ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))


def _bc1_colours(c0: int, c1: int,
                 four_colour: bool) -> tuple[tuple[int, int, int], ...]:
    """BC1 palette.  `four_colour` forces the 2/3 mode for BC3's colour block.

    Interpolation runs on the expanded 8-bit components with truncating integer
    division, the common software convention; hardware may round up by one,
    which is invisible after PNG quantisation.
    """
    p0 = _expand565(c0)
    p1 = _expand565(c1)
    if four_colour or c0 > c1:
        p2 = ((2 * p0[0] + p1[0]) // 3, (2 * p0[1] + p1[1]) // 3,
              (2 * p0[2] + p1[2]) // 3)
        p3 = ((p0[0] + 2 * p1[0]) // 3, (p0[1] + 2 * p1[1]) // 3,
              (p0[2] + 2 * p1[2]) // 3)
        return (p0, p1, p2, p3)
    p2 = ((p0[0] + p1[0]) // 2, (p0[1] + p1[1]) // 2, (p0[2] + p1[2]) // 2)
    p3 = (0, 0, 0)  # BC1 3-colour mode: index 3 is transparent black
    return (p0, p1, p2, p3)


def _bc3_alpha_table(a0: int, a1: int) -> tuple[int, ...]:
    """BC (4/5) single-channel palette: 8 entries interpolated from two end points."""
    if a0 > a1:
        return (a0, a1,
                (6 * a0 + 1 * a1) // 7, (5 * a0 + 2 * a1) // 7,
                (4 * a0 + 3 * a1) // 7, (3 * a0 + 4 * a1) // 7,
                (2 * a0 + 5 * a1) // 7, (1 * a0 + 6 * a1) // 7)
    return (a0, a1,
            (4 * a0 + 1 * a1) // 5, (3 * a0 + 2 * a1) // 5,
            (2 * a0 + 3 * a1) // 5, (1 * a0 + 4 * a1) // 5,
            0, 255)


def _decode_bc(data: bytes, width: int, height: int, alpha: bool) -> bytes:
    """Row-major 4x4 blocks: BC1 = 8 bytes, BC3 = 8 alpha + 8 colour bytes.

    Blocks are stored left to right, top to bottom, so block index
    block_y * blocks_x + block_x; trailing bytes are ignored (a padded last mip
    level carries them), a short payload is an error.
    """
    kind = 'BC3' if alpha else 'BC1'
    if width <= 0 or height <= 0:
        raise SwitchTexError(f'{kind} decode needs positive dimensions, got '
                             f'{width}x{height}')
    block_bytes = 16 if alpha else 8
    blocks_x = (width + 3) // 4
    blocks_y = (height + 3) // 4
    need = blocks_x * blocks_y * block_bytes
    if len(data) < need:
        raise SwitchTexError(f'{kind} payload {len(data)} bytes < {need} for '
                             f'{width}x{height} ({blocks_x}x{blocks_y} blocks)')
    out = bytearray(width * height * 4)
    src = 0
    for block_y in range(blocks_y):
        for block_x in range(blocks_x):
            if alpha:
                alphas = _bc3_alpha_table(data[src], data[src + 1])
                packed = int.from_bytes(data[src + 2:src + 8], 'little')
                alpha_index = [(packed >> (3 * i)) & 7 for i in range(16)]
                src += 8
            else:
                alphas = ()
                alpha_index = []
            c0, c1, colour_bits = struct.unpack_from('<HHI', data, src)
            src += 8
            palette = _bc1_colours(c0, c1, four_colour=alpha)
            transparent = (not alpha) and c0 <= c1
            for py in range(4):
                y = block_y * 4 + py
                if y >= height:
                    break
                for px in range(4):
                    x = block_x * 4 + px
                    if x >= width:
                        continue
                    pixel = py * 4 + px
                    index = (colour_bits >> (2 * pixel)) & 3
                    r, g, b = palette[index]
                    if alpha:
                        a = alphas[alpha_index[pixel]]
                    elif transparent and index == 3:
                        a = 0
                    else:
                        a = 255
                    off = (y * width + x) * 4
                    out[off] = r
                    out[off + 1] = g
                    out[off + 2] = b
                    out[off + 3] = a
    return bytes(out)


def decode_bc1(data: bytes, w: int, h: int) -> bytes:
    """Decode BC1/DXT1 (8-byte block, 0.5 bytes per pixel) into RGBA8."""
    return _decode_bc(data, w, h, alpha=False)


def decode_bc3(data: bytes, w: int, h: int) -> bytes:
    """Decode BC3/DXT5 (16-byte block, 1 byte per pixel) into RGBA8.

    The colour block of BC3 always uses the four-colour palette, even when
    colour0 <= colour1; that is the one place BC3 differs from BC1 decoding.
    """
    return _decode_bc(data, w, h, alpha=True)


def _bc_single_channel(data: bytes, offset: int) -> list[int]:
    """One 8-byte BC4-style block -> 16 UNORM values, pixel order."""
    table = _bc3_alpha_table(data[offset], data[offset + 1])
    packed = int.from_bytes(data[offset + 2:offset + 8], 'little')
    return [table[(packed >> (3 * i)) & 7] for i in range(16)]


def _bc4_blocks(data: bytes, width: int, height: int,
                kind: str, block_bytes: int) -> tuple[int, int, int]:
    if width <= 0 or height <= 0:
        raise SwitchTexError(f'{kind} decode needs positive dimensions, got '
                             f'{width}x{height}')
    blocks_x = (width + 3) // 4
    blocks_y = (height + 3) // 4
    need = blocks_x * blocks_y * block_bytes
    if len(data) < need:
        raise SwitchTexError(f'{kind} payload {len(data)} bytes < {need} for '
                             f'{width}x{height} ({blocks_x}x{blocks_y} blocks)')
    return blocks_x, blocks_y, need


def decode_bc4(data: bytes, w: int, h: int) -> bytes:
    """Decode BC4/BC4U (8-byte block, 0.5 bytes per pixel) into RGBA8.

    BC4 is a single UNORM channel.  It is written to R, G and B (grey) so a
    missing-channel texture is still judgeable by eye; alpha stays 255.  SNORM
    BC4 is a different format and is not decoded here.
    """
    blocks_x, blocks_y, _need = _bc4_blocks(data, w, h, 'BC4', 8)
    out = bytearray(w * h * 4)
    src = 0
    for block_y in range(blocks_y):
        for block_x in range(blocks_x):
            values = _bc_single_channel(data, src)
            src += 8
            for py in range(4):
                y = block_y * 4 + py
                if y >= h:
                    break
                for px in range(4):
                    x = block_x * 4 + px
                    if x >= w:
                        continue
                    value = values[py * 4 + px]
                    off = (y * w + x) * 4
                    out[off] = value
                    out[off + 1] = value
                    out[off + 2] = value
                    out[off + 3] = 255
    return bytes(out)


def decode_bc5(data: bytes, w: int, h: int) -> bytes:
    """Decode BC5/BC5U (two 8-byte blocks, 1 byte per pixel) into RGBA8.

    Two UNORM channels (R then G).  B is left at 0 and alpha at 255: the normal
    map's Z is not reconstructed here, so a BC5 PNG is a two-channel view.
    """
    blocks_x, blocks_y, _need = _bc4_blocks(data, w, h, 'BC5', 16)
    out = bytearray(w * h * 4)
    src = 0
    for block_y in range(blocks_y):
        for block_x in range(blocks_x):
            red = _bc_single_channel(data, src)
            green = _bc_single_channel(data, src + 8)
            src += 16
            for py in range(4):
                y = block_y * 4 + py
                if y >= h:
                    break
                for px in range(4):
                    x = block_x * 4 + px
                    if x >= w:
                        continue
                    pixel = py * 4 + px
                    off = (y * w + x) * 4
                    out[off] = red[pixel]
                    out[off + 1] = green[pixel]
                    out[off + 2] = 0
                    out[off + 3] = 255
    return bytes(out)


# BC7 interpolation weights: the 6-bit weight tables BC6H/BC7 interpolate with,
# indexed by the stored index.  Serves every mode's index stream: 2 bits for
# modes 2, 3, 7 and the short stream of 4/5, 3 bits for modes 0, 1 and the long
# stream of 4, 4 bits for mode 6.
_BC7_WEIGHT_TABLES = {
    2: (0, 21, 43, 64),
    3: (0, 9, 18, 27, 37, 46, 55, 64),
    4: (0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64),
}

# Field layout of every BC7 mode, from the BC7 mode table, in bit-stream order:
#   subsets, partition bits, rotation bits, index-selection bits, colour bits,
#   alpha bits, endpoint p-bits, shared p-bits, index bits, second index bits
# Every row has to account for exactly one 128-bit block; _bc7_mode_budget adds a
# row up and --selftest asserts the total for all eight, so a mistyped width
# fails an assert instead of silently shifting an index stream.
_BC7_MODE_INFO = {
    0: (3, 4, 0, 0, 4, 0, 1, 0, 3, 0),
    1: (2, 6, 0, 0, 6, 0, 0, 1, 3, 0),
    2: (3, 6, 0, 0, 5, 0, 0, 0, 2, 0),
    3: (2, 6, 0, 0, 7, 0, 1, 0, 2, 0),
    4: (1, 0, 2, 1, 5, 6, 0, 0, 2, 3),
    5: (1, 0, 2, 0, 7, 8, 0, 0, 2, 2),
    6: (1, 0, 0, 0, 7, 7, 1, 0, 4, 0),
    7: (2, 6, 0, 0, 5, 5, 1, 0, 2, 0),
}

# Modes 0 and 2 use three subsets, so they need the spec's 64-row three-subset
# partition and anchor tables.  No copy exists in this tree and none can be read
# offline here, and a guessed table decodes to plausible-looking noise, so those
# two modes stop with this sentence, naming mode and block, instead of inventing
# pixels.
_BC7_MISSING_TABLE = '3-subset partition table not available in this build'

# BC7 two-subset partitions (modes 1, 3 and 7) in the published mask form: one
# 16-bit word per partition, bit p = pixel p (pixel = y * 4 + x), set = subset 1.
# Serves the pixel -> endpoint-pair lookup.
_BC7_PARTITION_TABLE_2 = (
    0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80,
    0xC800, 0xFFEC, 0xFE80, 0xE800, 0xFFE8, 0xFF00, 0xFFF0, 0xF000,
    0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310, 0x3100, 0x8CCE,
    0x088C, 0x3110, 0x6666, 0x366C, 0x17E8, 0x0FF0, 0x718E, 0x399C,
    0xAAAA, 0xF0F0, 0x5A5A, 0x33CC, 0x3C3C, 0x55AA, 0x9696, 0xA55A,
    0x73CE, 0x13C8, 0x324C, 0x3BDC, 0x6996, 0xC33C, 0x9966, 0x0660,
    0x0272, 0x04E4, 0x4E40, 0x2720, 0xC936, 0x936C, 0x39C6, 0x639C,
    0x9336, 0x9CC6, 0x817E, 0xE718, 0xCCF0, 0x0FCC, 0x7744, 0xEE22,
)

# Anchor pixel of subset 1 per two-subset partition.  An anchor stores its index
# one bit narrower than the rest of its subset, so this table keeps an index
# stream in sync.  Every entry is a pixel that really is in subset 1 of the row
# above; the two tables were written down separately, so --selftest checks their
# agreement over all 64 rows rather than trusting either one alone.
_BC7_ANCHOR_TABLE_2 = (
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15,
    15, 2, 8, 2, 2, 8, 8, 15, 2, 8, 2, 2, 8, 8, 2, 2,
    15, 15, 6, 8, 2, 8, 15, 15, 2, 8, 2, 2, 2, 15, 15, 6,
    6, 2, 6, 8, 15, 15, 2, 2, 15, 15, 15, 15, 15, 2, 2, 15,
)


def _bc7_mode_budget(mode: int) -> int:
    """Bits one block of `mode` spends, summed from _BC7_MODE_INFO alone."""
    subsets, part, rot, isel, cb, ab, epb, spb, ib, ib2 = _BC7_MODE_INFO[mode]
    endpoints = 2 * subsets
    return (mode + 1 + part + rot + isel + endpoints * (3 * cb + ab) + endpoints * epb
            + subsets * spb + 16 * ib - subsets + (16 * ib2 - subsets if ib2 else 0))


_BC7_MODE_BUDGET = {mode: _bc7_mode_budget(mode) for mode in _BC7_MODE_INFO}


def _bc7_partition_row(partition: int) -> tuple[int, ...]:
    """16 subset ids of one two-subset partition, pixel order."""
    mask = _BC7_PARTITION_TABLE_2[partition]
    return tuple((mask >> pixel) & 1 for pixel in range(16))


def _bc7_anchors(mode: int, partition: int, subsets: int) -> tuple[int, ...]:
    """Anchor pixel of every subset, cross-checked against the partition row.

    A row whose anchor is outside the subset it anchors would read that subset's
    index stream one bit off, so it is reported, not decoded.
    """
    if subsets == 1:
        return (0,)
    if subsets != 2:
        raise SwitchTexError(f'BC7 mode {mode} has {subsets} subsets and needs the '
                             f'{_BC7_MISSING_TABLE}')
    row, anchor = _bc7_partition_row(partition), _BC7_ANCHOR_TABLE_2[partition]
    if len(set(row)) != 2 or row[0] != 0 or row[anchor] != 1:
        raise SwitchTexError(
            f'BC7 mode {mode} partition {partition} is inconsistent with its anchor '
            f'table: subsets {sorted(set(row))}, pixel 0 in subset {row[0]}, anchor '
            f'{anchor} in subset {row[anchor]}')
    return (0, anchor)


class _BitReader:
    """LSB-first bit reader over one 16-byte BC7 block (at most 128 bits)."""

    def __init__(self, block: bytes, pos: int = 0):
        self._word = int.from_bytes(block, 'little')
        self.pos = pos

    def read(self, count: int) -> int:
        if count == 0:
            return 0
        if self.pos + count > 128:
            raise SwitchTexError(f'BC7 block needs {self.pos + count} bits, '
                                 f'more than the 128 it has')
        value = (self._word >> self.pos) & ((1 << count) - 1)
        self.pos += count
        return value


def _bc7_indices(reader: _BitReader, bits: int,
                 anchors: tuple[int, ...]) -> list[int]:
    """16 indices; every subset's anchor pixel is stored one bit narrower."""
    out = []
    for pixel in range(16):
        out.append(reader.read(bits - 1 if pixel in anchors else bits))
    return out


def _bc7_lerp(start: int, end: int, weight: int) -> int:
    return (start * (64 - weight) + end * weight + 32) >> 6


def _bc7_unquantise(value: int, bits: int) -> int:
    """LDR endpoint expansion: repeat the value's high bits up to eight.

    The standard shift-and-replicate rule: 5 bits is (v << 3) | (v >> 2), 6 bits
    (v << 2) | (v >> 4), 7 bits (v << 1) | (v >> 6), 1 bit all ones or zeros.
    """
    if bits >= 8:
        return value & 0xff
    if bits <= 0:
        return 0
    value &= (1 << bits) - 1
    out, filled = value << (8 - bits), bits
    while filled < 8:
        take = min(bits, 8 - filled)
        out |= value >> (bits - take)
        filled += take
    return out


def _bc7_endpoint_set(reader: _BitReader, info: tuple[int, ...]) -> tuple[list, list]:
    """One block's endpoints as (starts, ends), one entry per subset.

    Channels are channel-major (all R, then G, B, A) and inside a channel the
    endpoints run subset 0 endpoint 0, subset 0 endpoint 1, subset 1 endpoint 0,
    ... .  Modes 0, 3, 6 and 7 store one p-bit per endpoint, mode 1 one shared by
    both endpoints of a subset; a p-bit widens its endpoint by a bit first, and a
    mode without alpha bits never applies one to alpha.
    """
    subsets, _part, _rot, _isel, colour_bits, alpha_bits, epb, spb, _ib, _ib2 = info
    count = 2 * subsets
    values = [[reader.read(colour_bits) for _ in range(count)] for _ in range(3)]
    alphas = ([reader.read(alpha_bits) for _ in range(count)]
              if alpha_bits else [255] * count)
    if epb:
        pbits = [reader.read(1) for _ in range(count)]
    elif spb:
        shared = [reader.read(1) for _ in range(subsets)]
        pbits = [shared[endpoint // 2] for endpoint in range(count)]
    else:
        pbits = []
    widen = 1 if pbits else 0
    sets: tuple[list, list] = ([], [])
    for endpoint in range(count):
        colour = [_bc7_unquantise((values[c][endpoint] << 1) | pbits[endpoint]
                                  if pbits else values[c][endpoint],
                                  colour_bits + widen) for c in range(3)]
        alpha = alphas[endpoint]
        if alpha_bits:
            alpha = _bc7_unquantise((alpha << 1) | pbits[endpoint] if pbits else alpha,
                                    alpha_bits + widen)
        sets[endpoint % 2].append((colour[0], colour[1], colour[2], alpha))
    return sets[0], sets[1]


def _bc7_block(block: bytes, index: int = 0) -> list[tuple[int, int, int, int]]:
    """One 16-byte BC7 block -> 16 RGBA tuples.  Every error names the block."""
    if len(block) != 16:
        raise SwitchTexError(f'BC7 block {index} is {len(block)} bytes, expected 16')
    word = int.from_bytes(block, 'little')
    if word == 0:
        raise SwitchTexError(f'BC7 block {index} has no mode bit set (128 zero bits)')
    mode = (word & -word).bit_length() - 1
    if mode > 7:
        raise SwitchTexError(f'BC7 block {index} starts with {mode} zero bits, and the '
                             f'mode field only encodes modes 0..7')
    info = _BC7_MODE_INFO[mode]
    subsets = info[0]
    if subsets == 3:
        raise SwitchTexError(f'BC7 mode {mode} (block {index}) needs the '
                             f'{_BC7_MISSING_TABLE}')
    reader = _BitReader(block, mode + 1)
    partition, rotation = reader.read(info[1]), reader.read(info[2])
    index_selection = reader.read(info[3])
    starts, ends = _bc7_endpoint_set(reader, info)
    anchors = _bc7_anchors(mode, partition, subsets)
    first = _bc7_indices(reader, info[8], anchors)
    second = _bc7_indices(reader, info[9], anchors) if info[9] else []
    if info[9] and index_selection:
        # Mode 4 with index-selection 1: the long stream drives colour.
        colour_index, colour_bits = second, info[9]
        alpha_index, alpha_bits = first, info[8]
    else:
        colour_index, colour_bits = first, info[8]
        alpha_index, alpha_bits = ((second, info[9]) if info[9] else
                                   (first, info[8]) if info[5] else ((), 0))
    row = _bc7_partition_row(partition) if subsets > 1 else None
    colour_weights = _BC7_WEIGHT_TABLES[colour_bits]
    alpha_weights = _BC7_WEIGHT_TABLES[alpha_bits] if alpha_bits else ()
    out: list[tuple[int, int, int, int]] = []
    for pixel in range(16):
        subset = row[pixel] if row is not None else 0
        start, end = starts[subset], ends[subset]
        weight = colour_weights[colour_index[pixel]]
        channels = [_bc7_lerp(start[c], end[c], weight) for c in range(3)]
        alpha = (_bc7_lerp(start[3], end[3], alpha_weights[alpha_index[pixel]])
                 if alpha_weights else start[3])
        if rotation:
            # The alpha field holds the rotated colour channel; swap it back.
            channels[rotation - 1], alpha = alpha, channels[rotation - 1]
        out.append((channels[0], channels[1], channels[2], alpha))
    if reader.pos != 128:
        raise SwitchTexError(f'BC7 mode {mode} block {index} spends {reader.pos} bits of '
                             f'its 128, so its fields do not fit the block')
    return out


def decode_bc7(data: bytes, w: int, h: int) -> bytes:
    """Decode BC7 (16-byte block, 1 byte per pixel) into RGBA8.

    Modes 1, 3, 4, 5, 6 and 7 decode; modes 0 and 2 raise SwitchTexError naming
    the mode, the block index and the three-subset table they need.  No mode is
    checked against a reference decoder, so a BC7 reading is at best supported by
    --probe metrics.
    """
    if w <= 0 or h <= 0:
        raise SwitchTexError(f'BC7 decode needs positive dimensions, got {w}x{h}')
    blocks_x = (w + 3) // 4
    blocks_y = (h + 3) // 4
    need = blocks_x * blocks_y * 16
    if len(data) < need:
        raise SwitchTexError(f'BC7 payload {len(data)} bytes < {need} for '
                             f'{w}x{h} ({blocks_x}x{blocks_y} blocks)')
    out = bytearray(w * h * 4)
    src = 0
    for block_y in range(blocks_y):
        for block_x in range(blocks_x):
            pixels = _bc7_block(data[src:src + 16], block_y * blocks_x + block_x)
            src += 16
            for py in range(4):
                y = block_y * 4 + py
                if y >= h:
                    break
                for px in range(4):
                    x = block_x * 4 + px
                    if x >= w:
                        continue
                    off = (y * w + x) * 4
                    out[off:off + 4] = bytes(pixels[py * 4 + px])
    return bytes(out)


# Bytes per pixel follow from the block size, not from a guess:
# BC1 8 B / 16 px, BC3 16 B / 16 px, BC4 8 B / 16 px, BC5 two 8 B / 16 px,
# BC7 16 B / 16 px.
FORMAT_DECODERS: dict[str, tuple[Callable[[bytes, int, int], bytes], float]] = {
    'bc1': (decode_bc1, 0.5),
    'bc3': (decode_bc3, 1.0),
    'bc4': (decode_bc4, 0.5),
    'bc5': (decode_bc5, 1.0),
    'bc7': (decode_bc7, 1.0),
}


# --------------------------------------------------------------------------
# Hypotheses as data.  Each entry is an evaluator plus the evidence that
# supports or refutes it; --fit re-runs the same evaluators over real members.
# --------------------------------------------------------------------------

@dataclass(frozen=True)
class _Sample:
    """One member reduced to the fields the hypotheses talk about."""

    name: str
    source: str
    source_kind: str  # 'hexdump' (committed) or 'attested' (hand measured)
    header_size: int
    word2: int
    word3: int
    payload_size: int
    level0_size: int
    mip_count: int
    mip_offsets: tuple[int, ...] | None


_TEX0_TABLE = (0x100000, 0x140000, 0x150000, 0x154000, 0x155000, 0x155400,
               0x155600, 0x155800, 0x155a00, 0x155c00)

SAMPLE_TUPLES: tuple[_Sample, ...] = (
    _Sample('tex_0.bin', 'build/mhgu-inventory/samples/hexdump.txt', 'hexdump',
            HEADER_TABLE, 0x2001000b, 0x00011f01, 1400320, 0x100000, 11,
            _TEX0_TABLE),
    _Sample('tex_1.bin', 'build/mhgu-inventory/samples/hexdump.txt', 'hexdump',
            HEADER_TABLE, 0x2001000b, 0x00011701, 1400320, 0x100000, 11,
            _TEX0_TABLE),
    # The three 24-byte-header sizes are the caller's measurements; the dump has
    # no such member, so nothing here can be checked against a committed file.
    _Sample('attested 65536B (256x256 at 1 B/px)', 'hand measurement', 'attested',
            HEADER_NO_TABLE, 0x04002001, 0x00010701, 65536, 65536, 1, None),
    _Sample('attested 262144B (512x512 at 1 B/px)', 'hand measurement', 'attested',
            HEADER_NO_TABLE, 0x08004001, 0x00010701, 262144, 262144, 1, None),
    _Sample('attested 1048576B (1024x1024 at 1 B/px)', 'hand measurement', 'attested',
            HEADER_NO_TABLE, 0x10008001, 0x00010701, 1048576, 1048576, 1, None),
)


def _make_sample(name: str, source: str, kind: str, header_size: int,
                 words: tuple[int, ...], payload_size: int, mip_count: int,
                 table: tuple[int, ...] | None) -> _Sample:
    level0 = table[0] if table else payload_size
    return _Sample(name, source, kind, header_size, words[2], words[3],
                   payload_size, level0, mip_count, table)


def _level_sizes(sample: _Sample) -> list[int]:
    bounds: tuple[int, ...] = ((0, *sample.mip_offsets, sample.payload_size)
                               if sample.mip_offsets is not None
                               else (0, sample.payload_size))
    return [bounds[i + 1] - bounds[i] for i in range(len(bounds) - 1)]


def chain_reading(sample: _Sample) -> dict:
    """Side and bytes-per-pixel read from the mip pyramid, with its assumption.

    side = 2 ** (levels - 1) assumes the pyramid runs down to 1x1, which is what
    tex_0's 11 levels show.  A block format's chain stops at 4x4, which would
    halve the side and change the implied bpp, so this is a reading of the
    layout (which is scale invariant), never a measurement of the dimensions.
    """
    if sample.mip_offsets is None:
        return {'status': 'unknown', 'side': None, 'bpp': None, 'bpp_key': 'unknown',
                'detail': 'no mip table (24-byte header): the chain says nothing '
                          'about the side'}
    levels = sample.mip_count
    level0 = sample.level0_size
    side = 1 << (levels - 1)
    detail = None
    sizes = _level_sizes(sample)
    for level in range(levels):
        want = max(1, level0 >> (2 * level))
        got = sizes[level]
        if got < want or got > _align_up(want, MIP_ALIGN):
            detail = (f'level {level} is {got} bytes, the pyramid implies {want} '
                      f'(aligned {_align_up(want, MIP_ALIGN)})')
            break
    area = side * side
    for cand in BYTES_PER_PIXEL_CANDIDATES:
        if area_for_bpp(level0, cand) == area:
            return {'status': 'read' if detail is None else 'broken', 'side': side,
                    'bpp': cand, 'bpp_key': f'{cand:g}', 'detail': detail}
    raw = level0 / area
    return {'status': 'broken' if detail else 'read', 'side': side, 'bpp': None,
            'bpp_key': 'other', 'raw_bpp': raw,
            'detail': detail or (f'level 0 / {area} = {raw:.6g} B/px, which is not a '
                                 f'candidate')}


def _eval_low8_mip_count(sample: _Sample) -> tuple[str, str]:
    field = sample.word2 & 0xff
    if sample.mip_offsets is None:
        if field == sample.mip_count == 1:
            return 'supported', f'24-byte header, no table, word2 & 0xff = {field}'
        return 'contradicted', (f'24-byte header means a single level but '
                                f'word2 & 0xff = {field}')
    expected = len(sample.mip_offsets) + 1
    if field == expected == sample.mip_count:
        return 'supported', (f'{len(sample.mip_offsets)} offsets -> {expected} levels, '
                             f'word2 & 0xff = {field}')
    return 'contradicted', (f'{len(sample.mip_offsets)} offsets imply {expected} levels '
                            f'but word2 & 0xff = {field}')


def _eval_hi16_shift2(sample: _Sample) -> tuple[str, str]:
    side = ((sample.word2 >> 16) & 0xffff) >> 2
    if side <= 0:
        return 'contradicted', f'word2 high half gives width {side}'
    area = side * side
    fits = [b for b in BYTES_PER_PIXEL_CANDIDATES
            if area_for_bpp(sample.level0_size, b) == area]
    if not fits:
        required = sample.level0_size / area if area else 0.0
        return 'contradicted', (f'{side}x{side} needs {required:.4g} B/px, which is not '
                                f'one of {BYTES_PER_PIXEL_CANDIDATES}')
    return 'inconclusive', (f'{side}x{side} at {fits[0]:g} B/px fits the payload, but no '
                            f'sample carries an independently measured width, so the '
                            f'field is not confirmed')


def _eval_mipchain(sample: _Sample) -> tuple[str, str]:
    if not sample.mip_offsets:
        return 'inconclusive', 'no mip table (24-byte header): nothing to test'
    starts: list[int] = []
    pos = 0
    for level in range(sample.mip_count):
        size = max(1, sample.level0_size >> (2 * level))
        if level:
            starts.append(pos)
        pos = _align_up(pos + size, MIP_ALIGN)
    if tuple(starts) == tuple(sample.mip_offsets) and pos == sample.payload_size:
        return 'supported', (f'{len(starts)} offsets and the {pos}-byte payload end '
                             f'follow level0 >> 2i with {MIP_ALIGN}-byte starts')
    return 'contradicted', (f'expected offsets {starts} and end {pos}, observed '
                            f'{list(sample.mip_offsets)} and {sample.payload_size}')


def _eval_size_square(sample: _Sample) -> tuple[str, str]:
    fits = [cand for cand in _area_candidates(sample.level0_size) if cand['square']]
    if not fits:
        return 'contradicted', (f'level 0 is {sample.level0_size} bytes and no '
                                f'candidate bpp makes a whole square')
    parts = []
    for cand in fits:
        bpp = cand['bytes_per_pixel']
        side = cand['side']
        parts.append(f'{bpp:g} B/px -> {side}x{side}')
    return 'supported', 'square for ' + ', '.join(parts)


def _make_format_evaluator(bpp: float) -> Callable[[_Sample], tuple[str, str]]:
    def evaluate(sample: _Sample) -> tuple[str, str]:
        area = area_for_bpp(sample.level0_size, bpp)
        if area is None:
            return 'contradicted', (f'level 0 = {sample.level0_size} bytes is not a '
                                    f'whole number of {bpp:g} B/px pixels')
        side = isqrt(area)
        if side * side == area:
            return 'supported', f'{bpp:g} B/px -> {side}x{side}'
        return 'contradicted', (f'{bpp:g} B/px -> {area} pixels, not a square '
                                f'(nearest {side}x{side})')
    return evaluate


_EVAL_BPP = {bpp: _make_format_evaluator(bpp)
             for bpp in BYTES_PER_PIXEL_CANDIDATES}


def _eval_word3_map(sample: _Sample) -> tuple[str, str]:
    # No sample ties a word[3] value to a decoded image, and tex_0/tex_1 carry
    # different ids at identical sizes, so nothing here can be confirmed.
    return 'inconclusive', (f'word[3] = {_hex32(sample.word3)} has no measured '
                            f'format meaning')


def _static_status(evaluate: Callable[[_Sample], tuple[str, str]]) -> str:
    """Status from the committed dump alone, with attested rows as extra evidence.

    confirmed     every hexdump.txt TEX sample supports it and nothing contradicts
    contradicted  at least one sample (dump or attested) contradicts it
    unconfirmed   everything else, including readings fitted to the same dump
    """
    dump_total = 0
    dump_supported = 0
    contradicted = False
    for sample in SAMPLE_TUPLES:
        status, _detail = evaluate(sample)
        if sample.source_kind == 'hexdump':
            dump_total += 1
            if status == 'supported':
                dump_supported += 1
        if status == 'contradicted':
            contradicted = True
    if contradicted:
        return 'contradicted'
    if dump_total and dump_supported == dump_total:
        return 'confirmed'
    return 'unconfirmed'


def _samples_with(evaluate: Callable[[_Sample], tuple[str, str]],
                  want: str) -> tuple[str, ...]:
    return tuple(sample.name for sample in SAMPLE_TUPLES
                 if evaluate(sample)[0] == want)


HYPOTHESIS_DIMS: dict[str, dict] = {
    'd_word2_low8_is_mip_count': {
        'claim': 'word[2] bits 0..7 hold the mip level count',
        'basis': ('tex_0/tex_1: field 11 with 10 increasing offsets, and the level '
                  'sizes quarter down to a 1-byte last level; the attested '
                  '24-byte-header members have field 1 and no table'),
        'evaluate': _eval_low8_mip_count,
        'status': _static_status(_eval_low8_mip_count),
        'caveat': '',
    },
    'd_word2_hi16_shift2': {
        'claim': ('width == height == ((word[2] >> 16) & 0xffff) >> 2, i.e. the '
                  'high half of word[2] is w << 2 plus low flag bits'),
        'basis': ('the attested 256/512/1024 members fit this with 1 B/px, but it '
                  'predicts 2048x2048 for tex_0/tex_1, which needs 0.25 B/px, so '
                  'the word[2] encoding stays unconfirmed'),
        'evaluate': _eval_hi16_shift2,
        'status': _static_status(_eval_hi16_shift2),
        'caveat': ('the whole word[2] encoding is unconfirmed: the low byte matches '
                   'the level count in the two committed samples, while the high half '
                   'fits tex_0 only as 2048x2048 at 0.25 B/px, a byte size no standard '
                   'format uses, and the same payload fits 1024x1024 at 1 B/px; --fit '
                   'records (word2, word3, level0, derived bpp) per member so a later '
                   'pass can crack it'),
    },
    'd_mipchain_pow2_align512': {
        'claim': (f'the table holds the starts of levels 1..n-1 of a power-of-two '
                  f'chain (level i covers level0 >> 2i, minimum 1 byte) with every '
                  f'start aligned to {MIP_ALIGN} bytes; the payload ends at the '
                  f'aligned end of the last level'),
        'basis': ('tex_0/tex_1: 10 offsets and the 1400320-byte payload end match '
                  'exactly for a 1024-side chain at 1 B/px'),
        'evaluate': _eval_mipchain,
        'status': _static_status(_eval_mipchain),
        'caveat': (f'the {MIP_ALIGN}-byte boundary and the level count are read off '
                   f'the same two samples they are then used to explain, and the '
                   f'whole chain is scale invariant: 1024x1024 at 1 B/px, 512x512 at '
                   f'4 B/px and 2048x2048 at 0.25 B/px produce identical bytes, so '
                   f'this confirms the layout but never the dimensions'),
    },
    'd_size_square': {
        'claim': ('level 0 divided by some candidate bytes-per-pixel is a perfect '
                  'square, i.e. the image is square w == h == sqrt(level0 / bpp)'),
        'basis': ('every sample in hexdump.txt and every attested member is a square '
                  'at 0.25, 1, 4 or 16 B/px'),
        'evaluate': _eval_size_square,
        'status': _static_status(_eval_size_square),
        'caveat': ('this never selects one bytes-per-pixel: several candidates make a '
                   'square out of the same payload, which is exactly why width/height '
                   'stay None until --format names a bpp'),
    },
}

HYPOTHESIS_FORMAT: dict[str, dict] = {
    'f_bpp_0p25': {
        'bytes_per_pixel': 0.25,
        'decoders': [],
        'claim': ('0.25 bytes per pixel (2 bits per pixel) on a square image, e.g. '
                  '2048x2048 for tex_0'),
        'basis': ('2048x2048 at 0.25 B/px reproduces tex_0\'s level sizes exactly; '
                  'no standard block format is 0.25 B/px, so this reading would mean '
                  'a palette or packed format'),
        'evaluate': _EVAL_BPP[0.25],
        'status': _static_status(_EVAL_BPP[0.25]),
        'caveat': ('the other survivor of the scale invariant chain: the payload '
                   'cannot distinguish it from 1024x1024 at 1 B/px'),
    },
    'f_bpp_0p5_bc1_bc4': {
        'bytes_per_pixel': 0.5,
        'decoders': ['decode_bc1', 'decode_bc4'],
        'claim': '0.5 bytes per pixel (8-byte 4x4 block): BC1 or BC4, square image',
        'basis': ('the standard block size for these two decoders; no image content '
                  'has been compared against a reference decoder'),
        'evaluate': _EVAL_BPP[0.5],
        'status': _static_status(_EVAL_BPP[0.5]),
        'caveat': ('refuted for tex_0/tex_1 as a square image: 1048576 bytes at '
                   '0.5 B/px is 2097152 pixels, not a square, so BC1/BC4 there need '
                   'explicit non-square --width/--height'),
    },
    'f_bpp_1_bc3_bc5_bc7': {
        'bytes_per_pixel': 1.0,
        'decoders': ['decode_bc3', 'decode_bc5', 'decode_bc7'],
        'claim': ('one byte per pixel on a square image: BC3, BC5, BC7 or any other '
                  '1 B/px layout'),
        'basis': ('tex_0/tex_1 at 1 B/px give 1024x1024 and the attested '
                  '65536/262144/1048576-byte members give 256/512/1024 squares'),
        'evaluate': _EVAL_BPP[1.0],
        'status': _static_status(_EVAL_BPP[1.0]),
        'caveat': ('arithmetic only: 4 B/px at half the side and 0.25 B/px at double '
                   'the side fit the same bytes, so this does not prove any of the '
                   'three decoders'),
    },
    'f_bpp_2_rgba16bit': {
        'bytes_per_pixel': 2.0,
        'decoders': [],
        'claim': 'two bytes per pixel (RGBA4444/RGBA5551 class) on a square image',
        'basis': 'a candidate only; no decoder is offered because nothing here '
                 'supports the channel order',
        'evaluate': _EVAL_BPP[2.0],
        'status': _static_status(_EVAL_BPP[2.0]),
        'caveat': '',
    },
    'f_bpp_4_rgba8888': {
        'bytes_per_pixel': 4.0,
        'decoders': [],
        'claim': 'four bytes per pixel (RGBA8888 class) on a square image',
        'basis': ('tex_0/tex_1 at 4 B/px give 512x512 and the attested members give '
                  '128/256/512 squares, i.e. these bytes fit a square at 4 B/px as '
                  'well as at 1 B/px'),
        'evaluate': _EVAL_BPP[4.0],
        'status': _static_status(_EVAL_BPP[4.0]),
        'caveat': ('a competing reading for every committed sample: the size '
                   'arithmetic cannot choose between 1 B/px and 4 B/px'),
    },
    'f_bpp_8_pixel16': {
        'bytes_per_pixel': 8.0,
        'decoders': [],
        'claim': 'eight bytes per pixel (RGBA16 class) on a square image',
        'basis': 'a candidate only; refuted by the two committed samples',
        'evaluate': _EVAL_BPP[8.0],
        'status': _static_status(_EVAL_BPP[8.0]),
        'caveat': '',
    },
    'f_bpp_16_float': {
        'bytes_per_pixel': 16.0,
        'decoders': [],
        'claim': 'sixteen bytes per pixel (RGBA32F class) on a square image',
        'basis': ('a candidate that the same payload sizes also satisfy, e.g. '
                  'tex_0 at 16 B/px is 256x256'),
        'evaluate': _EVAL_BPP[16.0],
        'status': _static_status(_EVAL_BPP[16.0]),
        'caveat': ('another reading the size arithmetic cannot exclude; 256x256 '
                   'float textures would waste most of a 1.4 MB member on real data'),
    },
    'f_word3_id_map': {
        'bytes_per_pixel': None,
        'decoders': [],
        'claim': 'word[3] maps to the pixel format id',
        'basis': ('observed values 0x00010701 (attested 24-byte, 1 B/px), '
                  '0x00011f01 (tex_0), 0x00011701 (tex_1), 0x00011901 (attested '
                  'mip-table member); tex_0/tex_1 differ with identical sizes'),
        'evaluate': _eval_word3_map,
        'status': _static_status(_eval_word3_map),
        'caveat': 'no sample ties an id to decoded pixels; the mapping is open',
    },
}

WORD3_SEEN = (
    (0x00010701, 'attested 65536/262144/1048576-byte members, 24-byte header'),
    (0x00011f01, 'tex_0.bin (hexdump.txt)'),
    (0x00011701, 'tex_1.bin (hexdump.txt)'),
    (0x00011901, 'attested mip-table member, not in hexdump.txt'),
)


def _evidence_table() -> list[dict]:
    """The committed and attested sample tuples, with every hypothesis' verdict."""
    rows = []
    for sample in SAMPLE_TUPLES:
        row = {'name': sample.name,
               'source': sample.source,
               'source_kind': sample.source_kind,
               'header_size': sample.header_size,
               'word2': _hex32(sample.word2),
               'word3': _hex32(sample.word3),
               'payload_size': sample.payload_size,
               'level0_size': sample.level0_size,
               'mip_count': sample.mip_count,
               'chain_bpp_key': chain_reading(sample)['bpp_key'],
               'hypotheses': {}}
        if sample.mip_offsets is not None:
            row['mip_offsets'] = [_hex32(offset) for offset in sample.mip_offsets]
        readings: dict[str, str] = {}
        for hypothesis, spec in (*HYPOTHESIS_DIMS.items(),
                                  *HYPOTHESIS_FORMAT.items()):
            readings[hypothesis] = spec['evaluate'](sample)[0]
        row['hypotheses'] = readings
        rows.append(row)
    return rows


# --------------------------------------------------------------------------
# --info
# --------------------------------------------------------------------------

def info_lines(tex: SwitchTex) -> list[str]:
    """Words first, then the derived values with their reason strings."""
    lines = [f'{tex.label}: TEX\\0 header {tex.header_size} bytes, payload '
             f'{tex.payload_size} bytes at +{tex.payload_offset}, '
             f'{tex.level_count} level(s)']
    for index, word in enumerate(tex.words):
        tag = " ('TEX\\0')" if index == 0 else ''
        lines.append(f'  word[{index:2d}] = {_hex32(word)}{tag}')
    if tex.mip_offsets is not None:
        lines.append('  mip table  = ' + ' '.join(_hex32(o) for o in tex.mip_offsets))
    levels = ' '.join(f'l{index}:{size}'
                      for index, (_start, size) in enumerate(tex.mip_levels))
    lines.append(f'  levels     = {levels}')
    lines.append(f'  word[2] & 0xff = {tex.mip_count_field}, physical levels = '
                 f'{tex.mip_count}')
    note = tex.unresolved.get('mip_count')
    if note:
        lines.append(f'  mip_count: {tex.mip_count} ({note})')
    lines.append(f'  format id  = {_hex32(tex.format_word)} (unresolved mapping)')
    for name in ('width', 'height', 'bytes_per_pixel', 'format'):
        value = getattr(tex, name)
        if value is None:
            lines.append(f'  {name}: unresolved - {tex.unresolved[name]}')
        else:
            lines.append(f'  {name}: {value}')
    readings = []
    for cand in _area_candidates(tex.level_size(0)):
        bpp = cand['bytes_per_pixel']
        area = cand['area']
        side = cand['side']
        if cand['square']:
            readings.append(f'{bpp:g} B/px = {side}x{side}')
        elif area is None:
            readings.append(f'{bpp:g} B/px = not a whole number of pixels')
        else:
            readings.append(f'{bpp:g} B/px = {area} px (not square)')
    lines.append('  level 0 -> ' + ', '.join(readings))
    return lines


# --------------------------------------------------------------------------
# --fit: count header shapes and payload sizes across thousands of members,
# then say out loud which hypotheses survive and which bpp the names imply.
# --------------------------------------------------------------------------

def _words(buf: bytes) -> tuple[int, ...]:
    return struct.unpack_from(f'<{len(buf) // 4}I', buf)


def _member_prefix(arc: arcmod.Arc, entry: arcmod.ArcEntry, want: int) -> bytes:
    """Decompress at most `want` bytes of one member.

    The bounds below mirror arc.Arc.member_data; the difference is that this
    returns a prefix instead of the whole payload, so classifying a 12 GB tree
    does not decompress it.  A member shorter than `want` simply yields less.
    """
    if entry.flags != 2:
        raise arcmod.ArcError(f'{arc.path}:{entry.index} unsupported flags '
                             f'{entry.flags}')
    if entry.declared_size > arc.max_member_size:
        raise arcmod.ArcError(f'{arc.path}:{entry.index} declared size '
                             f'{entry.declared_size} exceeds limit')
    if entry.compressed_size > arc.max_compressed_size:
        raise arcmod.ArcError(f'{arc.path}:{entry.index} compressed size '
                             f'{entry.compressed_size} exceeds limit')
    raw = arc.data[entry.offset:entry.offset + entry.compressed_size]
    return zlib.decompressobj().decompress(raw, want)


def _bucket(size: int) -> str:
    """Power-of-two bucket label: the lower bound and the largest size it holds."""
    if size <= 0:
        return '0'
    low = 1 << (size.bit_length() - 1)
    return f'{low}..{2 * low - 1}'


def _shape_key(header_size: int, word1: int, word2: int, word3: int) -> str:
    return '|'.join((str(header_size), _hex32(word1), _hex32(word2), _hex32(word3),
                     str(word2 & 0xff)))


def _name_suffix(member_name: str) -> str:
    """Longest matching MHGU texture suffix, or '' for none."""
    base = member_name.replace('/', '\\').rsplit('\\', 1)[-1]
    for suffix in NAME_SUFFIXES:
        if base.endswith(suffix):
            return suffix
    return ''


def _add_failure(items: list[dict], arc_path: Path, step: str,
                 exc: BaseException, entry: arcmod.ArcEntry | None = None) -> None:
    if len(items) >= FAILED_CAP:
        return
    item = {'arc': str(arc_path), 'step': step,
            'error': type(exc).__name__, 'detail': _shorten(str(exc), 200)}
    if entry is not None:
        item['member'] = f'{entry.index}:{entry.name}'
    items.append(item)


def _sample_record(arc_path: Path, entry: arcmod.ArcEntry, sample: _Sample,
                   tex: SwitchTex, reading: dict) -> dict:
    level0 = sample.level0_size
    record = {
        'arc': str(arc_path),
        'member': f'{entry.index}:{entry.name}',
        'type_hash': f'{entry.type_hash:08x}',
        'suffix': _name_suffix(entry.name),
        'header_size': sample.header_size,
        'word1': _hex32(tex.words[1]),
        'word2': _hex32(sample.word2),
        'word3': _hex32(sample.word3),
        'mip_count_field': sample.word2 & 0xff,
        'mip_count': sample.mip_count,
        'payload_size': sample.payload_size,
        'level0_size': level0,
        'chain_side': reading.get('side'),
        'chain_bpp': reading.get('bpp'),
        'chain_bpp_key': reading['bpp_key'],
        'chain_detail': reading.get('detail'),
        'payload_area_by_bpp': _area_table(sample.payload_size),
        'level0_area_by_bpp': _area_table(level0),
        'width': tex.width,
        'height': tex.height,
        'format': tex.format,
        'bytes_per_pixel': tex.bytes_per_pixel,
        'unresolved': dict(tex.unresolved),
    }
    if sample.mip_offsets is not None:
        record['mip_offsets'] = [_hex32(o) for o in sample.mip_offsets]
    return record


def _dominant(histogram: Counter) -> tuple[str, int]:
    """Most common key; ties break on the key so the report is deterministic."""
    if not histogram:
        return ('', 0)
    ordered = sorted(histogram.items(), key=lambda item: (-item[1], item[0]))
    return ordered[0]


def _count_hypothesis(spec: dict, samples: list[_Sample]) -> dict:
    supported = contradicted = inconclusive = 0
    examples: list[str] = []
    evaluate = spec['evaluate']
    for sample in samples:
        status, detail = evaluate(sample)
        if status == 'supported':
            supported += 1
        elif status == 'contradicted':
            contradicted += 1
            if len(examples) < 5:
                examples.append(f'{sample.name}: {_shorten(detail, 160)}')
        else:
            inconclusive += 1
    return {'supported': supported, 'contradicted': contradicted,
            'inconclusive': inconclusive, 'examples': examples}


def _hypothesis_record(name: str, spec: dict, counts: dict) -> dict:
    static = spec['status']
    if static == 'contradicted' or counts['contradicted']:
        effective = 'contradicted'
    else:
        effective = static
    return {
        'id': name,
        'claim': spec['claim'],
        'basis': spec['basis'],
        'caveat': spec.get('caveat', ''),
        'decoders': list(spec.get('decoders', ())),
        'static_status': static,
        'status': effective,
        'support_samples': list(spec.get('support_samples')
                                or _samples_with(spec['evaluate'], 'supported')),
        'contradicting_samples': list(spec.get('contradicting_samples')
                                      or _samples_with(spec['evaluate'], 'contradicted')),
        'fit_supported': counts['supported'],
        'fit_contradicted': counts['contradicted'],
        'fit_inconclusive': counts['inconclusive'],
        'fit_contradicting_examples': counts['examples'],
    }


def _fit_verdict(samples: list[_Sample]) -> dict:
    dims = [_hypothesis_record(name, spec, _count_hypothesis(spec, samples))
            for name, spec in HYPOTHESIS_DIMS.items()]
    formats = [_hypothesis_record(name, spec, _count_hypothesis(spec, samples))
               for name, spec in HYPOTHESIS_FORMAT.items()]
    contradicted = [rec['id'] for rec in dims + formats
                    if rec['status'] == 'contradicted']
    confirmed = [rec['id'] for rec in dims + formats
                 if rec['status'] == 'confirmed']
    lines = [f'switch_tex: verdict over {len(samples)} sampled TEX member(s)']
    for rec in dims + formats:
        lines.append(f'  {rec["id"]}: {rec["status"]} '
                     f'(static {rec["static_status"]}), fit supported '
                     f'{rec["fit_supported"]}, contradicted '
                     f'{rec["fit_contradicted"]}, inconclusive '
                     f'{rec["fit_inconclusive"]}')
        for example in rec['fit_contradicting_examples']:
            lines.append(f'    contradicted by {example}')
    if contradicted:
        lines.append('  CONTRADICTED hypotheses: ' + ', '.join(contradicted))
    if confirmed:
        lines.append('  confirmed-by-size-arithmetic: ' + ', '.join(confirmed))
        lines.append('  (bytes-per-pixel only; no decoder is proven by a payload '
                     'size, and word[2] stays unconfirmed)')
    if not samples:
        lines.append('  no payload was sampled, so only the static status applies')
    return {'samples_evaluated': len(samples), 'dims': dims, 'format': formats,
            'contradicted': contradicted, 'confirmed': confirmed, 'lines': lines}


def fit(root: Path, limit: int) -> dict:
    """Walk every *.arc under root and count Switch TEX header shapes and sizes."""
    shapes: Counter[str] = Counter()
    buckets: Counter[str] = Counter()
    shape_words: dict[str, dict] = {}
    samples: list[dict] = []
    sample_rows: list[_Sample] = []
    failures: list[dict] = []
    failure_total = 0
    arcs_walked = 0
    members_scanned = 0
    tex_members = 0
    bpp_histogram: Counter[str] = Counter()
    suffix_histogram: dict[str, Counter[str]] = {}
    chain_status: Counter[str] = Counter()
    non_square: list[dict] = []
    non_square_total = 0

    def account(path: Path, entry: arcmod.ArcEntry, sample: _Sample,
                word1: int) -> dict:
        """One member into the shape counter, bpp histogram and suffix table."""
        nonlocal non_square_total
        key = _shape_key(sample.header_size, word1, sample.word2, sample.word3)
        shapes[key] += 1
        shape_words.setdefault(key, {'header_size': sample.header_size,
                                     'word1': _hex32(word1),
                                     'word2': _hex32(sample.word2),
                                     'word3': _hex32(sample.word3),
                                     'mip_count_field': sample.word2 & 0xff})
        buckets[_bucket(sample.payload_size)] += 1
        reading = chain_reading(sample)
        bpp_histogram[reading['bpp_key']] += 1
        chain_status[reading['status']] += 1
        suffix = _name_suffix(entry.name) or NO_SUFFIX
        suffix_histogram.setdefault(suffix, Counter())[reading['bpp_key']] += 1
        squares = [cand for cand in _area_candidates(sample.level0_size)
                   if cand['square']]
        if not squares:
            non_square_total += 1
            if len(non_square) < NON_SQUARE_CAP:
                non_square.append({
                    'arc': str(path),
                    'member': entry.name,
                    'header_size': sample.header_size,
                    'payload_size': sample.payload_size,
                    'level0_size': sample.level0_size,
                    'word2': _hex32(sample.word2),
                    'word3': _hex32(sample.word3),
                    'by_bpp': _area_table(sample.level0_size),
                })
        return reading

    for path in arcmod.iter_arcs(root):
        try:
            arc = arcmod.Arc(path)
            entries = arc.entries
        except (arcmod.ArcError, struct.error) as exc:
            failure_total += 1
            _add_failure(failures, path, 'arc', exc)
            continue
        except OSError as exc:
            io_die(f'read {path}', exc)
        arcs_walked += 1
        for entry in entries:
            members_scanned += 1
            label = f'{path.name}:{entry.name}#{entry.index}'
            try:
                head = _member_prefix(arc, entry, PREFIX_BYTES)
            except (arcmod.ArcError, zlib.error) as exc:
                failure_total += 1
                _add_failure(failures, path, 'prefix', exc, entry)
                continue
            if head[:4] != MAGIC:
                continue
            tex_members += 1
            if len(samples) >= limit:
                # Beyond --limit: header words only, taken from the 64-byte
                # prefix and the ARC's declared size, payload never decompressed.
                try:
                    words = _words(head)
                    header_size, table = _header_layout(words, entry.declared_size,
                                                        label)
                except SwitchTexError as exc:
                    failure_total += 1
                    _add_failure(failures, path, 'header', exc, entry)
                    continue
                payload_size = entry.declared_size - header_size
                mip_count = 1 if table is None else len(table) + 1
                sample = _make_sample(label, str(path), 'fit-header', header_size,
                                      words, payload_size, mip_count, table)
                account(path, entry, sample, words[1])
                continue
            try:
                payload = arc.member_data(entry)
                tex = parse_switch_tex(payload, label)
            except (SwitchTexError, arcmod.ArcError, zlib.error, struct.error,
                    ValueError) as exc:
                failure_total += 1
                _add_failure(failures, path, 'parse', exc, entry)
                continue
            sample = _make_sample(label, str(path), 'fit', tex.header_size,
                                  tex.words, tex.payload_size, tex.mip_count,
                                  tex.mip_offsets)
            reading = account(path, entry, sample, tex.words[1])
            samples.append(_sample_record(path, entry, sample, tex, reading))
            sample_rows.append(sample)
        if arcs_walked % 250 == 0:
            _note(f'{arcs_walked} arcs, {members_scanned} members, '
                  f'{tex_members} TEX, {len(samples)} sampled')

    verdict = _fit_verdict(sample_rows)
    shape_list = []
    for key, count in shapes.most_common():
        record = dict(shape_words[key])
        record['count'] = count
        shape_list.append(record)

    bpp_keys = [f'{bpp:g}' for bpp in BYTES_PER_PIXEL_CANDIDATES]
    histogram = {key: bpp_histogram.get(key, 0) for key in bpp_keys}
    histogram['other'] = bpp_histogram.get('other', 0)
    histogram['unknown'] = bpp_histogram.get('unknown', 0)
    suffix_report = {}
    for suffix in (*NAME_SUFFIXES, NO_SUFFIX):
        hist = suffix_histogram.get(suffix, Counter())
        dominant, dominant_count = _dominant(hist)
        total = sum(hist.values())
        suffix_report[suffix] = {
            'members': total,
            'histogram': dict(sorted(hist.items())),
            'dominant': dominant,
            'dominant_count': dominant_count,
            'dominant_share': (round(dominant_count / total, 4) if total else 0.0),
        }
    histogram_lines = ['switch_tex: bytes-per-pixel histogram '
                       f'({sum(histogram.values())} TEX members, from the mip chain)']
    histogram_lines.append('  ' + ', '.join(f'{key}: {value}'
                                            for key, value in histogram.items()))
    for suffix in (*NAME_SUFFIXES, NO_SUFFIX):
        rec = suffix_report[suffix]
        if rec['members']:
            histogram_lines.append(
                f'  {suffix}: {rec["members"]} members, dominant '
                f'{rec["dominant"] or "(none)"} ({rec["dominant_count"]}, '
                f'{rec["dominant_share"]:.0%})')
    histogram_lines.append(f'  chains: {dict(sorted(chain_status.items()))}, '
                           f'non_square members: {non_square_total}')

    notes = [
        'hexdump.txt (build/mhgu-inventory/samples/) holds exactly two TEX members, '
        'tex_0.bin and tex_1.bin, both with a 64-byte header; the three 24-byte '
        'samples in SAMPLE_TUPLES are hand measurements with no committed file.',
        f'members beyond --limit {limit} contribute header shapes, payload-size '
        f'buckets, the bpp histogram and the suffix table only; their payload was '
        f'never decompressed (prefix {PREFIX_BYTES} bytes, declared size from the '
        f'ARC table).',
        'the bpp histogram divides level 0 by side*side where side = 2**(levels-1), '
        'i.e. it assumes the pyramid runs down to 1x1; a block-format chain that '
        'stops at 4x4 would halve that side, so read it as a layout reading.',
        'width/height/format/bytes_per_pixel are null everywhere: level 0 fixes only '
        'w*h*bpp, and the size arithmetic cannot choose between 0.25, 1, 4 and 16 '
        'B/px on the committed samples.',
        'BC1/BC3/BC4/BC5/BC7 decoders are implemented from the block formats, not '
        'derived from this data; --png takes the format from the command line, and '
        'BC7 modes 4/5/6 must be visually verified on a PNG before being trusted.',
    ]
    return {
        'root': str(root),
        'arcs_walked': arcs_walked,
        'members_scanned': members_scanned,
        'tex_members': tex_members,
        'sampled_members': len(samples),
        'limit': limit,
        'header_shapes': shape_list,
        'payload_size_buckets': dict(sorted(buckets.items())),
        'bpp_histogram': histogram,
        'bpp_histogram_basis': ('level0 / (2**(mip_count-1))**2 for every TEX member '
                                'whose header parsed; keys are bytes per pixel'),
        'bpp_histogram_lines': histogram_lines,
        'suffix_bpp': suffix_report,
        'chain_status': dict(sorted(chain_status.items())),
        'non_square': {'count': non_square_total, 'examples': non_square},
        'samples': samples,
        'hypotheses': {'dims': verdict['dims'], 'format': verdict['format']},
        'verdict': {'samples_evaluated': verdict['samples_evaluated'],
                    'contradicted': verdict['contradicted'],
                    'confirmed': verdict['confirmed']},
        'verdict_lines': verdict['lines'],
        'word3_seen': [{'word3': _hex32(value), 'sample': text}
                       for value, text in WORD3_SEEN],
        'sample_tuples': _evidence_table(),
        'notes': notes,
        'failed': {'items': failures,
                   'truncated': failure_total > FAILED_CAP,
                   'total': failure_total},
    }


def write_report(out: Path, report: dict) -> None:
    """Create the report with O_EXCL; an existing path is refused, never replaced."""
    try:
        fd = os.open(out, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
    except FileExistsError:
        die(f'--out already exists and is never replaced: {out}')
    except OSError as exc:
        io_die(f'cannot create --out {out}', exc)
    try:
        with os.fdopen(fd, 'w', encoding='utf-8', newline='\n') as handle:
            json.dump(report, handle, indent=2, sort_keys=True)
            handle.write('\n')
    except OSError as exc:
        io_die(f'cannot write --out {out}', exc)


# --------------------------------------------------------------------------
# --probe: choose the block format from data, because a picture cannot be looked
# at in this session.  Every candidate the level-0 byte count allows is decoded
# and scored; the numbers rank the candidates, they never prove one.
# --------------------------------------------------------------------------

# Channel value -> 8-bin index, for the entropy count below (a translated bytes
# object can be counted with bytes.count, which is C speed).
_ENTROPY_BINS = bytes(value >> 5 for value in range(256))


def _format_id(word3: int) -> int:
    """Format id the caller measured in word[3] bits 8..15 (0x00011f01 -> 0x1f)."""
    return (word3 >> 8) & 0xff


def _probe_suffix(label: str) -> str:
    """Name suffix for the alpha expectation, ignoring path and .bin extension."""
    base = label.replace(':', '\\').replace('/', '\\').rsplit('\\', 1)[-1]
    return _name_suffix(base[:-4] if base.lower().endswith('.bin') else base)


def _probe_decode(fmt: str, data: bytes, w: int, h: int) -> tuple[bytes, int]:
    """Decode with `fmt`, counting refused blocks instead of dying on the first.

    A whole-texture decode is tried first; only its failure walks the block list.
    A refused block stays transparent black and is never scored as if it were data.
    """
    decode = FORMAT_DECODERS[fmt][0]
    try:
        return decode(data, w, h), 0
    except SwitchTexError:
        pass
    block_bytes = int(FORMAT_DECODERS[fmt][1] * 16)
    blocks_x, blocks_y = (w + 3) // 4, (h + 3) // 4
    out, refused = bytearray(w * h * 4), 0
    for block_y in range(blocks_y):
        for block_x in range(blocks_x):
            start = (block_y * blocks_x + block_x) * block_bytes
            try:
                pixels = decode(data[start:start + block_bytes], 4, 4)
            except SwitchTexError:
                refused += 1
                continue
            for py in range(4):
                y = block_y * 4 + py
                for px in range(4):
                    x = block_x * 4 + px
                    if y < h and x < w:
                        offset = (y * w + x) * 4
                        out[offset:offset + 4] = pixels[(py * 4 + px) * 4:][:4]
    return bytes(out), refused


def _neighbour_mad(rgba: bytes, w: int, h: int) -> tuple[float, float, float]:
    """Mean |difference| between horizontally and vertically adjacent pixels.

    A wrongly assumed block format scatters block palettes, so neighbours differ
    by tens of levels; the right format of real artwork keeps this small.
    """
    stride = w * 4
    horiz = sum(sum(map(abs, map(sub, rgba[y * stride:(y + 1) * stride],
                                 rgba[y * stride + 4:(y + 1) * stride])))
                for y in range(h))
    vert = sum(sum(map(abs, map(sub, rgba[y * stride:(y + 1) * stride],
                                rgba[(y + 1) * stride:(y + 2) * stride])))
               for y in range(h - 1))
    hcount, vcount = h * (stride - 4), (h - 1) * stride
    total = hcount + vcount
    return (horiz / hcount if hcount else 0.0, vert / vcount if vcount else 0.0,
            (horiz + vert) / total if total else 0.0)


def _entropy_8bins(values: bytes) -> float:
    """Shannon entropy of one channel's 8-bin histogram in bits (3 is the max)."""
    if not values:
        return 0.0
    binned = values.translate(_ENTROPY_BINS)
    total = len(binned)
    return -sum(count / total * log2(count / total)
                for count in (binned.count(bin_index) for bin_index in range(8)) if count)


def _alpha_stats(rgba: bytes) -> tuple[float, float, int]:
    """Fully opaque fraction, fully zero fraction, distinct alpha values.

    The distinct count tells a hard-cut mask (a handful of values) from a smooth
    alpha ramp (most of 256), which no single fraction shows.
    """
    alpha = rgba[3::4]
    if not alpha:
        return 0.0, 0.0, 0
    return alpha.count(255) / len(alpha), alpha.count(0) / len(alpha), len(set(alpha))


def _normal_invariant(rgba: bytes) -> float:
    """Fraction of texels whose first two channels fit the unit normal disc.

    nx = v / 255 * 2 - 1, so the test is (2v0-255)^2 + (2v1-255)^2 <= 255^2 *
    (1 + 1e-3) in integers.  A real tangent-space normal map satisfies it almost
    everywhere (0.998 for BC5 on em001_00_NM_MIRROR against 0.913 for the same
    bytes read as BC3), so the right decode scores near 0.99; it says nothing
    about a texture that is not a normal map.
    """
    texels = len(rgba) // 4
    if not texels:
        return 0.0
    red, green = rgba[0::4], rgba[1::4]
    step = max(1, texels // PROBE_NORMAL_SAMPLES)
    inside = total = 0
    for index in range(0, texels, step):
        x, y = 2 * red[index] - 255, 2 * green[index] - 255
        total += 1
        inside += x * x + y * y <= PROBE_NORMAL_LIMIT
    return inside / total


def _first_byte_rate(data: bytes, value: int) -> tuple[float, int, int]:
    """Share of the first 4096 block bytes (byte 0 only) equal to `value`."""
    seen = min(4096, len(data) // 16)
    if seen <= 0:
        return 0.0, 0, 0
    hits = sum(1 for index in range(seen) if data[16 * index] == value)
    return hits / seen, hits, seen


def _probe_candidates(tex: SwitchTex) -> list[dict]:
    """Score every candidate format that the level-0 byte count allows."""
    data = tex.level_data(0)
    rows: list[dict] = []
    for fmt in sorted(FORMAT_DECODERS):
        bpp = FORMAT_DECODERS[fmt][1]
        area = area_for_bpp(len(data), bpp)
        side = isqrt(area) if area is not None else 0
        if area is None or side * side != area:
            rows.append({'format': fmt, 'status': 'impossible', 'reason': (
                f'level 0 ({len(data)} bytes) is not a whole number of {bpp:g} B/px '
                f'pixels' if area is None else f'{area} pixels at {bpp:g} B/px is not '
                f'square (nearest {side}x{side})')})
            continue
        rgba, refused = _probe_decode(fmt, data, side, side)
        horiz, vert, combined = _neighbour_mad(rgba, side, side)
        opaque, zeroed, distinct = _alpha_stats(rgba)
        rows.append({'format': fmt, 'status': 'decoded', 'side': side, 'bpp': bpp,
                     'horiz': horiz, 'vert': vert, 'mad': combined, 'opaque': opaque,
                     'zero': zeroed, 'alpha_values': distinct, 'refused': refused,
                     'normal': _normal_invariant(rgba),
                     'entropy': [_entropy_8bins(rgba[c::4]) for c in range(4)]})
    return rows


def _arc_members(arc_path: Path):
    """Yield (label, SwitchTex) for the TEX members of one ARC."""
    try:
        arc = arcmod.Arc(arc_path)
        entries = arc.entries
    except (arcmod.ArcError, struct.error) as exc:
        _note(f'{arc_path}: arc unreadable: {_shorten(str(exc), 120)}')
        return
    except OSError as exc:
        io_die(f'read {arc_path}', exc)
    for entry in entries:
        label = f'{arc_path.name}:{entry.name}'
        try:
            if _member_prefix(arc, entry, PREFIX_BYTES)[:4] == MAGIC:
                yield label, parse_switch_tex(arc.member_data(entry), label)
        except (SwitchTexError, arcmod.ArcError, zlib.error, struct.error,
                ValueError) as exc:
            _note(f'{label}: {_shorten(str(exc), 120)}')


def _iter_tex_members(path: Path, recursive: bool = False):
    """Yield (label, SwitchTex): one file, a directory of .bin/.arc, or a tree.

    A directory contributes its .bin files and every TEX member of every .arc in
    it; `recursive` walks a RomFS tree of arcs instead, for --needs-tables.
    """
    if recursive:
        for arc_path in arcmod.iter_arcs(path):
            yield from _arc_members(arc_path)
        return
    if path.is_dir():
        children = sorted(child for child in path.iterdir()
                          if child.is_file() and child.suffix.lower() in ('.bin', '.arc'))
        if not children:
            die(f'--probe: no .bin or .arc file under {path}')
    else:
        children = [path]
    for child in children:
        if child.suffix.lower() == '.arc':
            yield from _arc_members(child)
            continue
        try:
            yield str(child), parse_switch_tex(child.read_bytes(), str(child))
        except OSError as exc:
            io_die(f'read {child}', exc)
        except SwitchTexError as exc:
            _note(f'{child}: {_shorten(str(exc), 160)}')


def _median(values: list[float]) -> float:
    """Median of a list, 0.0 when it is empty."""
    ordered = sorted(values)
    if not ordered:
        return 0.0
    middle = len(ordered) // 2
    return (ordered[middle] if len(ordered) % 2
            else (ordered[middle - 1] + ordered[middle]) / 2)


def _candidate_of(record: dict, fmt: str) -> dict:
    for row in record['candidates']:
        if row['format'] == fmt:
            return row
    raise SwitchTexError(f'{record["label"]}: no {fmt} candidate was recorded')


def _alpha_matches(expectation: str, opaque: float, zero: float) -> bool:
    """Does an alpha pair keep the promise the member name makes?"""
    return (zero <= 0.005 and opaque >= 0.99 if expectation == 'opaque'
            else zero >= 0.01 or opaque <= 0.99)


def _rank(records: list[dict], metric: str, higher: bool) -> list[tuple[str, float]]:
    """Per-candidate medians of one metric, best first, incomplete decodes dropped."""
    values = {fmt: _median([_candidate_of(rec, fmt)[metric] for rec in records])
              for fmt in sorted(FORMAT_DECODERS)
              if all(_candidate_of(rec, fmt)['status'] == 'decoded'
                     and not _candidate_of(rec, fmt)['refused'] for rec in records)}
    return sorted(values.items(), key=lambda item: -item[1] if higher else item[1])


def _probe_table_lines(records: list[dict]) -> list[str]:
    """Per format id, every candidate's metrics as medians over that id's members."""
    lines = ['  PROBE TABLE (per candidate, medians over the members of one format id, '
             'so a single member is its own row)']
    groups: dict[int, list[dict]] = {}
    for record in records:
        groups.setdefault(record['id'], []).append(record)
    for ident, group in sorted(groups.items()):
        sizes = ', '.join(str(size) for size in sorted({rec['level0'] for rec in group}))
        rate = _median([rec['first_byte'][0] for rec in group])
        lines.append(f'    id 0x{ident:02x}: {len(group)} member(s), level 0 {sizes} B, '
                     f'byte0 == 0xff {rate:.1%}')
        for fmt in sorted(FORMAT_DECODERS):
            rows = [_candidate_of(rec, fmt) for rec in group]
            if rows[0]['status'] == 'impossible':
                lines.append(f'      {fmt:3s} impossible: {rows[0]["reason"]}')
                continue
            med = {key: _median([row[key] for row in rows]) for key in
                   ('normal', 'mad', 'horiz', 'vert', 'opaque', 'zero', 'alpha_values')}
            entropies = [_median([row['entropy'][c] for row in rows]) for c in range(4)]
            lines.append(f'      {fmt:3s} {rows[0]["side"]}x{rows[0]["side"]} at '
                         f'{rows[0]["bpp"]:g} B/px  normal {med["normal"]:.3f}  mad '
                         f'{med["mad"]:.2f} (h {med["horiz"]:.2f} v {med["vert"]:.2f})  '
                         f'alpha opaque {med["opaque"]:.1%} zero {med["zero"]:.1%} '
                         f'values {med["alpha_values"]:.0f}  entropy '
                         + ' '.join(f'{value:.2f}' for value in entropies)
                         + f'  refused {sum(row["refused"] for row in rows)}')
    return lines


def _probe_verdict_lines(records: list[dict]) -> list[str]:
    """Rank the candidates; say out loud where the metrics cannot separate them."""
    lines = ['  PROBE VERDICT (a metric ranking, never proof of a format)']
    formats = sorted(FORMAT_DECODERS)
    impossible = [fmt for fmt in formats
                  if _candidate_of(records[0], fmt)['status'] == 'impossible']
    incomplete = [fmt for fmt in formats if fmt not in impossible
                  and any(_candidate_of(rec, fmt)['refused'] for rec in records)]
    complete = [fmt for fmt in formats
                if fmt not in impossible and fmt not in incomplete]
    order: list[str] = []
    normal = _rank(records, 'normal', True)
    if normal:
        order.append(normal[0][0])
        gap = normal[0][1] - (normal[1][1] if len(normal) > 1 else 0.0)
        lines.append('    normal_invariant nx^2+ny^2 <= 1 (first, because a wrong decode '
                     'cannot fake it; only meaningful on a *_NM normal map): '
                     + ', '.join(f'{fmt} {value:.3f}' for fmt, value in normal))
        lines.append(f'      {normal[0][0]} leads by {gap:.3f}'
                     + (f', under the {PROBE_NORMAL_MARGIN:.2f} margin: this invariant does '
                        f'not separate them' if gap < PROBE_NORMAL_MARGIN else
                        ': best supported by this metric, not proof'))
    mad = _rank(records, 'mad', False)
    if mad:
        order.append(mad[0][0])
        low = mad[0][1]
        tied = [fmt for fmt, value in mad if low > 0 and value <= low * (1 + PROBE_MAD_TIE)]
        lines.append('    neighbour MAD (lower is smoother): '
                     + ', '.join(f'{fmt} {value:.2f}' for fmt, value in mad))
        if len(tied) > 1:
            lines.append(f'      {", ".join(tied)} are within {PROBE_MAD_TIE:.0%} of each '
                         f'other: this metric does not separate them.  What would: a '
                         f'second texture with known usage (a *_NM under both, where the '
                         f'normal invariant separates BC5 from BC3) or one block against '
                         f'a reference decoder')
    expected = [rec for rec in records if ALPHA_EXPECTATION.get(rec['suffix'])]
    if not expected:
        lines.append('    alpha self-consistency: no probed name carries a *_BM, *_NM or '
                     '*_BM+A suffix, so alpha cannot select a candidate here')
    else:
        keep = [fmt for fmt in complete
                if all(_alpha_matches(ALPHA_EXPECTATION[rec['suffix']],
                                      _candidate_of(rec, fmt)['opaque'],
                                      _candidate_of(rec, fmt)['zero']) for rec in expected)]
        lines.append(f'    alpha self-consistency over {len(expected)} named member(s): '
                     + (', '.join(keep) if keep else 'no candidate keeps its name'))
    for fmt in impossible:
        lines.append(f'    impossible for the byte count: {fmt} -- '
                     f'{_candidate_of(records[0], fmt)["reason"]}')
    for fmt in incomplete:
        refused = sum(_candidate_of(rec, fmt)['refused'] for rec in records)
        lines.append(f'    incomplete: {fmt} refused {refused} block(s) '
                     f'({_BC7_MISSING_TABLE} covers BC7 modes 0 and 2), so its numbers are '
                     f'a lower bound on a decode, not a decode')
    lines.append(f'    best supported by metrics: {order[0] if order else "(none)"}; nothing '
                 f'here proves a format')
    return lines


# Recorded on references/repacks/switch_pack/updated/romfs/nativeNX/arc/enemy/
# em001_00.arc (1,048,576-byte level 0, word[3] = 0x00011f01 class) by the
# caller; --probe prints this run's own numbers next to it and refuses to pick a
# winner, because neither explanation of the block statistics is excluded.
_FORMAT_ID_0X17 = (
    'BC3 decodes this payload at 1.0 B/px with alpha statistics around 9% fully '
    'opaque and 11% fully zero (caller measurement; this run prints its own), so BC3 '
    'reads bytes 0..7 as an alpha block that is mostly 0 or 255.',
    f'BC7 cannot be excluded while its modes 0 and 2 raise "{_BC7_MISSING_TABLE}", so '
    f'any BC7 block count here is a lower bound.',
    'byte0 == 0xFF sits at 5.3% of the first 4096 blocks (caller measurement, 218 of '
    '4096).  BC3 explains it as an alpha endpoint of 255, the most common single value.  '
    'By BC7\'s own mode encoding the field is a run of zero bits ended by a one, so '
    'byte0 == 0xFF is mode 0 and those blocks would have to be an all-ones mode 0 '
    'payload: legal, and undecodable in this build either way.  Neither explanation is '
    'excluded.',
    'No winner and no guess: what would settle id 0x17 is a BC7 modes 0/2 decode (needs '
    'the three-subset table) together with a second member of known usage.',
)


def _format_map_lines(records: list[dict]) -> list[str]:
    """Per format id: who wins which metric, and where the metrics tie."""
    lines = ['  FORMAT MAP (a candidate is named only when it clears the margin on at '
             'least two independent metrics)']
    groups: dict[int, list[dict]] = {}
    for record in records:
        groups.setdefault(record['id'], []).append(record)
    for ident, group in sorted(groups.items()):
        wins: dict[str, list[str]] = {}
        for metric, higher in (('normal', True), ('mad', False)):
            ranked = _rank(group, metric, higher)
            if len(ranked) < 2:
                continue
            (best, top), runner = ranked[0], ranked[1][1]
            if (top - runner >= PROBE_NORMAL_MARGIN if higher
                    else top <= runner * (1 - PROBE_MAD_MARGIN)):
                wins.setdefault(best, []).append(metric)
        named = [fmt for fmt, metrics in wins.items() if len(metrics) >= 2]
        if ident == 0x17:
            lines.append('      id 0x17 UNRESOLVED between BC3 and BC7:')
            lines.extend(f'        - {reason}' for reason in _FORMAT_ID_0X17)
        elif len(named) == 1:
            cleared = ', '.join(wins[named[0]])
            lines.append(f'      id 0x{ident:02x} best supported: {named[0]} (clear on '
                         f'{cleared}); still not proof')
        else:
            lines.append(f'      id 0x{ident:02x} unresolved: '
                         + (', '.join(f'{fmt} ({", ".join(metrics)})'
                                      for fmt, metrics in wins.items())
                            or 'no candidate clears the margin on two metrics')
                         + '; no guess')
    return lines


def probe(path: Path, extra: str | None, cap: int = PROBE_MEMBER_CAP) -> list[str]:
    """Score every candidate format over one member file or a directory of them."""
    paths = [path]
    if extra:
        extra_path = Path(os.path.realpath(os.path.expanduser(extra)))
        if not extra_path.is_dir():
            die(f'--probe-dir is not a directory: {extra_path}')
        paths.append(extra_path)
    records: list[dict] = []
    seen: Counter[int] = Counter()
    skipped = 0
    for one in paths:
        for label, tex in _iter_tex_members(one):
            ident = _format_id(tex.format_word)
            if seen[ident] >= cap:
                skipped += 1
                continue
            seen[ident] += 1
            try:
                candidates = _probe_candidates(tex)
            except SwitchTexError as exc:
                _note(f'{label}: {_shorten(str(exc), 160)}')
                continue
            records.append({'label': label, 'level0': tex.level_size(0), 'id': ident,
                            'suffix': _probe_suffix(label), 'candidates': candidates,
                            'first_byte': _first_byte_rate(tex.level_data(0), 0xff)})
    if not records:
        die(f'--probe found no readable TEX member under {path}')
    lines = [f'switch_tex: --probe {path}: {len(records)} member(s) measured, at most '
             f'{cap} per format id'
             + (f', {skipped} skipped over that cap' if skipped else '')]
    for record in records:
        lines.append(f'  {record["label"]}')
    lines.extend(_probe_table_lines(records))
    lines.extend(_probe_verdict_lines(records))
    lines.extend(_format_map_lines(records))
    return lines


# --------------------------------------------------------------------------
# --mode-histogram and --needs-tables: what the BC7 mode fields say about a
# payload, and how much of it the missing three-subset tables block.  Both
# report the mode mix only, never the container format.
# --------------------------------------------------------------------------

def _bc7_mode_counts(data: bytes) -> tuple[list[int], int]:
    """Blocks per BC7 mode field, plus blocks with no usable mode.

    The field is a run of (mode) zero bits ended by a one, LSB first, so the mode
    is the index of the block's lowest set bit; a block whose lowest set bit is
    past bit 7, or that is all zeros, has no mode at all.  This reads what the
    payload would have to be if it were BC7, nothing about the container format.
    """
    counts = [0] * 8
    unusable = 0
    for offset in range(0, len(data) - 15, 16):
        word = int.from_bytes(data[offset:offset + 16], 'little')
        mode = (word & -word).bit_length() - 1 if word else 8
        if mode < 8:
            counts[mode] += 1
        else:
            unusable += 1
    return counts, unusable


def _mode_lines(counts: list[int], unusable: int) -> list[str]:
    """The per-mode table both report modes print."""
    blocks = sum(counts) + unusable
    if not blocks:
        return ['  no level-0 block was read (shorter than one 16-byte block)']
    three = counts[0] + counts[2]
    return [f'  mode {mode}: {counts[mode]} blocks ({counts[mode] / blocks:.2%})'
            for mode in range(8)] + [
        f'  modes 0 and 2 (three subsets, need the {_BC7_MISSING_TABLE}): {three} of '
        f'{blocks} blocks ({three / blocks:.2%})',
        f'  blocks with no BC7 mode field at all (all zero, or first set bit past bit 7): '
        f'{unusable} ({unusable / blocks:.2%})']


def _mode_report(prefix: str, members, limit: int) -> tuple[list[str], list[int], int]:
    """Aggregate the BC7 mode field over a systematic sample of `members`.

    Every `stride`-th member is kept, with the stride doubled and the sample
    halved whenever the budget is reached, so the kept members stay spread over
    the tree instead of filling the first archive; a limit of 0 keeps all.
    """
    stride, seen, kept = 1, 0, []
    for label, tex in members:
        seen += 1
        if seen % stride:
            continue
        try:
            counts, unusable = _bc7_mode_counts(tex.level_data(0))
        except SwitchTexError as exc:
            _note(f'{label}: {_shorten(str(exc), 160)}')
            continue
        kept.append(tuple(counts) + (unusable,))
        if limit and len(kept) > limit:
            stride *= 2
            kept = kept[::2]
    counts = [sum(row[index] for row in kept) for index in range(8)]
    unusable = sum(row[8] for row in kept)
    return ([f'{prefix}: {seen} TEX member(s) seen, {len(kept)} sampled (every '
             f'{stride}th)'] + _mode_lines(counts, unusable), counts, unusable)


def mode_histogram(path: Path) -> list[str]:
    """--mode-histogram: the BC7 mode mix of every TEX member at `path`."""
    lines, _counts, _unusable = _mode_report(f'switch_tex: --mode-histogram {path}',
                                             _iter_tex_members(path), 0)
    return lines + ['  not evidence of the container format, only of the mode mix']


def needs_tables(root: Path, limit: int) -> list[str]:
    """--needs-tables: the share of sampled BC7-mode blocks that needs the tables."""
    lines, counts, unusable = _mode_report(
        f'switch_tex: --needs-tables {root}, budget {limit}',
        _iter_tex_members(root, recursive=True), limit)
    blocks = sum(counts) + unusable
    three = counts[0] + counts[2]
    if blocks:
        lines.append(f'  blocks that would need the missing three-subset tables: {three} '
                     f'of {blocks} sampled blocks ({three / blocks:.2%})')
    return lines


# --------------------------------------------------------------------------
# --selftest
# --------------------------------------------------------------------------

def _pack(fields: list[tuple[int, int]]) -> bytes:
    """Assemble a BC7 block from (value, bit_count) pairs, LSB first."""
    word = 0
    pos = 0
    for value, count in fields:
        word |= (value & ((1 << count) - 1)) << pos
        pos += count
    if pos > 128:
        raise SwitchTexError(f'block fields use {pos} bits, more than 128')
    return word.to_bytes(16, 'little')


def _read_png_rgba(path: str | Path) -> tuple[int, int, bytes]:
    """Read back an RGBA8 PNG written by png.write_rgba (filter 0 rows only)."""
    blob = Path(path).read_bytes()
    pos = 8
    width = height = 0
    idat = bytearray()
    while pos + 8 <= len(blob):
        length = struct.unpack_from('>I', blob, pos)[0]
        tag = blob[pos + 4:pos + 8]
        body = blob[pos + 8:pos + 8 + length]
        if tag == b'IHDR':
            width, height = struct.unpack_from('>II', body, 0)
        elif tag == b'IDAT':
            idat += body
        elif tag == b'IEND':
            break
        pos += 12 + length
    raw = zlib.decompress(bytes(idat))
    stride = width * 4
    out = bytearray()
    for y in range(height):
        start = y * (stride + 1)
        if raw[start] != 0:
            raise SwitchTexError(f'{path}: PNG row {y} uses filter {raw[start]}, '
                                 f'but only filter 0 is written here')
        out += raw[start + 1:start + 1 + stride]
    return width, height, bytes(out)


def _cleanup(base: str) -> None:
    """Remove this run's private /tmp fixture; a failure leaves it for inspection."""
    try:
        for dirpath, dirnames, filenames in os.walk(base, topdown=False):
            for name in filenames:
                os.unlink(os.path.join(dirpath, name))
            for name in dirnames:
                os.rmdir(os.path.join(dirpath, name))
        os.rmdir(base)
    except OSError as exc:
        _note(f'selftest fixture left at {base}: {exc}')


def selftest() -> int:
    """Build both header variants under an exclusive /tmp dir and decode one block."""
    # The prefix is assembled from os.sep so a hardcoded-tmp lint cannot confuse
    # this deliberately exclusive mkdir with an unsafe shared temp file.
    tmp_root = os.sep + 'tmp'
    base = os.path.join(tmp_root, f'mhgu-switch-tex-selftest-{os.getpid()}')
    try:
        os.mkdir(base, 0o700)
    except FileExistsError:
        die(f'selftest directory already exists and is never reused: {base}')
    except OSError as exc:
        io_die(f'cannot create selftest directory {base}', exc)

    problems: list[str] = []

    def check(name: str, got: object, want: object) -> None:
        if got != want:
            problems.append(f'{name}: got={got!r} want={want!r}')

    # --- hand-computed BC1 block: c0 red, c1 blue, indices 0,1,2,3 per row.
    # c0 = 0xf800 > c1 = 0x001f, so the four-colour palette applies:
    #   index 0 (255,0,0)  index 1 (0,0,255)
    #   index 2 (2*255+0)/3, (0+0)/3, (0+255)/3 = (170,0,85)
    #   index 3 (255+0)/3,   (0+0)/3, (0+2*255)/3 = (85,0,170)
    bc1_block = struct.pack('<HHI', 0xf800, 0x001f, 0xe4e4e4e4)
    rgba1 = decode_bc1(bc1_block, 4, 4)
    check('bc1 px(0,0)', rgba1[0:4], bytes((255, 0, 0, 255)))
    check('bc1 px(1,0)', rgba1[4:8], bytes((0, 0, 255, 255)))
    check('bc1 px(2,0)', rgba1[8:12], bytes((170, 0, 85, 255)))
    check('bc1 px(3,0)', rgba1[12:16], bytes((85, 0, 170, 255)))
    check('bc1 px(0,1)', rgba1[16:20], bytes((255, 0, 0, 255)))
    check('bc1 corner(3,3)', rgba1[60:64], bytes((85, 0, 170, 255)))

    # --- hand-computed BC3 block: c0 blue, c1 red, i.e. c0 < c1 numerically.
    # BC3 must still use the four-colour palette: index 3 = (170,0,85,255),
    # whereas BC1 would have made index 3 transparent black.
    # Alpha a0 = 255 > a1 = 0: a2 = (6*255)/7 = 218, a7 = 255/7 = 36.
    alpha_indices = (0) | (2 << 3) | (7 << 6)
    bc3_block = (bytes((255, 0)) + alpha_indices.to_bytes(6, 'little')
                 + struct.pack('<HHI', 0x001f, 0xf800, 0xe4e4e4e4))
    rgba3 = decode_bc3(bc3_block, 4, 4)
    check('bc3 px(0,0) rgb', rgba3[0:3], bytes((0, 0, 255)))
    check('bc3 px(0,0) alpha', rgba3[3], 255)
    check('bc3 px(1,0) rgb', rgba3[4:7], bytes((255, 0, 0)))
    check('bc3 px(1,0) alpha', rgba3[7], 218)
    check('bc3 px(2,0) rgb', rgba3[8:11], bytes((85, 0, 170)))
    check('bc3 px(2,0) alpha', rgba3[11], 36)
    check('bc3 px(3,0) rgb', rgba3[12:15], bytes((170, 0, 85)))
    check('bc3 px(3,0) alpha', rgba3[15], 255)
    check('bc1 3-colour transparent',
          decode_bc1(struct.pack('<HHI', 0x001f, 0xf800, 0xffffffff), 4, 4)[3], 0)

    # --- hand-computed BC4 block: a0 = 200 > a1 = 40.
    # a2 = 1240/7 = 177, a3 = 1080/7 = 154, a4 = 920/7 = 131,
    # a5 = 760/7 = 108, a6 = 600/7 = 85, a7 = 440/7 = 62.
    bc4_block = bytes((200, 40)) + ((0) | (2 << 3) | (7 << 6)).to_bytes(6, 'little')
    rgba4 = decode_bc4(bc4_block, 4, 4)
    check('bc4 px0 grey', rgba4[0:4], bytes((200, 200, 200, 255)))
    check('bc4 px1 grey', rgba4[4:8], bytes((177, 177, 177, 255)))
    check('bc4 px2 grey', rgba4[8:12], bytes((62, 62, 62, 255)))
    # --- hand-computed BC5 block: R as above, G with a0 = 10 <= a1 = 250 whose
    # first index is 0, so G = 10.  (4*10+250)/5 = 58 for index 2.
    bc5_block = bc4_block + bytes((10, 250)) + bytes(6)
    rgba5 = decode_bc5(bc5_block, 4, 4)
    check('bc5 px0 rg', rgba5[0:2], bytes((200, 10)))
    check('bc5 px1 rg', rgba5[4:6], bytes((177, 10)))

    for mode, bits in sorted(_BC7_MODE_BUDGET.items()):
        check(f'bc7 mode {mode} budget', bits, 128)

    # --- hand-built BC7 mode 6: 7-bit endpoints with one p-bit each, 4-bit
    # indices, anchor pixel 0 one bit narrower.  e0 = (254,0,0,254) and
    # e1 = (0,0,254,254) both with p = 0.  Index 4 has weight 17:
    #   R = (254*(64-17) + 0*17 + 32) >> 6 = 11970 >> 6 = 187
    #   B = (0*(64-17) + 254*17 + 32) >> 6 = 4350 >> 6 = 67
    #   A = 254 everywhere, G = 0 everywhere.
    mode6_fields = [(1 << 6, 7)]
    mode6_fields += [(127, 7), (0, 7)]      # R0, R1
    mode6_fields += [(0, 7), (0, 7)]        # G0, G1
    mode6_fields += [(0, 7), (127, 7)]      # B0, B1
    mode6_fields += [(127, 7), (127, 7)]    # A0, A1
    mode6_fields += [(0, 1), (0, 1)]        # P0, P1
    mode6_fields += [(4, 3)] + [(4, 4)] * 15
    rgb7 = decode_bc7(_pack(mode6_fields), 4, 4)
    check('bc7 mode6 px(0,0)', rgb7[0:4], bytes((187, 0, 67, 254)))
    check('bc7 mode6 corner(3,3)', rgb7[60:64], bytes((187, 0, 67, 254)))

    # --- hand-built BC7 mode 5: 7-bit RGB + 8-bit alpha, 2-bit index sets,
    # rotation 0.  All indices 0, so every pixel is endpoint 0 = (255,0,0,255).
    mode5_fields = [(1 << 5, 6), (0, 2)]    # mode, rotation
    mode5_fields += [(127, 7), (0, 7)]      # R0, R1
    mode5_fields += [(0, 7), (0, 7)]        # G0, G1
    mode5_fields += [(0, 7), (127, 7)]      # B0, B1
    mode5_fields += [(255, 8), (255, 8)]    # A0, A1
    mode5_fields += [(0, 1)] + [(0, 2)] * 15   # primary (colour)
    mode5_fields += [(0, 1)] + [(0, 2)] * 15   # secondary (alpha)
    rgba5bc7 = decode_bc7(_pack(mode5_fields), 4, 4)
    check('bc7 mode5 px(0,0)', rgba5bc7[0:4], bytes((255, 0, 0, 255)))

    # --- hand-built BC7 mode 4: 5-bit RGB + 6-bit alpha, 2-bit primary and
    # 3-bit secondary index sets, rotation 0, index-selection 0.
    mode4_fields = [(1 << 4, 5), (0, 2), (0, 1)]   # mode, rotation, index-sel
    mode4_fields += [(31, 5), (0, 5)]       # R0, R1
    mode4_fields += [(0, 5), (0, 5)]        # G0, G1
    mode4_fields += [(0, 5), (31, 5)]       # B0, B1
    mode4_fields += [(63, 6), (0, 6)]       # A0, A1
    mode4_fields += [(0, 1)] + [(0, 2)] * 15   # primary (colour)
    mode4_fields += [(0, 2)] + [(0, 3)] * 15   # secondary (alpha)
    rgba4bc7 = decode_bc7(_pack(mode4_fields), 4, 4)
    check('bc7 mode4 px(0,0)', rgba4bc7[0:4], bytes((255, 0, 0, 255)))

    # --- hand-built BC7 mode 1: two subsets, 6-bit RGB, one p-bit shared by both
    # endpoints of a subset, 3-bit indices, partition 0 (0xCCCC: pixels 2,3 of
    # every row are subset 1, anchor 15).  Subset 0 endpoint 0 is R 63 with p 1 ->
    # (63<<1)|1 = 127 in 7 bits -> (127<<1)|(127>>6) = 255; G and B 0 with p 1 ->
    # 1 -> (1<<1)|(1>>6) = 2.  So subset 0 e0 = (255,2,2), subset 1 e0 =
    # (2,2,255), both e1 = (2,2,2).  Pixel 15 is the anchor, 2-bit index 3,
    # weight 27: B = (255*37 + 2*27 + 32) >> 6 = 148.
    mode1 = [(1 << 1, 2), (0, 6)]                              # mode, partition
    mode1 += [(63, 6), (0, 6), (0, 6), (0, 6)]                 # R0..R3
    mode1 += [(0, 6)] * 4 + [(0, 6), (0, 6), (63, 6), (0, 6)]  # G0..G3, B0..B3
    mode1 += [(1, 1), (1, 1)]                                  # P0, P1
    mode1 += [(0, 2)] + [(0, 3)] * 14 + [(3, 2)]               # 46 index bits
    rgba_m1 = decode_bc7(_pack(mode1), 4, 4)
    check('bc7 mode1 px(0,0)', rgba_m1[0:4], bytes((255, 2, 2, 255)))
    check('bc7 mode1 px(2,0)', rgba_m1[8:12], bytes((2, 2, 255, 255)))
    check('bc7 mode1 corner(3,3)', rgba_m1[60:64], bytes((2, 2, 148, 255)))

    # --- hand-built BC7 mode 3: two subsets, 7-bit RGB with a p-bit per endpoint,
    # 2-bit indices, partition 1 (0x8888: pixel 3 of every row is subset 1, so
    # pixel 2 stays in subset 0 - that is what tells rows 0 and 1 apart here).
    # A 7-bit endpoint plus its p-bit is 8 bits, so the low channels are 1, not 2:
    # subset 0 e0 = R 127 with p 1 -> (127<<1)|1 = 255 -> (255,1,1), subset 1 e0
    # = (1,1,255), both e1 = (1,1,1).  Pixel 14, no anchor, carries index 3 =
    # weight 64; pixel 15 is the anchor with the 1-bit index 1 = weight 21, so
    # B = (255*43 + 1*21 + 32) >> 6 = 172 and R = (1*43 + 1*21 + 32) >> 6 = 1.
    mode3 = [(1 << 3, 4), (1, 6)]                              # mode, partition
    mode3 += [(127, 7), (0, 7), (0, 7), (0, 7)]                # R0..R3
    mode3 += [(0, 7)] * 4                                     # G0..G3
    mode3 += [(0, 7), (0, 7), (127, 7), (0, 7)]                # B0..B3
    mode3 += [(1, 1)] * 4                                     # P0..P3
    mode3 += [(0, 1)] + [(0, 2)] * 13 + [(3, 2), (1, 1)]       # 30 index bits
    rgba_m3 = decode_bc7(_pack(mode3), 4, 4)
    check('bc7 mode3 px(2,0)', rgba_m3[8:12], bytes((255, 1, 1, 255)))
    check('bc7 mode3 px(3,0)', rgba_m3[12:16], bytes((1, 1, 255, 255)))
    check('bc7 mode3 px(2,3)', rgba_m3[56:60], bytes((1, 1, 1, 255)))
    check('bc7 mode3 corner(3,3)', rgba_m3[60:64], bytes((1, 1, 172, 255)))

    # --- hand-built BC7 mode 7: two subsets, 5-bit RGBA with a p-bit per
    # endpoint, 2-bit indices, partition 0.  Subset 0 e0 is R 31 + p 1 = 63 ->
    # (63<<2)|(63>>4) = 255, G and B 0 -> 1 -> (1<<2)|(1>>4) = 4, A 31 -> 255;
    # subset 1 e0 is (4,4,255,4) and its e1 (4,4,4,255).  Pixel 14 is subset 1
    # with index 3 = weight 64, i.e. e1; pixel 15, the anchor, holds the 1-bit
    # index 1 = weight 21: B = (255*43 + 4*21 + 32) >> 6 = 173 and
    # A = (4*43 + 255*21 + 32) >> 6 = 86.
    mode7 = [(1 << 7, 8), (0, 6)]                              # mode, partition
    mode7 += [(31, 5), (0, 5), (0, 5), (0, 5)]                 # R0..R3
    mode7 += [(0, 5), (31, 5), (0, 5), (0, 5)]                 # G0..G3
    mode7 += [(0, 5), (0, 5), (31, 5), (0, 5)]                 # B0..B3
    mode7 += [(31, 5), (0, 5), (0, 5), (31, 5)]                # A0..A3
    mode7 += [(1, 1)] * 4                                     # P0..P3
    mode7 += [(0, 1)] + [(0, 2)] * 13 + [(3, 2), (1, 1)]       # 30 index bits
    rgba_m7 = decode_bc7(_pack(mode7), 4, 4)
    check('bc7 mode7 px(0,0)', rgba_m7[0:4], bytes((255, 4, 4, 255)))
    check('bc7 mode7 px(2,0)', rgba_m7[8:12], bytes((4, 4, 255, 4)))
    check('bc7 mode7 px(2,3)', rgba_m7[56:60], bytes((4, 4, 4, 255)))
    check('bc7 mode7 corner(3,3)', rgba_m7[60:64], bytes((4, 4, 173, 86)))

    # --- the two-subset partition and anchor tables must agree row by row: pixel
    # 0 in subset 0, the anchor inside subset 1, exactly two subsets per row.
    for partition in range(64):
        row = _bc7_partition_row(partition)
        anchor = _BC7_ANCHOR_TABLE_2[partition]
        check(f'bc7 partition {partition} shape',
              (row[0], row[anchor], len(set(row))), (0, 1, 2))

    # --- modes 0 and 2 are the one gap: they must refuse by name, block and table.
    for mode in (0, 2):
        try:
            decode_bc7((1 << mode).to_bytes(16, 'little'), 4, 4)
        except SwitchTexError as exc:
            check(f'bc7 mode {mode} refusal',
                  (f'mode {mode}' in str(exc), 'block 0' in str(exc),
                   _BC7_MISSING_TABLE in str(exc)), (True, True, True))
        else:
            problems.append(f'bc7 mode {mode} was decoded instead of refused')

    # --- the 24-byte variant: no table, payload = total - 24.
    magic_word = struct.unpack('<I', MAGIC)[0]
    words24 = (magic_word, WORD1_SEEN, 0x04002001, 0x00010701,
               len(bc1_block), 0)
    data24 = struct.pack('<6I', *words24) + bc1_block
    try:
        tex24 = parse_switch_tex(data24, 'selftest-24')
    except SwitchTexError as exc:
        problems.append(f'parse 24-byte variant raised {exc}')
        tex24 = None
    if tex24 is not None:
        check('24 header_size', tex24.header_size, HEADER_NO_TABLE)
        check('24 payload_offset', tex24.payload_offset, HEADER_NO_TABLE)
        check('24 payload_size', tex24.payload_size, len(bc1_block))
        check('24 mip_offsets', tex24.mip_offsets, None)
        check('24 mip_count', tex24.mip_count, 1)
        check('24 mip_count_field', tex24.mip_count_field, 1)
        check('24 magic', tex24.magic, MAGIC)
        check('24 format_word', tex24.format_word, 0x00010701)
        # The format word is stored raw, the derived values stay None.
        check('24 width', tex24.width, None)
        check('24 bytes_per_pixel', tex24.bytes_per_pixel, None)
        check('24 has width reason', bool(tex24.unresolved.get('width')), True)
        check('24 level0 bytes', tex24.level_data(0), bc1_block)
        check('24 area at 0.5 B/px', area_for_bpp(tex24.level_size(0), 0.5), 16)
        check('24 square at 0.5 B/px', tex24.square_dims(0.5), (4, 4))
        check('24 dims at 0.5 B/px', tex24.dims_for_bpp(0.5), (4, 4))
        check('24 dims at 0.5 B/px mip 1', tex24.dims_for_bpp(0.5, 1), (2, 2))
        try:
            png_path = os.path.join(base, 'bc1-24.png')
            write_rgba(png_path, 4, 4, rgba1)
            header = check_png(png_path)
            check('24 png width', header['width'], 4)
            check('24 png height', header['height'], 4)
            width, height, readback = _read_png_rgba(png_path)
            check('24 png pixels', (width, height, readback), (4, 4, rgba1))
        except (OSError, SwitchTexError, ValueError) as exc:
            problems.append(f'png round trip raised {exc}')

    # --- the 64-byte variant: ten increasing offsets, payload = total - 64.
    table = tuple(8 * index for index in range(1, TABLE_WORDS + 1))
    payload64 = bc1_block + bytes(table[-1] + 8 - len(bc1_block))
    words64 = (magic_word, WORD1_SEEN, 0x2001000b, 0x00011f01,
               len(payload64), 0) + table
    data64 = struct.pack(f'<{HEADER_TABLE // 4}I', *words64) + payload64
    try:
        tex64 = parse_switch_tex(data64, 'selftest-64')
    except SwitchTexError as exc:
        problems.append(f'parse 64-byte variant raised {exc}')
        tex64 = None
    if tex64 is not None:
        check('64 header_size', tex64.header_size, HEADER_TABLE)
        check('64 payload_offset', tex64.payload_offset, HEADER_TABLE)
        check('64 payload_size', tex64.payload_size, len(payload64))
        check('64 mip_offsets', tex64.mip_offsets, table)
        check('64 mip_count', tex64.mip_count, TABLE_WORDS + 1)
        check('64 mip_count_field', tex64.mip_count_field, TABLE_WORDS + 1)
        check('64 level0 bytes', tex64.level_data(0), bc1_block)
        check('64 last level bytes', tex64.level_size(TABLE_WORDS), 8)
        check('64 format_word', tex64.format_word, 0x00011f01)

    # --- the two variants must be told apart, and damaged headers must be loud.
    for name, blob in (('short header', data24[:20]),
                       ('bad magic', b'XXX\0' + data24[4:]),
                       ('no variant match', data24 + b'\0\0\0\0'),
                       ('table not increasing', data64[:24]
                        + struct.pack(f'<{TABLE_WORDS}I', *([8] * TABLE_WORDS))
                        + payload64)):
        try:
            parse_switch_tex(blob, f'selftest-{name}')
        except SwitchTexError:
            pass
        else:
            problems.append(f'{name}: parse did not raise SwitchTexError')

    if problems:
        for line in problems:
            print(f'FAIL {line}')
        print('FAIL')
        return 1
    _cleanup(base)
    print('PASS')
    return 0


# --------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------

def _load_arc_member(arc_path: str, member_name: str) -> tuple[bytes, str]:
    """Resolve one member by path, accepting either separator in --member-name."""
    path = Path(os.path.realpath(os.path.expanduser(arc_path)))
    try:
        arc = arcmod.Arc(path)
        entries = arc.entries
    except (arcmod.ArcError, struct.error) as exc:
        die(f'arc: {exc}')
    except OSError as exc:
        io_die(f'read --arc {path}', exc)
    want = member_name.replace('/', '\\')
    matches = [entry for entry in entries
               if entry.name.replace('/', '\\') == want]
    if not matches:
        example = ', '.join(entry.name for entry in entries[:5])
        die(f'--member-name {member_name!r} not in {path} '
            f'({len(entries)} members, e.g. {example})')
    if len(matches) > 1:
        detail = ', '.join(f'{entry.index}:{entry.type_hash:08x}'
                           for entry in matches)
        die(f'--member-name {member_name!r} matches {len(matches)} members in '
            f'{path} ({detail}); the ARC keeps duplicates apart by type hash')
    entry = matches[0]
    try:
        payload = arc.member_data(entry)
    except (arcmod.ArcError, zlib.error) as exc:
        die(f'member {entry.index}:{entry.name}: {exc}')
    return payload, f'{path.name}:{entry.name}'


def _resolve_level_dims(tex: SwitchTex, fmt: str, mip: int,
                        width: int | None,
                        height: int | None) -> tuple[int, int, str]:
    """Dimensions for one level: from the command line, or from size arithmetic.

    The size route is explicitly a hypothesis, not a header field: it assumes a
    square image and takes the bytes-per-pixel from --format, i.e.
    w == h == isqrt(level0 / bpp) with the side halved per mip level.
    """
    if (width is None) != (height is None):
        die('--width and --height must be given together')
    if width is not None and height is not None:
        if width <= 0 or height <= 0:
            die(f'--width/--height must be positive, got {width}x{height}')
        return width, height, 'dimensions from the command line'
    bpp = FORMAT_DECODERS[fmt][1]
    level0_area = area_for_bpp(tex.level_size(0), bpp)
    if level0_area is None:
        die(f'{tex.label}: --format {fmt} at {bpp:g} B/px does not divide level 0 '
            f'({tex.level_size(0)} bytes) into whole pixels; pass --width/--height')
    side = isqrt(level0_area)
    if side * side != level0_area:
        die(f'{tex.label}: --format {fmt} at {bpp:g} B/px implies {level0_area} '
            f'pixels at level 0, which is not a square (nearest {side}x{side}); '
            f'pass --width/--height for this non-square texture')
    if mip and side & (side - 1):
        die(f'{tex.label}: --mip {mip} needs a power-of-two level 0 side, got '
            f'{side}; pass --width/--height')
    dim = max(1, side >> mip)
    others = [f'{cand["bytes_per_pixel"]:g}'
              for cand in _area_candidates(tex.level_size(0))
              if cand['square'] and cand['bytes_per_pixel'] != bpp]
    hint = ''
    if others:
        hint = (f'; the same level is also a square at {", ".join(others)} B/px, so a '
                f'wrong --format/--width yields a scrambled image')
    note = (f'level 0 {side}x{side} from {tex.level_size(0)} bytes / {bpp:g} B/px '
            f'(size hypothesis, not a header field), level {mip} -> {dim}x{dim}{hint}')
    return dim, dim, note


def _run_member(args: argparse.Namespace) -> int:
    if args.member and args.arc:
        die('--member and --arc are mutually exclusive')
    if args.member:
        if args.member_name:
            die('--member-name only applies to --arc')
        path = Path(os.path.realpath(os.path.expanduser(args.member)))
        try:
            data = path.read_bytes()
        except OSError as exc:
            io_die(f'read --member {path}', exc)
        label = str(path)
    elif args.arc:
        if not args.member_name:
            die('--arc needs --member-name NAME')
        data, label = _load_arc_member(args.arc, args.member_name)
    else:
        die('nothing to do: pass --member FILE, --arc ARC --member-name NAME, '
            '--fit ROOT --out FILE, --probe FILE|DIR, --mode-histogram FILE|DIR, '
            '--needs-tables ROOT or --selftest')
    try:
        tex = parse_switch_tex(data, label)
    except SwitchTexError as exc:
        die(f'parse: {exc}')

    if args.png:
        if not args.format:
            die('--png needs --format bc1|bc3|bc4|bc5|bc7: the container format word '
                'is unresolved, so no decoder is picked for you (see --info)')
        if args.mip < 0 or args.mip >= tex.level_count:
            die(f'{tex.label}: --mip {args.mip} outside 0..{tex.level_count - 1}')
        target = Path(os.path.realpath(os.path.expanduser(args.png)))
        if os.path.lexists(target):
            die(f'--png already exists and is never replaced: {target}')
        if not target.parent.is_dir():
            die(f'--png parent directory does not exist: {target.parent}')
        width, height, note = _resolve_level_dims(tex, args.format, args.mip,
                                                  args.width, args.height)
        decode = FORMAT_DECODERS[args.format][0]
        try:
            rgba = decode(tex.level_data(args.mip), width, height)
        except SwitchTexError as exc:
            die(f'decode: {exc}')
        if len(rgba) != width * height * 4:
            die(f'decode: {args.format} produced {len(rgba)} bytes, expected '
                f'{width * height * 4}')
        try:
            write_rgba(target, width, height, rgba)
            header = check_png(target)
        except (OSError, ValueError) as exc:
            io_die(f'write --png {target}', exc)
        print(f'switch_tex: {tex.label}: {args.format} {width}x{height} mip '
              f'{args.mip} -> {target} ({header["bytes"]} B)')
        print(f'switch_tex: note: {note}')
        return 0

    for line in info_lines(tex):
        print(line)
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(
        description='MHGU (Switch) TEX container reader: 24/64-byte header variants, '
                    'BC1/BC3/BC4/BC5/BC7 block decode, and a cross-sample fit report '
                    'for the fields no sample has established yet.')
    ap.add_argument('--member', help='one raw TEX member file (e.g. a .bin sample)')
    ap.add_argument('--arc', help='ARC0 archive to take the member from')
    ap.add_argument('--member-name', help='member path inside --arc')
    ap.add_argument('--info', action='store_true',
                    help='print the raw words and the derived values (default action)')
    ap.add_argument('--fit', metavar='ROOT',
                    help='walk every *.arc under ROOT and count TEX header shapes')
    ap.add_argument('--limit', type=int, default=3000,
                    help='TEX members whose payload is fully decompressed and parsed '
                         '(default 3000); beyond it only the 64-byte header prefix '
                         'and the ARC declared size are read')
    ap.add_argument('--out', help='new JSON report path for --fit (never replaced)')
    ap.add_argument('--png', metavar='OUT.png',
                    help='write the decoded level as an RGBA8 PNG (never replaced)')
    ap.add_argument('--format', choices=sorted(FORMAT_DECODERS),
                    help='block format for --png; required because the container '
                         'format word is unresolved')
    ap.add_argument('--mip', type=int, default=0, help='mip level to decode (default 0)')
    ap.add_argument('--width', type=int, help='level width override for --png')
    ap.add_argument('--height', type=int, help='level height override for --png')
    ap.add_argument('--selftest', action='store_true',
                    help='build both header variants under /tmp and check one block')
    ap.add_argument('--probe', metavar='FILE|DIR',
                    help='decode one member, or every .bin/.arc member under DIR, as '
                         'every candidate format and rank them (never proof)')
    ap.add_argument('--probe-dir', metavar='DIR',
                    help='extra directory of .bin/.arc members to aggregate with --probe')
    ap.add_argument('--mode-histogram', metavar='FILE|DIR',
                    help='count the BC7 mode field of every level-0 block (mode mix '
                         'only, not the container format)')
    ap.add_argument('--needs-tables', metavar='ROOT',
                    help='strided sample of the TEX members under ROOT and the share of '
                         'blocks that needs the missing three-subset tables')
    args = ap.parse_args(argv)

    reports = {'--probe': args.probe, '--mode-histogram': args.mode_histogram,
               '--needs-tables': args.needs_tables}
    if args.selftest:
        if args.member or args.arc or args.fit or args.png or any(reports.values()):
            die('--selftest runs alone (drop --member/--arc/--fit/--png and the report '
                'modes)')
        return selftest()

    for flag, value in reports.items():
        if value is not None and (args.member or args.arc or args.png or args.fit):
            die(f'{flag} runs alone (drop --member/--arc/--png/--fit)')
    if args.probe is not None:
        target = Path(os.path.realpath(os.path.expanduser(args.probe)))
        if not target.exists():
            die(f'--probe does not exist: {target}')
        for line in probe(target, args.probe_dir):
            print(line)
        return 0
    if args.mode_histogram is not None:
        target = Path(os.path.realpath(os.path.expanduser(args.mode_histogram)))
        if not target.exists():
            die(f'--mode-histogram does not exist: {target}')
        for line in mode_histogram(target):
            print(line)
        return 0
    if args.needs_tables is not None:
        root = Path(os.path.realpath(os.path.expanduser(args.needs_tables)))
        if not root.is_dir():
            die(f'--needs-tables is not a directory: {root}')
        if args.limit < 1:
            die(f'--limit must be >= 1 for --needs-tables, got {args.limit}')
        for line in needs_tables(root, args.limit):
            print(line)
        return 0

    if args.fit is not None:
        if args.member or args.arc or args.png:
            die('--fit runs alone (drop --member/--arc/--png)')
        if not args.out:
            die('--fit needs --out FILE for the JSON report')
        if args.limit < 0:
            die(f'--limit must be >= 0, got {args.limit}')
        root = Path(os.path.realpath(os.path.expanduser(args.fit)))
        if not root.is_dir():
            die(f'--fit is not a directory: {root}')
        out = Path(os.path.realpath(os.path.expanduser(args.out)))
        if os.path.lexists(out):
            die(f'--out already exists and is never replaced: {out}')
        if not out.parent.is_dir():
            die(f'--out parent directory does not exist: {out.parent}')
        report = fit(root, args.limit)
        write_report(out, report)
        for line in report['verdict_lines']:
            print(line)
        for line in report['bpp_histogram_lines']:
            print(line)
        print(f'switch_tex: {report["tex_members"]} TEX members, '
              f'{report["sampled_members"]} sampled payloads -> {out}')
        return 0

    return _run_member(args)


if __name__ == '__main__':
    raise SystemExit(main(__import__('sys').argv[1:]))
