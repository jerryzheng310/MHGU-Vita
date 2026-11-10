"""MRL companion: minimal LMT (motion) inventory parser.

Only the container level is claimed here. Real MHXX LMT files start with:

  +00 'LMT\\0'
  +04 u16 format (0x43 observed)
  +06 u16 unknown (0x1F observed; not used as an array count)
  +08 u32 flags (0)
  +0C u32 first record offset (0x90 observed), followed by a u32 offset table
       whose entries advance by 0x40 until the table ends

Each 64-byte record is kept as 16 raw u32s. The samples show a float 1.0f in
word 12 and increasing offsets in word 14, but neither the track schema nor the
keyframe encoding is decoded. No animation playback is claimed as verified.
See docs/evidence/3ds-formats/arc-tex-mod-mrl-lmt.md.
"""
from __future__ import annotations

import struct
from dataclasses import dataclass
from pathlib import Path

MAGIC = b'LMT\0'
HEADER = struct.Struct('<4sHHII')
RECORD_SIZE = 0x40
RECORD = struct.Struct('<16I')


class LmtError(Exception):
    pass


@dataclass
class LmtRecord:
    index: int
    offset: int
    words: tuple[int, ...]


@dataclass
class Lmt:
    version: int
    unknown: int
    flags: int
    first_record: int
    records: list[LmtRecord]
    data_size: int
    name: str = ''

    @property
    def last_record_end(self) -> int:
        if not self.records:
            return self.first_record
        return self.records[-1].offset + RECORD_SIZE


def parse_lmt(data: bytes, name: str = '') -> Lmt:
    if len(data) < HEADER.size:
        raise LmtError(f'{name}: short LMT header')
    magic, version, unknown, flags, first = HEADER.unpack_from(data, 0)
    if magic != MAGIC:
        raise LmtError(f'{name}: bad LMT magic {magic!r}')
    if first < HEADER.size or first > len(data):
        raise LmtError(f'{name}: first record {first:#x} outside file')
    offsets = [first]
    pos = HEADER.size
    while pos + 4 <= len(data):
        value = struct.unpack_from('<I', data, pos)[0]
        if value != first + len(offsets) * RECORD_SIZE:
            break
        if value + RECORD_SIZE > len(data):
            break
        offsets.append(value)
        pos += 4
    records = []
    for i, offset in enumerate(offsets):
        words = RECORD.unpack_from(data, offset)
        records.append(LmtRecord(i, offset, tuple(words)))
    return Lmt(version, unknown, flags, first, records, len(data), name)


def _main(argv: list[str]) -> int:
    import argparse
    ap = argparse.ArgumentParser(description='MHXX LMT inventory')
    ap.add_argument('lmt')
    args = ap.parse_args(argv)
    lmt = parse_lmt(Path(args.lmt).read_bytes(), args.lmt)
    print(f'{args.lmt}: version={lmt.version} unknown={lmt.unknown} '
          f'records={len(lmt.records)} first={lmt.first_record:#x} '
          f'last_end={lmt.last_record_end:#x} size={lmt.data_size}')
    for rec in lmt.records[:5]:
        print(f'  rec {rec.index} @{rec.offset:#x} '
              f'words={[hex(w) for w in rec.words[:8]]}')
    return 0


if __name__ == '__main__':
    import sys
    raise SystemExit(_main(sys.argv[1:]))
