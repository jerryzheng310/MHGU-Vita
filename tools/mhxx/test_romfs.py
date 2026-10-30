#!/usr/bin/env python3
"""Synthetic RomFS/L3 fixtures for verify_romfs.py (stdlib unittest, real reads).

Each test builds a tiny but structurally real IVFC-wrapped RomFS image plus an
extracted tree in a TemporaryDirectory, then runs verify_romfs.verify_romfs_target
so the metadata parse, image range hashing and disk hashing are all exercised on
real bytes (nothing is mocked).
"""

from __future__ import annotations

import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest

import verify_ivfc as iv
import verify_romfs as vr

DIR_ENTRY = 24
TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "verify_romfs.py")


def align(value, size=4):
    return (value + size - 1) // size * size


def node(dirs=(), files=()):
    return {"dirs": list(dirs), "files": list(files)}


def dir_bytes(parent, sibling, child_dir, child_file, name):
    raw = name.encode("utf-16-le")
    return struct.pack("<6i", parent, sibling, child_dir, child_file, -1, len(raw)) + raw


def file_bytes(parent, sibling, data_off, size, name, width):
    raw = name.encode("utf-16-le")
    if width == 32:
        head = (struct.pack("<2i", parent, sibling) + struct.pack("<Q", data_off)
                + struct.pack("<Q", size) + struct.pack("<2i", -1, len(raw)))
    else:
        head = (struct.pack("<2i", parent, sibling) + struct.pack("<2I", data_off, size)
                + struct.pack("<2i", -1, len(raw)))
    assert len(head) == width
    return head + raw


def wrap_ivfc(payload, exp=5, tail=0):
    """Wrap an inner-FS payload into a minimal three-level IVFC image (zero hashes)."""
    block = 1 << exp
    l3_size = len(payload)
    l2_size = iv.blocks_of(l3_size, block) * 32
    l1_size = iv.blocks_of(l2_size, block) * 32
    master = iv.blocks_of(l1_size, block) * 32
    header_size = 0x3C
    master_base = align(header_size, 32)
    l3_base = align(master_base + master, block)
    l1_base = align(l3_base + l3_size, block)
    l2_logical = align(l1_size, block)
    l2_base = l1_base + l2_logical
    l3_logical = align(l2_logical + l2_size, block)
    image = bytearray(l2_base + l2_size + tail)
    struct.pack_into("<4sII", image, 0, b"IVFC", 0x10000, master)
    for i, (logical, size) in enumerate(((0, l1_size), (l2_logical, l2_size),
                                         (l3_logical, l3_size))):
        struct.pack_into("<QQII", image, 0x0C + i * 24, logical, size, exp, 0)
    struct.pack_into("<I", image, 0x54, header_size)
    image[l3_base:l3_base + l3_size] = payload
    return bytes(image), l3_base, l3_size


