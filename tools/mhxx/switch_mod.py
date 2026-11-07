"""Switch MHGU MOD ('MOD\\0', 0x00d4): header + section table, rule falsifier.

tools/mhxx/mod.py rejects these as 'unverified MOD version 0xd4'; this reads the Switch
container at header/section level only.  RULE_0xD4 carries the identities measured over
900 nativeNX/arc members (900/900 unless marked); CONTRADICTED_RULES keeps the old
2*(u32(+0x10)+1) clause and its 132/300 --fit result.  slot2 is a strong tendency
(869/900); slot4 accepts either bias because no tested header bit picks one, so the field
stays slot4_u16_count in {w4, w4+1}.  derived=None carries its reason, dump disagreements
(+0x0C 7221 vs 205, +0x24 132 vs 0) stay unresolved, kinds stay None, and the first-slot
gap is reported.  --fit scores each identity; --layout prints offsets, sizes and size
words.  Exit 0 ok, 1 contradicted, 90 refused.
"""
from __future__ import annotations

import argparse
import os
import shutil
import struct
import tempfile
from collections import namedtuple
from dataclasses import dataclass
from pathlib import Path
from typing import NoReturn

EXIT_REFUSED = 90
MAGIC, VERSION, HEADER_MIN, TAIL_SLACK, SLOT_COUNT = b'MOD\0', 0x00D4, 0x84, 4, 6
FX = 3                # contradicting examples kept per identity by --fit
PROVEN = ('hard', 'proven')
Identity = namedtuple('Identity', 'slot formula measured confidence calc settle')
RULE_0xD4 = {   # wN = u32 at +4N; measured counts are the 900-member nativeNX/arc sample
    # Dumps disagree at +0x0c (7221 vs 205) and +0x24 (132 vs 0): both stay raw below.
    'magic': {'offset': 0x00, 'expect': MAGIC},        # w0 00444f4d = 'MOD\0' in both
    'version': {'offset': 0x04, 'expect': VERSION},    # w1 003100d4 / 000000d4, low u16
    'header_min': {'bytes': HEADER_MIN},               # mod_1 w10 = 0x84; +0x70..78 equal
    'slots': {'word_indexes': (10, 11, 12, 13, 14, 15), 'offsets': (0x28, 0x2C, 0x30, 0x34, 0x38, 0x3C)},
    'tail_slack': {'bytes': TAIL_SLACK},               # slot5 is 4 B in 900/900
    'identities': (
        Identity(0, 'slot0_size == 32*u32(+0x20)', 'measured 900/900', 'proven',
                 lambda w: (32 * w[8],), ''),
        Identity(1, 'slot1_size == 128*(u32(+0x08) >> 16)', 'measured 900/900', 'proven',
                 lambda w: (128 * (w[2] >> 16),), 'high half of w2 = old u16(+0x0a)'),
        Identity(2, 'slot2_size == 6*slot0_size', 'measured 869/900', 'strong tendency',
                 lambda w: (6 * 32 * w[8],),
                 '31 exceptions are large multi-part enemy members, ratios 7.7..83.4: not a law'),
        Identity(3, 'slot3_size == u32(+0x18)', 'measured 900/900', 'proven',
                 lambda w: (w[6],), ''),
        Identity(4, 'slot4_size in {2*u32(+0x10), 2*(u32(+0x10)+1)}',
                 'measured 900/900 (383/500 bias 0, 117/500 bias 1)', 'proven',
                 lambda w: (2 * w[4], 2 * (w[4] + 1)), 'variant UNRESOLVED: see RULE_0xD4[unresolved]'),
        Identity(5, 'slot5_size == 4', 'measured 900/900', 'proven',
                 lambda w: (TAIL_SLACK,), ''),
        Identity(None, 'slot_starts ascending and inside the file', 'measured 900/900',
                 'proven', None, 'enforced at parse from w10..w15'),
    ),
    'unresolved': (
        {'field': 'slot4_u16_count', 'formula': 'slot4_u16_count in {w4, w4+1}', 'confidence': 'unresolved',
         'measured': '383/500 bias 0, 117/500 bias 1; combined 900/900',
         'settle': 'no tested header bit (w2 low, w3/w5/w6 parity, w7) separates them; a decoded slot4 trailing u16 or a format doc would settle it'},
    ),
}
CONTRADICTED_RULES = (   # kept so the record shows the correction, not just the winner
    {'claim': 'slot4_size == 2*(u32(+0x10)+1)',
     'support': '132/300 supported, 168/300 contradicted by --fit',
     'why': 'the +1 bias is per-member: 383/500 need 2*w4 and 117/500 need 2*(w4+1); no tested header bit predicts which'},
)
# 3DS role for the slot whose size fits the arithmetic; unverified, not Section.kind.
ANALOGUE_3DS = ('joints', 'materials', 'primitives', 'vertex_buffer', 'index_buffer', None)
# (offset, width, established name or None, one-line reason); derived=None carries why.
WORD_MEANINGS = (
    (0x00, 4, 'magic', "established: w0 == 'MOD\\0' in both dumps"),
    (0x04, 2, 'version', 'established: 0x00d4 in both dumps'),
    (0x06, 2, None, 'raw: 49 (mod_0) vs 0 (mod_1); no measured identity uses this half'),
    (0x08, 2, None, 'low half of w2: raw 37 vs 2; not used by any measured identity'),
    (0x0A, 2, 'slot1_record_count', 'high half of w2 (+0x08 >> 16): slot1 = this*128, 900/900'),
    (0x0C, 4, None, 'raw: 7221 vs 205; 205*28 = 5740 = slot3 but 7221*28 = 202188 != 266784'),
    (0x10, 4, 'slot4_u16_count', 'slot4_u16_count in {w4, w4+1}: 2*this or 2*(this+1), 900/900; variant unresolved'),
    (0x14, 4, None, 'raw: 7886 vs 194; plausible triangle counts, strips are not decoded'),
    (0x18, 4, 'slot3_byte_size', 'established: slot3 = this, 900/900'),
    (0x1C, 4, None, 'raw: 0 in both dumps; no structure observed'),
    (0x20, 4, 'slot0_record_count', 'established: slot0 = this*32, 900/900'),
    (0x24, 4, None, 'raw: 132 vs 0; 132 equals mod_1 slot0 start (0x84) only by coincidence'),
    (0x40, 0, None, 'raw block +0x40..+0x83: bbox-like floats then 0x3e8/0xbb8/0x80000001'),
)
Field = namedtuple('Field', 'offset width derived value reason')
Section = namedtuple('Section', 'kind offset size slot derived analogue_3ds')  # kind=None
Check = namedtuple('Check', 'group name ok detail')

