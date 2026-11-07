"""MHGU (Switch) GUI layout / GFD font reader, plus a fit harness for RULE_GUI.

build/mhgu-inventory/samples/hexdump_gui.txt is the only committed view: the first
256 bytes of nativeNX/eng/GUI/03_title/menu.gui (39,952 B), .../title_flow.gui
(8,496 B) and .../02_common/font/font_festa.gfd (429,662 B).  The title flow, save
select and chara make screens come from such .gui files (1,972 loose in the RomFS
plus 4,915 'GUI\\0' arc members); neither tools/mhxx nor docs/formats/ described
them before this module.

Per field in RULE_GUI / RULE_GFD: proven = the dump's own bytes decide it
arithmetically; inferred = one reading fits both .gui samples but a second fits
too; unresolved = nothing is supported, so the field stays raw, its derived value
is None and the claim is the one-line reason.  Where the two samples disagree both
byte strings are quoted in the rule comment and the entry stays unresolved.

RULE_GUI['table_rising'] is the structural claim: the u32 words at +0xA4 are
ascending file offsets, one per section, and the count is derived because no field
stores it (read a slot while the value does not decrease, stays in the file, and
ends at or before the first offset declared -- 0xA4 + 4*35 == 0x130 in both
samples).  No per-section kind tag is visible, so kinds are None; sizes are
offset differences and the last section is assumed to end at +0x08.

  --file X --info | --dump-section N --out F | --fit ROOT --limit N | --selftest
--dump-section creates one new file with O_EXCL and never replaces one; --fit
samples with a stride (never the first N) and decompresses bounded members only;
failures are one line on fd 2 then exit 90.  Standard library only.
"""
from __future__ import annotations

import argparse
import os
import shutil
import struct
from collections import Counter
from collections.abc import Callable, Iterator
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, NamedTuple, NoReturn

import arc as arcmod

GUI_MAGIC = b'GUI\0'
GFD_MAGIC = b'GFD\0'
EXIT_REFUSED = 90
GUI_TABLE, GUI_HEADER = 0xA4, 0x130   # 0xA4 + 4*35 == 0x130: table start, first offset
MAX_SECTIONS, GUI_MEMBER_MAX = 4096, 512 * 1024
GFD_NAME, GFD_GLYPHS, GFD_STRIDE = 0x44, 0x66, 0x14   # length u32, first record, stride
GFD_TAIL32, GFD_TAIL16 = 0x00001401, 0xFFFF           # every record's +0x0E u32, +0x12 u16
FIT_DEFAULT, FIT_FAILURES, FIT_ARCS, FIT_PER_ARC, FIT_ARC_GUI = 200, 5, 40, 25, 100


class GuiError(Exception):
    pass


class GfdError(Exception):
    pass


# A payload cut mid-record raises one of the builtins: a parse failure, not a crash.
GUI_ERRORS = (GuiError, struct.error, IndexError, ValueError)
GFD_ERRORS = (GfdError, struct.error, IndexError, ValueError)


def die(msg: str) -> NoReturn:
    os.write(2, f'gui_gfd: {msg}\n'.encode('utf-8', 'backslashreplace'))
    raise SystemExit(EXIT_REFUSED)


class GuiSection(NamedTuple):
    """(kind_or_None, offset, size); kind stays None wherever no tag is visible."""

    kind: str | None
    offset: int
    size: int


@dataclass
class GuiFile:
    """One parsed layout: the raw u32 words, the sections, and a derived field map.

    `derived` carries every RULE_GUI / RULE_GFD field name, and None wherever the
    dump establishes nothing -- that rule's claim text is then the reason.
    """

    words: tuple[int, ...]
    sections: list[GuiSection]
    derived: dict[str, Any]
    data: bytes = field(repr=False)
    name: str = ''

    @property
    def magic(self) -> bytes:
        return self.data[:4]

    @property
    def version_words(self) -> tuple[int, ...]:
        return (self.words[1],)

    @property
    def rules(self) -> dict[str, dict]:
        return RULE_GFD if isinstance(self, GfdFile) else RULE_GUI


class GfdFile(GuiFile):
    """Same shape as GuiFile; a GFD has no section table, so only `derived` differs."""


def _ok(cond: bool, detail: str) -> tuple[str, str]:
    return ('supported' if cond else 'contradicted'), detail


def _rule(offset: int | str | tuple[int, ...], claim: str, confidence: str,
          check: Callable[[Any], tuple[str, str]] | None = None,
          disagreement: str = '') -> dict:
    return {'offset': offset, 'claim': claim, 'confidence': confidence,
            'disagreement': disagreement,
            'check': check or (lambda obj: ('inconclusive', 'no reading established'))}


