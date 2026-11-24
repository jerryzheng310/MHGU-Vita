#!/usr/bin/env python3
"""Stage the real title/resident single-level TEX level 0 as GXM-ready native files.

Input is the updated ROMFS root (``--romfs``) and only these three original
archives are read; every other ARC is ignored and no source file is ever written:

    nativeNX/eng/arc/warning_eng.arc
    nativeNX/eng/arc/title_eng.arc
    nativeNX/loc/arc/resident.arc      (single-level TEX members only)

The two eng ARCs are staged in full (23 TEX records, the proved census below).
``resident.arc`` contributes only its SINGLE-LEVEL TEX members: a multi-level TEX
needs the original Tegra span out of the verbatim container, which the original
``rTexture`` factory reads for ``source_mips > 1``, so a multi-level resident TEX
is never converted here and never enters the store.  In the real ROMFS that is
exactly four single-level members (``button_festa_00_ID`` BC3 256x256,
``HD_window_BM_MQ_NOMIP`` and ``HD_custom_pnl2_BM_NOMIP`` BC3 512x512,
``manual/HD_manual_bg_BM_NOMIP`` BC1 2048x2048) and ten skipped 11-level RGBA8
``GUI\\02_common\\font\\font_festa_NN_HQ`` font atlas pages.  The conversion basis
is identical to the title path: the exact raw 80-byte ARC key, the same
block-linear -> row-major -> GXM move, and the same 144-byte TTX header.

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
    +0x04  u32  version (1, or 2 for the --full-mips RGBA8 chains)
    +0x08  80s  exact raw ARC entry key (name[64], typeHash, compressedSize,
                sizeFlags, payloadOffset)
    +0x58  u32  width
    +0x5c  u32  height
    +0x60  u32  format (0 BC1, 1 BC3, 2 RGBA8)
    +0x64  u32  level0_bytes  converted GXM-swizzled level-0 length
    +0x68  u32  source_mips   original TEX mip count
    +0x6c  u32  payload_bytes (v1 equals level0_bytes; v2 sums the chain)
    +0x70  32s  SHA-256(payload)
    =0x90

By default only level 0 is stored (TTX v1).  The real title census is 23
textures: 11 BC1, 7 BC3 and 5 RGBA8; 20 have source_mips == 1 (their complete
chain) and the 3 RGBA8 files HD_dl00_HQ/HD_dl01_HQ/HD_dl02_HQ have 11/11/9
source mips.  The resident pass adds 4 single-level records (1 BC1, 3 BC3), so
one store holds 27 TTX files; the 23 title records are byte-for-byte the ones
``title-textures-native-full-v2`` already holds.
Those three v1 records are mip0-only: they are not a complete chain and must not
be called complete or active.  The other 20 are single-level sources, not
truncated chains.

With ``--full-mips`` those 20 single-level textures stay byte-identical TTX v1
and only the three real square RGBA8 chains become TTX v2.  The 144-byte header
keeps the same struct: version 2, the same exact key, format 2, the converted
level-0 length, source_mips N, payload_bytes = sum((width >> i) ** 2 * 4) for
lod 0..N-1, and SHA-256 of that whole chain.  Every stored source level (slice
max(width*height*4, 512)) is decoded by ``rgba8_to_row_major`` and separately
GXM-swizzled, then tightly concatenated with no Tegra floor padding or offset
table.  A v2 source must be square with N == log2(width) + 1 and one of those
three exact original names; any other multi-level format is refused.  The
payload layout is offline address algebra, not an on-device result.

Run: python3 tools/mhxx/stage_title_textures.py --romfs <updated/romfs>
     --out <new dir> [--full-mips]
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
# resident.arc is staged, but only its single-level TEX members.  A multi-level
# resident TEX (the ten font atlas pages) keeps the original ARC path: the
# original factory reads the original Tegra span for source_mips > 1, and the
# font pages are also written at runtime, so a static TTX would not be the page
# the loader would see.
RESIDENT_ARC = 'nativeNX/loc/arc/resident.arc'
MAGIC = b'TTX\0'
VERSION = 1
VERSION_FULL_MIPS = 2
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
# resident.arc pass: exactly these four single-level members are staged, and
# exactly these ten 11-level RGBA8 font atlas pages are refused before any
# conversion.  A changed census is refused, never silently accepted.
RESIDENT_EXPECTED_COUNTS = {'BC1': 1, 'BC3': 3}
RESIDENT_EXPECTED_TOTAL = 4
RESIDENT_EXPECTED_SINGLE = {
    ('GUI\\02_common\\font\\button_festa_00_ID', 256, 256, 'BC3'),
    ('GUI\\99_texture\\HD_window_BM_MQ_NOMIP', 512, 512, 'BC3'),
    ('GUI\\99_texture\\manual\\HD_manual_bg_BM_NOMIP', 2048, 2048, 'BC1'),
    ('GUI\\99_texture\\HD_custom_pnl2_BM_NOMIP', 512, 512, 'BC3'),
}
RESIDENT_EXPECTED_MULTI = {
    (f'GUI\\02_common\\font\\font_festa_{page:02d}_HQ', 11, 'RGBA8')
    for page in range(10)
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


def resident_preflight(scope: str, key: bytes, entry: arc_module.ArcEntry,
                       info: dict, seen: dict[bytes, tuple[bytes, bytes]],
                       label: str) -> bool:
    """Resident pass: True means stage, False means skip the multi-level member.

    Only the four known single-level resident members may be staged; a
    multi-level resident TEX (a font atlas page) keeps the original ARC path, and
    a key that was already staged from a title ARC is refused.
    """
    if scope != 'resident':
        return True
    if info['mips'] > 1:
        return False
    if key in seen:
        raise StageError(f'{label}: resident TEX key was already staged '
                         f'from the title ARCs')
    if (entry.name, info['width'], info['height'], info['format']) \
            not in RESIDENT_EXPECTED_SINGLE:
        raise StageError(f'{label}: resident single-level TEX '
                         f'{info["width"]}x{info["height"]} {info["format"]} is not '
                         f'one of the four known resident members')
    return True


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
            'level0_bytes': sizes[0], 'header_bytes': header,
            'level_offsets': offsets, 'level_sizes': sizes,
            'row_major': row_major}


def swizzled_mip_chain(data: bytes, info: dict, label: str) -> bytes:
    """TTX v2 payload: every stored RGBA8 level decoded, swizzled and tightly joined.

    ``read_tex_level0`` already matched the original mip table against the
    per-level slices max(w*h*4, 512).  Each slice goes through
    ``rgba8_to_row_major`` and then ``tex_gxm.swizzle_level``; the GXM result is
    w*h*4 bytes, so lod0..lodN-1 follow with no Tegra floor padding and no table.
    """
    width, height, mips = info['width'], info['height'], info['mips']
    if info['format'] != 'RGBA8':
        raise StageError(f'{label}: a {info["format"]} multi-level chain is not supported')
    if width != height or mips != width.bit_length():
        raise StageError(f'{label}: {width}x{height} with {mips} levels is not a '
                         f'complete square chain')
    payload = data[info['header_bytes']:]
    parts = []
    for level, (offset, size) in enumerate(zip(info['level_offsets'],
                                               info['level_sizes'], strict=True)):
        dim = max(1, width >> level)
        try:
            row_major = rgba8_to_row_major(payload[offset:offset + size], dim, dim)
            parts.append(tex_gxm.swizzle_level(row_major, dim, dim, 'RGBA8'))
        except (StageError, tex_gxm.TexGxmError) as exc:
            raise StageError(f'{label}: mip {level}: {exc}') from exc
    chain = b''.join(parts)
    expected = sum(max(1, width >> level) ** 2 * 4 for level in range(mips))
    if len(chain) != expected:
        raise StageError(f'{label}: mip chain is {len(chain)} B, expected {expected} B')
    return chain


def pack_ttx(info: dict, key: bytes, payload: bytes,
             chain: bytes | None = None) -> bytes:
    """One finished TTX file: v1 level 0 only, or v2 with the complete mip chain."""
    body = payload if chain is None else chain
    header = HEADER.pack(
        MAGIC, VERSION if chain is None else VERSION_FULL_MIPS, key,
        info['width'], info['height'], FORMAT_CODE[info['format']],
        len(payload), info['mips'], len(body), hashlib.sha256(body).digest())
    return header + body


def stage(romfs: Path, out: Path, full_mips: bool = False) -> dict:
    if not romfs.is_dir():
        raise StageError(f'--romfs is not a directory: {romfs}')
    if os.path.lexists(out):
        raise StageError(f'--out already exists: {out}')
    out_abs = out.resolve(strict=False)
    if out_abs.is_relative_to(romfs.resolve()):
        raise StageError(f'--out must not be inside --romfs: {out_abs}')

    seen: dict[bytes, tuple[bytes, bytes]] = {}
    counts, records, multi = Counter(), [], []
    resident_counts, resident_records, resident_skipped = Counter(), [], []
    scopes = [('title', rel) for rel in ARCS] + [('resident', RESIDENT_ARC)]
    for scope, rel in scopes:
        path = romfs / rel
        if not path.is_file():
            raise StageError(f'missing real input ARC: {path}')
        arc = arc_module.Arc(path)
        for entry in arc.entries:
            data = arc.member_data(entry)
            if data[:4] != b'TEX\0':
                continue
            key = raw_key(arc, entry)
            label = f'{rel}:{entry.index}({entry.name})'
            info = read_tex_level0(data, label)
            if not resident_preflight(scope, key, entry, info, seen, label):
                # Multi-level resident TEX stays on the original ARC path; it is
                # recorded as skipped and never written, so it cannot become a
                # TTX file that the loader would probe and mis-shape.
                resident_skipped.append((entry.name, info['mips'], info['format']))
                continue
            try:
                payload = tex_gxm.swizzle_level(info['row_major'], info['width'],
                                                info['height'], info['format'])
            except tex_gxm.TexGxmError as exc:
                raise StageError(f'{label}: {exc}') from exc
            previous = seen.get(key)
            if previous is not None:
                if previous != (data, payload):
                    raise StageError(f'{label}: duplicate 80-byte key with '
                                     f'different content')
                continue
            seen[key] = (data, payload)
            chain = None
            if full_mips and info['mips'] > 1:
                if (entry.name, info['mips'], info['format']) not in EXPECTED_MULTI:
                    raise StageError(f'{label}: {info["mips"]}-level '
                                     f'{info["format"]} is not one of the three known '
                                     f'RGBA8 full chains')
                chain = swizzled_mip_chain(data, info, label)
                if chain[:len(payload)] != payload:
                    raise StageError(f'{label}: v2 level 0 differs from the v1 payload')
            if scope == 'resident':
                resident_counts[info['format']] += 1
                resident_records.append((entry, info, key, payload, chain))
                continue
            counts[info['format']] += 1
            records.append((entry, info, key, payload, chain))
            if info['mips'] > 1:
                multi.append((entry.name, info['mips'], info['format']))

    if (sum(counts.values()) != EXPECTED_TOTAL or dict(counts) != EXPECTED_COUNTS or
            sum(1 for _e, info, _k, _p, _c in records if info['mips'] == 1) !=
            EXPECTED_SINGLE_LEVEL or set(multi) != EXPECTED_MULTI):
        raise StageError(f'real ARC census changed: {dict(counts)}, '
                         f'{len(records)} records, multi={sorted(multi)}')
    if (sum(resident_counts.values()) != RESIDENT_EXPECTED_TOTAL or
            dict(resident_counts) != RESIDENT_EXPECTED_COUNTS or
            set(resident_skipped) != RESIDENT_EXPECTED_MULTI):
        raise StageError(f'resident ARC census changed: {dict(resident_counts)}, '
                         f'{len(resident_records)} staged, '
                         f'skipped={sorted(resident_skipped)}')

    out.mkdir(parents=True)
    written = []
    for _entry, info, key, payload, chain in [*records, *resident_records]:
        blob = pack_ttx(info, key, payload, chain)
        target = out / (hashlib.sha256(key).hexdigest() + '.ttx')
        with target.open('xb') as stream:
            stream.write(blob)
        written.append(target)
        # Read the finished file back: the key, header and hash must be exact.
        body = blob[HEADER_BYTES:]
        finished = target.read_bytes()
        if (len(finished) != HEADER_BYTES + len(body) or
                finished[:HEADER_BYTES] != blob[:HEADER_BYTES] or
                hashlib.sha256(finished[HEADER_BYTES:]).digest() !=
                hashlib.sha256(body).digest()):
            raise StageError(f'{target}: written file does not verify')
    return {'out': out_abs, 'written': written, 'counts': dict(counts),
            'records': records, 'multi': multi, 'full_mips': full_mips,
            'resident_arc': RESIDENT_ARC,
            'resident_counts': dict(resident_counts),
            'resident_records': resident_records,
            'resident_skipped': resident_skipped}


def main() -> int:
    parser = argparse.ArgumentParser(
        description='Stage the real warning_eng/title_eng and resident single-level '
                    'TEX level 0 for the Vita loader.')
    parser.add_argument('--romfs', type=Path, required=True,
                        help='updated ROMFS root (contains nativeNX/eng/arc)')
    parser.add_argument('--out', type=Path, required=True,
                        help='new output directory; an existing path is refused')
    parser.add_argument('--full-mips', action='store_true',
                        help='write the three real RGBA8 chains as complete TTX v2 '
                             '(default stores TTX v1 level 0 for every record)')
    args = parser.parse_args()
    try:
        summary = stage(args.romfs, args.out, args.full_mips)
    except (StageError, arc_module.ArcError, OSError, struct.error) as exc:
        parser.error(str(exc))
    multi_note = 'full TTX v2 chains' if args.full_mips else 'mip0-only'
    resident = summary['resident_counts']
    print(f'wrote {len(summary["written"])} textures to {summary["out"]}: '
          f'{summary["counts"]["BC1"]} BC1, {summary["counts"]["BC3"]} BC3, '
          f'{summary["counts"]["RGBA8"]} RGBA8; '
          f'{EXPECTED_SINGLE_LEVEL} single-level, {len(summary["multi"])} {multi_note} '
          f'(source mips {", ".join(str(m) for _n, m, _f in summary["multi"])})')
    print(f'resident pass {summary["resident_arc"]}: '
          f'{sum(resident.values())} single-level TEX staged '
          f'({resident.get("BC1", 0)} BC1, {resident.get("BC3", 0)} BC3, '
          f'{resident.get("RGBA8", 0)} RGBA8), '
          f'{len(summary["resident_skipped"])} multi-level TEX skipped '
          f'(original ARC path)')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
