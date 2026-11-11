#!/usr/bin/env python3
"""MRL material/resource table: texture list, material records, and the binding verdict.

An MHGU stage chunk ships a MOD\\0 member and an MRL\\0 member under the SAME member path,
one pair per chunk (stage/m24d/a01.arc has five: m24a01d, -a00, -c00, -c01, -sky).  The MRL
is the chunk's material resource list:

  +0x00 'MRL\\0'
  +0x04 u32 count_a            34 in every sample read so far
  +0x08 u32 material_count     material records that follow section 1
  +0x0C u32 texture_count      entries in section 1
  +0x10 u32 hash
  +0x14 u32 section1_offset    always 0x1C: section 1 starts right after this header
  +0x18 u32 section2_offset    == section1_offset + texture_count * 76
  section 1: texture_count x 76-byte entries
        +0x00 u32 type hash (0x241f5deb = TEX)
        +0x04 u32 unknown
        +0x08 u32 unknown
        +0x0C char[64] member path, NUL terminated, 0xCD padded
  section 2: material records, one per material (60 or 72 bytes), then the parameter blocks
        +0x00 u32 record type hash (0x3c8994e1 / 0x5fb0ebe4 observed)
        +0x04 u32 name hash  == crc32(material name, no final xor)   <-- verified below
        +0x08 u32 0x260 / 0x320 / 0x340 (parameter block size; 0x340 in enemy
              body blocks)
        +0x0C u32 0x62b2d186 (constant)
        +0x10 u32 0xb81391b9 (constant)
        +0x14.. u32 shader parameter hashes, mostly constant per arc
        +0x34/+0x38 u32 parameter block offset / size, per arc
        +0x3C.. zero padding

What this module proves, not guesses
------------------------------------
* The texture list order is the arc's own TEX member order (checked per arc, see
  `arc_order_matches`): the MRL is the authoritative "texture index -> sheet" table.
* The material name hash IS crc32 with init 0xFFFFFFFF and NO final xor.  `name_hash()` is
  that function and `check_name_hashes()` re-derives every record's hash from the MOD's
  material name, so "MRL record i belongs to MOD material j" is a checked identity, not an
  ordering assumption.
* A material's sheet is a 1-based index into the MRL texture list, decoded from the
  parameter block by block size, never by name or by scanning: a u8 at +0x58 (608-byte
  stage block) or +0x7C (800-byte stage block), and a u32 at +0xA0 preceded by the tag
  0x371DCDC3 at +0x9C in the 832-byte enemy body block.  On em071_00 the body record's
  value 2 resolves to texture 1 `em071_01_BM`; the 608/800-byte stage decoding is
  unchanged.  A block size outside TEXTURE_INDEX_SPECS stays None/REFUSED; there is no
  `_BM` first-match fallback and no index guessing.  `scan_index_fields()` re-runs the
  exhaustive u8/u16/u32 scan over the records and blocks and reports what it found.

Consequence for the packer: the per-material sheet is decoded from that proven field when
the block size is known, and `bound` is True only when every material resolves by name hash
and carries an in-range index.  `--report` prints the texture table, the material suffix
table, the hash match counts and the scan result.

Usage:
  python3 tools/mhxx/mrl_bind.py --report
  python3 tools/mhxx/mrl_bind.py --report --arc references/.../stage/m24d/a01.arc
  python3 tools/mhxx/mrl_bind.py --json build/vita-ubc-scene/pack-v1/mrl-bind.json
"""
from __future__ import annotations

import argparse
import hashlib
import itertools
import json
import os
import struct
import sys
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path

sys.dont_write_bytecode = True  # type: ignore[attr-defined]
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))  # type: ignore[attr-defined]
import arc as arcmod  # sibling reader; this file's directory is on sys.path

REPO = HERE.parents[1]
DEFAULT_ARC_ROOT = Path('/root/MHGU-Vita/references/repacks/switch_pack/updated/romfs/'
                        'nativeNX/arc')
DEFAULT_STAGE_ARC = 'stage/m24d/a01.arc'   # the arc ubc_pack selects (heaviest <= cap)

