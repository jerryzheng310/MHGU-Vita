#!/usr/bin/env python3
"""Unit tests for the source_identity function and its integration with check_build_identity.

Covers:
  * stable digest for unchanged sources across different absolute roots
  * modifying a C file, a header, the recipe, or renaming a file changes the digest
  * a missing required directory raises FileNotFoundError
  * no C/H sources raises ValueError
  * a missing recipe raises FileNotFoundError
  * a forged build-identity source_sha is rejected by check_build_identity
  * a matching source_sha passes check_build_identity

Fixtures are created in fresh temporary directories (never auto-cleaned, never
reusing old paths).  The original game image, compiler, or build system are
never invoked.

Run with:  python3 -m pytest tools/vita/test_source_identity.py -v
        or: python3 -m unittest tools.vita.test_source_identity -v
"""

from __future__ import annotations

import hashlib
import os
import sys
import tempfile
import unittest

# Make the tools/vita directory importable regardless of how the test is launched.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check_artifacts
from check_artifacts import check_build_identity, source_identity


def _make_fixture(root: str) -> None:
    """Create the minimal production source tree under *root*."""
    dirs = [
        os.path.join(root, "src", "app"),
        os.path.join(root, "src", "runtime"),
        os.path.join(root, "src", "compat", "3ds"),
        os.path.join(root, "src", "platform", "vita"),
    ]
    for d in dirs:
        os.makedirs(d, exist_ok=True)

    with open(os.path.join(root, "src", "app", "vita_main.c"), "w") as f:
        f.write("int main(void) { return 0; }\n")

    with open(os.path.join(root, "src", "runtime", "sha256.c"), "w") as f:
        f.write("/* sha256 impl */\n")
    with open(os.path.join(root, "src", "runtime", "sha256.h"), "w") as f:
        f.write("/* sha256 decl */\n")
    with open(os.path.join(root, "src", "runtime", "log.c"), "w") as f:
        f.write("/* log impl */\n")
    with open(os.path.join(root, "src", "runtime", "log.h"), "w") as f:
        f.write("/* log decl */\n")
    with open(os.path.join(root, "src", "runtime", "Makefile"), "w") as f:
        f.write("all:\n\techo build\n")

    with open(os.path.join(root, "src", "compat", "3ds", "hle_bridge.c"), "w") as f:
        f.write("/* hle bridge */\n")

    with open(os.path.join(root, "src", "platform", "vita", "vita_io.c"), "w") as f:
        f.write("/* vita io impl */\n")
    with open(os.path.join(root, "src", "platform", "vita", "vita_io.h"), "w") as f:
        f.write("/* vita io decl */\n")


def _fresh_root() -> str:
    """Return a new unique temporary directory for test fixtures."""
    return tempfile.mkdtemp(prefix="srcid_test_")


class TestSourceIdentityStability(unittest.TestCase):
    """Same sources produce the same digest regardless of absolute root path."""

    def test_identical_content_different_roots_same_sha(self):
        root_a = _fresh_root()
        root_b = _fresh_root()
        _make_fixture(root_a)
        _make_fixture(root_b)
        sha_a = source_identity(root_a)
        sha_b = source_identity(root_b)
        self.assertEqual(sha_a, sha_b,
                         "identical content at different absolute paths must produce the same digest")

    def test_repeated_call_same_result(self):
        root = _fresh_root()
        _make_fixture(root)
        self.assertEqual(source_identity(root), source_identity(root))


class TestSourceIdentitySensitivity(unittest.TestCase):
    """Any change to a production source or the recipe must change the digest."""

    def test_modify_c_file(self):
        root = _fresh_root()
        _make_fixture(root)
        before = source_identity(root)
        with open(os.path.join(root, "src", "runtime", "sha256.c"), "a") as f:
            f.write("/* added line */\n")
        after = source_identity(root)
        self.assertNotEqual(before, after, "modifying a C source must change the digest")

    def test_modify_header(self):
        root = _fresh_root()
        _make_fixture(root)
        before = source_identity(root)
        with open(os.path.join(root, "src", "runtime", "log.h"), "a") as f:
            f.write("/* added decl */\n")
        after = source_identity(root)
        self.assertNotEqual(before, after, "modifying a header must change the digest")

    def test_modify_recipe(self):
        root = _fresh_root()
        _make_fixture(root)
        before = source_identity(root)
        with open(os.path.join(root, "src", "runtime", "Makefile"), "a") as f:
            f.write("# extra comment\n")
        after = source_identity(root)
        self.assertNotEqual(before, after, "modifying the recipe must change the digest")

    def test_rename_file(self):
        root = _fresh_root()
        _make_fixture(root)
        before = source_identity(root)
        old = os.path.join(root, "src", "platform", "vita", "vita_io.c")
        new = os.path.join(root, "src", "platform", "vita", "vita_io_renamed.c")
        os.rename(old, new)
        after = source_identity(root)
        self.assertNotEqual(before, after, "renaming a source file must change the digest")


