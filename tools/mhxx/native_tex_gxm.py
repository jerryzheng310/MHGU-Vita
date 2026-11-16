#!/usr/bin/env python3
"""ARC TEX (type hash 0x241f5deb) -> GXM native sampling store (MRSC kind 3).

This is an offline converter, not a runtime loader and not a device-acceptance
claim.  For every explicitly named original ARC member whose ARC entry type
hash is --type (default 0x241f5deb) it:

  1. strict-inflates the member with arc.Arc.member_data (arc.py:114-150);
  2. parses the TEX\\0 header with the same field meanings as
     ubc_pack.parse_tex, which vita_assets.py:222-234 also uses: magic,
     +0x04 word1 0x200080a0, +0x08 mip count plus one-hot width/height,
     +0x0C format id in bits 8..15, +0x10 payload bytes, and the +0x14
     u32[N] mip table against tex_blocklinear.level_source_offsets
     (ubc_pack.py:498-565);
  3. skips, without failing the batch, a member whose format id is not
     0x13 BC1 / 0x17 BC3 or whose mip count is greater than one;
  4. converts level 0 exactly as the proved offline path: Tegra block-linear
     -> tight row-major BC blocks (tex_blocklinear.linearize_level) -> GXM
     swizzled block order (tex_gxm.verify_roundtrip).  No BC block is
     decoded, re-encoded or rewritten;
  5. writes <out>/members/<sha256(source stored level-0 payload)>.gxm,
     containing the original TEX header plus the GXM level-0 payload.

Header policy, taken from the existing code rather than invented:

  * word1 is NOT patched.  0x200080a0 is the only proved layout word and is
    checked, not rewritten (ubc_pack.py:206,519-521; tex_blocklinear.py:39,
    167-168).
  * GXM layout bit 3 is a field of the runtime scene-texture metadata
    (ubc_pack.py:204,468-474).  vita_assets.py:252-254,270-271 asserts and
    reports it after nativeize_textures(); the TEX member header has no flags
    field.  The member header therefore cannot carry bit 3; this tool records
    gxmFlagBit=8 in the manifest instead of inventing a header bit.
  * +0x10 is patched to the tight GXM payload length.  docs/textures.md
    section 3 defines +0x10 as the payload byte count and ubc_pack.py:513-514,
    553-557 enforces +0x10 == member - (20 + 4N).  The proved block-linear ->
    tight step drops only padded sectors, so a native member whose +0x10 still
    named the padded source size would be internally inconsistent.  Every
    other header word, including the 24-byte header/mip-table shape, is copied
    verbatim.

The MRSC store uses the row shape of native_cpu_resources.py:66-71,711-720
with row kind 3 (TEX_GXM) and row flags 0.  The 80-byte key is the lowercase
hex SHA-256 of the source stored level-0 payload (64 ASCII hex bytes + 16 NUL
pad), not the member name and not the converted output hash; the row sha is the
output file hash.  This is the key rule of docs/textures.md section 2b item 1.

The output root is staged only.  No root-ready, runtime-loader or device
acceptance state is claimed.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import struct
from dataclasses import dataclass
from pathlib import Path

try:  # package form: python3 -m tools.mhxx.native_tex_gxm
    from . import arc as arc_module
    from . import tex_blocklinear, tex_gxm
except ImportError:  # direct script form
    import arc as arc_module  # type: ignore[no-redef]
    import tex_blocklinear  # type: ignore[no-redef]
    import tex_gxm  # type: ignore[no-redef]

SCHEMA = 'mhgu-vita-native-tex-gxm-v1'
TEX_TYPE_HASH = 0x241F5DEB
DEFAULT_MAX_MEMBER_BYTES = 16 * 1024 * 1024

# TEX container constants.  These are the existing project constants, cited by
# source line instead of re-derived: TEX_MAGIC/TEX_TABLE_OFFSET/TEX_HEADER_MIN
# and the format ids come from ubc_pack.py:115,189-191,212-213; the word1 value
# is also tex_blocklinear.py:39; the bit-3 GXM flag is ubc_pack.py:204.
TEX_MAGIC = b'TEX\0'
TEX_WORD1_EXPECTED = tex_blocklinear.TEX_HEADER_WORD1
TEX_TABLE_OFFSET = 20
TEX_HEADER_MIN = 24
TEX_FORMAT_NAME = {0x13: 'BC1', 0x17: 'BC3'}
TEX_FLAG_GXM_SWIZZLED = 8

# MRSC store constants: native_cpu_resources.py:66-71,711-720.  kind 3 is the
# new TEX-GXM kind; the row flags stay 0 and the store header flag is STAGED.
MRSC_MAGIC = b'MRSC'
MRSC_VERSION = 1
MRSC_RECORD_SIZE = 128
MRSC_FLAG_STAGED = 1
MRSC_HEADER = struct.Struct('<4sHHII')
MRSC_ROW_TAIL = struct.Struct('<QII')
KIND_TEX_GXM = 3
MRSC_ROW_FLAGS = 0

STATUS_CONVERTED = 'CONVERTED'
STATUS_UNKNOWN_FORMAT = 'SKIP_UNKNOWN_FORMAT'
STATUS_MULTI_MIP = 'SKIP_MULTI_MIP'


class NativeTexError(Exception):
    """Malformed input, refused conversion, or an inconsistent output store."""


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


@dataclass(frozen=True)
class TexHeader:
    levels: int
    format_id: int
    format_name: str | None
    width: int
    height: int
    table_bytes: int
    payload_start: int
    payload_size: int
    level_sizes: tuple[int, ...]
    level0_raw: bytes
    level0_sha256: str | None


def _dim_field(value: int, lo: int, hi: int, bias: int, label: str,
               what: str) -> int:
    """One-hot width/height field, copied from ubc_pack.py:477-495."""
    found = -1
    for bit in range(lo, hi + 1):
        if (value >> bit) & 1:
            if found >= 0:
                raise NativeTexError(
                    f'{label}: TEX +0x08 {value:#010x} sets two bits in the '
                    f'{what} field (bits {lo}..{hi})')
            found = bit
    if found < 0:
        raise NativeTexError(
            f'{label}: TEX +0x08 {value:#010x} sets no bit in the {what} '
            f'field (bits {lo}..{hi})')
    return 1 << (found - bias)


def parse_tex_header(data: bytes, label: str) -> TexHeader:
    """Parse and close the TEX header, reusing the vita_assets/ubc_pack rules.

    Checks magic, word1, mip count, one-hot dimensions, +0x10 payload closure,
    and -- whenever the format id is known -- the whole +0x14 mip table against
    tex_blocklinear.level_source_offsets (ubc_pack.py:516-565).  Unknown format
    ids return a header with `format_name=None` so the caller can write a
    SKIP_UNKNOWN_FORMAT receipt; their per-level byte sizes are format-dependent
    and are deliberately not guessed.  ubc_pack.parse_tex's extra full-chain
    check `levels == max(width, height).bit_length()` (ubc_pack.py:538-540) is
    not applied here because this tool's contract is exactly the single-mip
    (level 0 only) subset; the mip table and +0x10 closures still apply.
    """
    if len(data) < TEX_HEADER_MIN or data[:4] != TEX_MAGIC:
        raise NativeTexError(f'{label}: not a TEX\\0 member ({len(data)} B)')
    words = struct.unpack_from('<5I', data, 0)
    if words[1] != TEX_WORD1_EXPECTED:
        raise NativeTexError(
            f'{label}: TEX +0x04 {words[1]:#010x} is not the proved '
            f'{TEX_WORD1_EXPECTED:#010x} block-linear layout')
    dimword = words[2]
    levels = dimword & 0x1F
    if levels < 1 or levels > 15:
        raise NativeTexError(
            f'{label}: TEX +0x08 mip count {levels} is implausible '
            f'(word[2]={dimword:#010x})')
    table_bytes = 4 * levels
    if len(data) < TEX_TABLE_OFFSET + table_bytes:
        raise NativeTexError(
            f'{label}: {len(data)} B member cannot hold the 20+4*{levels} B '
            f'header and mip table')
    width = _dim_field(dimword, 6, 18, 6, label, 'width')
    height = _dim_field(dimword, 19, 31, 19, label, 'height')
    if width < 4 or height < 4 or width % 4 or height % 4:
        raise NativeTexError(
            f'{label}: {width}x{height} is not a multiple of the 4x4 BC block')
    payload_start = TEX_TABLE_OFFSET + table_bytes
    payload_size = words[4]
    if payload_size != len(data) - payload_start:
        raise NativeTexError(
            f'{label}: +0x10 payload {payload_size} != member-payload_start '
            f'{len(data) - payload_start}')
    table = list(struct.unpack_from(f'<{levels}I', data, TEX_TABLE_OFFSET))
    if table[0] != 0:
        raise NativeTexError(
            f'{label}: mip table starts at {table[0]}, expected level0 offset 0')
    format_id = (words[3] >> 8) & 0xFF
    format_name = TEX_FORMAT_NAME.get(format_id)
    if format_name is None:
        if any(a >= b for a, b in zip(table, table[1:], strict=False)):
            raise NativeTexError(f'{label}: mip table {table} is not increasing')
        return TexHeader(levels, format_id, None, width, height, table_bytes,
                         payload_start, payload_size, (), b'', None)
    try:
        level_offsets = tex_blocklinear.level_source_offsets(
            width, height, levels, format_name)
    except tex_blocklinear.TexLayoutError as exc:
        raise NativeTexError(f'{label}: {exc}') from exc
    sizes = tuple(size for _offset, size in level_offsets)
    prefixes = [offset for offset, _size in level_offsets]
    if table != prefixes:
        raise NativeTexError(
            f'{label}: mip table {table} != padded level offsets {prefixes}')
    if payload_size != sum(sizes):
        raise NativeTexError(
            f'{label}: +0x10 payload {payload_size} != sum(padded levels) '
            f'{sum(sizes)}')
    level0_raw = data[payload_start:payload_start + sizes[0]]
    return TexHeader(levels, format_id, format_name, width, height, table_bytes,
                     payload_start, payload_size, sizes, level0_raw,
                     sha256_hex(level0_raw))


def convert_level0(header: TexHeader, label: str) -> tuple[bytes, bytes]:
    """blocklinear -> tight -> GXM, using only the proved block-copy code.

    tex_blocklinear.linearize_level moves every BC block into tight row-major
    order (tex_blocklinear.py:132-164); tex_gxm.verify_roundtrip swizzles into
    GXM block order and then strictly unswizzles, requiring byte equality with
    the tight stream (tex_gxm.py:126-151,180-191).  That inverse check is the
    block-set identity proof: every 4x4 BC block is copied verbatim, the block
    mapping is bijective, and no padding sector is read as image data.  Lengths
    are checked against tex_blocklinear.tight_size (tex_blocklinear.py:66-69).
    """
    if header.format_name is None:
        raise NativeTexError(f'{label}: no proved format')
    width, height, format_name = header.width, header.height, header.format_name
    try:
        tex_gxm.block_grid(width, height, format_name)
        tight = tex_blocklinear.linearize_level(
            header.level0_raw, width, height, format_name)
        gxm = tex_gxm.verify_roundtrip(tight, width, height, format_name)
    except (tex_blocklinear.TexLayoutError, tex_gxm.TexGxmError) as exc:
        raise NativeTexError(f'{label}: conversion refused: {exc}') from exc
    expected = tex_blocklinear.tight_size(width, height, format_name)
    if len(tight) != expected or len(gxm) != expected:
        raise NativeTexError(
            f'{label}: tight {len(tight)} B / GXM {len(gxm)} B != block grid '
            f'{expected} B')
    return tight, gxm


def build_native_member(data: bytes, header: TexHeader, gxm: bytes) -> bytes:
    """Original TEX header + GXM level-0 payload, with only +0x10 patched."""
    member = bytearray(data[:header.payload_start])
    if len(member) != header.payload_start:
        raise NativeTexError('short TEX header copy')
    struct.pack_into('<I', member, 0x10, len(gxm))
    out = bytes(member) + gxm
    words = struct.unpack_from('<5I', out, 0)
    src_words = struct.unpack_from('<5I', data, 0)
    if out[:4] != TEX_MAGIC or words[1] != TEX_WORD1_EXPECTED:
        raise NativeTexError('native member lost the TEX magic/word1')
    if words[2] != src_words[2] or words[3] != src_words[3]:
        raise NativeTexError('native member changed the dims or format word')
    if words[4] != len(gxm) or len(out) != header.payload_start + len(gxm):
        raise NativeTexError('native member +0x10 does not equal its GXM payload')
    return out


def write_exclusive(path: Path, data: bytes) -> str:
    """Create `path` exclusively, never overwrite, and read the bytes back."""
    fd = os.open(os.fspath(path), os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
    with os.fdopen(fd, 'wb') as stream:
        stream.write(data)
        stream.flush()
        os.fsync(stream.fileno())
    back = path.read_bytes()
    digest = sha256_hex(data)
    if len(back) != len(data) or sha256_hex(back) != digest:
        raise NativeTexError(f'{path}: read-back mismatch after exclusive write')
    return digest


def build_catalog(staged: dict[str, dict]) -> tuple[bytes, int, int]:
    """MRSC kind-3 catalog; rows are key80 + sha32 + u64 bytes + u32 kind/flags."""
    count = len(staged)
    body = bytearray(MRSC_HEADER.pack(
        MRSC_MAGIC, MRSC_VERSION, MRSC_RECORD_SIZE, count, MRSC_FLAG_STAGED))
    total_bytes = 0
    for key in sorted(staged):
        item = staged[key]
        if len(key) != 64 or any(ch not in '0123456789abcdef' for ch in key):
            raise NativeTexError(f'{key!r}: catalog key is not 64 lowercase hex')
        key80 = key.encode('ascii') + b'\0' * (80 - 64)
        if len(key80) != 80:
            raise NativeTexError('catalog key does not fit the 80-byte row key')
        sha = bytes.fromhex(item['outSha256'])
        if len(sha) != 32:
            raise NativeTexError(f'{key}: output sha is not 32 bytes')
        body += key80
        body += sha
        body += MRSC_ROW_TAIL.pack(item['outBytes'], KIND_TEX_GXM,
                                   MRSC_ROW_FLAGS)
        total_bytes += item['outBytes']
    expected = MRSC_HEADER.size + MRSC_RECORD_SIZE * count
    if len(body) != expected:
        raise NativeTexError(f'catalog is {len(body)} B, expected {expected} B')
    return bytes(body), count, total_bytes


def run(arc_paths: list[str], type_hash: int, out_root: Path,
        max_member_bytes: int) -> dict:
    try:
        os.makedirs(out_root, exist_ok=False)
    except FileExistsError as exc:
        raise NativeTexError(
            f'--out {out_root} already exists; a fresh store root is required'
        ) from exc
    members_dir = out_root / 'members'
    os.mkdir(members_dir)

    counts = {
        'arcEntries': 0,
        'selectedTypeHash': 0,
        'converted': 0,
        'stagedUniqueKeys': 0,
        'duplicateKeyMembers': 0,
        'skipUnknownFormat': 0,
        'skipMultiMip': 0,
    }
    arcs: list[dict] = []
    rows: list[dict] = []
    staged: dict[str, dict] = {}

    for arc_path in arc_paths:
        arc = arc_module.Arc(arc_path, max_member_size=max_member_bytes)
        entries = arc.entries
        selected = [entry for entry in entries if entry.type_hash == type_hash]
        arcs.append({
            'path': str(arc_path),
            'entries': len(entries),
            'selectedTypeHash': len(selected),
            'ignoredOtherTypeHash': len(entries) - len(selected),
        })
        counts['arcEntries'] += len(entries)
        counts['selectedTypeHash'] += len(selected)
        for entry in selected:
            label = f'{arc_path}:{entry.index}({entry.name})'
            data = arc.member_data(entry)
            header = parse_tex_header(data, label)
            row = {
                'arc': str(arc_path),
                'entryIndex': entry.index,
                'name': entry.name,
                'typeHash': f'{entry.type_hash:08x}',
                'srcBytes': len(data),
                'srcLevel0Sha256': header.level0_sha256,
                'outBytes': None,
                'outSha256': None,
                'dims': {'width': header.width, 'height': header.height},
                'format': header.format_name,
                'formatId': f'0x{header.format_id:02x}',
                'mipCount': header.levels,
                'status': None,
            }
            if header.format_name is None:
                row['status'] = STATUS_UNKNOWN_FORMAT
                row['skipReason'] = (
                    f'TEX format id 0x{header.format_id:02x} is not 0x13 BC1 / '
                    f'0x17 BC3; skipped as unsupported, not guessed and not '
                    f'given a block-linear size')
                counts['skipUnknownFormat'] += 1
                rows.append(row)
                continue
            if header.levels > 1:
                row['status'] = STATUS_MULTI_MIP
                row['skipReason'] = (
                    f'mip count {header.levels} > 1; the runtime upload face is '
                    f'level 0 only and multi-mip conversion is not implemented; '
                    f'skipped rather than guessed')
                counts['skipMultiMip'] += 1
                rows.append(row)
                continue

            tight, gxm = convert_level0(header, label)
            member = build_native_member(data, header, gxm)
            key = header.level0_sha256
            if key is None:
                raise NativeTexError(f'{label}: converted member has no level0 key')
            out_sha = sha256_hex(member)
            if key in staged:
                previous = staged[key]
                if (previous['outSha256'] != out_sha
                        or previous['outBytes'] != len(member)):
                    raise NativeTexError(
                        f'{label}: source level0 SHA-256 key {key} collides '
                        f'with a different native output')
                counts['duplicateKeyMembers'] += 1
            else:
                rel = f'members/{key}.gxm'
                written_sha = write_exclusive(out_root / rel, member)
                if written_sha != out_sha:
                    raise NativeTexError(f'{rel}: written sha {written_sha} != {out_sha}')
                staged[key] = {
                    'file': f'{key}.gxm',
                    'outSha256': out_sha,
                    'outBytes': len(member),
                    'tightBytes': len(tight),
                    'gxmBytes': len(gxm),
                }
            row.update(
                status=STATUS_CONVERTED,
                outBytes=len(member),
                outSha256=out_sha,
                srcStoredLevel0Bytes=header.level_sizes[0],
                tightLevel0Bytes=len(tight),
                gxmPayloadBytes=len(gxm),
                headerPatch={
                    'word1': 'unchanged 0x200080a0',
                    'payloadBytes': {
                        'sourceStoredLevel0': header.level_sizes[0],
                        'nativeGxm': len(gxm),
                    },
                    'gxmFlagBit': TEX_FLAG_GXM_SWIZZLED,
                    'gxmFlagPlacement': (
                        'runtime metadata only; the TEX member header has no '
                        'flags field'),
                },
                checks={
                    'payloadLengthPreservedAgainstTightSource': True,
                    'bcBlockSetIdentityByGxmInverse': True,
                    'gxmSwizzleRoundtripExact': True,
                },
            )
            rows.append(row)
            counts['converted'] += 1

    file_names = sorted(os.listdir(members_dir))
    expected_names = sorted(item['file'] for item in staged.values())
    if file_names != expected_names:
        raise NativeTexError(
            f'members/ holds {file_names}, expected {expected_names}')
    counts['stagedUniqueKeys'] = len(staged)
    if len(staged) + counts['duplicateKeyMembers'] != counts['converted']:
        raise NativeTexError(
            f'staged {len(staged)} + duplicates {counts["duplicateKeyMembers"]} '
            f'!= converted {counts["converted"]}')

    catalog_bytes, catalog_rows, catalog_total = build_catalog(staged)
    if catalog_rows != len(staged) or catalog_rows != len(file_names):
        raise NativeTexError(
            f'catalog {catalog_rows} rows != {len(staged)} staged keys != '
            f'{len(file_names)} member files')
    catalog_sha = write_exclusive(out_root / 'catalog.mrsc', catalog_bytes)
    counts['catalogRows'] = catalog_rows
    counts['membersFiles'] = len(file_names)
    counts['catalogBytes'] = len(catalog_bytes)

    for row in rows:
        if row['status'].startswith('SKIP_') and not row.get('skipReason'):
            raise NativeTexError(f'{row["name"]}: skip row has no reason')
        if row['status'] == STATUS_CONVERTED and (
                row['outBytes'] is None or row['outSha256'] is None):
            raise NativeTexError(f'{row["name"]}: converted row has no output')

    manifest = {
        'schema': SCHEMA,
        'tool': 'tools/mhxx/native_tex_gxm.py',
        'runStatus': ('NO_MEMBERS_CONVERTED' if counts['converted'] == 0
                      else 'OFFLINE_CONVERSION_ONLY'),
        'source': {
            'arcs': arcs,
            'typeHash': f'{type_hash:08x}',
            'typeHashSource': (
                'ARC entry type hash; mrl.py:27 assigns 0x241f5deb to TEX'),
        },
        'counts': counts,
        'members': rows,
        'catalog': {
            'path': 'catalog.mrsc',
            'format': 'MRSC',
            'magic': MRSC_MAGIC.decode('ascii'),
            'version': MRSC_VERSION,
            'recordSize': MRSC_RECORD_SIZE,
            'headerFlags': MRSC_FLAG_STAGED,
            'headerFlagsMeaning': 'STAGED',
            'rowKind': KIND_TEX_GXM,
            'rowKindMeaning': 'TEX_GXM',
            'rowFlags': MRSC_ROW_FLAGS,
            'rows': catalog_rows,
            'key': '64 lowercase hex chars of sha256(source stored level-0 payload) + 16 NUL pad',
            'rowSha': 'sha256 of the written native member bytes',
            'bytes': catalog_total,
            'fileBytes': len(catalog_bytes),
            'sha256': catalog_sha,
        },
        'policy': {
            'conversionIsOfflineSwizzleOnly': True,
            'noDecodeNoRecompress': True,
            'unknownFormatSkippedNotSupported': True,
            'multiMipSkipped': True,
            'notDeviceAcceptance': True,
            'legacyRowMajorFallback': False,
            'texHeaderWord1Unchanged': True,
            'texHeaderHasNoFlagsField': True,
            'gxmFlagBit': TEX_FLAG_GXM_SWIZZLED,
            'gxmFlagPlacement': (
                'runtime metadata only (vita_assets.py:252-254,270-271; '
                'ubc_pack.py:204,468-474); not encoded in the TEX member header'),
            'payloadBytesPatch': (
                '+0x10 set to tight GXM payload bytes; docs/textures.md section '
                '3 and ubc_pack.py:513-514,553-557 define it as the payload '
                'byte count'),
        },
        'claims': {
            'rootReady': False,
            'deviceAcceptance': False,
            'runtimeLoader': 'pending',
        },
    }
    manifest_bytes = (json.dumps(manifest, indent=2, sort_keys=True,
                                 ensure_ascii=True) + '\n').encode('utf-8')
    write_exclusive(out_root / 'tex-gxm-manifest.json', manifest_bytes)
    return manifest


def type_hash_arg(text: str) -> int:
    try:
        value = int(text, 16)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f'{text!r} is not a hex type hash') from exc
    if not 0 <= value <= 0xFFFFFFFF:
        raise argparse.ArgumentTypeError(f'{text!r} does not fit a u32 type hash')
    return value


def positive_int_arg(text: str) -> int:
    try:
        value = int(text, 0)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f'{text!r} is not an integer') from exc
    if value <= 0:
        raise argparse.ArgumentTypeError('--max-member-bytes must be positive')
    return value


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description=('Convert explicitly named ARC TEX members (type hash '
                     '0x241f5deb) to GXM native sampling members and an MRSC '
                     'kind-3 store; offline only, no device acceptance.'))
    parser.add_argument('--arc', action='append', required=True, metavar='ARC',
                        help=('original ARC file; repeat the option for each '
                              'additional explicit file (never a tree scan)'))
    parser.add_argument('--type', type=type_hash_arg, default=TEX_TYPE_HASH,
                        metavar='HEX',
                        help='ARC entry type hash to select (default: 241f5deb)')
    parser.add_argument('--out', required=True, metavar='STORE',
                        help='new store root; must not exist, even empty')
    parser.add_argument('--max-member-bytes', type=positive_int_arg,
                        default=DEFAULT_MAX_MEMBER_BYTES, metavar='BYTES',
                        help=('strict inflate bound per member '
                              f'(default: {DEFAULT_MAX_MEMBER_BYTES})'))
    args = parser.parse_args(argv)

    try:
        manifest = run(args.arc, args.type, Path(args.out),
                       args.max_member_bytes)
    except (NativeTexError, arc_module.ArcError, OSError, ValueError) as exc:
        os.write(2, f'native_tex_gxm: {exc}\n'.encode('utf-8', 'replace'))
        return 2
    counts = manifest['counts']
    print(f'native_tex_gxm: {counts["selectedTypeHash"]} selected, '
          f'{counts["converted"]} converted, '
          f'{counts["stagedUniqueKeys"]} staged, '
          f'{counts["skipUnknownFormat"]} unknown-format skipped, '
          f'{counts["skipMultiMip"]} multi-mip skipped; store {args.out} '
          f'(offline only, not device acceptance)')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
