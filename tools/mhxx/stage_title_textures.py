#!/usr/bin/env python3
"""Stage the real warning_eng/title_eng TEX level 0 as GXM-ready native files.

Input is the updated ROMFS root (``--romfs``) and only these two original archives
are read; every other ARC is ignored and no source file is ever written:

    nativeNX/eng/arc/warning_eng.arc
    nativeNX/eng/arc/title_eng.arc

Each member is strict-inflated by ``tools/mhxx/arc.py``.  The TEX header rules are
the ones in ``tools/vita/make_menu_pack.py::read_tex_level0`` (the GUI layout code
is not imported or used): ``TEX\\0``, +0x04 ``0x200080a0``, +0x08 mip count plus
one-hot width/height, +0x0C format id 0x13 BC1 / 0x17 BC3 / 0x07 RGBA8, +0x10
payload bytes and +0x14 u32[N] level offsets.  The payload equals the file minus
``20+4N``, level 0 starts at 0, every level is accounted for (with the proved
512-byte per-level floor), and level 0 is the tight level the GXM sizes demand.

Conversion is the existing proved path: BC1/BC3 level 0 is Tegra block-linear,
moved to tight row-major by ``tex_blocklinear.linearize_level`` and then to GXM
block order by ``tex_gxm.swizzle_level``.  RGBA8 is stored in the same Tegra
block-linear GOB/sector layout with 1x1 4-byte blocks; ``linearize_level``
deliberately refuses RGBA8, so ``rgba8_to_row_major`` below is that same mapping
built from tex_blocklinear's ``SWIZZLE_TABLE``/``GOB_BYTES``/``SECTOR_BYTES``
(the five real RGBA8 level 0s decode to their UI art under it), followed by
``tex_gxm.swizzle_level``'s RGBA8 path.

Output naming and identity:
  * the file stem is ``sha256(exact 80-byte raw ARC entry key).hexdigest()``;
  * the key is sliced from the ARC entry bytes and compared field by field with
    the parsed entry, never rebuilt from the decoded name;
  * a duplicate key is accepted only when the inflated member and converted
    payload are identical; otherwise the run is refused;
  * the original ARC is never modified and nothing is marked active.

File layout (little endian, 144-byte header, then the payload):

    +0x00  4s   b'TTX\\0'
    +0x04  u32  version = 1
    +0x08  80s  exact raw ARC entry key (name[64], typeHash, compressedSize,
                sizeFlags, payloadOffset)
    +0x58  u32  width
    +0x5c  u32  height
    +0x60  u32  format (0 BC1, 1 BC3, 2 RGBA8)
    +0x64  u32  level0_bytes  converted GXM-swizzled level-0 length
    +0x68  u32  source_mips   original TEX mip count
    +0x6c  u32  payload_bytes must equal level0_bytes; nothing follows it
    +0x70  32s  SHA-256(payload)
    =0x90

Only level 0 is stored.  The real census is 23 textures: 11 BC1, 7 BC3 and
5 RGBA8; 20 have source_mips == 1 (their complete chain) and the 3 RGBA8 files
HD_dl00_HQ/HD_dl01_HQ/HD_dl02_HQ have 11/11/9 source mips.  Those three records
are mip0-only: they are not a complete chain and must not be called complete or
active.  The other 20 are single-level sources, not truncated chains.

Run: python3 tools/mhxx/stage_title_textures.py --romfs <updated/romfs> --out <new dir>
"""
from __future__ import annotations

import argparse
import hashlib
import os
import struct
from collections import Counter
from pathlib import Path

try:  # package form: python3 -m tools.mhxx.stage_title_textures
    from . import arc as arc_module
    from . import tex_blocklinear, tex_gxm
except ImportError:  # direct script form
    import arc as arc_module  # type: ignore[no-redef]
    import tex_blocklinear  # type: ignore[no-redef]
    import tex_gxm  # type: ignore[no-redef]

ARCS = (
    'nativeNX/eng/arc/warning_eng.arc',
    'nativeNX/eng/arc/title_eng.arc',
)
MAGIC = b'TTX\0'
VERSION = 1
HEADER = struct.Struct('<4sI80sIIIIII32s')
HEADER_BYTES = HEADER.size
KEY_BYTES = 80
TEX_FORMAT = {0x13: 'BC1', 0x17: 'BC3', 0x07: 'RGBA8'}
FORMAT_CODE = {name: code for code, name in enumerate(('BC1', 'BC3', 'RGBA8'))}
EXPECTED_COUNTS = {'BC1': 11, 'BC3': 7, 'RGBA8': 5}
EXPECTED_TOTAL = 23
EXPECTED_SINGLE_LEVEL = 20
EXPECTED_MULTI = {
    ('eng\\GUI\\99_texture\\HD_dl00_HQ', 11, 'RGBA8'),
    ('eng\\GUI\\99_texture\\HD_dl01_HQ', 11, 'RGBA8'),
    ('eng\\GUI\\99_texture\\HD_dl02_HQ', 9, 'RGBA8'),
}
MIP_FLOOR = 512


