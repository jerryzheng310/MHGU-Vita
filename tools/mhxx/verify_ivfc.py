#!/usr/bin/env python3
"""Read-only 3DS IVFC three-level full hash-tree verifier.

Scope (deliberately narrow, see SUPPORT_BOUNDARY):
  * IVFC signature "IVFC", Id == 0x10000, exactly three levels, block exponent
    within [EXP_MIN, EXP_MAX], non-zero level sizes, level1 logical offset == 0
    (the layout of the confirmed samples).  Anything else is unsupported.
  * Physical layout derived from the IVFC header alone:
        master_base = align(header_size, 32)
        level3_base = align(master_base + masterhash_size, 1 << L3.exp)
        level1_base = align(level3_base + L3.size, 1 << L1.exp)
        level2_base = level1_base + L2.logical_offset
    and the size relations must hold exactly, otherwise GeometryError reports
    the observed values instead of a relaxed guess.
  * Every block of every level is hashed (SHA-256, a short final block is
    zero-padded to the block size) and compared with the 32-byte entry of the
    parent hash table: L3 -> level2 table, L2 -> level1 table, L1 -> master.
  * Root anchor from the NCCH header (first 0x200 bytes): magic at 0x100,
    media unit = 512 << (whole byte at 0x18E, the content-unit exponent),
    RomFS offset at 0x1B0,
    size at 0x1B4, hash-region size at 0x1B8, declared SHA-256 at 0x1E0..0x200.
    The declared root is compared with SHA-256 over the image's first
    HashRegionSize * media_unit bytes.

Not done here: RomFS file/dir index, NCCH signature or key bytes, encrypted
NCCH payload vs plaintext image comparison, runtime behaviour.  All inputs are
opened read-only; the report records scope and unverified items.
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import struct
import sys
import time

DESCRIPTION = "Read-only 3DS IVFC 3-level full hash-tree verifier (confirmed 3DS layout only)."

MAGIC = b"IVFC"
IVFC_ID = 0x10000
LEVEL_COUNT = 3
EXP_MIN = 5
EXP_MAX = 20
HASH_LEN = 32
HEADER_SIZE_FIELD = 0x54
HEADER_SIZE_MIN = 0x3C
HEADER_SIZE_MAX = 0x200
HEADER_READ_LEN = 0x60
DEFAULT_CACHE_MAX = 64 * 1024 * 1024
CHUNK = 1 << 20
MISMATCH_SAMPLE_LIMIT = 16
MISMATCH_RETAIN_LIMIT = 4096
NCCH_HEADER_LEN = 0x200
NCCH_MAGIC_OFF = 0x100
NCCH_MAGIC = b"NCCH"
NCCH_CONTENT_SIZE_OFF = 0x104
NCCH_FLAGS_OFF = 0x18E
# The whole byte at 0x18E is the content-unit exponent, not a 2-bit field:
# 3dstool src/ncch.cpp:415 m_nMediaUnitSize = 1LL << (Flags[SizeType] + 9) with
# SizeType == 6 (src/ncch.h:57) inside u8 Flags[8] at 0x188 (src/ncch.h:25), and
# tools/mhxx/fix_inputs.py:167 unit = 512 << flags[6].
MEDIA_UNIT_EXP_MAX = 8
NCCH_ROMFS_OFFSET_OFF = 0x1B0
NCCH_ROMFS_SIZE_OFF = 0x1B4
NCCH_ROMFS_HASH_SIZE_OFF = 0x1B8
NCCH_ROOT_HASH_OFF = 0x1E0
MERKLE_LEAF_BLOCK = 256

SAMPLE_PACK_ROOT = "/root/MHGU-Vita/references/repacks/3ds_pack"
BASELINE_ROOT = "/root/MHGU-Vita/references/derived/3ds-baseline"

SUPPORT_BOUNDARY = {
    "signature": "IVFC",
    "id": "0x10000",
    "levels": LEVEL_COUNT,
    "block_exponent_range": [EXP_MIN, EXP_MAX],
    "level_sizes": "non-zero",
    "level1_logical_offset": 0,
    "anything_else": "explicit unsupported, never guessed",
}

SCOPE = (
    "Read-only IVFC level1/level2/level3 full block hash verification "
    "(every block, zero-padded final block) plus the NCCH RomFS root anchor "
    "SHA-256 over the declared hash region."
)

NOT_VERIFIED = [
    "RomFS file/dir index and file contents (only the IVFC hash tree is verified)",
    "NCCH RSA-2048 signature and any key bytes (header fields only)",
    "encrypted NCCH payload vs plaintext image comparison",
    "runtime / in-game behaviour (static file analysis only)",
    "NCSD, ExeFS, logo and plain regions",
]


class Unsupported(Exception):
    """Input layout is outside the supported, confirmed 3DS layout."""


class GeometryError(Exception):
    """Header geometry or size relations do not hold; observed values are reported."""


class TruncatedInput(Exception):
    """The file ended earlier than the declared layout requires."""


def align_up(value: int, alignment: int) -> int:
    return (value + alignment - 1) // alignment * alignment


def blocks_of(size: int, block_size: int) -> int:
    return (size + block_size - 1) // block_size


def read_at(path: str, offset: int, size: int) -> bytes:
    with open(path, "rb") as handle:
        handle.seek(offset)
        buf = handle.read(size)
    if len(buf) != size:
        raise TruncatedInput(f"read_at({path}, {offset:#x}, {size:#x}) returned {len(buf)} bytes")
    return buf


def sha256_prefix(path: str, size: int) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        left = size
        while left:
            piece = handle.read(min(CHUNK, left))
            if not piece:
                break
            digest.update(piece)
            left -= len(piece)
    if left:
        raise TruncatedInput(f"{path}: prefix of {size:#x} bytes is not available")
    return digest.hexdigest()


def merkle_sha256_block(path: str, size: int, leaf: int = MERKLE_LEAF_BLOCK) -> str:
    """Diagnostic only: SHA-256 Merkle root over `leaf`-sized zero-padded blocks."""
    nodes: list[bytes] = []
    with open(path, "rb") as handle:
        left = size
        while left:
            piece = handle.read(min(leaf, left))
            if not piece:
                break
            left -= len(piece)
            nodes.append(hashlib.sha256(piece.ljust(leaf, b"\0")).digest())
    while len(nodes) > 1:
        if len(nodes) % 2:
            nodes.append(b"\0" * HASH_LEN)
        nodes = [hashlib.sha256(nodes[i] + nodes[i + 1]).digest() for i in range(0, len(nodes), 2)]
    return nodes[0].hex() if nodes else ""


def parent_table_reader(path: str, offset: int, size: int, cache_max: int):
    """Return (entry_callable, info) for a parent level's 32-byte hash entries."""
    if size % HASH_LEN:
        raise GeometryError(f"parent table at {offset:#x} has size {size:#x}, not a multiple of 32")
    if size > cache_max:
        def entry(index: int) -> bytes:
            return read_at(path, offset + index * HASH_LEN, HASH_LEN)
        info = {"cached_bytes": 0, "uncached_entry_reads": True}
        return entry, info
    table = read_at(path, offset, size)
    if len(table) != size:
        raise TruncatedInput(f"parent table [{offset:#x}, {offset + size:#x}) truncated in {path}")

    def entry(index: int) -> bytes:
        return table[index * HASH_LEN:(index + 1) * HASH_LEN]
    info = {"cached_bytes": size, "uncached_entry_reads": False}
    return entry, info


