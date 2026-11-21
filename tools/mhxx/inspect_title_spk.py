"""Offline title SPK key -> program -> VS/PS descriptor lookup (JSON only).

No translation, game execution, package install, or shader-bytecode output.
Input is the extracted MHGU 1.4.0 Switch SPK CPU member.

Layout (file offsets; metadata base 0x2c):
  0x00 "SPK\0"; 0x04 0xb2d34c60; 0x08 u16 0x26
  0x0a/0x0c/0x0e u16 program / VS / PS counts; 0x24 code bytes; 0x28 code start
  meta+0x0c/+0x10: relative VS/PS 12-byte descriptor arrays
  meta+0x24: relative 16-byte records {lo32, hi32, next, program}
  meta+0x28: 4096 u32 buckets; meta+0x4028 + i*0x48: program records
  program +0x20/+0x24: VS/PS descriptor indices
  bucket = u32(meta+0x28 + 4*(lo32 & 0xfff)); next == 0 ends a chain.
  Buckets 1..4095: raw 0 is empty.  Bucket 0 raw 0 is sentinel record 0, whose
  next starts the bucket-0 chain (verified: 0 -> 6176 in this title SPK).
  Out-of-range and cyclic chains are rejected.  program = program_raw & 0x7fffffff.
  descriptor = {flags_size, unknown, code_offset}; block = code_start + code_offset.
  Candidate bytes = (flags_size >> 12) * 4; only compared with the next known
  descriptor block (reported, not claimed as a semantic boundary).

Explicit ordered key words:
  lo32 = FNV-1 seed 0x811c9dc5, prime 0x01000193, over each word XOR 0x14da14da,
         bytes LSB..MSB (guest 0xdda358..0xdda38c).
  hi32 = CRC32 internal state over each word big-endian, initial 0xffffffff;
         == zlib.crc32(data) ^ 0xffffffff (guest 0xdda2d4..0xdda318).
"""

from __future__ import annotations

import argparse
import bisect
import hashlib
import json
import os
import struct
import zlib
from pathlib import Path

MAGIC2 = 0xB2D34C60
VERSION = 0x26
META = 0x2C
RECORD_SIZE = 16
PROGRAM_SIZE = 0x48
DESC_SIZE = 12
FNV_OFFSET = 0x811C9DC5
FNV_PRIME = 0x01000193
FNV_MASK = 0x14DA14DA


class SpkError(Exception):
    pass


def fail(message: str) -> None:
    os.write(2, f"inspect_title_spk: {message}\n".encode())


def u16(raw: bytes, offset: int) -> int:
    if offset < 0 or offset + 2 > len(raw):
        raise SpkError(f"u16 read past end at {offset:#x}")
    return struct.unpack_from("<H", raw, offset)[0]


def u32(raw: bytes, offset: int) -> int:
    if offset < 0 or offset + 4 > len(raw):
        raise SpkError(f"u32 read past end at {offset:#x}")
    return struct.unpack_from("<I", raw, offset)[0]


def parse_layout(raw: bytes) -> dict:
    if len(raw) < META or raw[:4] != b"SPK\0":
        raise SpkError("not a SPK file")
    if u32(raw, 4) != MAGIC2 or u16(raw, 8) != VERSION:
        raise SpkError("unexpected SPK magic/version")
    programs, vs_count, ps_count = u16(raw, 0x0A), u16(raw, 0x0C), u16(raw, 0x0E)
    if not programs or not vs_count or not ps_count:
        raise SpkError("zero program or descriptor count")
    code_bytes, code_start = u32(raw, 0x24), u32(raw, 0x28)
    if code_start < META or code_start + code_bytes != len(raw):
        raise SpkError("code segment does not cover the file exactly")

    record_offset = META + u32(raw, META + 0x24)
    vs_offset = META + u32(raw, META + 0x0C)
    ps_offset = META + u32(raw, META + 0x10)
    bucket_offset, program_offset = META + 0x28, META + 0x4028
    if record_offset >= code_start or (code_start - record_offset) % RECORD_SIZE:
        raise SpkError("key records do not end at code start")
    record_count = (code_start - record_offset) // RECORD_SIZE
    if record_count < 2:
        raise SpkError("too few key records")
    for offset, size, name in (
            (vs_offset, vs_count * DESC_SIZE, "VS descriptors"),
            (ps_offset, ps_count * DESC_SIZE, "PS descriptors"),
            (program_offset, programs * PROGRAM_SIZE, "programs")):
        if offset < META or offset + size > len(raw):
            raise SpkError(f"{name} outside file")
    if bucket_offset + 0x1000 * 4 > program_offset:
        raise SpkError("bucket table overlaps program records")

    starts = set()
    for base, count in ((vs_offset, vs_count), (ps_offset, ps_count)):
        for index in range(count):
            starts.add(code_start + u32(raw, base + index * DESC_SIZE + 8))
    return {
        "programs": programs, "vs_count": vs_count, "ps_count": ps_count,
        "code_start": code_start, "code_bytes": code_bytes,
        "record_offset": record_offset, "record_count": record_count,
        "vs_offset": vs_offset, "ps_offset": ps_offset,
        "bucket_offset": bucket_offset, "program_offset": program_offset,
        "code_starts": sorted(starts),
    }


def derive_key(words: list[int]) -> tuple[int, int]:
    low = FNV_OFFSET
    for word in words:
        value = word ^ FNV_MASK
        for _ in range(4):
            low = ((low * FNV_PRIME) & 0xFFFFFFFF) ^ (value & 0xFF)
            value >>= 8
    data = b"".join(struct.pack(">I", word) for word in words)
    return low, zlib.crc32(data) ^ 0xFFFFFFFF


