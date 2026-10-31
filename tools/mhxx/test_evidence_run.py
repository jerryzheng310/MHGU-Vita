#!/usr/bin/env python3
"""Unit tests for the exclusive ONE-shot evidence runner (evidence_run.py).

No original-game image, no capture and no gate is touched: every child here is
a real throwaway Python process in a temporary directory.  The tests assert the
mechanical properties the runner claims: an existing attempt path is refused
before the child starts (bytes/mtime frozen), each artifact is exclusive, the
recorded exit is the real child returncode (7 / -15 / None), and the inherited
environment is never serialised.
"""

from __future__ import annotations

import hashlib
import json
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import tempfile
import unittest

import evidence_run

HERE = pathlib.Path(__file__).resolve().parent
TOOL = HERE / "evidence_run.py"
PYTHON = sys.executable
POSIX = os.name == "posix"


def sha256(path) -> str:
    return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()


def snapshot(directory) -> dict:
    """Bytes + sha256 + mtime_ns of every file under ``directory``."""
    root = pathlib.Path(directory)
    return {path.relative_to(root).as_posix():
            (path.stat().st_size, sha256(path), path.stat().st_mtime_ns)
            for path in sorted(root.rglob("*")) if path.is_file()}


def load(path) -> dict:
    return json.loads(pathlib.Path(path).read_text(encoding="utf-8"))


class EvidenceRunTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = pathlib.Path(tempfile.mkdtemp(prefix="evidence-run-test-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)

    def attempt(self, name: str = "attempt") -> pathlib.Path:
        return self.tmp / name

    def run_child(self, argv, **kwargs):
        return evidence_run.run_once(self.attempt(), argv, **kwargs)

    def run_cli(self, *args):
        return subprocess.run([PYTHON, "-B", str(TOOL), *args],
                              capture_output=True, text=True, check=False)

    # ---- 1. success: real bytes, real metadata, split streams -------------
    def test_success_records_real_child_bytes_and_metadata(self) -> None:
        code = ("import sys\n"
                "sys.stdout.buffer.write(b'out-\\xff\\x00\\n')\n"
                "sys.stderr.buffer.write('err-\\u4e2d\\n'.encode('utf-8'))\n")
        record = self.run_child([PYTHON, "-c", code])
        out = self.attempt()
        self.assertEqual(record["status"], "child_exit_zero")
        self.assertEqual(record["child_returncode"], 0)
        self.assertIsNone(record["child_signal"])
        self.assertIsNone(record["spawn_error"])
        self.assertEqual((out / "exit.txt").read_text(encoding="utf-8"), "0\n")
        self.assertEqual((out / "stdout.bin").read_bytes(), b"out-\xff\x00\n")
        self.assertEqual((out / "stderr.bin").read_bytes(), b"err-\xe4\xb8\xad\n")
        self.assertEqual(record["stdout"]["bytes"], 7)
        self.assertEqual(record["stderr"]["bytes"], 8)
        self.assertEqual(record["stdout"]["sha256"], sha256(out / "stdout.bin"))
        self.assertEqual(record["stderr"]["sha256"], sha256(out / "stderr.bin"))
        self.assertNotEqual(record["stdout"]["sha256"], record["stderr"]["sha256"])

        started = load(out / "started.json")
        self.assertEqual(load(out / "result.json"), record)
        self.assertEqual(started["argv"], [PYTHON, "-c", code])
        self.assertEqual(started["cwd"], os.getcwd())
        self.assertEqual(started["env_override"], {})
        self.assertFalse(started["inherited_env_recorded"])
        self.assertFalse(started["shell"])
        self.assertIsNone(started["timeout_seconds"])
        self.assertEqual(started["launcher"]["sha256"], sha256(TOOL))
        self.assertEqual(started["launcher"]["version"], evidence_run.VERSION)
        self.assertNotIn("child_returncode", started)
        stamp = r"^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(\.\d+)?Z$"
        self.assertRegex(started["launcher_started_utc"], stamp)
        self.assertRegex(record["finished_utc"], stamp)
        self.assertIsInstance(record["child_pid"], int)
        self.assertGreater(record["child_pid"], 0)
        self.assertGreaterEqual(record["elapsed_seconds"], 0)

    # ---- 2. real nonzero exits are preserved, never parsed from stdout ----
    def test_child_exit_seven_is_preserved(self) -> None:
        record = self.run_child([PYTHON, "-c", "import sys; sys.exit(7)"])
        out = self.attempt()
        self.assertEqual(record["status"], "child_exit_nonzero")
        self.assertEqual(record["child_returncode"], 7)
        self.assertEqual(record["launcher_exit"], 7)
        self.assertEqual((out / "exit.txt").read_text(encoding="utf-8"), "7\n")
        self.assertTrue((out / "result.json").is_file())

    def test_stdout_pass_text_never_becomes_the_exit(self) -> None:
        record = self.run_child([PYTHON, "-c", "print('PASS'); import sys; sys.exit(5)"])
        self.assertEqual(record["child_returncode"], 5)
        self.assertEqual((self.attempt() / "stdout.bin").read_bytes(), b"PASS\n")

    # ---- 3. argv verbatim: spaces, no shell expansion, explicit cwd -------
    def test_argv_is_passed_verbatim_without_shell(self) -> None:
        code = "import os, sys; print(repr(sys.argv[1:]), os.getcwd())"
        work = self.tmp / "work dir"
        work.mkdir()
        record = self.run_child([PYTHON, "-c", code, "a b", "--out", "$HOME", "*"],
                                cwd=str(work))
        self.assertEqual(record["child_returncode"], 0)
        self.assertEqual((self.attempt() / "stdout.bin").read_text(encoding="utf-8"),
                         repr(["a b", "--out", "$HOME", "*"]) + " " + str(work) + "\n")
        self.assertEqual(record["cwd"], str(work))

    def test_nonexecutable_script_runs_through_the_interpreter(self) -> None:
        script = self.tmp / "probe script.py"
        script.write_text("import sys\nprint('hello', sys.argv[1])\n", encoding="utf-8")
        script.chmod(0o644)
        record = self.run_child([PYTHON, str(script), "x y"])
        self.assertEqual(record["child_returncode"], 0)
        self.assertEqual((self.attempt() / "stdout.bin").read_bytes(), b"hello x y\n")
        self.assertFalse(os.access(script, os.X_OK))

    # ---- 4. an existing attempt path is refused before the child starts ---
    def test_existing_directory_refused_before_child_starts(self) -> None:
        out = self.attempt()
        out.mkdir()
        marker = self.tmp / "marker"
        child = [PYTHON, "-c", f"open({str(marker)!r}, 'w').write('ran')"]
        before = snapshot(out)
        with self.assertRaises(evidence_run.AttemptExists):
            evidence_run.run_once(out, child)
        self.assertFalse(marker.exists())
        self.assertEqual(snapshot(out), before)
        self.assertEqual(list(out.iterdir()), [])

    def test_existing_file_dir_and_symlinks_are_refused_untouched(self) -> None:
        as_file = self.tmp / "file.out"
        as_file.write_text("old", encoding="utf-8")
        file_before = (as_file.stat().st_mtime_ns, sha256(as_file))
        empty = self.tmp / "empty.out"
        empty.mkdir()
        dir_before = empty.stat().st_mtime_ns
        link_target = self.tmp / "target.out"
        link_target.mkdir()
        as_link = self.tmp / "link.out"
        as_link.symlink_to(link_target, target_is_directory=True)
        broken = self.tmp / "broken.out"
        broken.symlink_to(self.tmp / "absent.out")
        for path in (as_file, empty, as_link, broken):
            with self.assertRaises(evidence_run.AttemptExists, msg=str(path)):
                evidence_run.run_once(path, [PYTHON, "-c", "pass"])
        self.assertEqual((as_file.stat().st_mtime_ns, sha256(as_file)), file_before)
        self.assertEqual(as_file.read_text(encoding="utf-8"), "old")
        self.assertEqual(empty.stat().st_mtime_ns, dir_before)
        self.assertEqual(list(empty.iterdir()), [])
        self.assertTrue(as_link.is_symlink())
        self.assertTrue(broken.is_symlink())
        self.assertFalse(broken.exists())

    def test_duplicate_success_and_duplicate_failure_are_refused(self) -> None:
        ok = self.attempt("dup-ok")
        evidence_run.run_once(ok, [PYTHON, "-c", "print('one')"])
        ok_before = snapshot(ok)
        with self.assertRaises(evidence_run.AttemptExists):
            evidence_run.run_once(ok, [PYTHON, "-c", "print('two')"])
        self.assertEqual(snapshot(ok), ok_before)

        failed = self.attempt("dup-fail")
        evidence_run.run_once(failed, [PYTHON, "-c", "import sys; sys.exit(9)"])
        fail_before = snapshot(failed)
        with self.assertRaises(evidence_run.AttemptExists):
            evidence_run.run_once(failed, [PYTHON, "-c", "import sys; sys.exit(0)"])
        self.assertEqual(snapshot(failed), fail_before)
        self.assertEqual((failed / "exit.txt").read_text(encoding="utf-8"), "9\n")

    def test_started_only_attempt_is_unknown_and_not_repaired(self) -> None:
        out = self.attempt()
        out.mkdir()
        (out / "started.json").write_text('{"status": "started"}\n', encoding="utf-8")
        (out / "stdout.bin").write_bytes(b"partial")
        before = snapshot(out)
        with self.assertRaises(evidence_run.AttemptExists):
            evidence_run.run_once(out, [PYTHON, "-c", "pass"])
        self.assertEqual(snapshot(out), before)
        self.assertFalse((out / "result.json").exists())
        self.assertFalse((out / "exit.txt").exists())

    # ---- 5. signal vs spawn failure vs normal exit ------------------------
    @unittest.skipUnless(POSIX, "POSIX signal semantics required")
    def test_child_sigterm_keeps_negative_returncode(self) -> None:
        code = "import os, signal; os.kill(os.getpid(), signal.SIGTERM)"
        record = self.run_child([PYTHON, "-c", code])
        out = self.attempt()
        self.assertEqual(record["status"], "child_signalled_by_signal")
        self.assertEqual(record["child_returncode"], -signal.SIGTERM)
        self.assertEqual(record["child_signal"], 15)
        self.assertEqual((out / "exit.txt").read_text(encoding="utf-8"), "-15\n")
        self.assertEqual(record["launcher_exit"], 128 + 15)

    def test_spawn_failure_records_none_not_a_child_exit(self) -> None:
        missing = str(self.tmp / "absent-binary-xyz")
        record = self.run_child([missing, "arg"])
        out = self.attempt()
        self.assertEqual(record["status"], "spawn_failed")
        self.assertIsNone(record["child_returncode"])
        self.assertIsNone(record["child_signal"])
        self.assertIsNone(record["child_pid"])
        self.assertEqual(record["spawn_error"]["type"], "FileNotFoundError")
        self.assertTrue(record["spawn_error"]["message"])
        self.assertEqual((out / "exit.txt").read_text(encoding="utf-8"), "none\n")
        self.assertEqual(record["launcher_exit"], evidence_run.EXIT_SPAWN_FAILED)
        self.assertEqual(load(out / "result.json")["spawn_error"], record["spawn_error"])
        self.assertEqual(record["stdout"]["bytes"], 0)

    # ---- 6. environment: explicit override only, no inherited dump --------
    def test_only_explicit_env_override_is_passed_and_recorded(self) -> None:
        canary = "mhgu-test-value-7f3a"
        os.environ["MHGU_TEST_SECRET"] = canary
        self.addCleanup(os.environ.pop, "MHGU_TEST_SECRET", None)
        before_env = dict(os.environ)
        record = self.run_child([PYTHON, "-c", "import os; print(os.environ['CPATH'])"],
                                env={"CPATH": "/isolated/headers"})
        out = self.attempt()
        self.assertEqual(dict(os.environ), before_env)
        self.assertEqual((out / "stdout.bin").read_text(encoding="utf-8"), "/isolated/headers\n")
        started = load(out / "started.json")
        self.assertEqual(started["env_override"], {"CPATH": "/isolated/headers"})
        self.assertNotIn(canary, json.dumps(record))
        for path in out.iterdir():
            self.assertNotIn(canary, path.read_bytes().decode("latin-1"), msg=str(path))

    def test_unlisted_env_override_is_refused_before_the_attempt_exists(self) -> None:
        with self.assertRaises(evidence_run.LauncherError):
            evidence_run.run_once(self.attempt(), [PYTHON, "-c", "pass"],
                                  env={"AWS_SECRET_ACCESS_KEY": "x"})
        with self.assertRaises(evidence_run.LauncherError):
            evidence_run.run_once(self.attempt(), [])
        self.assertFalse(self.attempt().exists())

    # ---- 7. CLI: real exit propagation, distinct launcher codes -----------
    def test_cli_propagates_real_exit_and_refuses_reuse(self) -> None:
        out = self.attempt()
        first = self.run_cli("--out", str(out), "--", PYTHON, "-c", "import sys; sys.exit(3)")
        self.assertEqual(first.returncode, 3, first.stderr)
        self.assertEqual((out / "exit.txt").read_text(encoding="utf-8"), "3\n")
        before = snapshot(out)
        second = self.run_cli("--out", str(out), "--", PYTHON, "-c", "import sys; sys.exit(0)")
        self.assertEqual(second.returncode, evidence_run.EXIT_ATTEMPT_EXISTS)
        self.assertIn("refusing to reuse", second.stderr)
        self.assertEqual(snapshot(out), before)

    def test_cli_launcher_codes_are_distinct_from_child_exits(self) -> None:
        bad_shape = self.run_cli("--out", str(self.tmp / "cli-bad"), PYTHON, "-c", "pass")
        self.assertEqual(bad_shape.returncode, evidence_run.EXIT_LAUNCHER_ERROR)
        self.assertFalse((self.tmp / "cli-bad").exists())
        missing = self.run_cli("--out", str(self.attempt()), "--", str(self.tmp / "absent"))
        self.assertEqual(missing.returncode, evidence_run.EXIT_SPAWN_FAILED)
        self.assertEqual((self.attempt() / "exit.txt").read_text(encoding="utf-8"), "none\n")

    @unittest.skipUnless(POSIX, "POSIX signal semantics required")
    def test_cli_forwards_signal_as_128_plus_signal(self) -> None:
        out = self.attempt()
        done = self.run_cli("--out", str(out), "--", PYTHON, "-c",
                            "import os, signal; os.kill(os.getpid(), signal.SIGTERM)")
        self.assertEqual(done.returncode, 143, done.stderr)
        self.assertEqual((out / "exit.txt").read_text(encoding="utf-8"), "-15\n")
        self.assertEqual(load(out / "result.json")["child_returncode"], -15)

    def test_cli_env_override_and_cwd(self) -> None:
        work = self.tmp / "cli wd"
        work.mkdir()
        done = self.run_cli("--out", str(self.attempt()), "--cwd", str(work),
                            "--env", "CPATH=/cpath/isolated", "--",
                            PYTHON, "-c", "import os; print(os.environ['CPATH'], os.getcwd())")
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual((self.attempt() / "stdout.bin").read_text(encoding="utf-8"),
                         f"/cpath/isolated {work}\n")
        started = load(self.attempt() / "started.json")
        self.assertEqual(started["env_override"], {"CPATH": "/cpath/isolated"})
        self.assertEqual(started["cwd"], str(work))


if __name__ == "__main__":
    unittest.main()