def consume(handle, digest, offset: int, size: int, path: str) -> int:
    """Read `size` bytes once, folding them into the whole-file SHA-256."""
    left = size
    while left:
        piece = handle.read(min(CHUNK, left))
        if not piece:
            raise TruncatedInput(f"{path}: expected {size:#x} bytes at {offset:#x}, file ended")
        digest.update(piece)
        left -= len(piece)
    return offset + size


def verify_level(handle, digest, path: str, level: dict, parent_entry, parent_info: dict,
                 physical_offset: int) -> dict:
    """Hash every block of one level and compare it against the parent table."""
    block_size = level["block_size"]
    size = level["size"]
    total = blocks_of(size, block_size)
    mismatches: list[dict] = []
    mismatch_count = 0
    for index in range(total):
        want = min(block_size, size - index * block_size)
        data = b""
        left = want
        while left:
            piece = handle.read(min(CHUNK, left))
            if not piece:
                break
            digest.update(piece)
            left -= len(piece)
            data += piece
        if len(data) != want:
            raise TruncatedInput(f"{path}: level{level['level']} block {index} at "
                                 f"{physical_offset + index * block_size:#x} is truncated")
        zero_padded = want < block_size
        if zero_padded:
            data = data.ljust(block_size, b"\0")
        actual = hashlib.sha256(data).digest()
        expected = parent_entry(index)
        if actual != expected:
            mismatch_count += 1
        if actual != expected and len(mismatches) < MISMATCH_RETAIN_LIMIT:
            mismatches.append({
                "block": index,
                "block_physical_offset": physical_offset + index * block_size,
                "block_bytes_in_file": want,
                "zero_padded": zero_padded,
                "expected_parent_sha256": expected.hex(),
                "actual_sha256": actual.hex(),
            })
    return {
        "level": level["level"],
        "logical_offset": level["logical_offset"],
        "physical_offset": physical_offset,
        "size": size,
        "block_size": block_size,
        "block_exponent": level["block_log2"],
        "parent_table": {"level": {3: 2, 2: 1, 1: "master(header)"}[level["level"]],
                         "size": parent_info["table_size"],
                         "physical_offset": parent_info["table_offset"], **parent_info},
        "total_blocks": total,
        "blocks_checked": total,
        "blocks_mismatched": mismatch_count,
        "mismatch_samples": mismatches[:MISMATCH_SAMPLE_LIMIT],
        "mismatch_sample_limit": MISMATCH_SAMPLE_LIMIT,
        "mismatch_retain_limit": MISMATCH_RETAIN_LIMIT,
        "level_pass": mismatch_count == 0,
    }


