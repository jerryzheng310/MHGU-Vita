#!/usr/bin/env python3
"""Guard + contract tests for tools/vita/build_runtime.py.

The wrapper's value is that a "successful" run cannot happen unless a real build
produced a real package in a directory that was empty before it started.  These
tests attack that contract from both sides:

  refusal side   - the output path is unsafe or already exists;
  contract side  - make is invoked in a way that could redirect or fake the
                   build (OUT override, -n, --eval, unknown target, duplicated
                   option, make expansion inside a value), or make exits 0
                   without producing a complete, regular-file artifact set.

Every refusal must exit 90 and must not create, modify or re-timestamp anything.
Every contract breach must exit non-zero -- never a printed warning plus 0.

A fake ``make`` on PATH is used throughout, so these cases never start a real
build.  The stub seeds artifacts into the OUT directory it is given, which makes
the missing / empty / symlink / fake-content cases real rather than simulated.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
import tempfile

EXIT_REFUSED = 90
# Resolved once, absolutely: some cases deliberately empty PATH so that make
# cannot be found, and the test itself must still be able to launch Python.
PYTHON = shutil.which("python3") or "python3"
FILE_MODE = 0x1ED  # 0755, written in hex to avoid octal literals

# The stub records its argv, finds OUT=<dir> in it, and seeds artifacts there
# according to FAKE_MAKE_MODE.  FAKE_MAKE_MODE=none reproduces "exit 0 but
# nothing built".
STUB = """#!/bin/sh
printf "%s\\n" "$@" >> "$FAKE_MAKE_LOG"
out=""
for a in "$@"; do
  case "$a" in
    OUT=*) out="${a#OUT=}";;
  esac
done
if [ -n "$out" ]; then
  case "${FAKE_MAKE_MODE:-none}" in
    empty)
      for f in mhxx-runtime.vpk mhxx-runtime.elf eboot.bin param.sfo build-identity.txt; do
        : > "$out/$f"
      done
      ;;
    symlink)
      ln -s "$FAKE_MAKE_SYMLINK_TARGET" "$out/mhxx-runtime.vpk"
      for f in mhxx-runtime.elf eboot.bin param.sfo build-identity.txt; do
        printf 'x' > "$out/$f"
      done
      ;;
    complete)
      for f in mhxx-runtime.vpk mhxx-runtime.elf eboot.bin param.sfo build-identity.txt; do
        printf 'not a real artifact' > "$out/$f"
      done
      ;;
  esac