MRL_MAGIC = b'MRL\0'
MOD_MAGIC = b'MOD\0'
MRL_HEADER = struct.Struct('<4s6I')
TEX_ENTRY = 76
TEX_TYPE = 0x241F5DEB
MRL_TYPE = 0x2749C8A8
MOD_TYPE = 0x58A15856
MATERIAL_RECORD_BYTES = 128
MATERIAL_NAME_BYTES = 64
NUL = 0x00
PAD = 0xCD
MIN_DISTINCT_FOR_INDEX = 4
# A sheet whose member name contains one of these is a sky / cloud / haze sheet: those prims
# are the original sky geometry and the renderer draws them like any other mesh.
SKY_NAME_KEYS = ('enkei', 'kumo', 'sora', 'kiri', 'sky')


class MrlBindError(Exception):
    """A failure that names the arc/member/offset being read."""


# --------------------------------------------------------------------------------------
# name hash
# --------------------------------------------------------------------------------------

def name_hash(name: str) -> int:
    """crc32 (reflected 0xEDB88320, init 0xFFFFFFFF) with the final xor left out.

    Verified, not assumed: every material record in every stage MRL read so far carries a
    u32 at +0x04 that equals this function applied to the MOD material name it belongs to
    (see check_name_hashes).  zlib.crc32() is this value xored with 0xFFFFFFFF.
    """
    crc = 0xFFFFFFFF
    for byte in name.encode('ascii'):
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0xEDB88320 if crc & 1 else 0)
    return crc


def u32_at(data: bytes, offset: int) -> int:
    if offset + 4 > len(data):
        raise MrlBindError(f'u32 at {offset:#x} is past the {len(data)} B member')
    return struct.unpack_from('<I', data, offset)[0]


# --------------------------------------------------------------------------------------
# MRL
# --------------------------------------------------------------------------------------

@dataclass
class MrlTexture:
    index: int
    type_hash: int
    unknown: tuple[int, int]
    name: str

    @property
    def leaf(self) -> str:
        return self.name.split('\\')[-1]


@dataclass
class MrlMaterial:
    index: int
    offset: int
    record_bytes: int
    type_hash: int
    name_hash: int
    block_bytes: int
    block_offset: int
    block_digest: str
    texture_index: int | None = None   # 0-based into the MRL texture list
    name: str = ''            # filled from the MOD when the hash matches
    matched: bool = False
    texture_index_offset: int | None = None   # member offset of the decoded field
    texture_index_rule: str = ''              # e.g. 'u32@+0xa0 tag 0x371dcdc3'
    texture_index_refused: str = ''           # non-empty when the block has no proven field

    @property
    def suffix(self) -> str:
        """The trailing number of a `..._m00_<k>` material name ('m00_4_2' -> '4_2')."""
        if '_m00_' not in self.name:
            return ''
        return self.name.rsplit('_m00_', 1)[1]


@dataclass
class Mrl:
    member: str
    size: int
    count_a: int
    material_count: int
    texture_count: int
    section1: int
    section2: int
    textures: list[MrlTexture] = field(default_factory=list)
    materials: list[MrlMaterial] = field(default_factory=list)
    block_variants: int = 0
    block_sizes: dict[int, int] = field(default_factory=dict)

    @property
    def leaf(self) -> str:
        return self.member.split('\\')[-1]

    def texture_names(self) -> list[str]:
        return [t.name for t in self.textures]