def parse_ivfc_header(head: bytes, file_size: int) -> dict:
    """Parse and validate the IVFC header; raise Unsupported outside the layout."""
    if head[:4] != MAGIC:
        raise Unsupported(f"IVFC signature missing: got {head[:4]!r}")
    ivfc_id = struct.unpack_from("<I", head, 4)[0]
    if ivfc_id != IVFC_ID:
        raise Unsupported(f"IVFC Id {ivfc_id:#x} != {IVFC_ID:#x}")
    masterhash_size = struct.unpack_from("<I", head, 8)[0]
    if masterhash_size == 0 or masterhash_size % HASH_LEN:
        raise Unsupported(f"master hash size {masterhash_size:#x} is zero or not a multiple of 32")
    levels = []
    for i in range(LEVEL_COUNT):
        logical, size, block_log2, reserved = struct.unpack_from("<QQII", head, 0x0C + i * 24)
        levels.append({"level": i + 1, "logical_offset": logical, "size": size,
                       "block_log2": block_log2, "reserved": reserved})
    if levels[0]["logical_offset"] != 0:
        raise Unsupported(f"level1 logical offset {levels[0]['logical_offset']:#x} != 0 (unhandled layout)")
    for level in levels:
        if not EXP_MIN <= level["block_log2"] <= EXP_MAX:
            raise Unsupported(f"level{level['level']} block exponent {level['block_log2']} "
                              f"outside [{EXP_MIN}, {EXP_MAX}]")
        if level["size"] == 0:
            raise Unsupported(f"level{level['level']} size is zero")
        level["block_size"] = 1 << level["block_log2"]
    header_size = struct.unpack_from("<I", head, HEADER_SIZE_FIELD)[0]
    if not HEADER_SIZE_MIN <= header_size <= HEADER_SIZE_MAX:
        raise Unsupported(f"header size {header_size:#x} outside "
                          f"[{HEADER_SIZE_MIN:#x}, {HEADER_SIZE_MAX:#x}]")
    master_base = align_up(header_size, HASH_LEN)
    if master_base + masterhash_size > file_size:
        raise Unsupported(f"master hash table [{master_base:#x}, {master_base + masterhash_size:#x}) "
                          f"exceeds file size {file_size:#x}")
    return {"ivfc_id": ivfc_id, "masterhash_size": masterhash_size, "levels": levels,
            "header_size": header_size, "master_base": master_base,
            "reserved_header_word": struct.unpack_from("<I", head, 0x58)[0]}