class StageError(Exception):
    """The supplied ROMFS is not the real pair this store describes."""


def one_bit(value: int, lo: int, hi: int) -> int | None:
    """log2 of the single set bit inside [lo,hi], else None (read_tex_level0 rule)."""
    bits = [bit for bit in range(lo, hi + 1) if value & (1 << bit)]
    return bits[0] - lo if len(bits) == 1 else None


def raw_key(arc: arc_module.Arc, entry: arc_module.ArcEntry) -> bytes:
    """The exact 80 ARC entry bytes, checked against the parsed entry fields."""
    start = arc_module.HEADER.size + entry.index * arc_module.ENTRY.size
    key = arc.data[start:start + KEY_BYTES]
    if len(key) != KEY_BYTES:
        raise StageError(f'{arc.path}:{entry.index}: raw ARC key is short')
    name, type_hash, compressed, size_flags, offset = arc_module.ENTRY.unpack(key)
    if (name.split(b'\0', 1)[0] != entry.name.encode('ascii', 'replace') or
            type_hash != entry.type_hash or compressed != entry.compressed_size or
            size_flags != ((entry.flags << 29) | entry.declared_size) or
            offset != entry.offset):
        raise StageError(f'{arc.path}:{entry.index}: raw ARC key does not match the entry')
    return key


def rgba8_to_row_major(source: bytes, width: int, height: int) -> bytes:
    """Tegra block-linear (1x1 4-byte blocks) -> tight row-major RGBA8 texels.

    tex_blocklinear.linearize_level refuses RGBA8 by design, so this copies the
    same GOB/sector mapping in 16-byte runs, exactly as the proved BC function
    does block by block.  The five real RGBA8 level 0s decode to coherent UI art.
    """
    row_bytes = width * 4
    gob_cols = (row_bytes + 63) // 64
    gob_rows = (height + 7) // 8
    stored = tex_blocklinear.GOB_BYTES * gob_cols * gob_rows
    if len(source) != stored:
        raise StageError(f'{width}x{height} RGBA8: source slice is {len(source)} B, '
                         f'the block-linear layout stores {stored} B')
    block_gobs = 1
    while block_gobs * 2 <= gob_rows and block_gobs < 16:
        block_gobs *= 2
    shift = block_gobs.bit_length() - 1
    out = bytearray(width * height * 4)
    for y in range(height):
        gy, ly = y >> 3, y & 7
        block_y = gy >> shift
        in_y = gy & (block_gobs - 1)
        for x in range(0, row_bytes, 16):
            gx, lx = x >> 6, x & 63
            rank = (block_y * gob_cols + gx) * block_gobs + in_y
            sector = tex_blocklinear.SWIZZLE_TABLE[(ly << 2) | (lx >> 4)]
            src = rank * tex_blocklinear.GOB_BYTES + sector * tex_blocklinear.SECTOR_BYTES
            run = min(16, row_bytes - x)
            out[y * row_bytes + x:y * row_bytes + x + run] = source[src:src + run]
    return bytes(out)


def read_tex_level0(data: bytes, label: str) -> dict:
    """Read one TEX member and return the converted level 0 (read_tex_level0 rules)."""
    if len(data) < 24 or data[:4] != b'TEX\0':
        raise StageError(f'{label}: not a TEX member')
    word1, dimword, fmtword, payload = struct.unpack_from('<4I', data, 4)
    if word1 != tex_blocklinear.TEX_HEADER_WORD1:
        raise StageError(f'{label}: TEX +0x04 {word1:#010x} is not the proved layout')
    mips = dimword & 0x1F
    fmt = TEX_FORMAT.get((fmtword >> 8) & 0xFF)
    lw, lh = one_bit(dimword, 6, 18), one_bit(dimword, 19, 31)
    if not 1 <= mips <= 15 or fmt is None or lw is None or lh is None:
        raise StageError(f'{label}: header bits are not a known TEX shape')
    width, height = 1 << lw, 1 << lh
    header = 20 + 4 * mips
    if payload != len(data) - header:
        raise StageError(f'{label}: payload {payload} != file-{header} '
                         f'({len(data) - header})')
    offsets = list(struct.unpack_from(f'<{mips}I', data, 20))
    if offsets[0] != 0:
        raise StageError(f'{label}: level 0 does not start at 0')
    if fmt == 'RGBA8':
        sizes = [max(MIP_FLOOR, max(1, width >> level) * max(1, height >> level) * 4)
                 for level in range(mips)]
    else:
        try:
            sizes = [size for _offset, size
                     in tex_blocklinear.level_source_offsets(width, height, mips, fmt)]
        except tex_blocklinear.TexLayoutError as exc:
            raise StageError(f'{label}: {exc}') from exc
    prefixes, total = [], 0
    for size in sizes:
        prefixes.append(total)
        total += size
    if offsets != prefixes or total != payload:
        raise StageError(f'{label}: mip table does not account for the payload')
    level0 = data[header:header + sizes[0]]
    try:
        if fmt == 'RGBA8':
            row_major = rgba8_to_row_major(level0, width, height)
        else:
            row_major = tex_blocklinear.linearize_level(level0, width, height, fmt)
    except (StageError, tex_blocklinear.TexLayoutError) as exc:
        raise StageError(f'{label}: level 0 refused: {exc}') from exc
    tight = width * height * 4 if fmt == 'RGBA8' else tex_blocklinear.tight_size(
        width, height, fmt)
    if len(row_major) != tight:
        raise StageError(f'{label}: converted level 0 is {len(row_major)} B, '
                         f'expected {tight} B')
    return {'width': width, 'height': height, 'format': fmt, 'mips': mips,
            'level0_bytes': sizes[0], 'row_major': row_major}