class SwitchModError(Exception):
    pass

def die(code: int, msg: str) -> NoReturn:
    os.write(2, f'switch_mod: {msg}\n'.encode('utf-8', 'backslashreplace'))
    raise SystemExit(code)

def io_die(what: str, exc: BaseException) -> NoReturn:
    die(EXIT_REFUSED, f'{what}: {exc}')     # one line, never a raw traceback

def rule_ok(ident: Identity, words: tuple[int, ...], size: int) -> tuple[bool, tuple[int, ...]]:
    want = ident.calc(words)
    return size in want, want

def _iname(ident: Identity) -> str:
    return 'starts' if ident.slot is None else f'slot{ident.slot}'

@dataclass
class SwitchMod:
    name: str
    magic: bytes
    version: int
    data_size: int
    raw_words: tuple[int, ...]
    fields: list[Field]
    sections: list[Section]

    def section_bytes(self, data: bytes, slot: int) -> bytes:
        s = self.sections[slot]
        return data[s.offset:s.offset + s.size]

    def cover(self) -> tuple[int, list[tuple[int, int]]]:
        spans = sorted((s.offset, s.offset + s.size) for s in self.sections if s.size)
        gaps = ([(0, spans[0][0])] if spans[0][0] else []) + (
            [(spans[-1][1], self.data_size)] if spans[-1][1] < self.data_size else [])
        return sum(b - a for a, b in spans), gaps   # disjoint by parse

    def checks(self) -> list[Check]:
        """Hard structure checks, one check per measured identity."""
        st = [s.offset for s in self.sections]
        sz = [s.size for s in self.sections]
        hard = (('inside_blob', all(o >= HEADER_MIN and o + n <= self.data_size
                                    for o, n in zip(st, sz, strict=True)),
                 f'{self.data_size} B, last slot ends at {st[-1] + sz[-1]}'),
                ('non_overlapping', all(a + n <= b for a, n, b in
                                        zip(st, sz, st[1:], strict=False)), 'no overlap'),
                ('tail_slack', st[-1] + TAIL_SLACK == self.data_size,
                 f'0x{st[-1]:x}+{TAIL_SLACK} of {self.data_size}'))
        out = [Check('hard', n, ok, d) for n, ok, d in hard]
        for ident in RULE_0xD4['identities']:
            if ident.slot is None:
                ok = all(a < b for a, b in zip(st, st[1:], strict=False))
                detail = ' < '.join(f'0x{o:x}' for o in st)
            else:
                ok, want = rule_ok(ident, self.raw_words, sz[ident.slot])
                detail = f'{sz[ident.slot]} vs ' + '/'.join(map(str, want))
            out.append(Check(ident.confidence, ident.formula, ok, detail))
        return out