def parse_mrl(data: bytes, member: str) -> Mrl:
    if len(data) < MRL_HEADER.size or data[:4] != MRL_MAGIC:
        raise MrlBindError(f'{member}: not an MRL\\0 member ({len(data)} B)')
    _magic, count_a, mat_count, tex_count, _hash, sec1, sec2 = \
        MRL_HEADER.unpack_from(data, 0)
    if tex_count > 4096 or mat_count > 4096:
        raise MrlBindError(f'{member}: implausible counts textures={tex_count} '
                           f'materials={mat_count}')
    expect = sec1 + tex_count * TEX_ENTRY
    if sec2 != expect:
        raise MrlBindError(f'{member}: section 2 at {sec2:#x} != section 1 '
                           f'{sec1:#x} + {tex_count}*{TEX_ENTRY} = {expect:#x}')
    if sec2 >= len(data):
        raise MrlBindError(f'{member}: section 2 at {sec2:#x} is past the member')
    mrl = Mrl(member, len(data), count_a, mat_count, tex_count, sec1, sec2)
    for i in range(tex_count):
        off = sec1 + i * TEX_ENTRY
        type_hash = u32_at(data, off)
        raw = data[off + 12:off + TEX_ENTRY]
        stop = raw.find(b'\0')
        if stop < 0:
            raise MrlBindError(f'{member}: texture {i} name is not NUL terminated')
        name = raw[:stop].decode('ascii', 'replace')
        if not name:
            raise MrlBindError(f'{member}: texture {i} has an empty name')
        mrl.textures.append(MrlTexture(i, type_hash, (u32_at(data, off + 4),
                                                      u32_at(data, off + 8)), name))
    mrl.materials, mrl.block_sizes, mrl.block_variants = \
        parse_material_records(data, mrl, member)
    return mrl


def parse_material_records(data: bytes, mrl: Mrl, member: str):
    """Records start at section 2; the first one has no `0x3c8994e1` marker to lean on, so
    the record stride is taken from the block offsets the records themselves carry."""
    start = mrl.section2
    limit = len(data)
    stride = None
    for candidate in (60, 72):
        offsets = []
        for i in range(mrl.material_count):
            off = start + i * candidate
            if off + 4 > limit:
                offsets = []
                break
            offsets.append(off)
        if not offsets:
            continue
        # a record's block offset must be inside the member and increasing
        blocks = []
        for off in offsets:
            blocks.append(block_offset_of(data, off, candidate))
        if all(b is not None and 0 < b < limit for b in blocks) and \
                all(a <= b for a, b in itertools.pairwise(blocks)):
            stride = candidate
            break
    if stride is None:
        raise MrlBindError(f'{member}: cannot find the material record stride at '
                           f'{start:#x} for {mrl.material_count} records')
    materials = []
    variants = {}
    sizes = Counter()
    for i in range(mrl.material_count):
        off = start + i * stride
        block = block_offset_of(data, off, stride)
        block_bytes = u32_at(data, off + 0x08)
        if block is None or not (0 < block < limit):
            raise MrlBindError(f'{member}: material record {i} at {off:#x} has no usable '
                               f'parameter block offset')
        end = min(block + block_bytes, limit)
        image = data[block:end]
        digest = hashlib.sha256(image).hexdigest()
        variants.setdefault(digest, []).append(i)
        sizes[block_bytes] += 1
        index, field_offset, rule, refused = texture_index_probe(data, block, block_bytes)
        materials.append(MrlMaterial(i, off, stride, u32_at(data, off),
                                     u32_at(data, off + 0x04), block_bytes, block,
                                     digest, index, texture_index_offset=field_offset,
                                     texture_index_rule=rule,
                                     texture_index_refused=refused))
    block_sizes = dict(sizes)
    return materials, block_sizes, len(variants)


# The one field that ties a material to a sheet: (field offset in block, width, tag u32).
# It sits at +0x58 in a 608-byte stage block and +0x7C in an 800-byte one -- the 800-byte
# variant carries one extra parameter entry before it, which is why a single fixed offset
# does not work.  Verified on stage/m24d/a01.arc: the 27 six-hundred-byte blocks name 1..7
# and 18..36, the 16 eight-hundred-byte blocks name 8..17 and 25..27, and the union is
# exactly 1..36 for the 36 sheets the MRL lists.  stage/m17d/a01.arc repeats it for 14/14.
#
# The 832-byte enemy body block is a different layout: a 1-based u32 at +0xA0 introduced by
# 0x371DCDC3 at +0x9C.  Verified on enemy/em071_00.arc: the body material
# `XfB_N__m00_body` has value 2 -> texture index 1 `em071_01_BM`, while its 0x320 siblings
# keep the +0x7C u8 decoding.  Any other block size has no proven field and stays
# None/REFUSED: never pick the first `_BM` by name and never scan for a guess.
TEXTURE_INDEX_SPECS = {
    0x260: (0x58, 1, None),
    0x320: (0x7C, 1, None),
    0x340: (0xA0, 4, 0x371DCDC3),
}
TEXTURE_INDEX_OFFSET = {size: spec[0] for size, spec in TEXTURE_INDEX_SPECS.items()}
TEXTURE_INDEX_TAG_DELTA = 4