def describe(raw: bytes, layout: dict, kind: str, index: int) -> dict:
    base = layout["vs_offset"] if kind == "VS" else layout["ps_offset"]
    count = layout["vs_count"] if kind == "VS" else layout["ps_count"]
    if index >= count:
        raise SpkError(f"{kind} descriptor index {index} >= {count}")
    flags, unknown, code_offset = struct.unpack_from("<3I", raw, base + index * 12)
    size_words = flags >> 12
    if not size_words:
        raise SpkError(f"{kind} descriptor {index} has zero size")
    block_offset, block_size = layout["code_start"] + code_offset, size_words * 4
    block_end = block_offset + block_size
    if block_offset < layout["code_start"] or block_end > layout["code_start"] + layout["code_bytes"]:
        raise SpkError(f"{kind} descriptor {index} block outside code segment")
    later = bisect.bisect_right(layout["code_starts"], block_offset)
    gap = (layout["code_starts"][later] - block_offset
           if later < len(layout["code_starts"]) else None)
    return {
        "descriptor_index": index, "flags_size": f"0x{flags:08x}",
        "unknown": f"0x{unknown:08x}", "code_offset": f"0x{code_offset:08x}",
        "block_offset": f"0x{block_offset:x}", "size_words": size_words,
        "size_bytes": block_size,
        "block_sha256": hashlib.sha256(raw[block_offset:block_end]).hexdigest(),
        "gap_to_next_known_block": gap,
        "size_matches_next_known_block": None if gap is None else gap == block_size,
    }


def lookup(raw: bytes, layout: dict, lo: int, hi: int) -> dict | None:
    if lo == 0 and hi == 0:
        return None  # original lookup returns NULL before reading a bucket
    bucket = lo & 0xFFF
    bucket_raw = u32(raw, layout["bucket_offset"] + bucket * 4)
    sentinel = bucket == 0 and bucket_raw == 0
    if sentinel:
        current = 0  # record 0 sentinel; its next field starts the chain
    elif bucket_raw == 0:
        return None
    else:
        current = bucket_raw

    seen, chain_length = set(), 0
    while current is not None:
        if current >= layout["record_count"]:
            raise SpkError(f"bucket {bucket}: record {current} out of range")
        if current in seen:
            raise SpkError(f"bucket {bucket}: cycle at record {current}")
        seen.add(current)
        chain_length += 1
        rlo, rhi, next_index, program_raw = struct.unpack_from(
            "<4I", raw, layout["record_offset"] + current * RECORD_SIZE)
        if (rlo, rhi) == (lo, hi):
            program = program_raw & 0x7FFFFFFF
            if program >= layout["programs"]:
                raise SpkError(f"record {current}: program {program} out of range")
            entry = layout["program_offset"] + program * PROGRAM_SIZE
            return {
                "bucket": bucket, "bucket_raw": bucket_raw,
                "bucket_zero_sentinel": sentinel, "chain_length": chain_length,
                "record_index": current,
                "record": {"lo32": f"0x{rlo:08x}", "hi32": f"0x{rhi:08x}",
                           "next_index": next_index,
                           "program_index_raw": f"0x{program_raw:08x}"},
                "program_index": program,
                "vs": describe(raw, layout, "VS", u32(raw, entry + 0x20)),
                "ps": describe(raw, layout, "PS", u32(raw, entry + 0x24)),
            }
        current = next_index if next_index else None
    return None


def parse_word(text: str) -> int:
    try:
        value = int(text, 0)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"not an integer: {text}") from exc
    if not 0 <= value <= 0xFFFFFFFF:
        raise argparse.ArgumentTypeError(f"outside u32 range: {text}")
    return value


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Offline SPK key -> program -> VS/PS lookup.")
    parser.add_argument("--spk", required=True, type=Path,
                        help="extracted root SPK CPU member")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--key-words", nargs="+", type=parse_word, metavar="U32",
                       help="explicitly ordered key words")
    group.add_argument("--key", nargs=2, type=parse_word, metavar=("LO32", "HI32"),
                       help="explicit 64-bit key")
    args = parser.parse_args(argv)

    try:
        raw = args.spk.read_bytes()
    except OSError as exc:
        fail(f"cannot read {args.spk}: {exc}")
        return 2
    try:
        layout = parse_layout(raw)
        if args.key_words is not None:
            words = args.key_words
            lo, hi = derive_key(words)
            source, word_list = "key-words", [f"0x{word:08x}" for word in words]
        else:
            lo, hi = args.key
            source, word_list = "key", None
        hit = lookup(raw, layout, lo, hi)
    except SpkError as exc:
        fail(str(exc))
        return 2

    result = {
        "tool": "inspect_title_spk",
        "spk": {"path": str(args.spk), "bytes": len(raw),
                "sha256": hashlib.sha256(raw).hexdigest()},
        "format": {"programs": layout["programs"], "vs": layout["vs_count"],
                   "ps": layout["ps_count"], "records": layout["record_count"],
                   "code_start": f"0x{layout['code_start']:x}",
                   "code_bytes": layout["code_bytes"]},
        "key": {"source": source, "words": word_list, "lo32": f"0x{lo:08x}",
                "hi32": f"0x{hi:08x}", "bucket": lo & 0xFFF},
        "hit": hit,
    }
    print(json.dumps(result, indent=2))
    if hit is None:
        fail("key not found")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