fi
exit "${FAKE_MAKE_RC:-0}"
"""


def repo_root() -> str:
    return os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def fingerprint(path: str) -> tuple[int, int, str]:
    """(size, mtime_ns, sha256) — used to prove a refusal changed nothing."""
    stat = os.stat(path)
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        digest.update(handle.read())
    return (stat.st_size, stat.st_mtime_ns, digest.hexdigest())


def run_wrapper(root: str, args: list[str], env_extra: dict[str, str] | None = None):
    command = [PYTHON, os.path.join(root, "tools", "vita", "build_runtime.py"), *args]
    env = dict(os.environ)
    env.update(env_extra or {})
    return subprocess.run(command, cwd=root, capture_output=True, env=env, check=False)


def make_fake_make(base: str, make_rc: int = 0, mode: str = "none") -> tuple[dict[str, str], str]:
    """Put a fake ``make`` first on PATH; it records argv and seeds artifacts."""
    bindir = os.path.join(base, "fakebin")
    os.makedirs(bindir, exist_ok=True)
    script = os.path.join(bindir, "make")
    with open(script, "w", encoding="utf-8") as handle:
        handle.write(STUB)
    os.chmod(script, FILE_MODE)
    symlink_target = os.path.join(base, "symlink-source.bin")
    with open(symlink_target, "wb") as handle:
        handle.write(b"real bytes behind the link")
    log = os.path.join(base, "make-argv.log")
    env = {
        "PATH": bindir + os.pathsep + os.environ.get("PATH", ""),
        "FAKE_MAKE_LOG": log,
        "FAKE_MAKE_RC": str(make_rc),
        "FAKE_MAKE_MODE": mode,
        "FAKE_MAKE_SYMLINK_TARGET": symlink_target,
    }
    return env, log


class Case:
    def __init__(self, name: str):
        self.name = name
        self.ok = True

    def check(self, condition: bool, what: str) -> None:
        if condition:
            print(f"PASS {self.name}: {what}")
        else:
            self.ok = False
            print(f"FAIL {self.name}: {what}")


# ---------------------------------------------------------------- refusal side
def case_existing_dir(root: str, base: str) -> Case:
    case = Case("existing-dir")
    target = os.path.join(base, "existing-dir")
    os.makedirs(target)
    sentinel = os.path.join(target, "stale-artifact.bin")
    with open(sentinel, "wb") as handle:
        handle.write(b"stale payload that must not be reused")
    before = fingerprint(sentinel)
    rc = run_wrapper(root, ["--out", target]).returncode
    case.check(rc == EXIT_REFUSED, f"refuses an existing directory (rc={rc})")
    case.check(fingerprint(sentinel) == before, "stale file bytes and mtime unchanged")
    return case


def case_existing_file(root: str, base: str) -> Case:
    case = Case("existing-file")
    target = os.path.join(base, "existing-file")
    with open(target, "wb") as handle:
        handle.write(b"i am a file, not a directory")
    before = fingerprint(target)
    rc = run_wrapper(root, ["--out", target]).returncode
    case.check(rc == EXIT_REFUSED, f"refuses an existing regular file (rc={rc})")
    case.check(fingerprint(target) == before, "existing file bytes and mtime unchanged")
    return case


def case_symlink(root: str, base: str) -> Case:
    case = Case("existing-symlink")
    target = os.path.join(base, "existing-symlink")
    real = os.path.join(base, "symlink-target")
    os.makedirs(real, exist_ok=True)
    sentinel = os.path.join(real, "keep.bin")
    with open(sentinel, "wb") as handle:
        handle.write(b"behind the symlink")
    if os.path.lexists(target):
        os.unlink(target)
    os.symlink(real, target)
    before = fingerprint(sentinel)
    rc = run_wrapper(root, ["--out", target]).returncode
    case.check(rc == EXIT_REFUSED, f"refuses an existing symlink (rc={rc})")
    case.check(os.path.islink(target), "symlink left in place")
    case.check(fingerprint(sentinel) == before, "symlink target contents unchanged")
    return case


def case_broken_symlink(root: str, base: str) -> Case:
    case = Case("broken-symlink")
    target = os.path.join(base, "broken-symlink")
    if os.path.lexists(target):
        os.unlink(target)
    os.symlink(os.path.join(base, "does-not-exist"), target)
    rc = run_wrapper(root, ["--out", target]).returncode
    case.check(rc == EXIT_REFUSED, f"refuses a broken symlink (rc={rc})")
    case.check(os.path.islink(target), "broken symlink left in place")
    return case


def case_outside_root(root: str) -> Case:
    case = Case("outside-root")
    target = os.path.join(root, "build", "wrapper-outside-root-must-not-exist")
    rc = run_wrapper(root, ["--out", target]).returncode
    case.check(rc == EXIT_REFUSED, f"refuses a path outside build/psv-runtime (rc={rc})")
    case.check(not os.path.exists(target), "nothing was created outside the allowed root")
    return case


# --------------------------------------------------------------- contract side
def _expect_refused_before_make(root: str, base: str, name: str, args: list[str]) -> Case:
    case = Case(name)
    env, log = make_fake_make(base)
    fresh = os.path.join(base, "-".join([name, "fresh"]))
    rc = run_wrapper(root, ["--out", fresh, *args], env).returncode
    case.check(rc == EXIT_REFUSED, f"refused with rc={rc}")
    case.check(not os.path.exists(fresh), "fresh output was not created")
    case.check(not os.path.exists(log), "make was never started")
    return case


def case_missing_out(root: str, base: str) -> Case:
    """No --out at all must be a refusal, not a traceback or a default path."""
    case = Case("missing-out")
    env, log = make_fake_make(base)
    rc = run_wrapper(root, ["--vitasdk", "/usr/local/vitasdk"], env).returncode
    case.check(rc == EXIT_REFUSED, f"refuses when --out is absent (rc={rc})")
    case.check(not os.path.exists(log), "make was never started")
    return case


def case_out_override(root: str, base: str) -> Case:
    """`-- OUT=<old>` used to be appended last, so make's last assignment won."""
    case = Case("out-override")
    env, log = make_fake_make(base)
    fresh = os.path.join(base, "override-fresh")
    old = os.path.join(base, "override-old")
    os.makedirs(old)
    sentinel = os.path.join(old, "keep.bin")
    with open(sentinel, "wb") as handle:
        handle.write(b"old build must stay untouched")
    before = fingerprint(sentinel)

    rc = run_wrapper(root, ["--out", fresh, "--", f"OUT={old}"], env).returncode
    case.check(rc == EXIT_REFUSED, f"refuses an OUT override attempt (rc={rc})")
    case.check(not os.path.exists(fresh), "fresh output was not created on refusal")
    case.check(fingerprint(sentinel) == before, "old output untouched (bytes and mtime)")
    case.check(not os.path.exists(log), "make was never started on a refusal")
    return case


def case_make_flag_rejected(root: str, base: str) -> Case:
    return _expect_refused_before_make(root, base, "make-flag", ["--", "-n"])


def case_eval_rejected(root: str, base: str) -> Case:
    return _expect_refused_before_make(root, base, "make-eval", ["--", "--eval=OUT=nope"])


def case_unknown_target_rejected(root: str, base: str) -> Case:
    """`print-config` exits 0 without building anything."""
    return _expect_refused_before_make(root, base, "unknown-target", ["--", "print-config"])