def texture_index_probe(data: bytes, block: int, block_bytes: int):
    """Return (0-based index, field offset in member, rule, refusal) for one block.

    `index` is None when the block size has no proven field or the value names no sheet.
    A refusal is non-empty only for a layout we cannot decode; a zero index is the known
    "white tile" case and is not called a refusal.
    """
    spec = TEXTURE_INDEX_SPECS.get(block_bytes)
    if spec is None:
        return None, None, '', (f'refused: block size {block_bytes:#x} has no proven '
                                'sheet field')
    delta, width, tag = spec
    field = block + delta
    rule = f'u{width * 8}@+{delta:#x}' + (f' tag {tag:#010x}' if tag is not None else '')
    if field + width > len(data):
        return None, None, rule, f'refused: field at {field:#x} is past the member'
    if tag is not None:
        tag_offset = field - TEXTURE_INDEX_TAG_DELTA
        got = u32_at(data, tag_offset)
        if got != tag:
            return None, None, rule, (f'refused: tag {got:#010x} at +{delta - 4:#x} != '
                                      f'{tag:#010x}')
    raw = int.from_bytes(data[field:field + width], 'little')
    if raw == 0:
        return None, field, rule, ''
    return raw - 1, field, rule, ''


def texture_index_at(data: bytes, block: int, block_bytes: int) -> int | None:
    """Compatibility wrapper: the decoded 0-based texture index, or None."""
    return texture_index_probe(data, block, block_bytes)[0]


def block_offset_of(data: bytes, off: int, stride: int) -> int | None:
    """The parameter block offset: the first u32 at +0x34/+0x38 that lands inside the
    member and is 8-byte aligned.  The two layouts observed (+0x34 for 60-byte records,
    +0x38 for 72-byte ones) both put it in that pair, so the field itself is chosen by
    plausibility and then checked against the block size at +0x08."""
    want = u32_at(data, off + 0x08) if off + 0x0C <= len(data) else 0
    for delta in (0x34, 0x38):
        if off + delta + 4 > len(data):
            continue
        value = u32_at(data, off + delta)
        if 0 < value < len(data) and value % 4 == 0 and want in TEXTURE_INDEX_SPECS:
            return value
    for delta in (0x34, 0x38):
        if off + delta + 4 > len(data):
            continue
        value = u32_at(data, off + delta)
        if 0 < value < len(data) and value % 4 == 0:
            return value
    return None


# --------------------------------------------------------------------------------------
# MOD side
# --------------------------------------------------------------------------------------

@dataclass
class ModMaterials:
    member: str
    prim_count: int
    material_names: list[str]
    prim_uint8_at_8: list[int]      # the u16 at +0x08, low byte 1, high byte = sheet slot?
    material_bits: list[int]


def parse_mod_materials(data: bytes, member: str) -> ModMaterials:
    if data[:4] != MOD_MAGIC:
        raise MrlBindError(f'{member}: not a MOD\\0 member')
    prim_count, material_count = struct.unpack_from('<HH', data, 8)
    sections = struct.unpack_from('<6I', data, 0x28)
    _joints, materials, prims, *_rest = sections
    span = (prims - materials) // MATERIAL_RECORD_BYTES if material_count else 0
    if span != material_count:
        raise MrlBindError(f'{member}: material section {prims - materials} B for '
                           f'{material_count} records is not {MATERIAL_RECORD_BYTES} B each')
    names = []
    for i in range(material_count):
        off = materials + i * MATERIAL_RECORD_BYTES
        raw = data[off:off + MATERIAL_NAME_BYTES]
        stop = raw.find(b'\0')
        names.append(raw[:max(stop, 0)].decode('ascii', 'replace'))
    slots = []
    bits = []
    for i in range(prim_count):
        off = prims + i * 48
        bits.append(u32_at(data, off + 4))
        slots.append(struct.unpack_from('<H', data, off + 8)[0] >> 8)
    return ModMaterials(member, prim_count, names, slots, bits)


