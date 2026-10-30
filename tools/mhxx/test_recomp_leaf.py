"""Fail-closed frontend/interface/evidence gates plus real compiled-C differential test."""
from __future__ import annotations

import copy
import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from typing import Any
from unittest.mock import patch

import recomp_leaf as leaf


class FrontendTests(unittest.TestCase):
    def setUp(self) -> None:
        self.raw = b"".join(w.to_bytes(4, "little") for w in leaf.WORDS)

    def test_exact_leaf(self) -> None:
        leaf.validate_words(self.raw)
        self.assertEqual(leaf.sha(self.raw), leaf.LEAF_SHA)

    def test_unsupported_opcode(self) -> None:
        with self.assertRaisesRegex(leaf.Rejected, "unsupported ARM opcode"):
            leaf.validate_words(b"\0" * 4 + self.raw[4:])

    def test_conditional_rejected(self) -> None:
        raw = bytearray(self.raw)
        raw[3] &= 0x0F
        with self.assertRaises(leaf.Rejected):
            leaf.validate_words(bytes(raw))

    def test_range_rejected(self) -> None:
        with self.assertRaisesRegex(leaf.Rejected, "range"):
            leaf.validate_words(self.raw[:-4])

    def test_wrong_code_hash_no_output(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            src, out = Path(d)/"code", leaf.BUILD/"must-not-be-created"
            src.write_bytes(b"corrupt")
            with self.assertRaisesRegex(leaf.Rejected, "code hash/size mismatch"):
                leaf.generate(src, leaf.UPSTREAM, out)
            self.assertFalse(out.exists())

    def test_modified_same_size_code(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            raw = bytearray(leaf.CODE.read_bytes())
            raw[0] ^= 1
            src = Path(d)/"code"
            src.write_bytes(raw)
            with self.assertRaisesRegex(leaf.Rejected, "code hash/size mismatch"):
                leaf.verify_sources(src, leaf.UPSTREAM)

    def test_upstream_head_rejected(self) -> None:
        with (patch.object(leaf.subprocess, "check_output", return_value="wrong\n"),
              self.assertRaisesRegex(leaf.Rejected, "HEAD mismatch")):
            leaf.verify_sources(leaf.CODE, leaf.UPSTREAM)

    def test_upstream_disk_hash_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            up = Path(d)
            (up/"tools").mkdir()
            (up/"tools/neon.py").write_text("raise RuntimeError('must never import')")
            real = subprocess.check_output

            def git(args: list[str], **kwargs: Any) -> Any:
                if args[-1] == "HEAD":
                    return leaf.COMMIT + "\n"
                return real([args[0], "-C", str(leaf.UPSTREAM), *args[3:]], **kwargs)

            with (patch.object(leaf.subprocess, "check_output", side_effect=git),
                  self.assertRaisesRegex(leaf.Rejected, "neon hash mismatch")):
                leaf.verify_sources(leaf.CODE, up)
            self.assertFalse((up/"tools/__pycache__").exists())

    def test_import_hash_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            up = Path(d)
            (up/"tools").mkdir()
            (up/"tools/neon.py").write_text("raise RuntimeError('must never import')")
            with self.assertRaisesRegex(leaf.Rejected, "hash mismatch before import"):
                leaf.lift(self.raw, up)

    def test_unsupported_retkind(self) -> None:
        for kind in ("br", "trap", "bl", "op"):
            with self.subTest(kind=kind), self.assertRaisesRegex(leaf.Rejected, "retkind"):
                leaf.validate_insn(SimpleNamespace(kind=kind), 5)

    def test_interface_rejected(self) -> None:
        normal = {"kind": "ret", "code": "", "target": None, "cond": None, "reads_pc_table": None}
        for field, value in (("code", "c->r[0]=0;"), ("cond", "COND_EQ"), ("target", 12), ("reads_pc_table", [])):
            with self.subTest(field=field), self.assertRaises(leaf.Rejected):
                leaf.validate_insn(SimpleNamespace(**(normal | {field: value})), 5)

    def test_generated_path_rejected(self) -> None:
        with self.assertRaisesRegex(leaf.Rejected, "under project build"):
            leaf.checked_build(leaf.SUPPORT / "generated")

    def test_fixture_cross_product_edge_and_flags(self) -> None:
        states = [leaf.fixture(i) for i in range(9)]
        self.assertEqual({v[1] for v in states}, {0, 0xF80F0000, 0xA0050000})
        mem = states[3][2]
        self.assertEqual(int.from_bytes(mem[0x104:0x108], "little") +
                         int.from_bytes(mem[0x108:0x10C], "little"), leaf.BASE+leaf.SIZE)


class CompiledDifferentialTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        leaf.BUILD.mkdir(parents=True, exist_ok=True)
        cls.temp = tempfile.TemporaryDirectory(prefix="unit-", dir=leaf.BUILD)
        cls.out = Path(cls.temp.name)
        leaf.test(leaf.CODE, leaf.UPSTREAM, cls.out)
        cls.host = json.loads((cls.out/"host.json").read_text())
        cls.refs = json.loads((cls.out/"oracle.json").read_text())

    @classmethod
    def tearDownClass(cls) -> None:
        cls.temp.cleanup()

    def test_actual_lifter_compiled_vs_original_unicorn(self) -> None:
        self.assertEqual(len(leaf.validate_host(self.host, self.refs)), 9)
        leaf.validate(leaf.CODE, leaf.UPSTREAM, self.out)

    def test_every_register_compared(self) -> None:
        for reg in range(15):
            broken = copy.deepcopy(self.host)
            broken["cases"][0]["r"][reg] ^= 1
            with self.subTest(reg=reg), self.assertRaisesRegex(leaf.Rejected, "mismatch: r"):
                leaf.validate_host(broken, self.refs)

    def test_apsr_pc_t_memory_writes_all_compared(self) -> None:
        for field in ("apsr", "return_pc", "return_t", "memory", "writes"):
            broken = copy.deepcopy(self.host)
            case = broken["cases"][0]
            if field == "apsr":
                case["apsr"] ^= 0x80000000
            elif field == "return_pc":
                case["return"]["target"] += 4
            elif field == "return_t":
                case["return"]["t"] = 1
            elif field == "memory":
                case["memory"] = "00" + case["memory"][2:]
            else:
                case["writes"] = []
            with self.subTest(field=field), self.assertRaises(leaf.Rejected):
                leaf.validate_host(broken, self.refs)

    def test_guards_not_omitted(self) -> None:
        broken = copy.deepcopy(self.refs)
        broken[0]["guards"] = []
        with self.assertRaisesRegex(leaf.Rejected, "guard"):
            leaf.validate_host(self.host, broken)

    def test_negative_no_side_effect_gate(self) -> None:
        for index in range(8):
            broken = copy.deepcopy(self.host)
            broken["negative"][index]["writes"] = 1
            with self.subTest(index=index), self.assertRaisesRegex(leaf.Rejected, "negative failed"):
                leaf.validate_host(broken, self.refs)

    def test_artifact_tamper_rejected(self) -> None:
        p = self.out/"leaf_generated.c"
        saved = p.read_bytes()
        manifest_path = self.out/"manifest.json"
        manifest_saved = manifest_path.read_bytes()
        try:
            p.write_bytes(saved+b"\n/* tamper */\n")
            with self.assertRaisesRegex(leaf.Rejected, "artifact changed"):
                leaf.validate(leaf.CODE, leaf.UPSTREAM, self.out)
            # Updating the digest is insufficient: fresh pinned lifter provenance is checked too.
            manifest = json.loads(manifest_saved)
            manifest["generated_sha256"] = leaf.sha(p.read_bytes())
            leaf.dump(manifest_path, manifest)
            with self.assertRaisesRegex(leaf.Rejected, "does not equal pinned lifter emission"):
                leaf.validate(leaf.CODE, leaf.UPSTREAM, self.out)
        finally:
            p.write_bytes(saved)
            manifest_path.write_bytes(manifest_saved)

    def test_dependency_change_rejected(self) -> None:
        manifest_path = self.out/"manifest.json"
        saved = manifest_path.read_bytes()
        try:
            data = json.loads(saved)
            data["support_sha256"]["tools/mhxx/recomp_leaf.py"] = "0"*64
            leaf.dump(manifest_path, data)
            with self.assertRaisesRegex(leaf.Rejected, "dependency changed"):
                leaf.validate(leaf.CODE, leaf.UPSTREAM, self.out)
        finally:
            manifest_path.write_bytes(saved)


if __name__ == "__main__":
    unittest.main()