def _coverage(sections: list[GuiSection], size: int) -> tuple[float, list[str]]:
    """Union of the section ranges: (percent of the file covered, problems found)."""
    problems: list[str] = []
    covered = cursor = 0
    for start, end in sorted((sec.offset, sec.offset + sec.size) for sec in sections):
        if end < start:
            problems.append(f'negative size at {start:#x}')
            continue
        if start < cursor:
            problems.append(f'overlap at {start:#x}, previous range ends {cursor:#x}')
        elif start > cursor:
            problems.append(f'gap {cursor:#x}..{start:#x}')
        covered += max(0, end - max(start, cursor))
        cursor = max(cursor, end)
    if cursor > size:
        problems.append(f'sections reach {cursor:#x}, past the file end {size:#x}')
    elif cursor < size:
        problems.append(f'tail {cursor:#x}..{size:#x} uncovered')
    return (100.0 * covered / size if size else 0.0), problems


# ---------------------------------------------------------------------------
# RULE_GUI: one entry per field.  Each comment quotes the exact offset and the
# bytes hexdump_gui.txt shows for gui_0 (menu.gui) and gui_1 (title_flow.gui).
# ---------------------------------------------------------------------------
RULE_GUI: dict[str, dict] = {
    'magic': _rule(0x00, "'GUI\\0' container magic", 'proven', lambda o: _ok(o.magic == GUI_MAGIC, o.magic.hex(' '))),  # +0x00 '47 55 49 00' / '47 55 49 00'
    'version': _rule(0x04, 'u32 id 0x00022715 in both: constant, but "version" is a guess', 'inferred', lambda o: _ok(o.words[1] == 0x00022715, f'+0x04 = {o.words[1]:#010x}')),  # +0x04 '15 27 02 00' / '15 27 02 00'
    'total_size': _rule(0x08, 'u32 equals the file length', 'proven', lambda o: _ok(o.derived['total_size'] == len(o.data), f'+0x08 = {o.derived["total_size"]} vs file {len(o.data)} B')),  # +0x08 '10 9c 00 00'=39952 / '30 21 00 00'=8496
    'zeros_0c_14': _rule((0x0C, 0x14), 'two zero words; no nonzero value was ever seen', 'inferred', lambda o: _ok(not any(o.words[3:4] + o.words[5:6]), f'+0x0c = {o.words[3]:#010x}, +0x14 = {o.words[5]:#010x}')),  # +0x0C '00 00 00 00' and +0x14 '00 00 00 00' in both
    'hash_10': _rule(0x10, 'u32 differing between the samples: hash, checksum, timestamp or per-file id; nothing survives it', 'unresolved', disagreement='c1 05 95 5a vs e3 19 f0 58'),  # +0x10 'c1 05 95 5a' / 'e3 19 f0 58'
    'counts_18_1c': _rule((0x18, 0x1C), 'two counts, both differ; 170/5 and 166/8 match nothing counted here (the table has 35 slots)', 'unresolved', disagreement='170/5 vs 166/8'),  # +0x18 'aa 00 00 00'/'a6 00 00 00', +0x1C 5/8
    'run_28_4c': _rule('0x28..0x4c', 'ten u32 counts/ids, every one differs between the samples, so no constant and no meaning can be read off', 'unresolved', disagreement='all ten words differ'),  # +0x28 '15 20 3f 78 45 05 15 1b 12 03 01' vs '04 04 0c 0c 0c 01 05 14 05 06 04'
    'zeros_50_6f': _rule('0x50..0x6f', 'eight zero words in both samples', 'inferred', lambda o: _ok(not any(o.words[0x50 // 4:0x70 // 4]), f'{sum(1 for w in o.words[0x50 // 4:0x70 // 4] if not w)}/8 zero')),  # +0x50..+0x6F '00' x32
    'run_70_a0': _rule('0x70..0xa0', 'ten u32; 0x74/0x78/0x7c are 1/2/0 in both, while 0x70, 0x80, 0x8c, 0x90, 0x94 and 0xa0 differ', 'unresolved', disagreement='0x70 5/4, 0x80 1/0, 0x8c 18/5, 0x90 2304/0, 0x94 1/5, 0xa0 1/0'),  # +0x70 '05 00 00 00'/'04 00 00 00', +0x74 1/1, +0x78 2/2, +0x7C 0/0
    'screen_98_9c': _rule((0x98, 0x9C), '1280 then 720: a screen extent, or a canvas/atlas pair', 'inferred', lambda o: _ok(o.words[0x98 // 4] == 1280 and o.words[0x9C // 4] == 720, f'+0x98 = {o.words[0x98 // 4]}, +0x9c = {o.words[0x9C // 4]}')),  # +0x98 '00 05 00 00'=1280, +0x9C 'd0 02 00 00'=720, both
    'table_rising': _rule(0xA4, 'ascending section offsets from +0xA4; the count is stored nowhere and is derived by the scan; the first section sits at 0x130 and the last ends at +0x08', 'inferred', lambda o: _ok(o.derived['stop_reason'].startswith('table filled') and o.sections[0].offset == GUI_HEADER and o.sections[-1].offset + o.sections[-1].size == o.derived['total_size'] and all(s.size >= 0 for s in o.sections), f'{o.derived["table_offset"]:#x}..{o.derived["table_end"]:#x}, {o.derived["table_count"]} entries: {o.derived["stop_reason"]}')),  # +0xA4 '30 01 00 00 30 03 00 00 b0 04 00 00 90 0d 00 00' (gui_0)
    'section_kind': _rule('0x66+', 'no per-section kind tag appears in the first 256 bytes, so every kind stays None', 'unresolved'),  # no type string anywhere in either sample
}

# ---------------------------------------------------------------------------
# RULE_GFD: one entry per field, quoting offset and bytes from font_festa.gfd.
# ---------------------------------------------------------------------------
RULE_GFD: dict[str, dict] = {
    'magic': _rule(0x00, "'GFD\\0' container magic", 'proven', lambda o: _ok(o.magic == GFD_MAGIC, o.magic.hex(' '))),  # +0x00 '47 46 44 00'
    'version': _rule(0x04, 'u32 0x00010f06: version or type id, one sample only', 'unresolved'),  # +0x04 '06 0f 01 00'
    'counts': _rule('0x0c..0x24', 'six small counts; +0x14 = 24 is NOT the record stride (24 B would need 515472 B for 21478 records)', 'unresolved'),  # +0x0C 02, +0x10 02, +0x14 '18 00 00 00'=24, +0x18 0a=10, +0x24 03
    'glyph_count': _rule(0x1C, 'u32 is the number of 0x14-byte records that fit after the name', 'proven', lambda o: _ok(o.words[0x1C // 4] == (len(o.data) - GFD_GLYPHS) // GFD_STRIDE, f'+0x1c = {o.words[0x1C // 4]}; ({len(o.data)} - {GFD_GLYPHS:#x}) / {GFD_STRIDE:#x} = {(len(o.data) - GFD_GLYPHS) // GFD_STRIDE}')),  # +0x1C 'e6 53 00 00' = 21478 = (429662 - 0x66) / 0x14
    'metrics': _rule('0x28..0x40', 'seven f32 (24, 24, 21, 3, 3, 2.375, 0) that look like font metrics; which is ascent/descent/line height is not established', 'inferred'),  # +0x28 '00 00 c0 41' x2, +0x30 '00 00 a8 41', +0x34/+0x38 '00 00 40 40', +0x3C '00 00 18 40'
    'name': _rule(GFD_NAME, 'u32 byte length then a NUL-padded backslash path naming this file', 'proven', lambda o: _ok(o.derived['resource_name'] is not None and len(o.derived['resource_name']) == o.derived['name_len'], f'+0x44 = {o.derived["name_len"]}, name = {o.derived["resource_name"]!r}')),  # +0x44 '1d 00 00 00'=29, +0x48 29 ASCII bytes, +0x65 '00'
    'glyph_stride': _rule('0x66+', 'one 0x14-byte record per character code from 0x66, closed by 0x00001401 and 0xffff at +0x0E/+0x12', 'proven', lambda o: _ok(bool(o.derived['glyph_count']) and o.derived['glyph_first'] is not None and o.derived['glyph_last'] is not None and o.derived['glyph_last'] - o.derived['glyph_first'] == o.derived['glyph_count'] - 1, f'{o.derived["glyph_count"]} record(s), codes {o.derived["glyph_first"]}..{o.derived["glyph_last"]}: {o.derived["glyph_stop"]}')),  # +0x66 '20 00', +0x7A '21 00', +0x8E '22 00' ... +0xF2 '27 00'
    'glyph_fields': _rule('0x66+0x02', 'record +0x02..+0x0D: +0x04 ascends (0x600, 0xd00, 0x1500, 0x2600, 0x3200, 0x4500, 0x5400), +0x08/+0x0C repeat one u16 with bit 15 set, +0x0A is 1', 'unresolved'),  # record +0x04 '00 06' '00 0d' '00 15' '00 26' '00 32' '00 45' '00 54'
}


def parse_gui(data: bytes, name: str = '') -> GuiFile:
    """Parse one 'GUI\\0' layout; every field the dump does not establish stays raw."""
    label = name or '<gui>'
    if len(data) < GUI_HEADER or data[:4] != GUI_MAGIC:
        raise GuiError(f'{label}: {len(data)} B, magic {data[:4].hex(" ")}: not a 0x130-byte GUI\\0 file')
    words = struct.unpack_from(f'<{GUI_HEADER // 4}I', data, 0)
    total = words[2]
    if not GUI_HEADER <= total <= len(data):
        raise GuiError(f'{label}: +0x08 total {total:#x} outside {GUI_HEADER:#x}..{len(data):#x}')
    first = words[GUI_TABLE // 4]
    if not GUI_TABLE + 8 <= first <= total:
        raise GuiError(f'{label}: +0xa4 first offset {first:#x} leaves no room for its table')
    # The table rule: one slot per section, read while the value does not decrease,
    # stays inside the file, and the slot ends at or before the first offset declared.
    offsets: list[int] = []
    pos = GUI_TABLE
    while pos + 4 <= min(first, len(data)) and len(offsets) < MAX_SECTIONS:
        value = struct.unpack_from('<I', data, pos)[0]
        if value > total or (offsets and value < offsets[-1]):
            stop = f'{value:#x} at {pos:#x} leaves the ascending range'
            break
        offsets.append(value)
        pos += 4
    else:
        stop = f'table filled {GUI_TABLE:#x}..{pos:#x}, first declared offset {first:#x}'
    if len(offsets) < 2:
        raise GuiError(f'{label}: {len(offsets)} section offset(s) before the table stopped')
    sections = [GuiSection(None, off, (offsets[i + 1] if i + 1 < len(offsets) else total) - off)
                for i, off in enumerate(offsets)]
    derived = dict.fromkeys(RULE_GUI)
    derived.update({'magic': data[:4], 'version': words[1], 'total_size': total,
                    'first_section': offsets[0], 'section_count': len(offsets),
                    'screen_98_9c': (words[0x98 // 4], words[0x9C // 4]),
                    'table_offset': GUI_TABLE, 'table_count': len(offsets),
                    'table_end': pos, 'stop_reason': stop})
    return GuiFile(words, sections, derived, data, name)


def parse_gfd(data: bytes, name: str = '') -> GfdFile:
    """Parse one 'GFD\\0' font: raw words, the name block, a scan of the record grid."""
    label = name or '<gfd>'
    if len(data) < GFD_GLYPHS + GFD_STRIDE or data[:4] != GFD_MAGIC:
        raise GfdError(f'{label}: {len(data)} B, magic {data[:4].hex(" ")}: not a GFD\\0 file')
    words = struct.unpack_from(f'<{(GFD_NAME + 4) // 4}I', data, 0)
    name_len = words[GFD_NAME // 4]
    end = GFD_NAME + 4 + name_len
    if name_len > 0x400 or end > len(data):
        raise GfdError(f'{label}: +0x44 length {name_len} runs past the file')
    raw = data[GFD_NAME + 4:end]
    resource_name = raw.decode('ascii') if raw and all(32 <= b < 127 for b in raw) else None
    pad = data[end:GFD_GLYPHS]
    pad = len(pad) if pad and not any(pad) else 0
    # The grid rule: 0x14 bytes per record, u16 code at +0x00, u32 0x00001401 at +0x0E
    # and u16 0xffff at +0x12, codes taken while they ascend by exactly one.
    codes: list[int] = []
    pos = GFD_GLYPHS
    while pos + GFD_STRIDE <= len(data):
        code = struct.unpack_from('<H', data, pos)[0]
        if (struct.unpack_from('<I', data, pos + 0x0E)[0] != GFD_TAIL32
                or struct.unpack_from('<H', data, pos + 0x12)[0] != GFD_TAIL16):
            stop = f'record at {pos:#x} has no 00001401/ffff tail'
            break
        if codes and code != codes[-1] + 1:
            stop = f'code {code:#x} at {pos:#x} does not follow {codes[-1]:#x}'
            break
        codes.append(code)
        pos += GFD_STRIDE
    else:
        stop = f'{len(codes)} record(s) up to {pos:#x}, the end of a {GFD_STRIDE:#x} grid'
    sections = [GuiSection('resource_name', GFD_NAME, 4 + name_len + pad),
                GuiSection('glyphs', GFD_GLYPHS, GFD_STRIDE * len(codes))]
    derived = dict.fromkeys(RULE_GFD)
    derived.update({'magic': data[:4], 'version': words[1], 'glyph_count': len(codes),
                    'metrics': struct.unpack_from('<7f', data, 0x28), 'name': resource_name,
                    'resource_name': resource_name, 'name_len': name_len, 'glyph_stop': stop,
                    'glyph_first': codes[0] if codes else None, 'glyph_offset': GFD_GLYPHS,
                    'glyph_last': codes[-1] if codes else None, 'glyph_stride': GFD_STRIDE})
    return GfdFile(words, sections, derived, data, name)


ASSUMPTIONS = (
    'ASSUMPTIONS: what a second sample set has to confirm',
    '  1. Section count. +0xA4 holds ascending offsets, but no field stores how many: the table '
    'only fits 0xA4..0x130 = 35 slots because the first offset is 0x130 in both samples. A file '
    'with fewer sections would either zero-pad its tail (this scan then stops at the first '
    'declining slot) or show the count living in +0x18/+0x1C/+0x8C/+0x90 (170/5, 166/8, 18, '
    '2304/0), which two samples cannot decide.',
    '  2. Section sizes and kinds. Only offsets are visible, so sizes are consecutive-offset '
    'differences and the last section is assumed to end at +0x08; a trailing pad or a size field '
    'read one word off would be invisible, and no per-section kind tag appears at all.',
    '  3. The GFD grid. 0x53E6 = 21478 = (429662 - 0x66) / 0x14 is exact, which fixes the stride '
    'and the 0x66 start for this one file only; a face whose name length or +0x1C breaks that '
    'arithmetic would show whether the grid covers every glyph or only the loaded ones.',
)


def info_lines(obj: GuiFile) -> list[str]:
    pct, problems = _coverage(obj.sections, len(obj.data))
    label, derived = obj.name or '<file>', obj.derived
    lines = [f'gui_gfd: {label}: magic {obj.magic.hex(" ")} {len(obj.data)} B, version_words '
             + ' '.join(f'{w:#010x}' for w in obj.version_words)]
    for start in range(0, len(obj.words), 8):
        lines.append(f'  words +{start * 4:#05x}: ' + ' '.join(f'{w:#010x}' for w in obj.words[start:start + 8]))
    if isinstance(obj, GfdFile):
        lines.append(f'  metrics {" ".join(f"{v:g}" for v in derived["metrics"])}; name('
                     f'{derived["name_len"]}) = {derived["resource_name"]!r}; grid '
                     f'{derived["glyph_count"]} x {derived["glyph_stride"]:#x} at '
                     f'{derived["glyph_offset"]:#x}, codes {derived["glyph_first"]}..'
                     f'{derived["glyph_last"]}: {derived["glyph_stop"]}')
    else:
        lines.append(f'  table {derived["table_offset"]:#x}..{derived["table_end"]:#x}: {derived["stop_reason"]}')
    for index, sec in enumerate(obj.sections):
        lines.append(f'    [{index:>3}] kind={sec.kind or "unknown"} +{sec.offset:#08x}..'
                     f'+{sec.offset + sec.size:#08x} ({sec.size:#x} B)')
    inside = sum(1 for sec in obj.sections if sec.offset >= 0 and sec.offset + sec.size <= len(obj.data))
    lines.append(f'  sanity: {inside}/{len(obj.sections)} sections inside the file; ranges: '
                 f'{"; ".join(problems) or "none"}; coverage {pct:.2f}% of {len(obj.data)} B')
    for name, rule in obj.rules.items():
        status, detail = rule['check'](obj)
        value = derived.get(name)
        extra = f' [samples disagree: {rule["disagreement"]}]' if rule['disagreement'] else ''
        shown = f'derived={value}' if value is not None else f'derived=None reason: {rule["claim"]}'
        lines.append(f'  {name:<16} {str(rule["offset"]):<12} {rule["confidence"]:<11} '
                     f'{status:<13} {shown}{extra}')
    lines.extend(ASSUMPTIONS)
    return lines


def dump_section(obj: GuiFile, index: int, out: Path) -> int:
    if not 0 <= index < len(obj.sections):
        die(f'{obj.name or "<file>"}: section {index} outside 0..{len(obj.sections) - 1}')
    section = obj.sections[index]
    payload = obj.data[section.offset:section.offset + section.size]
    if len(payload) != section.size:
        die(f'{obj.name or "<file>"}: section {index} runs past the end of the file')
    if os.path.lexists(out):
        die(f'--out already exists and is never replaced: {out}')
    if not out.parent.is_dir():
        die(f'--out parent directory does not exist: {out.parent}')
    try:
        fd = os.open(out, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
    except FileExistsError:
        die(f'--out already exists and is never replaced: {out}')
    except OSError as exc:
        die(f'cannot create --out {out}: {exc}')
    with os.fdopen(fd, 'wb') as handle:
        handle.write(payload)
    print(f'gui_gfd: {obj.name or "<file>"}: section {index} kind={section.kind or "unknown"} '
          f'+{section.offset:#x}..+{section.offset + section.size:#x} ({len(payload)} B) -> {out}')
    return 0


def _strided(items: list, count: int) -> list:
    """Every k-th item of a sorted list: a stride spans the tree, the first N would not."""
    return items[::max(1, len(items) // count)][:count] if count > 0 and items else []


def _gui_cases(root: Path, limit: int, stats: dict[str, int]) -> Iterator[tuple[str, bytes]]:
    """*.gui files (strided) first, then 'GUI\\0' arc members (strided arcs, bounded members)."""
    try:
        found = sorted(path for path in root.rglob('*.gui') if path.is_file())
    except OSError as exc:
        die(f'walk {root}: {exc}')
    stats['gui_found'] = len(found)
    stats['gui_stride'] = max(1, len(found) // limit) if limit > 0 and found else 0
    for path in _strided(found, limit):
        stats['gui_sampled'] += 1
        try:
            yield str(path.relative_to(root)), path.read_bytes()
        except OSError as exc:
            die(f'read {path}: {exc}')
    arcs = list(arcmod.iter_arcs(root))
    stats['arcs_found'] = len(arcs)
    for path in _strided(arcs, FIT_ARCS):
        if stats['gui_members'] >= FIT_ARC_GUI:
            return
        stats['arcs_sampled'] += 1
        try:
            archive = arcmod.Arc(path)
            entries = archive.entries
        except (arcmod.ArcError, struct.error):
            stats['arc_errors'] += 1
            continue
        for entry in entries[:FIT_PER_ARC]:
            if stats['gui_members'] >= FIT_ARC_GUI:
                return
            if not GUI_HEADER <= entry.declared_size <= GUI_MEMBER_MAX:
                stats['skipped'] += 1
                continue
            try:
                payload = archive.member_data(entry)
            except (arcmod.ArcError, struct.error):
                stats['member_errors'] += 1
                continue
            stats['members'] += 1
            if payload[:4] == GUI_MAGIC:
                stats['gui_members'] += 1
                yield f'{path.name}:{entry.name}#{entry.index}', payload


def fit(root: Path, limit: int) -> int:
    """Sample the tree, parse it, then print distributions, per-member coverage and a VERDICT."""
    stats: dict[str, int] = dict.fromkeys(
        ('gui_found', 'gui_sampled', 'gui_stride', 'arcs_found', 'arcs_sampled', 'members',
         'skipped', 'gui_members', 'arc_errors', 'member_errors'), 0)
    shapes: Counter[tuple[str, str, int, str]] = Counter()
    rows: list[str] = []
    failures: list[str] = []
    failed = clean = total = 0
    verdict = {name: Counter() for name in RULE_GUI}
    counter_examples: dict[str, list[str]] = {name: [] for name in RULE_GUI}
    for label, data in _gui_cases(root, limit, stats):
        total += 1
        try:
            gui = parse_gui(data, label)
        except GUI_ERRORS as exc:
            failed += 1
            if len(failures) < FIT_FAILURES:
                failures.append(f'{label}: {type(exc).__name__}: {exc}')
            continue
        clean += 1
        pct, problems = _coverage(gui.sections, len(data))
        shapes[(gui.magic.hex(' '), f'{gui.version_words[0]:#010x}', len(gui.sections),
                ','.join(sorted({str(sec.kind) for sec in gui.sections})))] += 1
        rows.append(f'    {label}: sections={len(gui.sections)} coverage={pct:.2f}% size={len(data)}'
                    + (f' problems={"; ".join(problems)}' if problems else ''))
        for name, rule in RULE_GUI.items():
            status, detail = rule['check'](gui)
            verdict[name][status] += 1
            if status == 'contradicted' and len(counter_examples[name]) < 3:
                counter_examples[name].append(f'{label}: {detail}')
    print(f'gui_gfd: fit over {root} (limit {limit})')
    print(f'  1. tree *.gui: found {stats["gui_found"]}, sampled {stats["gui_sampled"]} (every '
          f'{stats["gui_stride"]}th of the sorted list); RULE_GUI parsed cleanly {clean}/{total}'
          + (f' = {100.0 * clean / total:.1f}%' if total else ''))
    print(f'     failures: {len(failures)} shown of {failed}')
    for line in failures:
        print(f'       {line}')
    print(f'  2. arc members: {stats["arcs_found"]} arcs found, {stats["arcs_sampled"]} opened '
          f'(strided, <= {FIT_PER_ARC} members each), {stats["members"]} decompressed, '
          f'{stats["skipped"]} skipped by size, {stats["gui_members"]} with GUI\\0 magic; errors '
          f'{stats["arc_errors"]} arc / {stats["member_errors"]} member')
    print('  3. distribution of (magic, version, section count, section kinds)')
    for (magic, version, count, kinds), hits in shapes.most_common(12):
        print(f'     {hits:>4}x magic={magic} version={version} sections={count} kinds={kinds}')
    print(f'  4. coverage per sampled member ({len(rows)} rows)')
    for line in rows:
        print(line)
    print(f'gui_gfd: VERDICT over {clean} cleanly parsed sample(s) of {total}')
    for name, rule in RULE_GUI.items():
        counts = verdict[name]
        print(f'  {name:<16} {rule["confidence"]:<11} supported {counts["supported"]:>4} '
              f'contradicted {counts["contradicted"]:>4} inconclusive {counts["inconclusive"]:>4}')
        for example in counter_examples[name]:
            print(f'    contradicted by {example}')
    contradicted = [name for name in RULE_GUI if verdict[name]['contradicted']]
    print('  rules contradicted: ' + (', '.join(contradicted) or 'none'))
    print('  rules supported and never contradicted: ' + (', '.join(
        name for name in RULE_GUI
        if verdict[name]['supported'] and not verdict[name]['contradicted']) or 'none'))
    return 0


def _fixture_gui(count: int = 35, step: int = 0x40) -> tuple[bytes, list[tuple]]:
    """A blob matching RULE_GUI: 0x130 header, `count` ascending offsets, total at +0x08."""
    offsets = [GUI_HEADER + index * step for index in range(count)]
    header = bytearray(GUI_HEADER)
    struct.pack_into('<4sII', header, 0, GUI_MAGIC, 0x00022715, offsets[-1] + step)
    struct.pack_into('<I', header, 0x0C, 0)
    struct.pack_into('<I', header, 0x14, 0)
    struct.pack_into('<II', header, 0x98, 1280, 720)
    struct.pack_into(f'<{count}I', header, GUI_TABLE, *offsets)
    return (bytes(header) + b''.join(bytes((index,)) * step for index in range(count)),
            [(None, offsets[index], step) for index in range(count)])


def _fixture_gfd() -> bytes:
    """A blob matching RULE_GFD: name block at 0x44, three 0x14-byte records at 0x66."""
    name = b'GUI\\02_common\\font\\fixture'
    header = bytearray(GFD_GLYPHS)
    struct.pack_into('<4sI', header, 0, GFD_MAGIC, 0x00010F06)
    struct.pack_into('<I', header, GFD_NAME, len(name))
    struct.pack_into('<I', header, 0x1C, 3)
    header[GFD_NAME + 4:GFD_NAME + 4 + len(name)] = name
    return bytes(header) + b''.join(struct.pack('<H', 0x41 + index) + bytes(12)
                                    + struct.pack('<IH', GFD_TAIL32, GFD_TAIL16)
                                    for index in range(3))


def selftest() -> int:
    """Fabricate both formats in an exclusive /tmp dir, parse them back, check the round trip."""
    base = os.path.join(os.sep + 'tmp', f'mhgu-gui-gfd-selftest-{os.getpid()}')
    try:
        os.mkdir(base)  # refuses an existing path, so a stale directory is never reused
    except FileExistsError:
        die(f'selftest directory already exists and is never reused: {base}')
    except OSError as exc:
        die(f'cannot create selftest directory {base}: {exc}')
    problems: list[str] = []

    def check(name: str, got: object, want: object) -> None:
        if got != want:
            problems.append(f'{name}: got={got!r} want={want!r}')

    blob, expect = _fixture_gui()
    try:
        (Path(base) / 'fixture.gui').write_bytes(blob)
        (Path(base) / 'fixture.gfd').write_bytes(_fixture_gfd())
    except OSError as exc:
        die(f'cannot write selftest fixture under {base}: {exc}')
    try:
        gui = parse_gui(blob, 'fixture.gui')
    except GUI_ERRORS as exc:
        problems.append(f'parse_gui raised {type(exc).__name__}: {exc}')
        gui = None
    if gui is not None:
        check('magic', gui.magic, GUI_MAGIC)
        check('total', gui.derived['total_size'], len(blob))
        check('sections round-trip', [(s.kind, s.offset, s.size) for s in gui.sections], expect)
        check('table bounded', str(gui.derived['stop_reason']).startswith('table filled'), True)
        for index, section in enumerate(gui.sections):
            check(f'section {index} bytes', gui.data[section.offset:section.offset + section.size],
                  bytes((index,)) * section.size)
        check('no gaps or overlaps', _coverage(gui.sections, len(blob))[1],
              [f'gap {0:#x}..{GUI_HEADER:#x}'])  # only the 0x130-byte header is uncovered
        check('coverage percent', round(_coverage(gui.sections, len(blob))[0], 2),
              round(100.0 * (len(blob) - GUI_HEADER) / len(blob), 2))
    dup = bytearray(GUI_HEADER)
    struct.pack_into('<4sII', dup, 0, GUI_MAGIC, 0x00022715, 0x1B0)
    struct.pack_into('<4I', dup, GUI_TABLE, 0x130, 0x170, 0x170, 0x1B0)
    try:
        repeated = parse_gui(bytes(dup) + bytes(0x1B0 - GUI_HEADER), 'repeat.gui')
    except GUI_ERRORS as exc:
        problems.append(f'repeated offsets raised {type(exc).__name__}: {exc}')
        repeated = None
    if repeated is not None:
        check('repeated offsets give a zero-size section',
              [s.size for s in repeated.sections], [0x40, 0, 0x40, 0])
    for name, bad in (('bad magic', b'XXX\0' + blob[4:]), ('short header', blob[:0x100]),
                      ('total past the file', blob[:8] + struct.pack('<I', len(blob) + 0x40) + blob[12:])):
        try:
            parse_gui(bad, name)
        except GuiError:
            continue
        except (struct.error, IndexError, ValueError) as exc:
            problems.append(f'{name}: raised {type(exc).__name__} instead of GuiError')
        else:
            problems.append(f'{name}: parse did not raise GuiError')
    try:
        gfd = parse_gfd(_fixture_gfd(), 'fixture.gfd')
    except GFD_ERRORS as exc:
        problems.append(f'parse_gfd raised {type(exc).__name__}: {exc}')
        gfd = None
    if gfd is not None:
        check('gfd name', gfd.derived['resource_name'], 'GUI\\02_common\\font\\fixture')
        check('gfd records', (gfd.derived['glyph_count'], gfd.derived['glyph_first'],
                              gfd.derived['glyph_last']), (3, 0x41, 0x43))
        check('gfd count rule', RULE_GFD['glyph_count']['check'](gfd)[0], 'supported')
        check('gfd sections', [(s.kind, s.offset, s.size) for s in gfd.sections],
              [('resource_name', GFD_NAME, GFD_GLYPHS - GFD_NAME), ('glyphs', GFD_GLYPHS, 0x3C)])
    if not problems:
        try:
            shutil.rmtree(base)
        except OSError as exc:
            os.write(2, f'gui_gfd: notice: fixture left at {base}: {exc}\n'
                     .encode('utf-8', 'backslashreplace'))
    for line in problems:
        print(f'FAIL {line}')
    print('FAIL' if problems else 'PASS')
    return 1 if problems else 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description='MHGU (Switch) GUI layout / GFD font reader: raw '
                                            'header words, an offset-table section rule, and a '
                                            'fit report for RULE_GUI.')
    ap.add_argument('--file', help='one .gui or .gfd file (its magic picks the reader)')
    ap.add_argument('--info', action='store_true',
                    help='print magic, words, sections, sanity, rules and assumptions (default)')
    ap.add_argument('--dump-section', type=int, metavar='N', help='write section N of --file to --out')
    ap.add_argument('--out', help='new output path for --dump-section (never replaced)')
    ap.add_argument('--fit', metavar='ROOT', help='sample *.gui files and GUI\\0 arc members')
    ap.add_argument('--limit', type=int, default=FIT_DEFAULT,
                    help=f'.gui files to sample, strided (default {FIT_DEFAULT})')
    ap.add_argument('--selftest', action='store_true',
                    help='fabricate a .gui and a .gfd under /tmp and parse them back')
    args = ap.parse_args(argv)
    if args.selftest:
        if args.file or args.fit or args.dump_section is not None:
            die('--selftest runs alone (drop --file/--fit/--dump-section)')
        return selftest()
    if args.fit is not None:
        if args.file or args.dump_section is not None:
            die('--fit runs alone (drop --file/--dump-section)')
        if args.limit < 0:
            die(f'--limit must be >= 0, got {args.limit}')
        root = Path(os.path.realpath(os.path.expanduser(args.fit)))
        if not root.is_dir():
            die(f'--fit is not a directory: {root}')
        return fit(root, args.limit)
    if not args.file:
        die('nothing to do: pass --file PATH, --fit ROOT or --selftest')
    path = Path(os.path.realpath(os.path.expanduser(args.file)))
    try:
        data = path.read_bytes()
    except OSError as exc:
        die(f'read --file {path}: {exc}')
    try:
        parsed = parse_gui(data, str(path)) if data[:4] == GUI_MAGIC else parse_gfd(data, str(path))
    except GUI_ERRORS + GFD_ERRORS as exc:
        die(f'parse: {exc}')
    if args.dump_section is not None:
        if not args.out:
            die('--dump-section needs --out FILE')
        return dump_section(parsed, args.dump_section,
                            Path(os.path.realpath(os.path.expanduser(args.out))))
    if args.out:
        die('--out only applies to --dump-section')
    for line in info_lines(parsed):
        print(line)
    return 0


if __name__ == '__main__':
    raise SystemExit(main(__import__('sys').argv[1:]))