def parse_switch_mod(data: bytes, name: str = '') -> SwitchMod:
    """Parse the 0x00d4 table; raise SwitchModError on short header, bad magic, bad version or an out-of-place slot start."""
    ctx = name or '<bytes>'
    size = len(data)
    if size < HEADER_MIN:
        raise SwitchModError(f'{ctx}: short MOD header, {size} < 0x{HEADER_MIN:x} bytes')
    if bytes(data[0:4]) != MAGIC:
        raise SwitchModError(f'{ctx}: bad magic {bytes(data[0:4])!r}')
    version = struct.unpack_from('<H', data, 0x04)[0]
    if version != VERSION:
        raise SwitchModError(f'{ctx}: MOD version {version:#06x} is not 0x{VERSION:04x}; '
                             f'RULE_0xD4 does not describe it')
    words = struct.unpack_from(f'<{HEADER_MIN // 4}I', data, 0)
    fields = [Field(off, width, derived,
                    words[off // 4] if width == 4 else
                    (words[off // 4] >> (8 * (off % 4))) & 0xFFFF if width == 2 else None,
                    reason) for off, width, derived, reason in WORD_MEANINGS]
    starts = [words[i] for i in RULE_0xD4['slots']['word_indexes']]
    for slot, off in enumerate(starts):
        prev = starts[slot - 1] if slot else HEADER_MIN - 1
        if off < HEADER_MIN or off >= size or off <= prev:
            raise SwitchModError(f'{ctx}: slot {slot} start 0x{off:x} is not in '
                                 f'0x{HEADER_MIN:x}..{size} above {prev:#x}')
    sizes = [b - a for a, b in zip(starts, starts[1:], strict=False)] + [size - starts[-1]]
    sized = {i.slot: i.formula for i in RULE_0xD4['identities'] if i.slot is not None}
    sections = [Section(None, off, length, slot, sized.get(slot, ''), ANALOGUE_3DS[slot])
                for slot, (off, length) in enumerate(zip(starts, sizes, strict=True))]
    return SwitchMod(ctx, MAGIC, version, size, words, fields, sections)

def _print_info(mod: SwitchMod) -> None:
    checks = mod.checks()
    held = [c for c in checks if c.group in PROVEN]
    tend = [c for c in checks if c.group == 'strong tendency' and not c.ok]
    print(f'{mod.name}: MOD 0x{mod.version:04x}, {mod.data_size} bytes, {len(mod.sections)} '
          f'slots, verdict={"supported" if all(c.ok for c in held) else "contradicted"}'
          + (f' ({len(tend)} strong-tendency exception)' if tend else ''))
    print(f'words +0x00..+0x{HEADER_MIN - 4:02x} (wN is the u32 at +4N):')
    for row in range(0, len(mod.raw_words), 4):
        print(f'  +0x{row * 4:02x}: ' + ' '.join(f'{w:08x}' for w in mod.raw_words[row:row + 4]))
    for f in mod.fields:
        print(f'  field +0x{f.offset:02x} w{"-" if f.width == 0 else f.width:<2} '
              f'{"raw" if f.value is None else hex(f.value):>9} derived={f.derived or "None"} {f.reason}')
    for s in mod.sections:
        print(f'  slot {s.slot}: kind={s.kind} off=0x{s.offset:06x} size={s.size} {s.derived}'
              + ('' if s.analogue_3ds is None else f' analogue={s.analogue_3ds}(unverified)'))
    for c in checks:
        print(f'  {"ok  " if c.ok else "FAIL"} {c.group:<15} {c.name}: {c.detail}')
    print('  history: ' + '; '.join(f'{o["claim"]} ({o["support"]}): {o["why"]}' for o in CONTRADICTED_RULES))
    covered, gaps = mod.cover()
    print(f'sanity: {sum(c.ok for c in held)}/{len(held)} proven checks; coverage '
          f'{covered}/{mod.data_size} = {100.0 * covered / mod.data_size:.2f}%; gaps '
          + (', '.join(f'0x{a:06x}..0x{b:06x} ({b - a} B)' for a, b in gaps) or 'none'))

def _load(args: argparse.Namespace) -> tuple[bytes, str]:
    if args.member is not None:
        try:
            return Path(args.member).read_bytes(), args.member
        except OSError as exc:
            io_die(f'cannot read {args.member}', exc)
    import arc as arcmod  # sibling reader; this script's own dir is on sys.path
    try:
        arc = arcmod.Arc(args.arc)
        for entry in arc.entries:
            if args.member_name in (entry.name, arc.member_filename(entry)):
                return arc.member_data(entry), f'{args.arc}:{entry.index}:{entry.name}'
    except (arcmod.ArcError, OSError) as exc:
        io_die(f'cannot read {args.arc}', exc)
    die(EXIT_REFUSED, f'{args.arc}: no member named {args.member_name!r} of {len(arc.entries)}')

def _dump(mod: SwitchMod, data: bytes, slot: int, out: Path) -> None:
    if not 0 <= slot < len(mod.sections):
        die(EXIT_REFUSED, f'--dump-section {slot} out of range 0..{len(mod.sections) - 1}')
    section = mod.sections[slot]
    payload = mod.section_bytes(data, slot)
    if len(payload) != section.size:
        die(EXIT_REFUSED, f'slot {slot} 0x{section.offset:x}+{section.size} exceeds the blob')
    if os.path.lexists(out):
        die(EXIT_REFUSED, f'--out already exists and is never replaced: {out}')
    try:
        fd = os.open(out, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
    except OSError as exc:
        io_die(f'cannot create {out}', exc)
    with os.fdopen(fd, 'wb') as f:
        f.write(payload)
    print(f'slot {slot}: 0x{section.offset:06x}+{section.size} -> {out}')

def _determinants(mod: SwitchMod, slot: int) -> str:
    w = mod.raw_words
    start = w[10 + slot]
    nxt = w[11 + slot] if slot < 5 else mod.data_size
    head = f'w{10 + slot}=0x{start:x} w{11 + slot}=0x{nxt:x}' if slot < 5 else f'w15=0x{start:x} EOF=0x{nxt:x}'
    tail = (f'w8(+0x20)={w[8]}: 32*{w[8]}={32 * w[8]}',
            f'w2(+0x08)={w[2]:08x} high u16={w[2] >> 16}: 128*{w[2] >> 16}={128 * (w[2] >> 16)}',
            f'w8(+0x20)={w[8]}: 6*(32*{w[8]})={6 * 32 * w[8]} [tendency 869/900]',
            f'w6(+0x18)={w[6]}: 1*{w[6]}={w[6]}',
            f'w4(+0x10)={w[4]}: 2*{w[4]}={2 * w[4]} or 2*({w[4]}+1)={2 * (w[4] + 1)} [variant unresolved]',
            'constant 4 (no size word)')[slot]
    return f'{head} -> {nxt - start}; {tail}'

def _layout(mod: SwitchMod) -> None:
    print(f'{mod.name}: layout; section table at +0x28..+0x3c = w10..w15; kind is unknown')
    print(f'  {"slot":>4} {"kind":<4} {"offset":>9} {"size":>6}  size determinants')
    for s in mod.sections:
        print(f'  {s.slot:>4} {str(s.kind):<4} 0x{s.offset:06x} {s.size:>6} '
              f'{_determinants(mod, s.slot)}')
    covered, gaps = mod.cover()
    print(f'  coverage {covered}/{mod.data_size} = {100.0 * covered / mod.data_size:.2f}%; gaps '
          + (', '.join(f'0x{a:06x}..0x{b:06x} ({b - a} B)' for a, b in gaps) or 'none'))

def fit(root: Path, limit: int) -> int:
    """Score every measured identity separately over a strided sample of real MOD members."""
    import arc as arcmod  # sibling reader; this script's own dir is on sys.path
    if limit < 1:
        die(EXIT_REFUSED, f'--limit must be >= 1, got {limit}')
    root = Path(os.path.realpath(os.path.expanduser(str(root))))
    if not root.is_dir():
        die(EXIT_REFUSED, f'--fit is not a directory: {root}')
    arcs = list(arcmod.iter_arcs(root))
    if not arcs:
        die(EXIT_REFUSED, f'no *.arc under {root}')
    sample = arcs[::max(1, len(arcs) // limit)]
    idents = RULE_0xD4['identities']
    rows = [{'n': 0, 'ok': 0, 'bad': []} for _ in idents]
    starts_row = rows[next(i for i, x in enumerate(idents) if x.slot is None)]
    io_err, parse_err, mods = 0, 0, 0
    for arc_path in sample:
        if mods >= limit:
            break
        try:
            arc = arcmod.Arc(arc_path)
        except (arcmod.ArcError, OSError):
            io_err += 1
            continue
        for entry in arc.entries:
            if mods >= limit:
                break
            try:
                payload = arc.member_data(entry)
            except (arcmod.ArcError, OSError):
                io_err += 1
                continue
            if payload[:4] != MAGIC:
                continue
            if len(payload) < 6:
                continue
            version = struct.unpack_from('<H', payload, 4)[0]
            if version != VERSION:
                continue     # RULE_0xD4 describes 0x00d4 only
            mods += 1
            label = f'{arc_path.name}:{entry.index}:{entry.name}'
            try:
                mod = parse_switch_mod(payload, label)
            except SwitchModError as exc:
                parse_err += 1
                starts_row['n'] += 1
                if len(starts_row['bad']) < FX:
                    starts_row['bad'].append((label, str(exc), None))
                continue
            for ident, row in zip(idents, rows, strict=True):
                row['n'] += 1
                if ident.slot is None:
                    ok, want = mod.sections[-1].offset < mod.data_size, ()
                else:
                    ok, want = rule_ok(ident, mod.raw_words, mod.sections[ident.slot].size)
                row['ok'] += ok
                if not ok and len(row['bad']) < FX:
                    actual = ('all starts inside' if ident.slot is None else mod.sections[ident.slot].size)
                    row['bad'].append((label, actual, want))
    print(f'--fit {root}: {len(arcs)} arcs, {len(sample)} visited, '
          f'{mods} MOD 0xd4 members, {parse_err} parse refusals, {io_err} arc/payload errors')
    holds, misses, fatal = [], [], []
    for ident, row in zip(idents, rows, strict=True):
        name = _iname(ident)
        pct = 100.0 * row['ok'] / row['n'] if row['n'] else 0.0
        holds_it = bool(row['n']) and row['ok'] == row['n']
        print(f'  {name}: {row["ok"]}/{row["n"]} supported ({pct:.1f}%) '
              f'[{ident.confidence}; {ident.measured}] {"HOLDS" if holds_it else "FAILS"}')
        (holds if holds_it else misses).append(name)
        if ident.confidence == 'proven' and row['n'] and not holds_it:
            fatal.append(name)
        for label, actual, want in row['bad']:
            shown = (f'parse refused: {actual}' if want is None
                     else f'actual={actual} expected={"/".join(map(str, want))}')
            print(f'    contradiction: file/member={label} {shown}')
    if not mods:
        die(EXIT_REFUSED, f'--fit {root}: no MOD 0xd4 members sampled, untested')
    print('  VERDICT: holds: ' + (', '.join(holds) or 'none') + '; does not hold: ' + (', '.join(misses) or 'none'))
    if fatal:
        print('  VERDICT: RULE_0xD4 CONTRADICTED on proven identity: ' + ', '.join(fatal) + ' (exit 1)')
        return 1
    print('  VERDICT: RULE_0xD4 SUPPORTED on all proven identities; strong-tendency exceptions above are reported, not hidden (exit 0)')
    return 0

def _fixture_blob(w4: int = 6) -> tuple[bytes, list[tuple[None, int, int]]]:
    # slot4 is 2*(w4+1) when w4=6 (bias 1) and 2*w4 when w4=7 (bias 0); both give 14.
    sizes = [64, 128, 384, 140, 14, TAIL_SLACK]
    starts = [HEADER_MIN] + [HEADER_MIN + sum(sizes[:i]) for i in range(1, SLOT_COUNT)]
    blob = bytearray(starts[-1] + sizes[-1])
    blob[0:4] = MAGIC
    for off, fmt, value in ((0x04, '<H', VERSION), (0x06, '<H', 3), (0x08, '<I', (1 << 16) | 3),
                            (0x0C, '<I', 5), (0x10, '<I', w4), (0x14, '<I', 3),
                            (0x18, '<I', sizes[3]), (0x1C, '<I', 0), (0x20, '<I', 2),
                            (0x24, '<I', 0)):
        struct.pack_into(fmt, blob, off, value)
    for slot, off in enumerate(starts):
        struct.pack_into('<I', blob, 0x28 + 4 * slot, off)
        blob[off:off + sizes[slot]] = bytes([0x90 + slot]) * sizes[slot]
    return bytes(blob), [(None, starts[i], sizes[i]) for i in range(SLOT_COUNT)]

def selftest() -> int:
    base = Path(tempfile.gettempdir()) / f'switch_mod_selftest.{os.getpid()}'
    try:
        os.mkdir(base, 0o700)
    except FileExistsError:
        die(EXIT_REFUSED, f'selftest directory already exists, never reused: {base}')
    except OSError as exc:
        io_die(f'cannot create selftest directory {base}', exc)
    problems: list[str] = []
    def check(name: str, got: object, want: object) -> None:
        if got != want:
            problems.append(f'{name}: got={got!r} want={want!r}')
    try:
        blob, want = _fixture_blob()
        mod = parse_switch_mod(blob, 'fixture_d4')
        check('sections', [(s.kind, s.offset, s.size) for s in mod.sections], want)
        check('slot0_32*w8', (mod.raw_words[8], mod.sections[0].size), (2, 64))       # 32*2=64
        check('slot1_128*high_w2', (mod.raw_words[2] >> 16, mod.sections[1].size), (1, 128))
        # 128 * (0x00010003 >> 16) = 128 * 1 = 128
        check('slot2_6*slot0', (mod.sections[0].size, mod.sections[2].size), (64, 384))  # 6*64
        check('slot3_w6', (mod.raw_words[6], mod.sections[3].size), (140, 140))     # w6=140
        check('slot4_bias1', (mod.raw_words[4], mod.sections[4].size), (6, 14))     # 2*(6+1)=14
        check('slot5_4', (mod.sections[5].size, mod.data_size - mod.sections[5].offset), (4, 4))  # EOF-start=4
        check('starts', (mod.sections[0].offset, mod.sections[-1].offset + 4), (0x84, 866))  # 0x84+734=866
        amod = parse_switch_mod(_fixture_blob(w4=7)[0], 'fixture_d4_bias0')
        check('slot4_bias0', (amod.raw_words[4], amod.sections[4].size), (7, 14))   # 2*7=14
        broken = (
            ('slot0', blob[:0x20] + struct.pack('<I', 3) + blob[0x24:], 64, 96),   # 32*3=96
            ('slot1', blob[:0x08] + struct.pack('<I', (2 << 16) | 3) + blob[0x0C:], 128, 256),  # 128*2
            ('slot3', blob[:0x18] + struct.pack('<I', 139) + blob[0x1C:], 140, 139),  # 139!=140
            ('slot4', blob[:0x10] + struct.pack('<I', 8) + blob[0x14:], 14, 16),   # 2*8=16
            ('slot5', blob[:-1], 3, 4),     # EOF-1: slot5 is 3, identity says 4
        )
        for name, broken_blob, actual, expected in broken:
            slot = int(name[-1])
            bmod = parse_switch_mod(broken_blob, f'broken_{name}')
            ident = next(i for i in RULE_0xD4['identities'] if i.slot == slot)
            got_ok, got_want = rule_ok(ident, bmod.raw_words, bmod.sections[slot].size)
            failed = [c.name for c in bmod.checks() if c.group in PROVEN and not c.ok]
            check(f'broken_{name}_rejected',
                  (got_ok, any(ident.formula == f for f in failed), bmod.sections[slot].size,
                   got_want[0]), (False, True, actual, expected))
        exc = bytearray(blob)
        struct.pack_into('<I', exc, 0x34, 0x2C4 + 10)   # w13: slot3 start 708 -> 718
        struct.pack_into('<I', exc, 0x18, 140 - 10)     # w6: slot3 size 140 -> 130
        emod = parse_switch_mod(bytes(exc), 'slot2_exception')
        bad2 = [c.name for c in emod.checks() if c.group == 'strong tendency' and not c.ok]
        proven_bad = [c.name for c in emod.checks() if c.group in PROVEN and not c.ok]
        check('slot2_exception_reported',
              (emod.sections[2].size, 6 * emod.sections[0].size, len(bad2), proven_bad),
              (394, 384, 1, []))   # 6*64 = 384 != 394; all proven checks still hold
        malformed = (
            ('version_0xd3', blob[:4] + struct.pack('<H', 0xD3) + blob[6:]),
            ('bad_magic', b'MOT\0' + blob[4:]),
            ('short_header', blob[:0x40]),
            ('slots_descending', blob[:0x28] + struct.pack('<I', 0x200) + blob[0x2C:]),  # starts identity
        )
        for name, blob_in in malformed:
            try:
                parse_switch_mod(blob_in, name)
            except SwitchModError:
                continue
            problems.append(f'{name}: parsed but should have raised SwitchModError')
    finally:
        shutil.rmtree(base, ignore_errors=True)  # ours: fixed name plus pid, made above
    if problems:
        print('\n'.join(f'FAIL {line}' for line in problems))
        print('FAIL')
        return 1
    print(f'PASS switch_mod: {len(want)} sections match explicit arithmetic, both slot4 biases '
          f'parse, {len(broken)} broken identities rejected, {len(malformed)} malformed blobs refused')
    return 0

def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description='Switch MHGU MOD (0x00d4) header/section reader, RULE_0xD4 falsifier.')
    src = ap.add_mutually_exclusive_group()
    src.add_argument('--member', help='a dumped MOD file')
    src.add_argument('--arc', help='an ARC0 archive; needs --member-name')
    src.add_argument('--fit', metavar='ROOT', help='parse a strided MOD sample under ROOT')
    src.add_argument('--selftest', action='store_true', help='fabricate a MOD 0xd4 blob in /tmp')
    ap.add_argument('--member-name', help='member path in --arc, or <path>.<8 hex type hash>')
    ap.add_argument('--info', action='store_true', help='words, sections, checks, coverage')
    ap.add_argument('--layout', action='store_true', help='six slots: offsets, sizes, size words')
    ap.add_argument('--dump-section', type=int, metavar='N', help='write section N to --out')
    ap.add_argument('--out', help='new file for --dump-section; never replaced')
    ap.add_argument('--limit', type=int, default=300, help='MOD members sampled by --fit')
    args = ap.parse_args(argv)
    if args.selftest:
        return selftest()
    if args.fit is not None:
        return fit(Path(args.fit), args.limit)
    if (args.member is None) == (args.arc is None):
        die(EXIT_REFUSED, 'give exactly one of --member, --arc --member-name, --fit, --selftest')
    if args.arc is not None and not args.member_name:
        die(EXIT_REFUSED, '--arc needs --member-name NAME')
    data, label = _load(args)
    try:
        mod = parse_switch_mod(data, label)
    except SwitchModError as exc:
        die(EXIT_REFUSED, str(exc))
    if args.dump_section is None and not args.info and not args.layout:
        die(EXIT_REFUSED, 'nothing to do: pass --info, --layout or --dump-section N --out FILE')
    if args.dump_section is not None:
        if not args.out:
            die(EXIT_REFUSED, '--dump-section needs --out FILE')
        _dump(mod, data, args.dump_section, Path(args.out))
    if args.info:
        _print_info(mod)
    if args.layout:
        _layout(mod)
    return 0
if __name__ == '__main__':
    raise SystemExit(main(__import__('sys').argv[1:]))