def derive_geometry(header: dict, file_size: int) -> dict:
    """Derive physical bases and assert every relation the layout implies."""
    levels = header["levels"]
    level1, level2, level3 = levels[0], levels[1], levels[2]
    master_base = header["master_base"]
    masterhash_size = header["masterhash_size"]
    level3_base = align_up(master_base + masterhash_size, level3["block_size"])
    level1_base = align_up(level3_base + level3["size"], level1["block_size"])
    level2_base = level1_base + level2["logical_offset"]
    checks = []

    def check(name: str, observed: int, required: int) -> None:
        passed = observed == required
        checks.append({"relation": name, "observed": observed, "required": required,
                       "pass": passed})
        if not passed:
            raise GeometryError(f"{name}: observed {observed:#x}, relation requires {required:#x}")

    check("level2.logical_offset == align(level1.size, 1<<L2.exp)",
          level2["logical_offset"], align_up(level1["size"], level2["block_size"]))
    check("level3.logical_offset == align(level2.logical_offset + level2.size, 1<<L3.exp)",
          level3["logical_offset"],
          align_up(level2["logical_offset"] + level2["size"], level3["block_size"]))
    check("masterhash_size == ceil(level1.size / L1.block) * 32",
          masterhash_size, blocks_of(level1["size"], level1["block_size"]) * HASH_LEN)
    check("level1.size == ceil(level2.size / L2.block) * 32",
          level1["size"], blocks_of(level2["size"], level2["block_size"]) * HASH_LEN)
    check("level2.size == ceil(level3.size / L3.block) * 32",
          level2["size"], blocks_of(level3["size"], level3["block_size"]) * HASH_LEN)
    check("level2.physical_offset == level1_base + align(level1.size, 1<<L2.exp)",
          level2_base, level1_base + align_up(level1["size"], level2["block_size"]))

    ranges = [("master", master_base, masterhash_size), ("level3", level3_base, level3["size"]),
              ("level1", level1_base, level1["size"]), ("level2", level2_base, level2["size"])]
    for name, offset, size in ranges:
        if offset + size > file_size:
            raise GeometryError(f"{name} physical range [{offset:#x}, {offset + size:#x}) "
                                f"exceeds file size {file_size:#x}")
    ordered = [(master_base, master_base + masterhash_size), (level3_base, level3_base + level3["size"]),
               (level1_base, level1_base + level1["size"]), (level2_base, level2_base + level2["size"])]
    for i in range(1, len(ordered)):
        if ordered[i][0] < ordered[i - 1][1]:
            raise GeometryError(f"physical ranges overlap: {ordered[i - 1]} and {ordered[i]}")

    return {"master_base": master_base, "level1_base": level1_base,
            "level2_base": level2_base, "level3_base": level3_base,
            "file_size": file_size,
            "layout_rule": ("master_base=align(header_size,32); "
                            "level3_base=align(master_base+masterhash_size,1<<L3.exp); "
                            "level1_base=align(level3_base+L3.size,1<<L1.exp); "
                            "level2_base=level1_base+L2.logical_offset"),
            "alignment_note": ("the sample uses block exponent 12 for all three levels, so the "
                               "per-level alignment choices coincide and are not distinguishable "
                               "by this sample"),
            "relation_checks": checks,
            "ranges_within_file_and_non_overlapping": True}


