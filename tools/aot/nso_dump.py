#!/usr/bin/env python3
"""Extract one NSO segment, or its printable strings with guest addresses.

Why this tool exists: the generated AOT C contains no string literals, so a name such as
"cGUIObject" can only be found in the module's own .rodata, and a code reference to it can only be
followed once the string's GUEST address is known.  Reading those bytes by hand meant rewriting the
NSO segment table plus LZ4-block framing in every throwaway script (and getting the compressed
length wrong, which surfaces as a corrupt-block error), so it is fixed here instead.

Segment framing (as in references/repacks/switch_pack/updated/exefs/main, NSO0):
  magic @0x00, flags @0x0C (bit i set = segment i is LZ4-block compressed),
  segment i = {file_off, mem_off, size} at 0x10 + 0x10*i, bss size @0x3C, build id @0x40.
  A compressed segment runs to the next segment's file_off (the last one to end of file); LZ4-block
  decompression needs that exact compressed length.

Fail-closed: an unreadable path, a wrong magic or header size, a segment range outside the file, a
decompressed size that disagrees with the header, a missing lz4 module, or an existing --out without
--force all stop with a named reason.  Nothing is guessed or silently truncated.

Usage:
  nso_dump.py --nso main --segment ro --strings --grep GUI
  nso_dump.py --nso main --segment text --out /tmp/main.text.bin
"""
from __future__ import annotations

import argparse
import importlib
import importlib.util
import json
import pathlib
import re
import struct
from collections.abc import Callable

HEADER_MIN = 0x80
SEG_COUNT = 3
SEG_NAMES = ('text', 'ro', 'data')
STR_MIN = 4


def _read_blob(path: str) -> bytes:
    try:
        return pathlib.Path(path).read_bytes()
    except OSError as exc:
        raise ValueError(f'cannot read {path}: {exc}') from exc


def read_segments(path: str) -> tuple[list[tuple[int, int, int]], int, list[bytes]]:
    """Return (segment triples, bss size, decompressed segment bytes)."""
    blob = _read_blob(path)
    if len(blob) < HEADER_MIN:
        raise ValueError(f'{path}: only {len(blob)} bytes, an NSO header needs {HEADER_MIN}')
    if blob[:4] != b'NSO0':
        raise ValueError(f'{path}: magic {blob[:4]!r} is not NSO0')
    flags = struct.unpack_from('<I', blob, 0xC)[0]
    segs = [struct.unpack_from('<3I', blob, 0x10 + 0x10 * i) for i in range(SEG_COUNT)]
    starts = [seg[0] for seg in segs] + [len(blob)]
    # lz4.block.decompress(data, uncompressed_size=n) -> bytes
    decompress: Callable[..., bytes] | None = None
    if flags & 0b111:
        if importlib.util.find_spec('lz4') is None:
            raise ValueError(f'{path}: a segment is LZ4-compressed and the lz4 module is not importable '
                             '(install it into the build virtual environment)')
        # Bound by name rather than imported directly: the module lives in the build environment only
        # (build/vita-aot-deps/python-v1), so a static `from lz4 import block` would not resolve here.
        decompress = getattr(importlib.import_module('lz4.block'), 'decompress', None)
        if decompress is None:
            raise ValueError(f'{path}: lz4.block has no decompress(); unexpected lz4 build')
    out: list[bytes] = []
    for index, (foff, _moff, size) in enumerate(segs):
        name = SEG_NAMES[index]
        if foff >= len(blob) or size > (1 << 31):
            raise ValueError(f'{path}: segment {name} {{off {foff:x} size {size:x}}} is outside the file')
        if flags & (1 << index):
            if decompress is None:  # bound above whenever any segment is compressed
                raise ValueError(f'{path}: segment {name} is compressed but no decompressor is bound')
            try:
                raw = decompress(blob[foff:starts[index + 1]], uncompressed_size=size)
            except Exception as exc:  # lz4 raises its own exception type
                raise ValueError(f'{path}: segment {name} failed to decompress ({exc}); the compressed-range '
                                 'framing or the header size is wrong') from exc
        else:
            raw = blob[foff:foff + size]
        if len(raw) != size:
            raise ValueError(f'{path}: segment {name} produced {len(raw)} bytes, header says {size}')
        out.append(raw)
    bss = struct.unpack_from('<I', blob, 0x3C)[0]
    return segs, bss, out


def strings_with_addresses(raw: bytes, base: int, needle: str | None):
    """Yield (guest_address, text) for printable runs of STR_MIN bytes or longer."""
    lowered = needle.lower() if needle else None
    pattern = rb'[\x20-\x7e]{%d,256}' % STR_MIN
    for match in re.finditer(pattern, raw):
        text = match.group().decode('ascii')
        if lowered is None or lowered in text.lower():
            yield base + match.start(), text


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description='dump one NSO segment or its strings')
    ap.add_argument('--nso', required=True, help='path to an NSO0 file (main, sdk, subsdk0, rtld)')
    ap.add_argument('--segment', required=True, choices=SEG_NAMES)
    ap.add_argument('--out', default=None, help='write the raw segment here (binary)')
    ap.add_argument('--force', action='store_true', help='allow --out to exist already')
    ap.add_argument('--strings', action='store_true', help='print "guest_addr  text" lines')
    ap.add_argument('--grep', default=None, help='keep strings containing this (case-insensitive)')
    ap.add_argument('--summary', default=None, help='write a JSON summary here')
    args = ap.parse_args(argv)

    try:
        segs, bss, data = read_segments(args.nso)
    except ValueError as exc:
        raise SystemExit(f'NSO REFUSED: {exc}') from None

    index = SEG_NAMES.index(args.segment)
    flags = struct.unpack_from('<I', _read_blob(args.nso), 0xC)[0]
    _foff, moff, size = segs[index]
    raw = data[index]

    if args.out:
        target = pathlib.Path(args.out)
        if target.exists() and not args.force:
            raise SystemExit(f'NSO REFUSED: --out {target} already exists (pass --force)')
        target.parent.mkdir(parents=True, exist_ok=True)
        try:
            target.write_bytes(raw)
        except OSError as exc:
            raise SystemExit(f'NSO REFUSED: cannot write --out {target}: {exc}') from None

    if args.strings:
        found = 0
        for addr, text in strings_with_addresses(raw, moff, args.grep):
            print(f'{addr:08x}  {text}')
            found += 1
        print(f'# {found} strings, segment {args.segment} at guest {moff:08x}, {size} bytes, from {args.nso}')
    elif not args.out:
        raise SystemExit('NSO REFUSED: nothing to do (pass --strings and/or --out)')

    if args.summary:
        path = pathlib.Path(args.summary)
        path.parent.mkdir(parents=True, exist_ok=True)
        payload = {
            'nso': args.nso,
            'segment': args.segment,
            'guest_base': f'0x{moff:08x}',
            'size': size,
            'bss_size': f'0x{bss:x}',
            'all_segments': [
                {'name': SEG_NAMES[i], 'guest_base': f'0x{segs[i][1]:08x}', 'size': f'0x{segs[i][2]:x}',
                 'compressed': bool(flags & (1 << i))}
                for i in range(SEG_COUNT)],
            'note': 'reports what the header and LZ4 framing say; not a verification of contents',
        }
        try:
            path.write_text(json.dumps(payload, indent=2) + '\n')
        except OSError as exc:
            raise SystemExit(f'NSO REFUSED: cannot write --summary {path}: {exc}') from None
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
