#!/usr/bin/env python3
"""Tests for the 64 KiB responsibility-review notification in check_sources().

AGENTS.md section 7 makes 64 KiB (65536 bytes) a source-size *review prompt*,
not an automatic rejection and not an approval.  These tests exercise the real
``check_artifacts.check_sources`` against throwaway fixtures only (no real
sources, resources, game image, compiler or build system) and observe the
module's own bookkeeping: the ``check()`` counter, the ``failures`` list and the
captured stdout.

Covered:
  * a small, well-formed production tree still passes the functional checks;
  * a file of exactly 65536 bytes is reported as RESPONSIBILITY REVIEW REQUIRED
    with its project-relative path and its measured bytes, and adds no failure
    and no extra ``check()`` call;
  * a file of 65535 bytes is not reported (the threshold was not loosened);
  * every oversized file is reported, in a deterministic order;
  * only the four production directories and only .c/.h files are considered;
  * a missing entry source, a missing ``int main(void)`` and a missing
    ``sceKernelExitProcess`` still fail, with or without an oversized file;
  * the output never claims a large file is approved, and never claims from
    size alone that no source embeds bulk data.

Run with:  python3 -m pytest tools/vita/test_source_size_review.py -v
        or: python3 tools/vita/test_source_size_review.py
"""

from __future__ import annotations

import contextlib
import io
import os
import re
import sys
import tempfile
import unittest

# Make the tools/vita directory importable regardless of how the test is launched.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check_artifacts

REVIEW_BYTES = 65536
REVIEW_TAG = "RESPONSIBILITY REVIEW REQUIRED"
# One reported line looks exactly like:
#   RESPONSIBILITY REVIEW REQUIRED src/runtime/big_table.c=65536 B
REVIEW_LINE = re.compile(rf"^{REVIEW_TAG} (\S+)=(\d+) B$")
# The four production directories check_sources() enumerates, project-relative.
PRODUCTION_DIRS = ("src/runtime", "src/app", "src/compat/3ds", "src/platform/vita")

ENTRY_BODY = "int main(void) { sceKernelExitProcess(0); return 0; }\n"


def _write(path: str, data) -> None:
    os.makedirs(os.path.dirname(path), exist_ok=True)
    if isinstance(data, bytes):
        with open(path, "wb") as handle:
            handle.write(data)
    else:
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(data)


def _abs(root: str, rel: str) -> str:
    return os.path.join(root, *rel.split("/"))


def _fixture(root: str, extra: dict[str, bytes] | None = None) -> None:
    """Create the minimal production tree; *extra* maps rel path -> bytes content."""
    for rel in PRODUCTION_DIRS:
        os.makedirs(_abs(root, rel), exist_ok=True)
    _write(_abs(root, "src/app/vita_main.c"), ENTRY_BODY)
    _write(_abs(root, "src/runtime/Makefile"), "all:\n\techo build\n")
    _write(_abs(root, "src/runtime/log.c"), "/* log impl */\n")
    for rel, data in (extra or {}).items():
        _write(_abs(root, rel), data)


def _fresh_root() -> str:
    return tempfile.mkdtemp(prefix="srcsize_test_")


def _counted_sources(root: str) -> int:
    """Independently count the .c/.h files inside the four production directories."""
    total = 0
    for rel in PRODUCTION_DIRS:
        directory = _abs(root, rel)
        if not os.path.isdir(directory):
            continue
        total += sum(1 for name in os.listdir(directory) if name.endswith((".c", ".h")))
    return total


class Observed:
    """What one check_sources() call really did."""

    def __init__(self, failures, calls, checks_delta, stdout):
        self.failures = failures          # module failure list after the call
        self.calls = calls                # [(condition, message)] passed to check()
        self.checks_delta = checks_delta  # growth of the check() counter
        self.stdout = stdout

    @property
    def reviewed(self) -> list[tuple[str, int]]:
        """The reported (project-relative path, measured bytes) pairs, in print order."""
        found = []
        for line in self.stdout.splitlines():
            match = REVIEW_LINE.match(line)
            if match:
                found.append((match.group(1), int(match.group(2))))
        return found