def verify_tree(image: str, file_size: int, header: dict, geometry: dict,
                cache_max: int = DEFAULT_CACHE_MAX) -> dict:
    """Hash every block of every level in one sequential pass over the image."""
    levels = {level["level"]: level for level in header["levels"]}
    tables = {
        3: (geometry["level2_base"], levels[2]["size"], 2),
        2: (geometry["level1_base"], levels[1]["size"], 1),
        1: (geometry["master_base"], header["masterhash_size"], "master(header)"),
    }
    readers = {}
    for level_no, (offset, size, parent_level) in tables.items():
        entry, info = parent_table_reader(image, offset, size, cache_max)
        info["table_offset"] = offset
        info["table_size"] = size
        info["parent_of"] = level_no
        info["parent_level"] = parent_level
        readers[level_no] = (entry, info)

    regions = [
        ("header_and_master", 0, geometry["level3_base"], None),
        ("level3", geometry["level3_base"], levels[3]["size"], 3),
        ("gap_level3_to_level1", geometry["level3_base"] + levels[3]["size"],
         geometry["level1_base"] - (geometry["level3_base"] + levels[3]["size"]), None),
        ("level1", geometry["level1_base"], levels[1]["size"], 1),
        ("gap_level1_to_level2", geometry["level1_base"] + levels[1]["size"],
         geometry["level2_base"] - (geometry["level1_base"] + levels[1]["size"]), None),
        ("level2", geometry["level2_base"], levels[2]["size"], 2),
    ]
    per_level = []
    regions_visited = []
    started = time.time()
    digest = hashlib.sha256()
    with open(image, "rb") as handle:
        pos = 0
        for name, offset, size, level_no in regions:
            if size < 0:
                raise GeometryError(f"{name} has negative size at {offset:#x}")
            if offset != pos:
                raise GeometryError(f"sequential reader at {pos:#x} but {name} starts at {offset:#x}")
            if level_no is None:
                pos = consume(handle, digest, offset, size, image)
            else:
                entry, info = readers[level_no]
                record = verify_level(handle, digest, image, levels[level_no], entry, info, offset)
                per_level.append(record)
                pos = offset + size
            regions_visited.append({"region": name, "offset": offset, "bytes": size})
        tail = 0
        while True:
            piece = handle.read(CHUNK)
            if not piece:
                break
            digest.update(piece)
            pos += len(piece)
            tail += len(piece)
    if pos != file_size:
        raise TruncatedInput(f"visited {pos:#x} bytes of {file_size:#x}")
    per_level.sort(key=lambda item: item["level"])
    return {
        "levels": per_level,
        "tree_pass": all(item["level_pass"] for item in per_level),
        "blocks_total": sum(item["total_blocks"] for item in per_level),
        "blocks_checked": sum(item["blocks_checked"] for item in per_level),
        "blocks_mismatched": sum(item["blocks_mismatched"] for item in per_level),
        "image_sha256_whole_file": digest.hexdigest(),
        "bytes_read_sequentially": pos,
        "tail_padding_bytes": tail,
        "physical_region_order": regions_visited,
        "read_passes_over_image": 1,
        "seconds": round(time.time() - started, 3),
    }