def build(spec, width=32, tail=8, pad=0):
    """Serialise spec into a complete IVFC image; returns offsets for patching."""
    dirs = [()]

    def collect(current, path):
        for name, sub in current.get("dirs", []):
            child = path + (name,)
            dirs.append(child)
            collect(sub, child)

    collect(spec, ())
    per_dir = {}

    def gather(current, path):
        per_dir[path] = list(current.get("files", []))
        for name, sub in current.get("dirs", []):
            gather(sub, path + (name,))

    gather(spec, ())
    flat = [(p, name, data) for p in dirs for name, data in per_dir[p]]
    if not flat or flat[0][0] != ():
        raise AssertionError("the fixture needs at least one root file for entry-layout probing")

    dir_off, cursor = {}, 0
    for path in dirs:
        dir_off[path] = cursor
        cursor += align(DIR_ENTRY + len((path[-1] if path else "").encode("utf-16-le")))
    file_off, cursor = {}, 0
    for index, (path, name, _) in enumerate(flat):
        file_off[index] = cursor
        cursor += align(width + len(name.encode("utf-16-le")))

    data_blob = bytearray()
    data_at = {}
    for index, (_, _, payload) in enumerate(flat):
        data_at[index] = len(data_blob)
        data_blob += payload

    dir_meta = bytearray()
    for path in dirs:
        parent_path = path[:-1]
        kids = [c for c in dirs if c != () and c[:-1] == path]
        sisters = [c for c in dirs if c != () and c[:-1] == parent_path]
        own = [i for i, (p, _, _) in enumerate(flat) if p == path]
        position = sisters.index(path) if path in sisters else -1
        sibling = dir_off[sisters[position + 1]] if 0 <= position + 1 < len(sisters) else -1
        child_dir = dir_off[kids[0]] if kids else -1
        child_file = file_off[own[0]] if own else -1
        parent = dir_off[parent_path] if path else 0
        blob = dir_bytes(parent, sibling, child_dir, child_file, path[-1] if path else "")
        dir_meta += blob + b"\0" * (align(len(blob)) - len(blob))
    file_meta = bytearray()
    for index, (path, name, payload) in enumerate(flat):
        own = [i for i, (p, _, _) in enumerate(flat) if p == path]
        nxt = own.index(index) + 1
        sibling = file_off[own[nxt]] if nxt < len(own) else -1
        blob = file_bytes(dir_off[path], sibling, data_at[index], len(payload), name, width)
        file_meta += blob + b"\0" * (align(len(blob)) - len(blob))

    header_size = 0x28
    dir_hash = b"\xff" * (4 * (len(dirs) + 1))
    file_hash = b"\xff" * (4 * (len(flat) + 1))
    pos = header_size
    dh = pos
    pos = align(pos + len(dir_hash))
    dm = pos
    pos = align(pos + len(dir_meta))
    fh = pos
    pos = align(pos + len(file_hash))
    fm = pos
    pos = align(pos + len(file_meta), 16)
    data_off = pos
    image_l3 = bytearray(data_off + len(data_blob))
    struct.pack_into("<10I", image_l3, 0, header_size, dh, len(dir_hash), dm, len(dir_meta),
                     fh, len(file_hash), fm, len(file_meta), data_off)
    image_l3[dh:dh + len(dir_hash)] = dir_hash
    image_l3[dm:dm + len(dir_meta)] = dir_meta
    image_l3[fh:fh + len(file_hash)] = file_hash
    image_l3[fm:fm + len(file_meta)] = file_meta
    image_l3[data_off:data_off + len(data_blob)] = data_blob
    image, l3_base, l3_size = wrap_ivfc(bytes(image_l3) + b"\0" * tail, tail=pad)
    return {"image": bytearray(image), "l3_base": l3_base, "l3_size": l3_size,
            "dir_off": dir_off, "file_off": file_off, "file_meta_off": fm,
            "dir_meta_off": dm, "dir_meta_size": len(dir_meta),
            "file_meta_size": len(file_meta), "dir_blob_len": len(dir_meta),
            "file_blob_len": len(file_meta),
            "data_abs": l3_base + data_off, "data_off_in_l3": data_off,
            "flat": flat, "width": width,
            "sizes": {"/".join(p + (n,)): len(d) for p, n, d in flat}}