# --------------------------------------------------------------------------------------
# pairing + checks
# --------------------------------------------------------------------------------------

@dataclass
class StageBinding:
    arc: str
    pairs: list[tuple[Mrl, ModMaterials]] = field(default_factory=list)
    arc_order_matches: dict[str, bool] = field(default_factory=dict)
    hash_matches: dict[str, int] = field(default_factory=dict)
    hash_mismatches: list[str] = field(default_factory=list)
    texture_slots: dict[str, list[int]] = field(default_factory=dict)
    scan: dict[str, dict] = field(default_factory=dict)
    coverage: dict[str, dict] = field(default_factory=dict)
    material_texture: dict[str, list[int | None]] = field(default_factory=dict)
    sky_textures: list[int] = field(default_factory=list)
    sheetless_materials: dict[str, list[str]] = field(default_factory=dict)
    # (member, texture index) -> MRL texture path: the index is per chunk, never global
    texture_of: dict[tuple[str, int], str] = field(default_factory=dict)
    bound: bool = False
    reason: str = ''

    def report(self) -> dict:
        return {
            'arc': self.arc,
            'bound': self.bound,
            'reason': self.reason,
            'mods': [{
                'member': mod.member,
                'prims': mod.prim_count,
                'materials': len(mod.material_names),
                'mrl_textures': mrl.texture_count,
                'mrl_material_records': mrl.material_count,
                'block_sizes': {str(k): v for k, v in mrl.block_sizes.items()},
                'block_variants': mrl.block_variants,
                'texture_names': mrl.texture_names(),
                'texture_leafs': [t.leaf for t in mrl.textures],
                'material_suffixes': [m.suffix for m in mrl.materials],
                'records_matched_by_name_hash': self.hash_matches.get(mrl.member, 0),
                'arc_order_matches': self.arc_order_matches.get(mrl.member),
                'material_slots': dict(Counter(mod.prim_uint8_at_8).most_common()),
                'index_field_scan': self.scan.get(mrl.member),
                'binding': self.coverage.get(mrl.member),
                'material_texture_index': self.material_texture.get(mrl.member),
                'texture_leafs_by_index': [t.leaf for t in mrl.textures],
            } for mrl, mod in self.pairs],
            'sky_textures': self.sky_textures,
            'texture_of': {f'{k[0]}|{k[1]}': v for k, v in self.texture_of.items()},
            'hash_mismatches': self.hash_mismatches,
        }


def texture_index_rule(mrl: Mrl) -> str:
    """The proven field(s) for the block sizes this MRL actually uses."""
    sizes = set(mrl.block_sizes)
    if sizes <= {0x260, 0x320}:
        return ('block byte +0x58 (608-byte block) / +0x7C (800-byte block), 1-based, '
                'minus one')
    known = []
    if 0x260 in sizes:
        known.append('+0x58 u8 (608-byte block)')
    if 0x320 in sizes:
        known.append('+0x7C u8 (800-byte block)')
    if 0x340 in sizes:
        known.append('+0xA0 u32, tag 0x371dcdc3 (832-byte block)')
    unknown = sorted(sizes - set(TEXTURE_INDEX_SPECS))
    rule = ('block field ' + ' / '.join(known) + ', 1-based, minus one'
            if known else 'no proven sheet field')
    if unknown:
        rule += ('; refused block size(s) '
                 + ', '.join(f'{size:#x}' for size in unknown))
    return rule


