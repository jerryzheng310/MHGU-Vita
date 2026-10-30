#!/usr/bin/env python3
"""Synthetic unit tests for verify_ivfc.py (stdlib unittest, no real images).

The builder below derives the IVFC layout independently of the tool so that the
verifier is checked against an outside construction: header at 0x00, master
hash table at align(header_size, 32), then level3 data, level1 table, level2
table, each level aligned to its own block size.  A synthetic 0x200-byte NCCH
header carries the RomFS offset/size/hash-region fields and the declared root.
"""

from __future__ import annotations

import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest

import verify_ivfc as iv

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "verify_ivfc.py")
HEADER_SIZE = 0x5C


def ceil_div(a: int, b: int) -> int:
    return (a + b - 1) // b


def rnd(value: int, align: int) -> int:
    return ceil_div(value, align) * align


def build_image(payload: bytes, exp: int = 5, header_size: int = HEADER_SIZE,
                tail_to: int = 512) -> tuple[bytes, dict]:
    """Return (image_bytes, meta) for a correct three-level IVFC image."""
    block = 1 << exp
    l3_size = len(payload)
    l2_size = ceil_div(l3_size, block) * 32
    l1_size = ceil_div(l2_size, block) * 32
    master_size = ceil_div(l1_size, block) * 32
    master_base = rnd(header_size, 32)
    level3_base = rnd(master_base + master_size, block)
    l2_logical = rnd(l1_size, block)
    l3_logical = rnd(l2_logical + l2_size, block)
    level1_base = rnd(level3_base + l3_size, block)
    level2_base = level1_base + l2_logical
    size = rnd(level2_base + l2_size, tail_to)

    def table(child: bytes) -> bytes:
        out = bytearray()
        for i in range(ceil_div(len(child), block)):
            chunk = child[i * block:(i + 1) * block].ljust(block, b"\0")
            out += sha(chunk)
        return bytes(out)

    l2_table = table(payload)
    l1_table = table(l2_table)
    master_table = table(l1_table)
    image = bytearray(size)
    struct.pack_into("<4sIII", image, 0, b"IVFC", 0x10000, len(master_table), 0)
    for i, (logical, data) in enumerate(((0, l1_table), (l2_logical, l2_table), (l3_logical, payload))):
        struct.pack_into("<QQII", image, 0x0C + i * 24, logical, len(data), exp, 0)
    struct.pack_into("<II", image, 0x54, header_size, 0)
    image[master_base:master_base + len(master_table)] = master_table
    image[level3_base:level3_base + l3_size] = payload
    image[level1_base:level1_base + len(l1_table)] = l1_table
    image[level2_base:level2_base + len(l2_table)] = l2_table
    meta = {"exp": exp, "block": block, "master_base": master_base,
            "master_size": len(master_table), "level3_base": level3_base,
            "level1_base": level1_base, "level2_base": level2_base,
            "l3_size": l3_size, "l2_size": len(l2_table), "l1_size": len(l1_table),
            "l3_blocks": ceil_div(l3_size, block), "l2_blocks": ceil_div(len(l2_table), block),
            "l1_blocks": ceil_div(len(l1_table), block), "size": size}
    return bytes(image), meta


def sha(data: bytes) -> bytes:
    import hashlib
    return hashlib.sha256(data).digest()


# Independent content-unit table: the byte at NCCH 0x18E is the exponent of the
# media unit (512 << exponent).  Tests assert against these literals instead of
# reusing the function under test.
UNIT_BY_EXP = {0: 512, 1: 1024, 2: 2048, 3: 4096, 8: 131072}


