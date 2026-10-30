"""MHXX 3DS ARC0 container reader.

Layout used by all 12,255 archives in the main RomFS (verified by
docs/evidence/review-3ds-arc.json):

  +0x00 'ARC\\0'
  +0x04 u16 version (0x11 observed)
  +0x06 u16 file count
  +0x08 u32 reserved
  +0x0C entry[count], 80 bytes each:
        +0x00 char[64] path, backslash separated, NUL padded
        +0x40 u32 type hash (same hash for members of one extension family)
        +0x44 u32 compressed size (zlib stream)
        +0x48 u32 declared size (bits 0-28), flags (bits 29-31)
        +0x4C u32 payload offset

Every observed member is a zlib stream whose output length equals the declared
size; compressed and declared ranges are checked against the file bounds.
The largest member in the whole RomFS is 2,898,267 bytes (em087_00.arc), so
the 32 MiB per-member decompression bound below is far above real data.

Extraction never overwrites: each member is written to
'<member path>.<8 hex type hash>' so members that share a path but differ in
type hash (e.g. weapon/w07/119.arc members 4 and 5, both 'ken119') all stay.
"""
from __future__ import annotations

import os
import struct
import zlib
from collections import Counter
from collections.abc import Iterator
from dataclasses import dataclass
from pathlib import Path, PurePosixPath

HEADER = struct.Struct('<4sHHI')
ENTRY = struct.Struct('<64sIIII')
MAGIC = b'ARC\0'

# Hard bounds applied before any decompression happens.  Both are generous
# compared with real ROMFS data (max member 2.9 MB) and are configurable per
# Arc instance.
MAX_MEMBER_SIZE = 32 * 1024 * 1024
MAX_COMPRESSED_SIZE = 32 * 1024 * 1024


class ArcError(Exception):
    pass


@dataclass(frozen=True)
class ArcEntry:
    index: int
    name: str
    type_hash: int
    compressed_size: int
    declared_size: int
    flags: int
    offset: int


