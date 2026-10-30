"""3DS MHXX CRO/CRS parser.

The CRO hash area occupies the first 0x80 bytes; the CRO0 header starts at
0x80. Header fields are 46 consecutive u32 values (index 0 = Magic). Field
names and table layouts follow Azahar's cro_helper.h, checked against
roEm001.cro and static.crs:

  SegmentEntry            12 B  (offset, size, type; type 0=text 1=rodata 2=data 3=bss)
  ExportNamedSymbol        8 B  (absolute string offset, segment tag)
  ExportIndexedSymbol      4 B  (segment tag)
  ExportTreeEntry          8 B  (u16 test bit, u16 left, u16 right, u16 export index)
  ImportModuleEntry       20 B  (absolute name offset, indexed table off/num,
                                 anonymous table off/num)
  ImportNamedSymbol        8 B  (absolute string offset, relocation batch offset)
  ImportIndexedSymbol      8 B  (index, relocation batch offset)
  ImportAnonymousSymbol    8 B  (segment tag, relocation batch offset)
  StaticAnonymousSymbol    8 B  (segment tag, relocation batch offset)
  RelocationEntry         12 B  (target tag, type u8, batch end u8,
                                 batch resolved u8 / symbol segment u8, pad, addend)

SegmentTag: bits 0-3 segment index, bits 4-31 offset into segment.
String offsets in export/import tables are absolute file offsets (verified:
static.crs export 0 -> 0xE28 = ExportStringsOffset; import module 0 -> 0xB62C
= ImportStringsOffset).
"""
from __future__ import annotations

import struct
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path

CRO_HASH_SIZE = 0x80
CRO_HEADER_SIZE = 0x138
FIELDS = (
    'Magic', 'NameOffset', 'NextCRO', 'PreviousCRO', 'FileSize', 'BssSize',
    'FixedSize', 'UnknownZero', 'UnkSegmentTag', 'OnLoadSegmentTag',
    'OnExitSegmentTag', 'OnUnresolvedSegmentTag', 'CodeOffset', 'CodeSize',
    'DataOffset', 'DataSize', 'ModuleNameOffset', 'ModuleNameSize',
    'SegmentTableOffset', 'SegmentNum', 'ExportNamedTableOffset',
    'ExportNamedNum', 'ExportIndexedTableOffset', 'ExportIndexedNum',
    'ExportStringsOffset', 'ExportStringsSize', 'ExportTreeTableOffset',
    'ExportTreeNum', 'ImportModuleTableOffset', 'ImportModuleNum',
    'ExternalRelocTableOffset', 'ExternalRelocNum', 'ImportNamedTableOffset',
    'ImportNamedNum', 'ImportIndexedTableOffset', 'ImportIndexedNum',
    'ImportAnonymousTableOffset', 'ImportAnonymousNum', 'ImportStringsOffset',
    'ImportStringsSize', 'StaticAnonymousTableOffset', 'StaticAnonymousNum',
    'InternalRelocTableOffset', 'InternalRelocNum', 'StaticRelocTableOffset',
    'StaticRelocNum',
)
FIELD_INDEX = {name: i for i, name in enumerate(FIELDS)}
MAGIC = b'CRO0'
SEGMENT_TYPES = {0: 'text', 1: 'rodata', 2: 'data', 3: 'bss'}


class CroError(Exception):
    pass


def split_tag(tag: int) -> tuple[int, int]:
    return tag & 0xf, tag >> 4


@dataclass
class Segment:
    index: int
    offset: int
    size: int
    type: int

    @property
    def kind(self) -> str:
        return SEGMENT_TYPES.get(self.type, f'type{self.type}')


@dataclass
class ExportNamed:
    index: int
    name: str
    tag: int
    segment: int
    offset: int


@dataclass
class ImportModule:
    index: int
    name: str
    indexed_offset: int
    indexed_count: int
    anonymous_offset: int
    anonymous_count: int


@dataclass
class Relocation:
    index: int
    target_tag: int
    type: int
    batch_end: int
    resolved_or_symbol: int
    addend: int

    @property
    def segment(self) -> int:
        return self.target_tag & 0xf

    @property
    def offset(self) -> int:
        return self.target_tag >> 4