def _run_check_sources(root: str) -> Observed:
    """Call the real check_sources() and observe check() stats plus real stdout."""
    check_artifacts.failures.clear()
    baseline = check_artifacts.checks
    calls: list[tuple[bool, str]] = []
    real_check = check_artifacts.check

    def spy(condition: bool, what: str) -> None:
        calls.append((bool(condition), what))
        real_check(condition, what)

    stream = io.StringIO()
    check_artifacts.check = spy
    try:
        with contextlib.redirect_stdout(stream):
            check_artifacts.check_sources(root)
        delta = check_artifacts.checks - baseline
        failures = list(check_artifacts.failures)
    finally:
        check_artifacts.check = real_check
        check_artifacts.checks = baseline
        check_artifacts.failures.clear()
    return Observed(failures, calls, delta, stream.getvalue())


class SmallTreeKeepsExistingChecks(unittest.TestCase):
    def test_small_source_passes_existing_checks(self):
        root = _fresh_root()
        _fixture(root)
        obs = _run_check_sources(root)
        self.assertEqual(obs.failures, [],
                         f"a small, well-formed tree must not fail: {obs.failures}")
        passed = {message for ok, message in obs.calls if ok}
        self.assertIn("vita_main.c defines the C entry point", passed)
        self.assertIn("vita_main.c exits through the Vita kernel", passed)
        self.assertEqual(obs.reviewed, [],
                         f"nothing is over the threshold: {obs.stdout}")


class ThresholdIsReviewNotFailure(unittest.TestCase):
    def test_exactly_65536_bytes_is_review_without_size_failure(self):
        root = _fresh_root()
        rel = "src/runtime/big_table.c"
        _fixture(root, {rel: b"x" * REVIEW_BYTES})
        obs = _run_check_sources(root)
        self.assertEqual(obs.failures, [],
                         f"over-threshold must stay non-fatal: {obs.failures}")
        # The real measured size and the project-relative path are printed.
        self.assertEqual(obs.reviewed, [(rel, REVIEW_BYTES)],
                         f"expected one review line:\n{obs.stdout}")
        self.assertEqual(os.stat(_abs(root, rel)).st_size, REVIEW_BYTES)
        for path, _size in obs.reviewed:
            self.assertFalse(os.path.isabs(path), f"path must stay relative: {path}")

    def test_size_never_reaches_the_check_gate(self):
        """The same checks run whether or not a file is over the threshold."""
        root_small = _fresh_root()
        _fixture(root_small)
        small = _run_check_sources(root_small)

        root_big = _fresh_root()
        rel = "src/runtime/big_table.c"
        _fixture(root_big, {rel: b"x" * (REVIEW_BYTES + 4096)})
        big = _run_check_sources(root_big)

        self.assertEqual(big.checks_delta, small.checks_delta,
                         "an oversized file must not add or remove a check() call")
        self.assertEqual([m for _ok, m in big.calls if rel in m], [],
                         "the oversized file must never be passed to check()")
        self.assertEqual(big.failures, [])
        self.assertEqual(big.reviewed, [(rel, REVIEW_BYTES + 4096)])

    def test_one_byte_under_threshold_is_not_reported(self):
        root = _fresh_root()
        rel = "src/runtime/nearly_big.c"
        _fixture(root, {rel: b"y" * (REVIEW_BYTES - 1)})
        obs = _run_check_sources(root)
        self.assertEqual(os.stat(_abs(root, rel)).st_size, REVIEW_BYTES - 1)
        self.assertEqual(obs.failures, [])
        self.assertEqual(obs.reviewed, [],
                         f"65535 B is under the threshold, do not raise it:\n{obs.stdout}")

    def test_only_production_dirs_and_c_h_files_are_reviewed(self):
        root = _fresh_root()
        _fixture(root, {
            "src/other/big_other.c": b"q" * (REVIEW_BYTES * 2),      # outside the 4 dirs
            "src/runtime/notes.txt": b"t" * (REVIEW_BYTES * 2),      # not C/H
        })
        obs = _run_check_sources(root)
        self.assertEqual(obs.failures, [])
        self.assertEqual(obs.reviewed, [],
                         f"out-of-scope files must not be reported:\n{obs.stdout}")