def verify_root_anchor(image: str, image_size: int, ncch: str) -> dict:
    """NCCH RomFS root anchor: declared SHA-256 vs the image hash-region SHA-256."""
    with open(ncch, "rb") as handle:
        head = handle.read(NCCH_HEADER_LEN)
    if len(head) != NCCH_HEADER_LEN:
        raise TruncatedInput(f"{ncch}: NCCH header is {len(head)} bytes, expected {NCCH_HEADER_LEN}")
    out = {
        "ncch_path": ncch,
        "ncch_file_size": os.path.getsize(ncch),
        "ncch_header_sha256_first_0x200": hashlib.sha256(head).hexdigest(),
        "magic_at_0x100": head[NCCH_MAGIC_OFF:NCCH_MAGIC_OFF + 4].decode("latin-1"),
        "ncch_content_size_units_at_0x104": struct.unpack_from("<I", head, NCCH_CONTENT_SIZE_OFF)[0],
        "flags_byte_at_0x18E": head[NCCH_FLAGS_OFF],
        "romfs_offset_units_at_0x1B0": struct.unpack_from("<I", head, NCCH_ROMFS_OFFSET_OFF)[0],
        "romfs_size_units_at_0x1B4": struct.unpack_from("<I", head, NCCH_ROMFS_SIZE_OFF)[0],
        "romfs_hash_region_units_at_0x1B8": struct.unpack_from("<I", head, NCCH_ROMFS_HASH_SIZE_OFF)[0],
        "declared_root_sha256_at_0x1E0": head[NCCH_ROOT_HASH_OFF:NCCH_ROOT_HASH_OFF + HASH_LEN].hex(),
        "root_hash_method": "sha256(image[0 : HashRegionSize * media_unit])",
        "media_unit_rule": ("media_unit = 512 << (whole byte at 0x18E); that byte is the "
                            "content-unit exponent, not a bitfield (no >>6 masking)"),
        "media_unit_exponent_max": MEDIA_UNIT_EXP_MAX,
        "encrypted_payload_compared": False,
        "signature_verified": False,
    }
    if out["magic_at_0x100"] != NCCH_MAGIC.decode():
        out["root_pass"] = False
        out["failure"] = (f"NCCH magic at {NCCH_MAGIC_OFF:#x} is {out['magic_at_0x100']!r}, "
                          f"expected {NCCH_MAGIC.decode()!r}")
        return out
    exponent = out["flags_byte_at_0x18E"]
    if exponent > MEDIA_UNIT_EXP_MAX:
        raise Unsupported(f"NCCH content-unit exponent {exponent} at {NCCH_FLAGS_OFF:#x} exceeds "
                          f"the supported maximum {MEDIA_UNIT_EXP_MAX}")
    unit = 512 << exponent
    out["media_unit_exponent"] = exponent
    out["media_unit"] = unit
    declared_bytes = out["romfs_size_units_at_0x1B4"] * unit
    out["declared_romfs_partition_bytes"] = declared_bytes
    out["declared_romfs_partition_offset_bytes"] = out["romfs_offset_units_at_0x1B0"] * unit
    out["image_size_matches_declared_partition"] = declared_bytes == image_size
    region = out["romfs_hash_region_units_at_0x1B8"] * unit
    out["hash_region_bytes"] = region
    if region == 0 or region > image_size:
        out["root_pass"] = False
        out["failure"] = f"hash region {region:#x} is invalid for image size {image_size:#x}"
        return out
    computed = sha256_prefix(image, region)
    out["computed_root_sha256"] = computed
    out["root_pass"] = computed == out["declared_root_sha256_at_0x1E0"]
    if not out["root_pass"]:
        out["fallback_merkle_sha256_256block"] = merkle_sha256_block(image, region)
        out["fallback_is_pass_criterion"] = False  # diagnostic only, never relaxes root_pass
        out["failure"] = (f"computed root {computed} != declared "
                          f"{out['declared_root_sha256_at_0x1E0']}")
    if not out["image_size_matches_declared_partition"]:
        out["root_pass"] = False
        out["failure"] = (f"image size {image_size:#x} != declared RomFS partition "
                          f"{declared_bytes:#x}")
    return out


def verify_target(label: str, image: str, ncch: str, cache_max: int = DEFAULT_CACHE_MAX) -> dict:
    image_size = os.path.getsize(image)
    record = {"label": label, "image_path": image, "image_size": image_size,
              "ncch_path": ncch, "status": "failed", "tree_pass": False,
              "root_pass": False, "overall_pass": False}
    started = time.time()
    try:
        head = read_at(image, 0, HEADER_READ_LEN)
        header = parse_ivfc_header(head, image_size)
        geometry = derive_geometry(header, image_size)
        record["ivfc_header"] = header
        record["geometry"] = geometry
        record.update(verify_tree(image, image_size, header, geometry, cache_max))
        record["root_anchor"] = verify_root_anchor(image, image_size, ncch)
        record["root_pass"] = bool(record["root_anchor"].get("root_pass"))
        record["overall_pass"] = bool(record["tree_pass"] and record["root_pass"])
        record["status"] = "pass" if record["overall_pass"] else "failed"
    except Unsupported as exc:
        record["status"] = "unsupported"
        record["failure"] = str(exc)
    except GeometryError as exc:
        record["status"] = "geometry_mismatch"
        record["failure"] = str(exc)
    except TruncatedInput as exc:
        record["status"] = "truncated"
        record["failure"] = str(exc)
    record["seconds"] = round(time.time() - started, 3)
    return record