class Arc:
    def __init__(self, path: str | Path,
                 max_member_size: int = MAX_MEMBER_SIZE,
                 max_compressed_size: int = MAX_COMPRESSED_SIZE):
        if max_member_size <= 0 or max_compressed_size <= 0:
            raise ValueError('size limits must be positive')
        self.path = Path(path)
        self.max_member_size = max_member_size
        self.max_compressed_size = max_compressed_size
        self._data: bytes | None = None
        self._entries: list[ArcEntry] | None = None

    @property
    def data(self) -> bytes:
        if self._data is None:
            self._data = self.path.read_bytes()
        return self._data

    @property
    def entries(self) -> list[ArcEntry]:
        if self._entries is None:
            self._entries = self._parse()
        return self._entries

    def _parse(self) -> list[ArcEntry]:
        data = self.data
        if len(data) < HEADER.size:
            raise ArcError(f'{self.path}: short header')
        magic, version, count, reserved = HEADER.unpack_from(data, 0)
        if magic != MAGIC:
            raise ArcError(f'{self.path}: bad magic {magic!r}')
        table_end = HEADER.size + count * ENTRY.size
        if table_end > len(data):
            raise ArcError(f'{self.path}: table end {table_end:#x} > file')
        entries = []
        ranges = []
        for i in range(count):
            raw_name, type_hash, comp, size_flags, offset = ENTRY.unpack_from(
                data, HEADER.size + i * ENTRY.size)
            declared = size_flags & 0x1fffffff
            flags = size_flags >> 29
            name = raw_name.split(b'\0', 1)[0].decode('ascii', 'replace')
            if offset < table_end or offset + comp > len(data):
                raise ArcError(f'{self.path}: member {i} outside payload')
            ranges.append((offset, offset + comp))
            entries.append(ArcEntry(i, name, type_hash, comp, declared, flags, offset))
        ranges.sort()
        for (_, end), (start, _) in zip(ranges, ranges[1:], strict=False):
            if end > start:
                raise ArcError(f'{self.path}: overlapping payload ranges')
        return entries

    def member_data(self, entry: ArcEntry) -> bytes:
        """Decode one member with a bounded output and strict stream checks.

        Rejected before decompression: declared_size above max_member_size,
        compressed_size above max_compressed_size.  Rejected after: output
        longer than declared_size, truncated stream, trailing bytes after the
        zlib stream, leftover tail, and any length mismatch.  No unbounded
        flush() is used, so a hostile stream cannot balloon memory.
        """
        if entry.flags != 2:
            raise ArcError(f'{self.path}:{entry.index} unsupported flags {entry.flags}')
        ctx = f'{self.path}:{entry.index}({entry.name})'
        limit = self.max_member_size
        if entry.declared_size > limit:
            raise ArcError(f'{ctx}: declared size {entry.declared_size} exceeds '
                           f'limit {limit}')
        if entry.compressed_size > self.max_compressed_size:
            raise ArcError(f'{ctx}: compressed size {entry.compressed_size} '
                           f'exceeds limit {self.max_compressed_size}')
        raw = self.data[entry.offset:entry.offset + entry.compressed_size]
        de = zlib.decompressobj()
        try:
            out = de.decompress(raw, min(entry.declared_size, limit) + 1)
        except zlib.error as exc:
            raise ArcError(f'{ctx}: zlib error: {exc}') from exc
        if de.unconsumed_tail:
            raise ArcError(f'{ctx}: output exceeds declared size '
                           f'{entry.declared_size}')
        if not de.eof:
            raise ArcError(f'{ctx}: truncated zlib stream at {len(out)} of '
                           f'{entry.declared_size} bytes')
        if de.unused_data:
            raise ArcError(f'{ctx}: {len(de.unused_data)} trailing bytes after '
                           f'zlib stream')
        if len(out) != entry.declared_size:
            raise ArcError(f'{ctx}: size {len(out)} != {entry.declared_size}')
        return out

    def member_filename(self, entry: ArcEntry) -> str:
        """Stable member name on disk: path plus its 8-hex-digit type hash."""
        return f'{entry.name.replace(chr(92), "/")}.{entry.type_hash:08x}'

    def extract_to(self, outdir: str | Path) -> list[Path]:
        """Write every member under outdir, never overwriting an existing file.

        Output names are member_filename(), which keeps same-path/different
        type members apart.  A duplicate name+hash pair inside one archive gets
        a deterministic '.<index>' suffix; a second collision is an ArcError.
        Members escaping outdir through '..' or symlinks are refused, and
        writing uses O_EXCL so pre-existing targets are never replaced.
        """
        out = Path(outdir)
        out.mkdir(parents=True, exist_ok=True)
        out = out.resolve()
        written: list[Path] = []
        seen: set[str] = set()
        for entry in self.entries:
            payload = self.member_data(entry)
            rel = self.member_filename(entry)
            path = PurePosixPath(rel)
            if path.is_absolute() or '..' in path.parts or not rel:
                raise ArcError(f'{self.path}:{entry.index} unsafe member '
                               f'path {entry.name!r}')
            if rel in seen:
                rel = f'{rel}.{entry.index}'
                if rel in seen:
                    raise ArcError(f'{self.path}:{entry.index} duplicate member '
                                   f'path {entry.name!r}')
            seen.add(rel)
            target = (out / Path(rel)).resolve()
            if not target.is_relative_to(out):
                raise ArcError(f'{self.path}:{entry.index} escapes output dir: '
                               f'{entry.name!r}')
            target.parent.mkdir(parents=True, exist_ok=True)
            try:
                fd = os.open(target, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
            except FileExistsError as exc:
                raise ArcError(f'{self.path}:{entry.index} refuses to overwrite '
                               f'existing {target}') from exc
            with os.fdopen(fd, 'wb') as f:
                f.write(payload)
            written.append(target)
        return written

    def iter_members(self) -> Iterator[tuple[ArcEntry, bytes]]:
        for entry in self.entries:
            yield entry, self.member_data(entry)


def iter_arcs(root: str | Path) -> Iterator[Path]:
    root = Path(root)
    yield from sorted(root.rglob('*.arc'))


def scan_archive(path: str | Path) -> dict:
    """Read only the header/table, validate member ranges, return counters."""
    path = Path(path)
    size = path.stat().st_size
    with path.open('rb') as f:
        head = f.read(HEADER.size)
        if len(head) != HEADER.size:
            raise ArcError(f'{path}: short header')
        magic, version, count, _reserved = HEADER.unpack(head)
        if magic != MAGIC:
            raise ArcError(f'{path}: bad magic {magic!r}')
        table_end = HEADER.size + count * ENTRY.size
        if table_end > size:
            raise ArcError(f'{path}: table end {table_end:#x} > file')
        table = f.read(count * ENTRY.size)
    types: Counter[int] = Counter()
    flags: Counter[int] = Counter()
    bad_ranges = 0
    for i in range(count):
        _name, type_hash, comp, size_flags, offset = ENTRY.unpack_from(
            table, i * ENTRY.size)
        types[type_hash] += 1
        flags[size_flags >> 29] += 1
        if offset < table_end or offset + comp > size:
            bad_ranges += 1
    return {'path': str(path), 'size': size, 'version': version,
            'count': count, 'types': dict(types), 'flags': dict(flags),
            'bad_ranges': bad_ranges}


def type_magic_table(arcs: list[str | Path]) -> dict[int, dict]:
    """Map type_hash -> {magic, count, examples} by sampling member payloads."""
    table: dict[int, dict] = {}
    for p in arcs:
        arc = Arc(p)
        for entry in arc.entries:
            rec = table.setdefault(entry.type_hash, {'magic': set(), 'count': 0,
                                                     'examples': []})
            rec['count'] += 1
            if len(rec['examples']) < 3:
                try:
                    payload = arc.member_data(entry)
                except (ArcError, zlib.error) as exc:
                    rec['magic'].add('<error>')
                    rec['examples'].append(
                        f'{arc.path.name}:{entry.name}:{type(exc).__name__}')
                    continue
                magic = payload[:4].decode('latin-1') if len(payload) >= 4 else ''
                rec['magic'].add(magic)
                rec['examples'].append(f'{arc.path.name}:{entry.name}')
    for rec in table.values():
        rec['magic'] = sorted(rec['magic'])
    return table


def _main(argv: list[str]) -> int:
    import argparse
    ap = argparse.ArgumentParser(description='MHXX ARC0 reader')
    sub = ap.add_subparsers(dest='cmd', required=True)
    limit = argparse.ArgumentParser(add_help=False)
    limit.add_argument('--max-member-size', type=int, default=MAX_MEMBER_SIZE,
                       help=f'decompression bound in bytes (default {MAX_MEMBER_SIZE})')
    p = sub.add_parser('list', parents=[limit])
    p.add_argument('arc')
    p = sub.add_parser('extract', parents=[limit],
                       description='write each member to '
                                   '<member-path>.<8-hex-type-hash> under OUTDIR '
                                   '(backslashes become directories; the type hash '
                                   'keeps same-named members apart); existing files '
                                   'are never overwritten',
                       help='write members as <member-path>.<8-hex-type-hash>')
    p.add_argument('arc')
    p.add_argument('outdir')
    args = ap.parse_args(argv)

    arc = Arc(args.arc, max_member_size=args.max_member_size)
    if args.cmd == 'list':
        print(f'{args.arc}: {len(arc.entries)} members')
        for e in arc.entries:
            print(f'{e.index:4d} {e.type_hash:08x} {e.declared_size:9d} '
                  f'{e.compressed_size:9d} {e.name}')
        return 0
    out = Path(args.outdir)
    written = arc.extract_to(out)
    for target in written:
        print(f'{target.relative_to(out.resolve())}: {target.stat().st_size}')
    print(f'extracted {len(written)} members to {out.resolve()} '
          f'as <member-path>.<8-hex-type-hash>')
    return 0


if __name__ == '__main__':
    import sys
    raise SystemExit(_main(sys.argv[1:]))
