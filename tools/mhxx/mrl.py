"""MHXX 3DS MRL material/resource table (header + section 1 only).

Header (little endian):
  +00 'MRL\\0'
  +04 u32 version
  +08 u32 section 2 count
  +0C u32 section 1 count
  +10 u32 unknown
  +14 u32 section 1 offset
  +18 u32 section 2 offset
Section 1 entries are 76 bytes: u32 type hash, u32 unknown, u32 unknown,
char[64] resource path (NUL terminated). Type hash 0x241f5deb marks TEX
resources in the samples; other types carry binary data in the path field.

Section 2 is the material table (count matches MOD material count), but its
inner layout is not yet recovered; only its size/count is reported.
"""
from __future__ import annotations

import struct
from dataclasses import dataclass
from pathlib import Path

MAGIC = b'MRL\0'
HEADER = struct.Struct('<4sIIIIII')
ENTRY = struct.Struct('<III64s')
TEX_TYPE = 0x241f5deb


class MrlError(Exception):
    pass


@dataclass
class MrlEntry:
    index: int
    type_hash: int
    unknown0: int
    unknown1: int
    text: str | None


@dataclass
class Mrl:
    version: int
    count2: int
    count1: int
    unknown: int
    off1: int
    off2: int
    entries: list[MrlEntry]
    data_size: int
    name: str = ''

    @property
    def texture_paths(self) -> list[str]:
        return [e.text for e in self.entries
                if e.text and (e.type_hash == TEX_TYPE or '\\' in e.text)]


def parse_mrl(data: bytes, name: str = '') -> Mrl:
    if len(data) < HEADER.size:
        raise MrlError(f'{name}: short MRL header')
    magic, version, count2, count1, unknown, off1, off2 = HEADER.unpack_from(data, 0)
    if magic != MAGIC:
        raise MrlError(f'{name}: bad MRL magic {magic!r}')
    if off1 + count1 * ENTRY.size > len(data):
        raise MrlError(f'{name}: section 1 outside file')
    entries = []
    for i in range(count1):
        type_hash, u0, u1, raw = ENTRY.unpack_from(data, off1 + i * ENTRY.size)
        raw = raw.split(b'\0', 1)[0]
        text = raw.decode('ascii') if raw and all(32 <= b < 127 for b in raw) else None
        entries.append(MrlEntry(i, type_hash, u0, u1, text))
    return Mrl(version, count2, count1, unknown, off1, off2, entries, len(data), name)


def _main(argv: list[str]) -> int:
    import argparse
    ap = argparse.ArgumentParser(description='MHXX MRL info')
    ap.add_argument('mrl')
    args = ap.parse_args(argv)
    mrl = parse_mrl(Path(args.mrl).read_bytes(), args.mrl)
    print(f'{args.mrl}: version={mrl.version} texture_slots={mrl.count1} '
          f'materials={mrl.count2} off1={mrl.off1:#x} off2={mrl.off2:#x}')
    for e in mrl.entries:
        print(f'  {e.index}: type={e.type_hash:08x} text={e.text!r}')
    return 0


if __name__ == '__main__':
    import sys
    raise SystemExit(_main(sys.argv[1:]))