def binding_coverage(mrl: Mrl) -> dict:
    """Every record's sheet index, how many sheets are named, and whether the mapping is
    consistent: all indices inside the texture list and (for the whole arc) every sheet
    referenced by at least one material."""
    ntex = mrl.texture_count
    indices = [m.texture_index for m in mrl.materials]
    named = [i for i in indices if i is not None]
    outside = [i for i in named if not 0 <= i < ntex]
    covered = sorted({i for i in named if 0 <= i < ntex})
    refused = [m for m in mrl.materials if m.texture_index_refused]
    conclusion = (f'{len(named)}/{len(indices)} records name a sheet, '
                  f'{len(covered)}/{ntex} sheets referenced'
                  + ('' if not outside else f', {len(outside)} out of range')
                  + ('' if not refused else f', {len(refused)} refused')
                  + ('' if not covered or not (set(range(ntex)) - set(covered))
                     else f', never referenced: {sorted(set(range(ntex)) - set(covered))}'))
    coverage = {
        'texture_count': ntex,
        'records': len(indices),
        'resolved': len(named),
        'unresolved': indices.count(None),
        'outside_range': len(outside),
        'covered': len(covered),
        'unreferenced': [i for i in range(ntex) if i not in covered],
        'rule': texture_index_rule(mrl),
        'conclusion': conclusion,
    }
    if refused:
        coverage['refused'] = [{'record': m.index, 'block_bytes': m.block_bytes,
                                'reason': m.texture_index_refused} for m in refused]
    return coverage


def scan_index_fields(data: bytes, mrl: Mrl) -> dict:
    """Exhaustive: is there a u8/u16/u32 in the records or the blocks whose value set over
    the materials is a subset of 0..texture_count-1 and wide enough to name a sheet?"""
    ntex = mrl.texture_count
    if ntex < 2:
        return {'candidates': [], 'conclusion': f'{ntex} texture: no field can discriminate'}
    rows = []
    for mat in mrl.materials:
        rec = data[mat.offset:mat.offset + mat.record_bytes]
        block = data[mat.block_offset:mat.block_offset + mat.block_bytes]
        rows.append((rec, block))
    best = []
    for label, getter in (('record', 0), ('block', 1)):
        span = min(len(r[getter]) for r in rows)
        for width in (1, 2, 4):
            for base in range(span - width + 1):
                values = [int.from_bytes(r[getter][base:base + width], 'little') for r in rows]
                distinct = set(values)
                if len(distinct) < max(MIN_DISTINCT_FOR_INDEX, 2) or max(distinct) >= ntex:
                    continue
                best.append({'where': label, 'offset': base, 'width': width,
                             'distinct': len(distinct), 'values': sorted(distinct)})
    best.sort(key=lambda c: (-c['distinct'], c['where'] != 'record', c['offset']))
    if 0x340 in mrl.block_sizes:
        decoded = ('block field at +0x58/+0x7C (u8) or +0xA0 (u32, tag 0x371dcdc3) '
                   '(see TEXTURE_INDEX_SPECS)')
    else:
        decoded = 'single block byte at +0x58 / +0x7C (see TEXTURE_INDEX_OFFSET)'
    if best:
        conclusion = (f"{len(best)} field(s) hold values inside 0..{ntex - 1}; the widest "
                      f"is {best[0]['where']}+{best[0]['offset']:#x} (u{best[0]['width'] * 8}"
                      f", {best[0]['distinct']} values).  The decoded binding is the "
                      f'{decoded}')
        if 0x340 not in mrl.block_sizes:
            conclusion += (', which the scan sees only as a one-distinct-value field per '
                           'block size')
    else:
        conclusion = (f'no u8/u16/u32 in the {len(rows)} records or their parameter blocks '
                      f'holds a value set inside 0..{ntex - 1} with >= '
                      f'{MIN_DISTINCT_FOR_INDEX} distinct values: the decoded binding is the '
                      f'{decoded}')
    return {'candidates': best[:8], 'conclusion': conclusion}