@dataclass
class Cro:
    path: Path
    data_size: int
    fields: dict[str, int]
    module_name: str
    segments: list[Segment]
    exports_named: list[ExportNamed]
    exports_indexed: list[int]
    export_tree: list[tuple[int, int, int, int]]
    import_modules: list[ImportModule]
    import_named: list[tuple[int, str, int]]
    import_indexed: list[tuple[int, int]]
    import_anonymous: list[tuple[int, int]]
    import_strings: list[str]
    static_anonymous: list[tuple[int, int]]
    external_relocs: list[Relocation]
    internal_relocs: list[Relocation]
    static_relocs: list[Relocation]
    errors: list[str] = field(default_factory=list)

    @property
    def name(self) -> str:
        return self.path.name

    def field(self, name: str) -> int:
        return self.fields[name]

    def segment_counts(self) -> dict[str, int]:
        counts: dict[str, int] = {'text': 0, 'rodata': 0, 'data': 0, 'bss': 0}
        for seg in self.segments:
            key = seg.kind
            counts[key] = counts.get(key, 0) + seg.size
        return counts

    def reloc_types(self) -> dict[int, int]:
        return dict(Counter(r.type for r in self.external_relocs + self.internal_relocs))


def _read_string(data: bytes, off: int, start: int, end: int, label: str) -> str:
    if not start <= off < end:
        raise CroError(f'{label}: string offset {off:#x} outside [{start:#x},{end:#x})')
    stop = data.find(b'\0', off, end)
    if stop < 0:
        raise CroError(f'{label}: unterminated string at {off:#x}')
    return data[off:stop].decode('ascii', 'replace')


def _table(data: bytes, off: int, count: int, size: int, label: str) -> bytes:
    if count == 0:
        return b''
    end = off + count * size
    if off < CRO_HASH_SIZE or end > len(data):
        raise CroError(f'{label}: table [{off:#x},{end:#x}) outside file {len(data):#x}')
    return data[off:end]