def case_duplicate_option(root: str, base: str) -> Case:
    case = Case("duplicate-option")
    env, log = make_fake_make(base)
    first = os.path.join(base, "dup-a")
    second = os.path.join(base, "dup-b")
    rc = run_wrapper(root, ["--out", first, "--out", second], env).returncode
    case.check(rc == EXIT_REFUSED, f"refuses a duplicated --out (rc={rc})")
    case.check(not os.path.exists(first) and not os.path.exists(second),
               "neither output was created")
    case.check(not os.path.exists(log), "make was never started")
    return case


def case_dollar_in_value(root: str, base: str) -> Case:
    """A make expansion in a value could redirect the build."""
    return _expect_refused_before_make(root, base, "dollar-injection",
                                       ["--vitasdk", "$(touch pwned)"])


def case_make_exit_zero_without_artifacts(root: str, base: str) -> Case:
    """make exit 0 but nothing produced: must NOT be reported as built."""
    case = Case("make-no-artifacts")
    env, _ = make_fake_make(base, make_rc=0, mode="none")
    fresh = os.path.join(base, "no-artifacts-fresh")
    result = run_wrapper(root, ["--out", fresh], env)
    case.check(result.returncode != 0,
               f"fails when make exits 0 without artifacts (rc={result.returncode})")
    case.check(b"vpk=present" not in result.stdout, "does not claim the vpk is present")
    return case


def case_make_spawn_failure(root: str, base: str) -> Case:
    """No make on PATH at all: a real spawn failure, not a fake success."""
    case = Case("make-spawn-failure")
    empty = os.path.join(base, "empty-bin")
    os.makedirs(empty, exist_ok=True)
    fresh = os.path.join(base, "spawn-fresh")
    result = run_wrapper(root, ["--out", fresh], {"PATH": empty})
    case.check(result.returncode != 0,
               f"surfaces a make spawn failure as non-zero (rc={result.returncode})")
    case.check(b"vpk=present" not in result.stdout, "does not claim success")
    return case


def case_empty_artifact(root: str, base: str) -> Case:
    """Zero-byte artifacts must not pass as a package."""
    case = Case("empty-artifact")
    env, _ = make_fake_make(base, make_rc=0, mode="empty")
    fresh = os.path.join(base, "empty-artifact-fresh")
    result = run_wrapper(root, ["--out", fresh], env)
    case.check(result.returncode != 0,
               f"fails when artifacts are empty (rc={result.returncode})")
    return case


def case_symlink_artifact(root: str, base: str) -> Case:
    """An artifact that is a symlink must not pass as a built file."""
    case = Case("symlink-artifact")
    env, _ = make_fake_make(base, make_rc=0, mode="symlink")
    fresh = os.path.join(base, "symlink-artifact-fresh")
    result = run_wrapper(root, ["--out", fresh], env)
    case.check(result.returncode != 0,
               f"fails when an artifact is a symlink (rc={result.returncode})")
    return case


def case_fake_content_rejected(root: str, base: str) -> Case:
    """All files present and non-empty but bogus: the real checker must reject."""
    case = Case("fake-content")
    env, _ = make_fake_make(base, make_rc=0, mode="complete")
    fresh = os.path.join(base, "fake-content-fresh")
    result = run_wrapper(root, ["--out", fresh], env)
    case.check(result.returncode != 0,
               f"fails when artifacts are not a real package (rc={result.returncode})")
    case.check(b"not a real artifact" not in result.stdout, "does not echo fake payloads")
    return case


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Guard and contract tests for build_runtime.py.")
    parser.parse_args(argv)
    root = repo_root()
    parent = os.path.join(root, "build", "psv-runtime")
    os.makedirs(parent, exist_ok=True)
    base = tempfile.mkdtemp(prefix="wrapper-fixtures-", dir=parent)
    print(f"wrapper fixtures: {base}")

    cases = [
        # refusal side: nothing may be created or modified
        case_existing_dir(root, base),
        case_existing_file(root, base),
        case_symlink(root, base),
        case_broken_symlink(root, base),
        case_outside_root(root),
        # contract side: make must not be redirectable or fakeable
        case_missing_out(root, base),
        case_out_override(root, base),
        case_make_flag_rejected(root, base),
        case_eval_rejected(root, base),
        case_unknown_target_rejected(root, base),
        case_duplicate_option(root, base),
        case_dollar_in_value(root, base),
        case_make_exit_zero_without_artifacts(root, base),
        case_make_spawn_failure(root, base),
        case_empty_artifact(root, base),
        case_symlink_artifact(root, base),
        case_fake_content_rejected(root, base),
    ]

    failed = [case.name for case in cases if not case.ok]
    print(f"\n{len(cases)} wrapper cases, {len(failed)} failing")
    if failed:
        print("RESULT FAIL")
        return 1
    print("RESULT PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