def load_stage(arc_path: Path) -> StageBinding:
    reader = arcmod.Arc(arc_path)
    members = {}
    for entry in reader.entries:
        data = reader.member_data(entry)
        if data[:4] in (MRL_MAGIC, MOD_MAGIC):
            members.setdefault(entry.name, {})[data[:4]] = data
    if not members:
        raise MrlBindError(f'{arc_path}: no MRL/MOD member at all')
    stage = StageBinding(str(arc_path))
    laid_out = 0
    for name, pair in members.items():
        if MRL_MAGIC not in pair or MOD_MAGIC not in pair:
            continue
        mrl = parse_mrl(pair[MRL_MAGIC], name)
        mod = parse_mod_materials(pair[MOD_MAGIC], name)
        stage.pairs.append((mrl, mod))
        # the MRL texture list must be the arc's own TEX order for this chunk
        arc_order = []
        prefix = name.rsplit('\\', 1)[0] + '\\'
        for entry in reader.entries:
            if entry.type_hash == TEX_TYPE and entry.name.startswith(prefix):
                leaf = entry.name.rsplit('\\', 1)[-1]
                if leaf.split('-')[0] == name.rsplit('\\', 1)[-1]:
                    arc_order.append(entry.name)
        stage.arc_order_matches[name] = (arc_order == mrl.texture_names())
        # material name hash identity
        wanted = {name_hash(n): n for n in mod.material_names}
        matched = 0
        for mat in mrl.materials:
            if mat.name_hash in wanted:
                mat.name = wanted[mat.name_hash]
                mat.matched = True
                matched += 1
            else:
                stage.hash_mismatches.append(
                    f'{mrl.leaf}: record {mat.index} hash {mat.name_hash:#010x} names no '
                    f'MOD material')
        stage.hash_matches[name] = matched
        stage.texture_slots[name] = mod.prim_uint8_at_8
        stage.scan[name] = scan_index_fields(pair[MRL_MAGIC], mrl)
        stage.coverage[name] = binding_coverage(mrl)
        # material index -> texture index, by the name hash (never by table order)
        per_material: list[int | None] = [None] * len(mod.material_names)
        by_name = {mat.name: mat.texture_index for mat in mrl.materials if mat.matched}
        for i, mat_name in enumerate(mod.material_names):
            per_material[i] = by_name.get(mat_name)
        # A material with no `_m00_<k>` suffix names no sheet by construction (Scene_Material
        # is the alpha/invisible helper every stage chunk ships).  Those are expected to be
        # None; anything else missing one is a real gap and keeps `bound` False.
        sheetless = [i for i, t in enumerate(per_material)
                     if t is None and '_m00_' not in mod.material_names[i]]
        stage.sheetless_materials[name] = [mod.material_names[i] for i in sheetless]
        stage.material_texture[name] = per_material
        for tex in mrl.textures:
            stage.texture_of[(name, tex.index)] = tex.name
        for tex in mrl.textures:
            if tex.index not in stage.sky_textures and any(key in tex.leaf.lower()
                                                           for key in SKY_NAME_KEYS):
                stage.sky_textures.append(tex.index)
        laid_out += matched
    if not stage.pairs:
        raise MrlBindError(f'{arc_path}: no MRL/MOD pair shares a member name')
    total = sum(m.material_count for m, _ in stage.pairs)
    named = sum(c['resolved'] for c in stage.coverage.values())
    outside = sum(c['outside_range'] for c in stage.coverage.values())
    unresolvable = sum(len([t for t in per if t is None])
                       for per in stage.material_texture.values()) - \
        sum(len(v) for v in stage.sheetless_materials.values())
    if laid_out == total and outside == 0 and unresolvable == 0:
        stage.bound = True
        stage.reason = (f'{laid_out}/{total} material records resolve to a MOD material by '
                        f'crc32 name hash and {named} of them name a sheet inside the MRL '
                        f'texture list; every material of every MOD has an index')
    else:
        stage.bound = False
        stage.reason = (f'{laid_out}/{total} records matched by name hash, {named} name a '
                        f'sheet, {outside} out of range, {unresolvable} MOD materials have '
                        'no texture index')
    return stage


# --------------------------------------------------------------------------------------
# report
# --------------------------------------------------------------------------------------