class MultipleOversizedAreAllReported(unittest.TestCase):
    def test_every_oversized_file_is_reported_deterministically(self):
        root = _fresh_root()
        files = {
            "src/runtime/big_runtime.c": b"a" * (REVIEW_BYTES + 1),
            "src/platform/vita/big_vita.h": b"b" * (REVIEW_BYTES * 2),
            "src/compat/3ds/big_bridge.c": b"c" * 70000,
        }
        _fixture(root, files)
        first = _run_check_sources(root)
        second = _run_check_sources(root)

        self.assertEqual(first.failures, [])
        expected = sorted((rel, len(data)) for rel, data in files.items())
        self.assertEqual(first.reviewed, expected,
                         f"all three oversized files must be listed:\n{first.stdout}")
        for rel, size in first.reviewed:
            self.assertEqual(os.stat(_abs(root, rel)).st_size, size,
                             f"{rel} must be reported with its actual bytes")
        self.assertEqual(first.reviewed, second.reviewed,
                         "the report order must be deterministic across runs")


class FunctionalChecksPreserved(unittest.TestCase):
    def test_missing_entry_source_still_fails(self):
        root = _fresh_root()
        _fixture(root)
        entry = _abs(root, "src/app/vita_main.c")
        os.remove(entry)
        obs = _run_check_sources(root)
        self.assertEqual([m for ok, m in obs.calls if not ok],
                         [f"entry point source present: {entry}"],
                         f"the missing entry must still be a failure: {obs.calls}")

    def test_entry_without_main_still_fails(self):
        root = _fresh_root()
        _fixture(root)
        _write(_abs(root, "src/app/vita_main.c"),
               "void not_main(void) { sceKernelExitProcess(0); }\n")
        obs = _run_check_sources(root)
        self.assertIn("vita_main.c defines the C entry point", obs.failures)
        self.assertNotIn("vita_main.c exits through the Vita kernel", obs.failures)

    def test_entry_without_kernel_exit_still_fails(self):
        root = _fresh_root()
        _fixture(root)
        _write(_abs(root, "src/app/vita_main.c"), "int main(void) { return 0; }\n")
        obs = _run_check_sources(root)
        self.assertIn("vita_main.c exits through the Vita kernel", obs.failures)
        self.assertNotIn("vita_main.c defines the C entry point", obs.failures)

    def test_oversized_file_does_not_mask_a_functional_failure(self):
        root = _fresh_root()
        rel = "src/runtime/big_table.c"
        _fixture(root, {rel: b"x" * (REVIEW_BYTES + 512)})
        _write(_abs(root, "src/app/vita_main.c"), "int main(void) { return 0; }\n")
        obs = _run_check_sources(root)
        self.assertIn("vita_main.c exits through the Vita kernel", obs.failures)
        self.assertEqual(obs.reviewed, [(rel, REVIEW_BYTES + 512)],
                         "the review notification is reported alongside the failure")


class OutputDoesNotOverclaim(unittest.TestCase):
    def test_review_output_claims_neither_approval_nor_bulk_data_absence(self):
        root = _fresh_root()
        _fixture(root, {"src/runtime/big_table.c": b"x" * REVIEW_BYTES})
        obs = _run_check_sources(root)
        self.assertEqual(len(obs.reviewed), 1)
        lowered = obs.stdout.lower()
        self.assertNotIn("approved", lowered,
                         f"size review must not read as acceptance:\n{obs.stdout}")
        self.assertNotIn("no source embeds bulk data", lowered,
                         "the old size-derived PASS wording must be gone")
        self.assertNotIn("result pass", lowered,
                         "check_sources() does not decide the run verdict")

    def test_enumeration_reports_the_files_actually_scanned(self):
        root = _fresh_root()
        _fixture(root, {"src/compat/3ds/extra.c": b"z" * 10,
                        "src/platform/vita/unused.h": b"w" * 10})
        obs = _run_check_sources(root)
        self.assertEqual(obs.failures, [])
        reported = [m for _ok, m in obs.calls if "found" in m]
        self.assertEqual(len(reported), 1,
                         f"exactly one enumeration check expected: {obs.calls}")
        match = re.search(r"found (\d+)", reported[0])
        self.assertIsNotNone(match, f"count must be printed: {reported[0]}")
        if match is None:
            # Explicit guard: never read a possibly-None match, never skip the case.
            self.fail(f"count must be printed: {reported[0]}")
        self.assertEqual(int(match.group(1)), _counted_sources(root),
                         "the enumeration count must match the files on disk")


if __name__ == "__main__":
    unittest.main()