def parse_cro(path: str | Path, data: bytes | None = None) -> Cro:
    path = Path(path)
    if data is None:
        data = path.read_bytes()
    if len(data) < CRO_HASH_SIZE + CRO_HEADER_SIZE:
        raise CroError(f'{path}: too small')
    if data[CRO_HASH_SIZE:CRO_HASH_SIZE + 4] != MAGIC:
        raise CroError(f'{path}: CRO0 magic missing at 0x80')
    values = struct.unpack_from(f'<{len(FIELDS)}I', data, CRO_HASH_SIZE)
    fields = {name: int(value) for name, value in zip(FIELDS, values, strict=True)}
    if fields['FileSize'] != len(data):
        raise CroError(f"{path}: FileSize {fields['FileSize']:#x} != {len(data):#x}")
    errors: list[str] = []

    def get(name: str) -> int:
        return values[FIELD_INDEX[name]]

    module_name = _read_string(data, get('ModuleNameOffset'), 0x80, len(data),
                               f'{path}:module')
    seg_start = get('SegmentTableOffset')
    segments = []
    for i in range(get('SegmentNum')):
        off, size, seg_type = struct.unpack_from('<3I', data, seg_start + i * 12)
        segments.append(Segment(i, off, size, seg_type))

    exp_start = get('ExportStringsOffset')
    exp_end = exp_start + get('ExportStringsSize')
    exports_named = []
    for i in range(get('ExportNamedNum')):
        name_off, tag = struct.unpack_from('<2I', data, get('ExportNamedTableOffset') + i * 8)
        seg, off = split_tag(tag)
        exports_named.append(ExportNamed(
            i, _read_string(data, name_off, exp_start, exp_end, f'{path}:export{i}'),
            tag, seg, off))
    exports_indexed = [struct.unpack_from('<I', data, get('ExportIndexedTableOffset') + i * 4)[0]
                       for i in range(get('ExportIndexedNum'))]
    export_tree = []
    for i in range(get('ExportTreeNum')):
        export_tree.append(struct.unpack_from(
            '<4H', data, get('ExportTreeTableOffset') + i * 8))

    imp_str_start = get('ImportStringsOffset')
    imp_str_end = imp_str_start + get('ImportStringsSize')
    import_strings = []
    pos = imp_str_start
    while pos < imp_str_end:
        stop = data.find(b'\0', pos, imp_str_end)
        if stop < 0:
            break
        import_strings.append(data[pos:stop].decode('ascii', 'replace'))
        pos = stop + 1

    import_modules = []
    for i in range(get('ImportModuleNum')):
        name_off, idx_off, idx_num, anon_off, anon_num = struct.unpack_from(
            '<5I', data, get('ImportModuleTableOffset') + i * 20)
        import_modules.append(ImportModule(
            i, _read_string(data, name_off, imp_str_start, imp_str_end,
                            f'{path}:import-module{i}'),
            idx_off, idx_num, anon_off, anon_num))
    import_named = []
    for i in range(get('ImportNamedNum')):
        name_off, batch = struct.unpack_from(
            '<2I', data, get('ImportNamedTableOffset') + i * 8)
        import_named.append((i, _read_string(
            data, name_off, imp_str_start, imp_str_end, f'{path}:import-named{i}'), batch))
    import_indexed = [struct.unpack_from(
        '<2I', data, get('ImportIndexedTableOffset') + i * 8)
        for i in range(get('ImportIndexedNum'))]
    import_anonymous = [struct.unpack_from(
        '<2I', data, get('ImportAnonymousTableOffset') + i * 8)
        for i in range(get('ImportAnonymousNum'))]
    static_anonymous = [struct.unpack_from(
        '<2I', data, get('StaticAnonymousTableOffset') + i * 8)
        for i in range(get('StaticAnonymousNum'))]

    def relocs(table_name: str, count_name: str) -> list[Relocation]:
        out = []
        table = get(table_name)
        count = get(count_name)
        _table(data, table, count, 12, f'{path}:{table_name}')
        for i in range(count):
            tag, rtype, batch_end, third, _pad, addend = struct.unpack_from(
                '<I4BI', data, table + i * 12)
            out.append(Relocation(i, tag, rtype, batch_end, third, addend))
        return out

    external = relocs('ExternalRelocTableOffset', 'ExternalRelocNum')
    internal = relocs('InternalRelocTableOffset', 'InternalRelocNum')
    static_rel = relocs('StaticRelocTableOffset', 'StaticRelocNum')

    # Structural checks that do not assume runtime linkage.
    if len(segments) > 8:
        errors.append(f'segment count {len(segments)} > 8')
    for exp in exports_named:
        if exp.segment >= len(segments):
            errors.append(f'export {exp.name!r} segment {exp.segment} out of range')
        elif exp.segment < 3 and exp.offset > segments[exp.segment].size:
            errors.append(f'export {exp.name!r} offset {exp.offset:#x} beyond segment')
    for reloc in external + internal:
        if reloc.segment >= len(segments):
            errors.append(f'reloc {reloc.index} segment {reloc.segment} out of range')

    return Cro(path, len(data), fields, module_name, segments, exports_named,
               exports_indexed, export_tree, import_modules, import_named,
               import_indexed, import_anonymous, import_strings,
               static_anonymous, external, internal, static_rel, errors)


def _main(argv: list[str]) -> int:
    import argparse
    ap = argparse.ArgumentParser(description='3DS CRO/CRS info')
    ap.add_argument('cro')
    args = ap.parse_args(argv)
    cro = parse_cro(args.cro)
    print(f'{args.cro}: {cro.module_name} size={cro.data_size} '
          f'bss={cro.field("BssSize")}')
    print(f'  segments={[(s.kind, hex(s.offset), s.size) for s in cro.segments]}')
    print(f'  exports named={len(cro.exports_named)} indexed={len(cro.exports_indexed)} '
          f'imports modules={len(cro.import_modules)} named={len(cro.import_named)} '
          f'indexed={len(cro.import_indexed)} anonymous={len(cro.import_anonymous)}')
    print(f'  relocs external={len(cro.external_relocs)} '
          f'internal={len(cro.internal_relocs)} static={len(cro.static_relocs)} '
          f'types={cro.reloc_types()}')
    for mod in cro.import_modules[:10]:
        print(f'  import {mod.name!r} indexed={mod.indexed_count} '
              f'anonymous={mod.anonymous_count}')
    for exp in cro.exports_named[:10]:
        print(f'  export {exp.name!r} seg={exp.segment} off={exp.offset:#x}')
    if cro.errors:
        print('  errors:', cro.errors[:5])
    return 0


if __name__ == '__main__':
    import sys
    raise SystemExit(_main(sys.argv[1:]))