class TestSourceIdentityFailsClosed(unittest.TestCase):
    """Missing required components must raise, never produce an empty digest."""

    def test_missing_required_directory(self):
        root = _fresh_root()
        _make_fixture(root)
        target = os.path.join(root, "src", "compat", "3ds")
        os.rename(target, os.path.join(root, "src", "compat", "3ds-moved"))
        with self.assertRaises(FileNotFoundError):
            source_identity(root)

    def test_no_c_sources(self):
        root = _fresh_root()
        _make_fixture(root)
        # Remove all .c files, keep only .h
        for d in [
            os.path.join(root, "src", "app"),
            os.path.join(root, "src", "runtime"),
            os.path.join(root, "src", "compat", "3ds"),
            os.path.join(root, "src", "platform", "vita"),
        ]:
            for name in os.listdir(d):
                if name.endswith(".c"):
                    os.remove(os.path.join(d, name))
        with self.assertRaises(ValueError):
            source_identity(root)

    def test_missing_recipe(self):
        root = _fresh_root()
        _make_fixture(root)
        os.remove(os.path.join(root, "src", "runtime", "Makefile"))
        with self.assertRaises(FileNotFoundError):
            source_identity(root)


class TestBuildIdentitySourceSha(unittest.TestCase):
    """check_build_identity must reject a forged or stale source_sha."""

    def _setup_identity(self, root: str, source_sha: str) -> tuple[str, str, str]:
        """Create a build-identity.txt with correct hashes and return (build_dir, runtime_dir, overlay_dir)."""
        build_dir = os.path.join(root, "build", "test")
        os.makedirs(build_dir, exist_ok=True)

        # Create the overlay manifest first so we can hash it.
        overlay_dir = os.path.join(root, "build", "overlay")
        os.makedirs(overlay_dir, exist_ok=True)
        overlay_manifest_path = os.path.join(overlay_dir, "MANIFEST.sha256")
        with open(overlay_manifest_path, "w") as f:
            f.write("some manifest entry\n")
        with open(overlay_manifest_path, "rb") as f:
            overlay_manifest_sha = hashlib.sha256(f.read()).hexdigest()

        # Compute the actual recipe hash.
        runtime_dir = os.path.join(root, "src", "runtime")
        with open(os.path.join(runtime_dir, "Makefile"), "rb") as f:
            recipe_sha = hashlib.sha256(f.read()).hexdigest()

        with open(os.path.join(build_dir, "build-identity.txt"), "w") as f:
            f.write("title_id=MHXXPORT1\n")
            f.write(f"source_sha={source_sha}\n")
            f.write(f"recipe_sha={recipe_sha}\n")
            f.write(f"overlay_manifest_sha={overlay_manifest_sha}\n")
            f.write("cc_version=arm-vita-eabi-gcc (VitaSDK) 13.2.0\n")
            f.write("cflags=-std=c11 -isystem /overlay\n")

        return build_dir, runtime_dir, overlay_dir

    def test_forged_source_sha_rejected(self):
        root = _fresh_root()
        _make_fixture(root)
        forged_sha = "ab" * 32  # valid 64-hex but wrong
        build_dir, runtime_dir, overlay_dir = self._setup_identity(root, forged_sha)

        # Reset the module-level failure tracker
        check_artifacts.failures.clear()
        check_build_identity(build_dir, runtime_dir, overlay_dir)
        source_failures = [m for m in check_artifacts.failures if "source_sha" in m]
        self.assertEqual(len(source_failures), 1,
                         f"expected exactly one source_sha failure, got: {check_artifacts.failures}")
        self.assertEqual(len(check_artifacts.failures), 1,
                         f"expected only the source_sha failure, got: {check_artifacts.failures}")

    def test_matching_source_sha_passes(self):
        root = _fresh_root()
        _make_fixture(root)
        real_sha = source_identity(root)
        build_dir, runtime_dir, overlay_dir = self._setup_identity(root, real_sha)

        check_artifacts.failures.clear()
        check_build_identity(build_dir, runtime_dir, overlay_dir)
        self.assertEqual(check_artifacts.failures, [],
                         f"all identity checks must pass, got failures: {check_artifacts.failures}")

    def test_source_modified_after_build_rejected(self):
        root = _fresh_root()
        _make_fixture(root)
        sha_before_modification = source_identity(root)
        # Simulate a source change after the build was made
        with open(os.path.join(root, "src", "runtime", "log.c"), "a") as f:
            f.write("/* post-build modification */\n")
        build_dir, runtime_dir, overlay_dir = self._setup_identity(root, sha_before_modification)

        check_artifacts.failures.clear()
        check_build_identity(build_dir, runtime_dir, overlay_dir)
        source_failures = [m for m in check_artifacts.failures if "source_sha" in m]
        self.assertEqual(len(source_failures), 1,
                         f"expected exactly one source_sha failure, got: {check_artifacts.failures}")
        self.assertEqual(len(check_artifacts.failures), 1,
                         f"expected only the source_sha failure, got: {check_artifacts.failures}")


if __name__ == "__main__":
    unittest.main()