def stage(romfs: Path, out: Path) -> dict:
    if not romfs.is_dir():
        raise StageError(f'--romfs is not a directory: {romfs}')
    if os.path.lexists(out):
        raise StageError(f'--out already exists: {out}')
    out_abs = out.resolve(strict=False)
    if out_abs.is_relative_to(romfs.resolve()):
        raise StageError(f'--out must not be inside --romfs: {out_abs}')

    seen: dict[bytes, tuple[bytes, bytes]] = {}
    counts, records, multi = Counter(), [], []
    for rel in ARCS:
        path = romfs / rel
        if not path.is_file():
            raise StageError(f'missing real input ARC: {path}')
        arc = arc_module.Arc(path)
        for entry in arc.entries:
            data = arc.member_data(entry)
            if data[:4] != b'TEX\0':
                continue
            key = raw_key(arc, entry)
            info = read_tex_level0(data, f'{rel}:{entry.index}({entry.name})')
            try:
                payload = tex_gxm.swizzle_level(info['row_major'], info['width'],
                                                info['height'], info['format'])
            except tex_gxm.TexGxmError as exc:
                raise StageError(f'{rel}:{entry.index}({entry.name}): {exc}') from exc
            previous = seen.get(key)
            if previous is not None:
                if previous != (data, payload):
                    raise StageError(f'{rel}:{entry.index}({entry.name}): duplicate '
                                     f'80-byte key with different content')
                continue
            seen[key] = (data, payload)
            counts[info['format']] += 1
            records.append((entry, info, key, payload))
            if info['mips'] > 1:
                multi.append((entry.name, info['mips'], info['format']))

    if (sum(counts.values()) != EXPECTED_TOTAL or dict(counts) != EXPECTED_COUNTS or
            sum(1 for _e, info, _k, _p in records if info['mips'] == 1) !=
            EXPECTED_SINGLE_LEVEL or set(multi) != EXPECTED_MULTI):
        raise StageError(f'real ARC census changed: {dict(counts)}, '
                         f'{len(records)} records, multi={sorted(multi)}')

    out.mkdir(parents=True)
    written = []
    for _entry, info, key, payload in records:
        digest = hashlib.sha256(payload).digest()
        header = HEADER.pack(MAGIC, VERSION, key, info['width'], info['height'],
                             FORMAT_CODE[info['format']], len(payload),
                             info['mips'], len(payload), digest)
        target = out / (hashlib.sha256(key).hexdigest() + '.ttx')
        with target.open('xb') as stream:
            stream.write(header)
            stream.write(payload)
        written.append(target)
        # Read the finished file back: the key, header and hash must be exact.
        finished = target.read_bytes()
        if (len(finished) != HEADER_BYTES + len(payload) or
                finished[:HEADER_BYTES] != header or
                hashlib.sha256(finished[HEADER_BYTES:]).digest() != digest):
            raise StageError(f'{target}: written file does not verify')
    return {'out': out_abs, 'written': written, 'counts': dict(counts),
            'records': records, 'multi': multi}


def main() -> int:
    parser = argparse.ArgumentParser(
        description='Stage the real warning_eng/title_eng TEX level 0 for the Vita loader.')
    parser.add_argument('--romfs', type=Path, required=True,
                        help='updated ROMFS root (contains nativeNX/eng/arc)')
    parser.add_argument('--out', type=Path, required=True,
                        help='new output directory; an existing path is refused')
    args = parser.parse_args()
    try:
        summary = stage(args.romfs, args.out)
    except (StageError, arc_module.ArcError, OSError, struct.error) as exc:
        parser.error(str(exc))
    print(f'wrote {len(summary["written"])} textures to {summary["out"]}: '
          f'{summary["counts"]["BC1"]} BC1, {summary["counts"]["BC3"]} BC3, '
          f'{summary["counts"]["RGBA8"]} RGBA8; '
          f'{EXPECTED_SINGLE_LEVEL} single-level, {len(summary["multi"])} mip0-only '
          f'(source mips {", ".join(str(m) for _n, m, _f in summary["multi"])})')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