def default_targets(sample_root: str, baseline_root: str) -> list:
    return [
        ("main", os.path.join(sample_root, "decrypted", "romfs.bin"),
         os.path.join(baseline_root, "content0.cxi")),
        ("manual", os.path.join(sample_root, "decrypted", "manual_romfs.bin"),
         os.path.join(baseline_root, "content1.cfa")),
    ]


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=DESCRIPTION)
    parser.add_argument("--image", help="plaintext IVFC/RomFS image (read-only)")
    parser.add_argument("--ncch", help="NCCH (.cxi/.cfa) providing the RomFS root anchor")
    parser.add_argument("--out", help="report path; must differ from every input")
    parser.add_argument("--label", default="single")
    parser.add_argument("--sample-pack-root", default=SAMPLE_PACK_ROOT,
                        help="root holding decrypted/romfs.bin and decrypted/manual_romfs.bin")
    parser.add_argument("--baseline-root", default=BASELINE_ROOT,
                        help="root holding content0.cxi and content1.cfa")
    parser.add_argument("--targets", default="main,manual", help="comma separated batch targets")
    parser.add_argument("--cache-max", type=int, default=DEFAULT_CACHE_MAX,
                        help="max bytes cached for a parent hash table (default 64MiB)")
    parser.add_argument("--indent", type=int, default=2)
    return parser


def resolve_targets(args) -> list:
    if args.image or args.ncch:
        if not (args.image and args.ncch):
            raise SystemExit("error: --image and --ncch must be given together")
        return [(args.label, args.image, args.ncch)]
    wanted = {x.strip() for x in args.targets.split(",") if x.strip()}
    known = {name: (image, ncch) for name, image, ncch in
             default_targets(args.sample_pack_root, args.baseline_root)}
    unknown = wanted - set(known)
    if unknown:
        raise SystemExit(f"error: unknown targets {','.join(sorted(unknown))}")
    return [(name, known[name][0], known[name][1]) for name in known if name in wanted]


def main(argv=None) -> int:
    args = build_parser().parse_args(argv)
    targets = resolve_targets(args)
    inputs = [path for _, image, ncch in targets for path in (image, ncch)]
    for path in inputs:
        if not os.path.isfile(path):
            print(f"error: input not found: {path}", file=sys.stderr)
            return 2
    if not args.out:
        print("error: --out is required", file=sys.stderr)
        return 2
    out_abs = os.path.abspath(args.out)
    for path in inputs:
        if os.path.abspath(path) == out_abs:
            print(f"error: --out {args.out} is also an input file", file=sys.stderr)
            return 2

    report = {
        "tool": "verify_ivfc.py",
        "schema_version": 1,
        "generated_utc": dt.datetime.now(dt.UTC).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "mode": "read-only static verification",
        "scope": SCOPE,
        "support_boundary": SUPPORT_BOUNDARY,
        "not_verified": NOT_VERIFIED,
        "inputs": [{"label": name, "image": image, "image_size": os.path.getsize(image),
                    "ncch": ncch, "ncch_size": os.path.getsize(ncch)}
                   for name, image, ncch in targets],
        "targets": [],
    }
    for name, image, ncch in targets:
        record = verify_target(name, image, ncch, args.cache_max)
        report["targets"].append(record)
        print(f"{name}: status={record['status']} tree_pass={record['tree_pass']} "
              f"root_pass={record['root_pass']} blocks={record.get('blocks_total')} "
              f"checked={record.get('blocks_checked')} mismatched={record.get('blocks_mismatched')}")
    report["overall_pass"] = bool(report["targets"]) and all(t["overall_pass"] for t in report["targets"])
    report["image_sha256_by_label"] = {t["label"]: t.get("image_sha256_whole_file")
                                       for t in report["targets"]}
    report["ncch_header_sha256_by_label"] = {t["label"]: t.get("root_anchor", {}).get(
        "ncch_header_sha256_first_0x200") for t in report["targets"]}

    with open(out_abs, "w") as handle:
        json.dump(report, handle, indent=args.indent, sort_keys=False)
        handle.write("\n")
    print(f"report: {out_abs} overall_pass={report['overall_pass']}")
    return 0 if report["overall_pass"] else 1


if __name__ == "__main__":
    sys.exit(main())