def print_report(stage: StageBinding) -> None:
    print(f'mrl_bind: {stage.arc}')
    print(f'  pairs (MRL + MOD share one member path): {len(stage.pairs)}')
    for mrl, mod in stage.pairs:
        print()
        print(f'  == {mrl.leaf}  ({mrl.size} B MRL, {mod.prim_count} prims, '
              f'{len(mod.material_names)} MOD materials)')
        print(f'     header: count_a={mrl.count_a} material_records={mrl.material_count} '
              f'textures={mrl.texture_count} section1={mrl.section1:#x} '
              f'section2={mrl.section2:#x}')
        print(f'     texture list (MRL order == arc TEX order: '
              f'{stage.arc_order_matches.get(mrl.member)}):')
        for tex in mrl.textures:
            print(f'       {tex.index:2d} {tex.leaf}')
        print(f'     material suffix table ({len(mod.material_names)} MOD materials):')
        for i, name in enumerate(mod.material_names):
            suffix = name.rsplit('_m00_', 1)[1] if '_m00_' in name else '-'
            print(f'       {i:2d} {name:<24} m00_{suffix}')
        suffixes = [s for s in (n.rsplit('_m00_', 1)[1] if '_m00_' in n else ''
                                for n in mod.material_names) if s]
        numeric = []
        for s in suffixes:
            head = s.split('_')[0]
            if head.isdigit():
                numeric.append(int(head))
        if numeric:
            print(f'     suffix numbers: min={min(numeric)} max={max(numeric)} '
                  f'distinct={len(set(numeric))} -> '
                  f'{"IS" if max(numeric) < mrl.texture_count else "is NOT"} a texture index '
                  f'(texture_count={mrl.texture_count})')
        print(f'     records matched to a MOD material by crc32 name hash: '
              f'{stage.hash_matches.get(mrl.member)}/{mrl.material_count}')
        print(f'     parameter blocks: sizes '
              f'{ {f"0x{k:x}": v for k, v in mrl.block_sizes.items()} }, '
              f'{mrl.block_variants} distinct byte image(s)')
        binding = stage.coverage.get(mrl.member, {})
        per_material = stage.material_texture.get(mrl.member, [])
        for i, tex_index in enumerate(per_material):
            name = mod.material_names[i] if i < len(mod.material_names) else '?'
            leaf = (mrl.textures[tex_index].leaf
                    if tex_index is not None and 0 <= tex_index < mrl.texture_count else '??')
            refusal = mrl.materials[i].texture_index_refused if i < len(mrl.materials) else ''
            print(f'       material {i:2d} {name:<24} -> texture {tex_index} {leaf}'
                  + (f'  [{refusal}]' if refusal else ''))
        print(f'     binding: {binding.get("conclusion")} [{binding.get("rule")}]')
        scan = stage.scan.get(mrl.member, {})
        for cand in scan.get('candidates', [])[:3]:
            print(f'     index candidate: {cand["where"]}+{cand["offset"]:#x} '
                  f'u{cand["width"] * 8} distinct={cand["distinct"]} {cand["values"]}')
        print(f'     scan: {scan.get("conclusion")}')
        print(f'     per-prim u16@+0x08 high byte: '
              f'{dict(Counter(mod.prim_uint8_at_8).most_common())}')
    print()
    print(f'  bound: {stage.bound}')
    print(f'  reason: {stage.reason}')
    if stage.hash_mismatches:
        print(f'  hash mismatches: {len(stage.hash_mismatches)}')
        for line in stage.hash_mismatches[:5]:
            print(f'    {line}')


def default_arc_path() -> Path:
    return DEFAULT_ARC_ROOT / DEFAULT_STAGE_ARC


def _main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description='MHGU MRL material/texture binding reader')
    parser.add_argument('--arc', default=str(default_arc_path()),
                        help=f'stage arc to read (default: {DEFAULT_STAGE_ARC})')
    parser.add_argument('--report', action='store_true', help='print the full report')
    parser.add_argument('--json', default=None, help='write the report as JSON here')
    args = parser.parse_args(argv)
    try:
        stage = load_stage(Path(args.arc))
    except (MrlBindError, arcmod.ArcError, OSError, struct.error) as exc:
        os.write(2, f'mrl_bind: {exc}\n'.encode('utf-8', 'backslashreplace'))
        return 90
    if args.report or not args.json:
        print_report(stage)
    if args.json:
        Path(args.json).write_text(json.dumps(stage.report(), indent=2) + '\n')
        print(f'mrl_bind: wrote {args.json}')
    return 0


if __name__ == '__main__':
    raise SystemExit(_main(__import__('sys').argv[1:]))
