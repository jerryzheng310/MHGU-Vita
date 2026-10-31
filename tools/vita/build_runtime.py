#!/usr/bin/env python3
"""Build the PSV runtime into a guaranteed-fresh output directory, then verify it.

The wrapper exists because the build recipe can only be trusted if its output
directory was empty and if a package really landed in it.  Both halves are
enforced here, and neither can be redirected from the command line:

  fresh side
    * the output path must resolve inside ``build/psv-runtime/``;
    * it is created with an atomic exclusive mkdir, so an existing directory,
      regular file, symbolic link or broken symbolic link are all refused;
    * every check runs BEFORE anything is created, so a refusal leaves the disk
      exactly as it was and does not create the new directory either.

  no-redirect side
    * make is never given free-form arguments.  Only named options are accepted
      (``--vitasdk``, ``--overlay``, ``--source-date-epoch``); any extra argument,
      make flag, target, ``--eval``, ``KEY=VALUE`` or repeated option is refused,
      and values may not contain make/shell expansion characters;
    * ``OUT=`` is the first assignment and is fixed by this wrapper, so nothing
      the caller can express may override it.

  verified-success side
    * make exiting 0 is not success.  The artifacts must exist in THIS directory
      as non-symlink, non-empty regular files, and the existing
      ``check_artifacts.py`` must accept the package.  Anything else is a
      non-zero exit, never a warning followed by 0.

This wrapper never deletes anything.  There is deliberately no clean mode: the
build recipe has no generic ``rm -rf $(OUT)`` for the same reason.

usage: build_runtime.py --out build/psv-runtime/<new-name>
                        [--vitasdk DIR] [--overlay DIR] [--source-date-epoch N]

Exit codes:
    0  built and verified
   90  safety refusal (bad/unsafe path, forbidden argument) - nothing created
   91  make succeeded but the package is missing, empty, a symlink, or rejected
   92  make could not be started
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
from typing import NoReturn

EXIT_REFUSED = 90
EXIT_INCOMPLETE = 91
EXIT_SPAWN_FAILED = 92

ALLOWED_SUBDIR = os.path.join("build", "psv-runtime")

# Absolutely resolved so that a caller emptying PATH cannot stop the artifact
# checker from running.
PYTHON = shutil.which("python3") or "python3"

OPTIONS = ("--out", "--vitasdk", "--overlay", "--source-date-epoch")
# Characters that would let a value be re-interpreted by make or a shell, or
# that would split/short-circuit the invocation.
FORBIDDEN_VALUE_CHARS = "$`\n\r\t"

# Everything a real build must leave behind, all of it inside the new directory.
REQUIRED_ARTIFACTS = (
    "mhxx-runtime.vpk",
    "mhxx-runtime.elf",
    "mhxx-runtime.velf",
    "eboot.bin",
    "param.sfo",
    "build-identity.txt",
)


def repo_root() -> str:
    return os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


class Refused(Exception):
    """A safety refusal: reported on stderr and exits with EXIT_REFUSED."""


def refuse(message: str) -> NoReturn:
    """Refuse and never return: NoReturn lets callers narrow honestly."""
    raise Refused(message)


class _Parser(argparse.ArgumentParser):
    """argparse that reports through the refusal path instead of exiting 2."""

    def error(self, message: str) -> NoReturn:  # noqa: D102 - argparse hook
        raise Refused(message)


def single(name: str, values: list[str] | None) -> str | None:
    """Collapse an append-list to one value, refusing a repeated option."""
    if values is None:
        return None
    if len(values) > 1:
        refuse(f"option given more than once: {name}")
    return values[0]


def required_single(name: str, values: list[str] | None) -> str:
    """Like single(), but the caller guarantees the value is present.

    Returning ``str`` (not ``str | None``) is the point: the None case is
    rejected here, at run time, so the type is narrowed honestly instead of
    being papered over with a cast, an assert-any or a type-ignore.
    """
    value = single(name, values)
    if value is None:
        refuse(f"{name} is required")
    return value


def check_value(name: str, value: str | None) -> str | None:
    """Reject empty values and anything make or a shell could expand."""
    if value is None:
        return None
    if value == "":
        refuse(f"{name} must not be empty")
    for char in FORBIDDEN_VALUE_CHARS:
        if char in value:
            refuse(f"{name} must not contain {char!r} (make/shell expansion is not allowed): "
                   f"{value!r}")
    return value


def validate_out(root: str, out_arg: str) -> str:
    """Return the absolute output path, or refuse. Creates nothing."""
    if not out_arg:
        refuse("--out is required")
    out = os.path.normpath(out_arg if os.path.isabs(out_arg) else os.path.join(root, out_arg))
    if not os.path.basename(out):
        refuse(f"--out must name a new directory, got {out_arg!r}")

    allowed_root = os.path.realpath(os.path.join(root, ALLOWED_SUBDIR))
    real_parent = os.path.realpath(os.path.dirname(out))
    if os.path.commonpath([real_parent, allowed_root]) != allowed_root:
        refuse(f"--out must stay inside {ALLOWED_SUBDIR}/, got {out_arg!r}")
    if real_parent == allowed_root and os.path.realpath(out) == allowed_root:
        refuse(f"--out must be a child of {ALLOWED_SUBDIR}/, not the directory itself")

    # Checked explicitly, before any directory is created, so a refusal cannot
    # leave a new parent chain behind.  lexists() also catches broken symlinks.
    if os.path.lexists(out):
        refuse(f"output already exists, refusing to reuse it: {out}")
    return out


def create_fresh(out: str) -> None:
    """Create only the new leaf directory; a racing entry is still refused."""
    try:
        os.makedirs(os.path.dirname(out), exist_ok=True)
        os.mkdir(out)
    except FileExistsError:
        refuse(f"output already exists, refusing to reuse it: {out}")
    except OSError as exc:
        refuse(f"cannot create output directory {out}: {exc}")


def make_command(root: str, out: str, vitasdk: str | None, overlay: str | None,
                 epoch: str | None) -> list[str]:
    """Build argv: OUT is the first assignment and cannot be overridden."""
    runtime_dir = os.path.join(root, "src", "platform", "vita", "runtime")
    command = ["make", "-C", runtime_dir, f"OUT={out}"]
    if vitasdk is not None:
        command.append(f"VITASDK={vitasdk}")
    if overlay is not None:
        command.append(f"OVERLAY={overlay}")
    if epoch is not None:
        command.append(f"SOURCE_DATE_EPOCH={epoch}")
    return command


def verify_artifacts(out: str) -> list[str]:
    """Return the list of problems with the artifact set (empty means good)."""
    problems: list[str] = []
    for name in REQUIRED_ARTIFACTS:
        path = os.path.join(out, name)
        if not os.path.lexists(path):
            problems.append(f"{name}: missing")
        elif os.path.islink(path):
            problems.append(f"{name}: is a symbolic link")
        elif not os.path.isfile(path):
            problems.append(f"{name}: not a regular file")
        elif os.path.getsize(path) == 0:
            problems.append(f"{name}: empty")
    return problems


def run_artifact_checker(root: str, out: str) -> int:
    """Run the existing checker; its output goes to the same stdout/stderr."""
    checker = os.path.join(root, "tools", "vita", "check_artifacts.py")
    result = subprocess.run([PYTHON, checker, out], cwd=root, check=False)
    return result.returncode


def main(argv: list[str] | None = None) -> int:
    try:
        # action="append" makes a repeated option visible as a list longer than
        # one, which is what lets duplicates be refused instead of silently
        # taking the last value.  argv=None means the real process argv, read by
        # argparse itself.
        parser = _Parser(description="Build the PSV runtime into a guaranteed-fresh directory.",
                         allow_abbrev=False)
        parser.add_argument("--out", action="append", required=True)
        parser.add_argument("--vitasdk", action="append")
        parser.add_argument("--overlay", action="append")
        parser.add_argument("--source-date-epoch", dest="epoch", action="append")
        args, unknown = parser.parse_known_args(argv)
        if unknown:
            # Covers make flags, targets, --eval, KEY=VALUE and anything else.
            refuse(f"unexpected argument(s): {' '.join(unknown)}; "
                   "only --out/--vitasdk/--overlay/--source-date-epoch are accepted")

        out_arg = required_single("--out", args.out)
        vitasdk = check_value("--vitasdk", single("--vitasdk", args.vitasdk))
        overlay = check_value("--overlay", single("--overlay", args.overlay))
        epoch = check_value("--source-date-epoch", single("--source-date-epoch", args.epoch))

        root = repo_root()
        out = validate_out(root, out_arg)
        create_fresh(out)
    except Refused as exc:
        # fd 2 directly: the refusal contract must not depend on anything else.
        os.write(2, f"error: {exc}\n".encode())
        return EXIT_REFUSED

    print(f"build_runtime: fresh output {out}", flush=True)
    command = make_command(root, out, vitasdk, overlay, epoch)
    print("build_runtime: " + " ".join(command), flush=True)
    try:
        result = subprocess.run(command, cwd=root, check=False)
    except OSError as exc:
        print(f"build_runtime: cannot start make: {exc}", flush=True)
        return EXIT_SPAWN_FAILED
    if result.returncode != 0:
        print(f"build_runtime: build FAILED rc={result.returncode}; "
              "output left in place for inspection", flush=True)
        return result.returncode

    problems = verify_artifacts(out)
    if problems:
        print("build_runtime: build reported success but the package is incomplete:",
              flush=True)
        for problem in problems:
            print(f"  {problem}", flush=True)
        return EXIT_INCOMPLETE

    checker_rc = run_artifact_checker(root, out)
    if checker_rc != 0:
        print(f"build_runtime: artifact verification FAILED rc={checker_rc}", flush=True)
        return EXIT_INCOMPLETE

    print("build_runtime: package verified", flush=True)
    print("build_runtime: build identity follows", flush=True)
    with open(os.path.join(out, "build-identity.txt"), encoding="utf-8") as handle:
        for line in handle:
            print("  " + line.rstrip("\n"), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