def build_ncch(image: bytes, exp6: int = 0, hash_units: int = 1, romfs_offset_units: int = 3,
               declared_root: bytes | None = None, size_units: int | None = None,
               magic: bytes = b"NCCH") -> bytes:
    """Synthesize a 0x200-byte NCCH header; exp6 is written raw at 0x18E."""
    unit = 512 << exp6
    region = hash_units * unit
    root = declared_root if declared_root is not None else sha(image[:region])
    units = size_units if size_units is not None else len(image) // unit
    head = bytearray(0x200)
    head[0x100:0x104] = magic
    struct.pack_into("<I", head, 0x104, len(head) // 512)
    head[0x18E] = exp6
    struct.pack_into("<III", head, 0x1B0, romfs_offset_units, units, hash_units)
    head[0x1E0:0x200] = root
    return bytes(head)


class Case(unittest.TestCase):
    """Base class: builds one passing synthetic image/NCCH pair in a temp dir."""

    payload = bytes(range(256)) * 2 + b"\xff"  # 513 bytes: final L3 block is short

    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.dir = self._tmp.name
        self.image_bytes, self.meta = build_image(self.payload)
        self.ncch_bytes = build_ncch(self.image_bytes)

    def write(self, image: bytes | None = None, ncch: bytes | None = None) -> tuple[str, str]:
        image_path = os.path.join(self.dir, "image.bin")
        ncch_path = os.path.join(self.dir, "ncch.bin")
        with open(image_path, "wb") as handle:
            handle.write(self.image_bytes if image is None else image)
        with open(ncch_path, "wb") as handle:
            handle.write(self.ncch_bytes if ncch is None else ncch)
        return image_path, ncch_path

    def padded_to(self, multiple: int) -> bytes:
        """The verified image, zero-padded up to a multiple of `multiple`."""
        size = rnd(len(self.image_bytes), multiple)
        return self.image_bytes + b"\0" * (size - len(self.image_bytes))

    def run_case(self, image: bytes | None = None, ncch: bytes | None = None) -> dict:
        image_path, ncch_path = self.write(image, ncch)
        return iv.verify_target("synthetic", image_path, ncch_path)

    def levels(self, record: dict) -> dict:
        return {item["level"]: item for item in record.get("levels", [])}

    def corrupt(self, offset: int, payload: bytes | None = None) -> bytes:
        data = bytearray(self.image_bytes if payload is None else payload)
        data[offset] ^= 0x01
        return bytes(data)


class TestHappyPath(Case):
    def test_full_tree_and_root_pass(self) -> None:
        record = self.run_case()
        self.assertEqual(record["status"], "pass", record.get("failure"))
        self.assertTrue(record["tree_pass"])
        self.assertTrue(record["root_pass"])
        self.assertTrue(record["overall_pass"])
        levels = self.levels(record)
        self.assertEqual(sorted(levels), [1, 2, 3])
        for number, expected in ((1, self.meta["l1_blocks"]), (2, self.meta["l2_blocks"]),
                                 (3, self.meta["l3_blocks"])):
            self.assertEqual(levels[number]["total_blocks"], expected)
            self.assertEqual(levels[number]["blocks_checked"], expected)
            self.assertEqual(levels[number]["blocks_mismatched"], 0)
        self.assertEqual(levels[3]["physical_offset"], self.meta["level3_base"])
        self.assertEqual(levels[1]["physical_offset"], self.meta["level1_base"])
        self.assertEqual(levels[2]["physical_offset"], self.meta["level2_base"])
        self.assertEqual(record["blocks_mismatched"], 0)
        self.assertEqual(record["read_passes_over_image"], 1)
        self.assertEqual(record["bytes_read_sequentially"], self.meta["size"])

    def test_whole_file_sha_is_recomputed(self) -> None:
        import hashlib
        record = self.run_case()
        self.assertEqual(record["image_sha256_whole_file"], hashlib.sha256(self.image_bytes).hexdigest())
        self.assertEqual(record["root_anchor"]["ncch_header_sha256_first_0x200"],
                         hashlib.sha256(self.ncch_bytes).hexdigest())

    def test_final_short_block_is_zero_padded(self) -> None:
        # 513 bytes of level3 data with 32-byte blocks: last block holds 1 byte + 31 zeros.
        self.assertEqual(self.meta["l3_size"] % self.meta["block"], 1)
        record = self.run_case()
        self.assertTrue(record["tree_pass"], "padded final block must hash correctly")
        last = self.meta["l3_blocks"] - 1
        broken = self.corrupt(self.meta["level3_base"] + last * self.meta["block"])
        record = self.run_case(image=broken)
        level3 = self.levels(record)[3]
        self.assertEqual(level3["blocks_mismatched"], 1)
        self.assertEqual(level3["mismatch_samples"][0]["block"], last)
        self.assertTrue(level3["mismatch_samples"][0]["zero_padded"])


class TestCorruption(Case):
    def test_level3_data_corruption_is_localized(self) -> None:
        block = 3
        record = self.run_case(image=self.corrupt(self.meta["level3_base"] + block * self.meta["block"]))
        levels = self.levels(record)
        self.assertFalse(record["tree_pass"])
        self.assertEqual(levels[3]["blocks_mismatched"], 1)
        self.assertEqual(levels[3]["mismatch_samples"][0]["block"], block)
        self.assertEqual(levels[2]["blocks_mismatched"], 0)
        self.assertEqual(levels[1]["blocks_mismatched"], 0)
        self.assertTrue(record["root_pass"], "root anchor covers only the master region")
        self.assertFalse(record["overall_pass"])
        self.assertEqual(record["status"], "failed")

    def test_parent_hash_corruption_breaks_child_and_own_parent(self) -> None:
        # A byte of the level2 table is (a) the parent entry of a level3 block and
        # (b) payload that one level2 block hashes into the level1 table.
        offset = self.meta["level2_base"] + 4 * self.meta["block"] + 7
        record = self.run_case(image=self.corrupt(offset))
        levels = self.levels(record)
        self.assertEqual(levels[3]["mismatch_samples"][0]["block"], 4)
        self.assertEqual(levels[2]["mismatch_samples"][0]["block"], 4)
        self.assertEqual(levels[1]["blocks_mismatched"], 0)
        self.assertFalse(record["overall_pass"])

    def test_master_hash_anchor_corruption_detected(self) -> None:
        record = self.run_case(image=self.corrupt(self.meta["master_base"] + 32))
        levels = self.levels(record)
        self.assertEqual(levels[1]["blocks_mismatched"], 1)
        self.assertEqual(levels[1]["mismatch_samples"][0]["block"], 1)
        self.assertEqual(levels[2]["blocks_mismatched"], 0)
        self.assertFalse(record["tree_pass"])
        self.assertFalse(record["overall_pass"])
        # The declared NCCH root covers the hash region that contains the master
        # table, so a corrupted master entry must also break the root anchor.
        self.assertFalse(record["root_pass"])

    def test_mismatch_samples_are_capped(self) -> None:
        image = bytearray(self.meta["size"])
        image[:0x60] = self.image_bytes[:0x60]  # keep the header, wipe all hash data
        record = self.run_case(image=bytes(image))
        levels = self.levels(record)
        self.assertEqual(record["status"], "failed")
        for number in (1, 2, 3):
            self.assertLessEqual(len(levels[number]["mismatch_samples"]), 16)
            self.assertEqual(levels[number]["blocks_mismatched"], levels[number]["total_blocks"])
        self.assertFalse(record["overall_pass"])


class TestRootAnchor(Case):
    def test_independent_tree_pass_but_root_mismatch_fails(self) -> None:
        bad = bytearray(self.ncch_bytes)
        bad[0x1E0] ^= 0xFF
        record = self.run_case(ncch=bytes(bad))
        self.assertTrue(record["tree_pass"])
        self.assertFalse(record["root_pass"])
        self.assertFalse(record["overall_pass"])
        self.assertIn("computed root", record["root_anchor"]["failure"])

    def test_declared_partition_size_mismatch_fails(self) -> None:
        ncch = build_ncch(self.image_bytes, size_units=len(self.image_bytes) // 512 - 1)
        record = self.run_case(ncch=ncch)
        self.assertTrue(record["tree_pass"])
        self.assertFalse(record["root_pass"])
        self.assertFalse(record["overall_pass"])
        self.assertIn("declared RomFS partition", record["root_anchor"]["failure"])

    def test_bad_ncch_magic_fails_root(self) -> None:
        record = self.run_case(ncch=build_ncch(self.image_bytes, magic=b"NCXD"))
        self.assertTrue(record["tree_pass"])
        self.assertFalse(record["root_pass"])
        self.assertIn("magic", record["root_anchor"]["failure"])

    def test_media_unit_exponent_one_is_1024(self) -> None:
        image = self.padded_to(1024)
        ncch = build_ncch(image, exp6=1, hash_units=1, size_units=len(image) // 1024)
        self.assertEqual(ncch[0x18E], 1)  # fixture writes the raw exponent byte
        record = self.run_case(image=image, ncch=ncch)
        anchor = record["root_anchor"]
        self.assertEqual(anchor["media_unit_exponent"], 1)
        self.assertEqual(anchor["media_unit"], UNIT_BY_EXP[1])
        self.assertEqual(anchor["media_unit"], 1024)
        self.assertEqual(anchor["hash_region_bytes"], 1024)
        self.assertEqual(anchor["declared_romfs_partition_bytes"], len(image))
        self.assertTrue(record["root_pass"], anchor.get("failure"))
        self.assertTrue(record["tree_pass"])
        self.assertTrue(record["overall_pass"])

    def test_media_unit_exponent_two_is_2048(self) -> None:
        image = self.padded_to(2048)
        ncch = build_ncch(image, exp6=2, hash_units=1, size_units=len(image) // 2048)
        self.assertEqual(ncch[0x18E], 2)
        record = self.run_case(image=image, ncch=ncch)
        anchor = record["root_anchor"]
        self.assertEqual(anchor["media_unit_exponent"], 2)
        self.assertEqual(anchor["media_unit"], UNIT_BY_EXP[2])
        self.assertEqual(anchor["media_unit"], 2048)
        self.assertEqual(anchor["hash_region_bytes"], 2048)
        self.assertEqual(anchor["declared_romfs_partition_bytes"], len(image))
        self.assertTrue(record["root_pass"], anchor.get("failure"))
        self.assertTrue(record["overall_pass"])

    def test_media_unit_exponent_boundary_eight_accepted(self) -> None:
        image = self.padded_to(131072)
        ncch = build_ncch(image, exp6=8, hash_units=1, size_units=len(image) // 131072)
        record = self.run_case(image=image, ncch=ncch)
        self.assertEqual(record["root_anchor"]["media_unit"], UNIT_BY_EXP[8])
        self.assertEqual(record["root_anchor"]["media_unit"], 131072)
        self.assertTrue(record["overall_pass"], record.get("failure"))

    def test_illegal_media_unit_exponents_are_unsupported(self) -> None:
        # A whole-byte exponent must not be silently masked to 2 bits: 0x40 would
        # have read as 0 under the old (flags >> 6) & 3 rule.
        for bad in (0x40, 0x80, 255):
            ncch = bytearray(self.ncch_bytes)
            ncch[0x18E] = bad
            record = self.run_case(ncch=bytes(ncch))
            self.assertEqual(record["status"], "unsupported", f"exponent {bad}")
            self.assertIn("content-unit exponent", record["failure"])
            self.assertFalse(record["root_pass"])
            self.assertFalse(record["overall_pass"])

    def test_reported_media_unit_rule_is_unmasked(self) -> None:
        anchor = self.run_case()["root_anchor"]
        self.assertIn("whole byte at 0x18E", anchor["media_unit_rule"])
        self.assertNotIn(">> 6", anchor["media_unit_rule"])
        self.assertEqual(anchor["media_unit_exponent_max"], 8)


class TestUnsupportedAndGeometry(Case):
    def test_block_exponent_out_of_range_is_unsupported(self) -> None:
        for exp in (4, 21, 25):
            image, _ = build_image(self.payload, exp=max(exp, 5))
            if exp < 5:
                image = bytearray(image)
                for i in range(3):
                    struct.pack_into("<I", image, 0x0C + i * 24 + 16, exp)
                image = bytes(image)
            record = self.run_case(image=image)
            self.assertEqual(record["status"], "unsupported", f"exp={exp}")
            self.assertIn("block exponent", record["failure"])
            self.assertFalse(record["overall_pass"])

    def test_wrong_ivfc_id_is_unsupported(self) -> None:
        image = bytearray(self.image_bytes)
        struct.pack_into("<I", image, 4, 0x20000)
        record = self.run_case(image=bytes(image))
        self.assertEqual(record["status"], "unsupported")
        self.assertIn("Id", record["failure"])

    def test_zero_level_size_is_unsupported(self) -> None:
        image = bytearray(self.image_bytes)
        struct.pack_into("<Q", image, 0x0C + 2 * 24 + 8, 0)
        record = self.run_case(image=bytes(image))
        self.assertEqual(record["status"], "unsupported")
        self.assertIn("size is zero", record["failure"])

    def test_nonzero_level1_logical_offset_is_unsupported(self) -> None:
        image = bytearray(self.image_bytes)
        struct.pack_into("<Q", image, 0x0C, self.meta["block"])
        record = self.run_case(image=bytes(image))
        self.assertEqual(record["status"], "unsupported")
        self.assertIn("level1 logical offset", record["failure"])

    def test_geometry_violation_reports_observed_relation(self) -> None:
        image = bytearray(self.image_bytes)
        struct.pack_into("<Q", image, 0x0C + 24, self.meta["block"] * 3)  # bogus level2 logical
        record = self.run_case(image=bytes(image))
        self.assertEqual(record["status"], "geometry_mismatch")
        self.assertIn("observed", record["failure"])
        self.assertFalse(record["overall_pass"])

    def test_truncated_image_is_not_guessed(self) -> None:
        # Cut inside the declared level2 range: the layout no longer fits the file.
        short = self.meta["level2_base"] + self.meta["l2_size"] - 1
        record = self.run_case(image=self.image_bytes[:short])
        self.assertFalse(record["overall_pass"])
        self.assertIn(record["status"], ("truncated", "geometry_mismatch"))
        self.assertIn("exceeds file size", record["failure"])
        # Losing only trailing padding keeps the tree intact but breaks the anchor.
        record = self.run_case(image=self.image_bytes[:-1])
        self.assertTrue(record["tree_pass"])
        self.assertFalse(record["overall_pass"])
        self.assertIn("declared RomFS partition", record["root_anchor"]["failure"])
        with open(os.path.join(self.dir, "short.bin"), "wb") as handle:
            handle.write(self.image_bytes[:0x40])
        with self.assertRaises(iv.TruncatedInput):
            iv.read_at(os.path.join(self.dir, "short.bin"), 0, 0x60)


    def test_cli_batch_mode_uses_pack_roots(self) -> None:
        # Regression: batch mode (the default, no --image) must resolve both targets.
        pack = os.path.join(self.dir, "pack")
        base = os.path.join(self.dir, "base")
        os.makedirs(os.path.join(pack, "decrypted"))
        os.makedirs(base)
        for image_name, ncch_name in (("romfs.bin", "content0.cxi"),
                                      ("manual_romfs.bin", "content1.cfa")):
            with open(os.path.join(pack, "decrypted", image_name), "wb") as handle:
                handle.write(self.image_bytes)
            with open(os.path.join(base, ncch_name), "wb") as handle:
                handle.write(self.ncch_bytes)
        out = os.path.join(self.dir, "batch.json")
        cmd = [sys.executable, TOOL, "--sample-pack-root", pack, "--baseline-root", base, "--out", out]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        with open(out) as handle:
            report = json.load(handle)
        self.assertTrue(report["overall_pass"])
        self.assertEqual([item["label"] for item in report["targets"]], ["main", "manual"])
        with open(os.path.join(pack, "decrypted", "manual_romfs.bin"), "wb") as handle:
            handle.write(self.corrupt(self.meta["level3_base"]))
        proc = subprocess.run(cmd, capture_output=True, text=True)
        self.assertEqual(proc.returncode, 1)
        self.assertIn("status=failed", proc.stdout)


class TestCommandLine(Case):
    def run_cli(self, *extra: str) -> subprocess.CompletedProcess:
        image_path, ncch_path = self.write()
        out = os.path.join(self.dir, "report.json")
        cmd = [sys.executable, TOOL, "--image", image_path, "--ncch", ncch_path,
               "--out", out, "--label", "synthetic", *extra]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        return proc

    def test_cli_pass_writes_report_and_exits_zero(self) -> None:
        proc = self.run_cli()
        self.assertEqual(proc.returncode, 0, proc.stderr)
        with open(os.path.join(self.dir, "report.json")) as handle:
            report = json.load(handle)
        self.assertTrue(report["overall_pass"])
        self.assertEqual(report["targets"][0]["label"], "synthetic")
        for key in ("scope", "support_boundary", "not_verified"):
            self.assertIn(key, report)
        self.assertEqual(report["image_sha256_by_label"]["synthetic"],
                         self.levels(report["targets"][0]) and report["targets"][0]["image_sha256_whole_file"])

    def test_cli_failure_exits_nonzero(self) -> None:
        self.image_bytes = self.corrupt(self.meta["level3_base"] + 2 * self.meta["block"])
        proc = self.run_cli()
        self.assertEqual(proc.returncode, 1)
        with open(os.path.join(self.dir, "report.json")) as handle:
            report = json.load(handle)
        self.assertFalse(report["overall_pass"])
        self.assertEqual(report["targets"][0]["status"], "failed")

    def test_cli_rejects_out_equal_to_input(self) -> None:
        image_path, ncch_path = self.write()
        cmd = [sys.executable, TOOL, "--image", image_path, "--ncch", ncch_path, "--out", image_path]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("also an input", proc.stderr)

    def test_cli_missing_image_fails_cleanly(self) -> None:
        cmd = [sys.executable, TOOL, "--image", os.path.join(self.dir, "nope.bin"),
               "--ncch", os.path.join(self.dir, "also-nope.bin"),
               "--out", os.path.join(self.dir, "report.json")]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("input not found", proc.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