def write_image(tmp, fixture, ivfc_sha=None, label="main", report_name="ivfc.json",
                rel="image.bin"):
    path = os.path.join(tmp, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as handle:
        handle.write(bytes(fixture["image"]))
    digest = ivfc_sha if ivfc_sha is not None else hashlib.sha256(bytes(fixture["image"])).hexdigest()
    report = {"targets": [{"label": label, "image_size": len(fixture["image"]),
                           "image_sha256_whole_file": digest,
                           "tree_pass": True, "root_pass": True, "overall_pass": True,
                           "ncch_path": os.path.join(tmp, "anchor.ncch"),
                           "root_anchor": {"ncch_header_sha256_first_0x200": "0" * 64,
                                           "declared_root_sha256_at_0x1E0": "1" * 64}}]}
    report_path = os.path.join(tmp, report_name)
    with open(report_path, "w") as handle:
        json.dump(report, handle)
    return path, report_path


def write_tree(tmp, spec, skip=(), extra=(), corrupt=(), symlink_escape=(), dirname="tree"):
    root = os.path.join(tmp, dirname)

    def emit(current, path):
        # directories first so a dir-vs-file name clash leaves the directory in place
        for name, sub in current.get("dirs", []):
            os.makedirs(os.path.join(root, *path, name), exist_ok=True)
            emit(sub, path + (name,))
        for name, payload in current.get("files", []):
            rel = "/".join(path + (name,))
            dest = os.path.join(root, *path, name)
            if rel in skip or os.path.isdir(dest):
                continue
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            with open(dest, "wb") as handle:
                handle.write(corrupt.get(rel, payload) if isinstance(corrupt, dict) else payload)

    os.makedirs(root, exist_ok=True)
    emit(spec, ())
    for rel in extra:
        dest = os.path.join(root, *rel.split("/"))
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with open(dest, "wb") as handle:
            handle.write(b"unexpected\n")
    for rel in symlink_escape:
        dest = os.path.join(root, *rel.split("/"))
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        os.symlink(os.path.join(tmp, "outside.bin"), dest)
    with open(os.path.join(tmp, "outside.bin"), "wb") as handle:
        handle.write(b"outside\n")
    return root


def spec_sample():
    inner = node(files=[("nested.txt", b"nested content\n")])
    sub = node(files=[("deep.bin", bytes(range(64)))], dirs=[("inner", inner)])
    return node(files=[("root.bin", b"root-data-0123456789"), ("empty.dat", b"")],
                dirs=[("sub", sub)])


class RomFsCheckCase(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(prefix="romfs-check-")
        self.tmp = self._tmp.name
        self.addCleanup(self._tmp.cleanup)

    def check(self, fixture, spec, label="main", ivfc_sha=None, **tree_kwargs):
        image, report = write_image(self.tmp, fixture, ivfc_sha=ivfc_sha, label=label)
        tree = write_tree(self.tmp, spec, **tree_kwargs)
        return vr.verify_romfs_target(label, image, tree, report)

    def test_clean_nested_tree_passes(self):
        spec = spec_sample()
        record = self.check(build(spec), spec)
        self.assertEqual(record["status"], "pass", record.get("failure", record["error_samples"]))
        self.assertTrue(record["overall_pass"])
        self.assertEqual(record["counts"]["file_count"], 4)
        self.assertEqual(record["counts"]["directory_count"], 2)
        self.assertEqual(record["counts"]["bytes"], len(b"root-data-0123456789") + 0 + 64 + 15)
        paths = [item["path"] for item in record["files"]]
        self.assertEqual(paths, sorted(paths))
        self.assertIn("sub/inner/nested.txt", paths)
        self.assertTrue(all(item["match"] for item in record["files"]))
        self.assertTrue(record["source_sha_match_ivfc"])

    def test_24_byte_file_entries_are_detected(self):
        spec = node(files=[("only.bin", b"abcdef")], dirs=[("d", node(files=[("x.bin", b"xy")]))])
        record = self.check(build(spec, width=24), spec)
        self.assertEqual(record["entry_sizes_bytes"]["file"], 24)
        self.assertEqual(record["counts"]["file_count"], 2)
        self.assertTrue(record["overall_pass"], record["error_samples"])

    def test_disk_content_corruption_is_detected(self):
        spec = spec_sample()
        record = self.check(build(spec), spec, corrupt={"sub/deep.bin": bytes(range(63)) + b"\xff"})
        self.assertEqual(record["status"], "failed")
        self.assertEqual(record["counts"]["hash_mismatch"], 1)
        self.assertIn("content_hash_mismatch", record["structural_error_counts"])
        bad = [i for i in record["files"] if i["path"] == "sub/deep.bin"][0]
        self.assertNotEqual(bad["image_sha256"], bad["disk_sha256"])

    def test_missing_and_extra_entries_are_reported(self):
        spec = spec_sample()
        record = self.check(build(spec), spec, skip=("sub/inner/nested.txt",),
                            extra=("stray.bin",))
        self.assertEqual(record["counts"]["missing_in_tree"], 1)
        self.assertEqual(record["counts"]["extra_in_tree"], 1)
        self.assertIn("stray.bin", record["extra_in_tree"])
        self.assertIn("missing_in_tree", record["structural_error_counts"])
        self.assertFalse(record["overall_pass"])

    def test_file_range_running_past_level3_is_rejected(self):
        spec = spec_sample()
        fixture = build(spec)
        # inflate a non-first entry so the entry-layout probe (first entry) still succeeds
        index = [i for i, (p, n, _) in enumerate(fixture["flat"]) if n == "deep.bin"][0]
        entry = fixture["l3_base"] + fixture["file_meta_off"] + fixture["file_off"][index]
        struct.pack_into("<Q", fixture["image"], entry + 16, fixture["l3_size"])
        record = self.check(fixture, spec)
        self.assertEqual(record["structural_error_counts"].get("file_range_out_of_level3"), 1)
        self.assertFalse(record["overall_pass"])
        paths = [i["path"] for i in record["files"]]
        self.assertNotIn("sub/deep.bin", paths)
        self.assertIn("sub/inner/nested.txt", paths)
        self.assertEqual(record["counts"]["extra_in_tree"], 1)
        self.assertEqual(record["counts"]["hash_mismatch"], 0)

    def test_metadata_region_out_of_level3_is_rejected(self):
        spec = spec_sample()
        fixture = build(spec)
        struct.pack_into("<I", fixture["image"], fixture["l3_base"] + 0x20, fixture["l3_size"])
        record = self.check(fixture, spec)
        self.assertEqual(record["status"], "metadata_out_of_range")
        self.assertIn("file_meta", record["failure"])

    def test_dir_sibling_cycle_is_detected(self):
        spec = spec_sample()
        fixture = build(spec)
        entry = (fixture["l3_base"] + fixture["dir_meta_off"]
                 + fixture["dir_off"][("sub",)] + 4)
        struct.pack_into("<i", fixture["image"], entry, fixture["dir_off"][("sub",)])
        # 'sub' now points at itself inside the root child chain
        record = self.check(fixture, spec)
        self.assertIn("dir_sibling_cycle", record["structural_error_counts"])
        self.assertFalse(record["overall_pass"])

    def test_file_sibling_cycle_is_detected(self):
        spec = node(files=[("a.bin", b"aaa"), ("b.bin", b"bb")])
        fixture = build(spec)
        second = fixture["l3_base"] + fixture["file_meta_off"] + fixture["file_off"][1]
        struct.pack_into("<i", fixture["image"], second + 4, fixture["file_off"][0])
        record = self.check(fixture, spec)
        self.assertIn("file_sibling_cycle", record["structural_error_counts"])
        self.assertEqual(record["counts"]["file_count"], 2)
        self.assertFalse(record["overall_pass"])

    def test_duplicate_path_is_reported(self):
        spec = node(files=[("a.bin", b"aaa"), ("a.bin", b"bbbb")],
                    dirs=[("d1", node(files=[("x.bin", b"x")])),
                          ("d2", node(files=[("x.bin", b"y")]))])
        fixture = build(spec)
        record = self.check(fixture, spec)
        self.assertIn("duplicate_path", record["structural_error_counts"])
        self.assertFalse(record["overall_pass"])

    def test_casefold_conflict_is_reported(self):
        spec = node(files=[("keep.bin", b"k")],
                    dirs=[("other", node(files=[("A.txt", b"upper\n"), ("a.txt", b"lower\n")]))])
        fixture = build(spec)
        record = self.check(fixture, spec)
        self.assertIn("casefold_path_conflict", record["structural_error_counts"])
        self.assertFalse(record["overall_pass"])

    def test_odd_utf16_name_length_is_rejected(self):
        spec = node(files=[("a.bin", b"aaa")], dirs=[("d", node(files=[("x.bin", b"xy")]))])
        fixture = build(spec)
        index = len(fixture["flat"]) - 1
        entry = fixture["l3_base"] + fixture["file_meta_off"] + fixture["file_off"][index]
        struct.pack_into("<i", fixture["image"], entry + fixture["width"] - 4, 9)  # odd length
        record = self.check(fixture, spec)
        self.assertIn("name_length_odd", record["structural_error_counts"])
        self.assertEqual(record["counts"]["file_count"], 1)

    def test_name_with_slash_is_rejected(self):
        spec = node(files=[("a.bin", b"aaa")], dirs=[("d", node(files=[("x.bin", b"xy")]))])
        fixture = build(spec)
        index = len(fixture["flat"]) - 1
        entry = fixture["l3_base"] + fixture["file_meta_off"] + fixture["file_off"][index]
        struct.pack_into("<H", fixture["image"], entry + fixture["width"], ord("/"))
        record = self.check(fixture, spec)
        self.assertIn("illegal_name", record["structural_error_counts"])

    def test_symlink_in_tree_is_rejected(self):
        spec = spec_sample()
        record = self.check(build(spec), spec, symlink_escape=("sub/link.bin",))
        self.assertIn("symlink_in_tree", record["structural_error_counts"])
        self.assertEqual(record["counts"]["missing_in_tree"], 0)
        self.assertFalse(record["overall_pass"])

    def test_ivfc_binding_mismatch_fails(self):
        spec = spec_sample()
        record = self.check(build(spec), spec, ivfc_sha="f" * 64)
        self.assertFalse(record["source_sha_match_ivfc"])
        self.assertEqual(record["status"], "failed")
        self.assertEqual(record["counts"]["hash_mismatch"], 0)

    def test_ivfc_binding_requires_record_pass_booleans(self):
        spec = spec_sample()
        fixture = build(spec)
        image, report = write_image(self.tmp, fixture)
        with open(report) as handle:
            payload = json.load(handle)
        payload["targets"][0]["tree_pass"] = False
        with open(report, "w") as handle:
            json.dump(payload, handle)
        tree = write_tree(self.tmp, spec)
        record = vr.verify_romfs_target("main", image, tree, report)
        self.assertTrue(record["source_sha_match_ivfc"])
        self.assertFalse(record["overall_pass"])
        self.assertFalse(record["ivfc_binding"]["ivfc_record_all_pass"])


    def test_empty_dir_end_pointers_are_legal(self):
        spec = node(files=[("a.bin", b"aaa")],
                    dirs=[("empty", node()), ("used", node(files=[("b.bin", b"bb")]))])
        record = self.check(build(spec), spec)
        self.assertEqual(record["structural_error_counts"], {})
        self.assertEqual(record["counts"]["directory_count"], 2)
        self.assertTrue(record["overall_pass"], record["error_samples"])

    def test_non_end_child_file_pointer_out_of_range_is_rejected(self):
        spec = spec_sample()
        fixture = build(spec)
        entry = fixture["l3_base"] + fixture["dir_meta_off"]  # root entry, child_file at +12
        struct.pack_into("<i", fixture["image"], entry + 12, fixture["file_meta_size"] + 8)
        record = self.check(fixture, spec)
        self.assertEqual(record["structural_error_counts"].get("file_pointer_out_of_range"), 1)
        self.assertFalse(record["overall_pass"])
        self.assertGreater(record["counts"]["file_count"], 0)

    def test_non_end_file_sibling_pointer_out_of_range_is_rejected(self):
        spec = node(files=[("a.bin", b"aaa"), ("b.bin", b"bbbb")])
        fixture = build(spec)
        entry = fixture["l3_base"] + fixture["file_meta_off"] + fixture["file_off"][0]
        struct.pack_into("<i", fixture["image"], entry + 4, -(2 ** 20))  # negative, not END
        record = self.check(fixture, spec)
        self.assertEqual(record["structural_error_counts"].get("file_pointer_out_of_range"), 1)
        self.assertFalse(record["overall_pass"])
        self.assertEqual(record["counts"]["file_count"], 1)

    def test_non_end_child_dir_pointer_out_of_range_is_rejected(self):
        spec = spec_sample()
        fixture = build(spec)
        entry = fixture["l3_base"] + fixture["dir_meta_off"]  # root entry, child_dir at +8
        struct.pack_into("<i", fixture["image"], entry + 8, fixture["dir_meta_size"] + 4)
        record = self.check(fixture, spec)
        self.assertEqual(record["structural_error_counts"].get("dir_pointer_out_of_range"), 1)
        self.assertFalse(record["overall_pass"])
        paths = [i["path"] for i in record["files"]]
        self.assertTrue(all("/" not in p for p in paths), paths)

    def test_non_end_dir_sibling_pointer_out_of_range_is_rejected(self):
        spec = node(files=[("a.bin", b"aaa")],
                    dirs=[("d1", node(files=[("x.bin", b"x")])),
                          ("d2", node(files=[("y.bin", b"y")]))])
        fixture = build(spec)
        entry = (fixture["l3_base"] + fixture["dir_meta_off"] + fixture["dir_off"][("d1",)])
        struct.pack_into("<i", fixture["image"], entry + 4, fixture["dir_meta_size"] + 4)
        record = self.check(fixture, spec)
        self.assertEqual(record["structural_error_counts"].get("dir_pointer_out_of_range"), 1)
        self.assertEqual(record["counts"]["directory_count"], 1)
        self.assertFalse(record["overall_pass"])

    def test_duplicate_dir_name_is_reported(self):
        spec = node(files=[("a.bin", b"aaa")],
                    dirs=[("dup", node(files=[("f1.bin", b"1")])),
                          ("dup", node(files=[("f2.bin", b"2")]))])
        record = self.check(build(spec), spec)
        self.assertIn("duplicate_path", record["structural_error_counts"])
        self.assertFalse(record["overall_pass"])

    def test_casefold_dir_conflict_is_reported(self):
        spec = node(files=[("a.bin", b"aaa")],
                    dirs=[("Up", node(files=[("f1.bin", b"1")])),
                          ("up", node(files=[("f2.bin", b"2")]))])
        record = self.check(build(spec), spec)
        self.assertIn("casefold_path_conflict", record["structural_error_counts"])
        self.assertFalse(record["overall_pass"])

    def test_dir_and_file_path_conflict_is_reported(self):
        spec = node(files=[("a.bin", b"aaa"), ("doc", b"i am a file")],
                    dirs=[("doc", node(files=[("inner.bin", b"i am inside")]))])
        record = self.check(build(spec), spec)
        self.assertIn("dir_file_path_conflict", record["structural_error_counts"])
        self.assertFalse(record["overall_pass"])


class CliCase(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(prefix="romfs-cli-")
        self.tmp = self._tmp.name
        self.addCleanup(self._tmp.cleanup)

    def test_batch_run_writes_report_and_exit_zero(self):
        # --out must be outside every image and extracted tree; see the guard test.
        spec = node(files=[("a.bin", b"aaa"), ("b.bin", b"bbbb")],
                    dirs=[("d", node(files=[("x.bin", b"xyz")]))])
        fixture = build(spec)
        image, report = write_image(self.tmp, fixture, rel=os.path.join("decrypted", "romfs.bin"))
        write_tree(self.tmp, spec, dirname="romfs")
        out = os.path.join(self.tmp, "out.json")
        proc = subprocess.run([sys.executable, TOOL, "--out", out,
                               "--sample-pack-root", self.tmp, "--ivfc-report", report,
                               "--targets", "main"], capture_output=True, text=True)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        with open(out) as handle:
            payload = json.load(handle)
        self.assertTrue(payload["overall_pass"])
        self.assertEqual(payload["targets"][0]["counts"]["file_count"], 3)
        self.assertTrue(payload["image_sha256_by_label"]["main"])

    def test_out_must_not_be_an_input(self):
        spec = node(files=[("a.bin", b"aaa")])
        fixture = build(spec)
        image, report = write_image(self.tmp, fixture, rel=os.path.join("decrypted", "romfs.bin"))
        write_tree(self.tmp, spec, dirname="romfs")
        proc = subprocess.run([sys.executable, TOOL, "--out", image,
                               "--sample-pack-root", self.tmp, "--ivfc-report", report,
                               "--targets", "main"], capture_output=True, text=True)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("also an input", proc.stderr)

    def test_unsupported_layout_exits_three(self):
        spec = node(files=[("a.bin", b"aaa")])
        fixture = build(spec)
        struct.pack_into("<I", fixture["image"], fixture["l3_base"] + 0x00, 0x10)  # tiny header
        image, report = write_image(self.tmp, fixture, rel=os.path.join("decrypted", "romfs.bin"))
        write_tree(self.tmp, spec, dirname="romfs")
        out = os.path.join(self.tmp, "out.json")
        proc = subprocess.run([sys.executable, TOOL, "--out", out,
                               "--sample-pack-root", self.tmp, "--ivfc-report", report,
                               "--targets", "main"], capture_output=True, text=True)
        self.assertEqual(proc.returncode, 3, proc.stdout + proc.stderr)
        with open(out) as handle:
            payload = json.load(handle)
        self.assertEqual(payload["targets"][0]["status"], "unsupported")

    def test_chunk_larger_than_1mib_is_refused(self):
        proc = subprocess.run([sys.executable, TOOL, "--out", os.path.join(self.tmp, "o.json"),
                               "--chunk", str(2 * 1024 * 1024)], capture_output=True, text=True)
        self.assertEqual(proc.returncode, 2)
        self.assertIn("--chunk", proc.stderr)


if __name__ == "__main__":
    unittest.main()
