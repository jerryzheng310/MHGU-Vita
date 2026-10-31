#!/usr/bin/env python3
"""One-shot exclusive evidence runner: run ONE argv and record the REAL child exit.

Why this exists: earlier capture rounds overwrote failed preflight/postflight
logs under the same filename and lost a v0 attempt, so failure and success could
no longer be told apart.  This tool never reuses an attempt directory, never
rewrites an outcome and never fabricates a child exit code.

Mechanical contract (see docs/compatibility/evidence-runs.md):
  * ``os.mkdir(out, exist_ok=False)`` runs BEFORE the command: an existing
    directory, file or (broken) symlink at ``--out`` aborts with a non-zero
    launcher exit before anything is started, and touches no old byte/mtime.
  * every artifact is opened with mode ``'x'``/``'xb'`` (exclusive); the child
    receives the real ``stdout.bin``/``stderr.bin`` binary file descriptors, so
    sizes/SHA-256 come from the bytes actually written, not a re-rendered log.
  * ``started.json`` (argv, cwd, explicit env override, launcher version+SHA,
    UTC before spawn) is written once before spawn and never rewritten;
    ``result.json`` and ``exit.txt`` are separate new files written after the
    child is reaped.
  * the recorded exit is the real ``Popen.returncode``: ``>= 0`` normal exit,
    ``< 0`` killed by signal ``-rc`` (kept negative, e.g. ``-15``), ``None``
    when the child never started (``spawn_error``).  ``exit.txt`` holds that raw
    value; the launcher's own process exit code is a separate field/CLI code
    (``128+signal`` for a signalled child, because a Unix process cannot exit
    negative).
  * no shell, no pipes, no timeout, no retry, no PASS parsing, no automatic
    repair, no delete/rename/reuse of an old attempt.  ``stdin`` is DEVNULL.
  * only explicit non-secret env overrides (``--env CPATH=...``) are passed and
    recorded; the inherited environment is never dumped or serialised.
"""

from __future__ import annotations

import datetime as dt
import hashlib
import json
import os
import subprocess
import sys
import time
from contextlib import ExitStack

VERSION = "1.0.0"
LAUNCHER_NAME = "evidence_run.py"
# Deliberately tiny: project verification knobs that are not secrets.  Inherited
# env (PI_*/tokens/keys) is passed through untouched but never recorded.
ALLOWED_ENV = ("CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "PYTHONPATH",
               "PYTHONDONTWRITEBYTECODE", "LC_ALL", "TZ")
EXIT_ATTEMPT_EXISTS = 91
EXIT_SPAWN_FAILED = 92
EXIT_LAUNCHER_ERROR = 90
MAX_ERROR_TEXT = 400


class LauncherError(Exception):
    """Bad invocation or artifact problem: no child was started."""


class AttemptExists(LauncherError):
    """The attempt path already exists: refuse before starting anything."""


def _utc():
    return dt.datetime.now(dt.UTC).isoformat(timespec="microseconds").replace("+00:00", "Z")


def _sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _bounded(text):
    flat = " ".join(str(text).split())
    return flat if len(flat) <= MAX_ERROR_TEXT else flat[:MAX_ERROR_TEXT] + "..."


def _new_json(path, payload):
    with open(path, "x", encoding="utf-8") as handle:
        json.dump(payload, handle, indent=2)
        handle.write("\n")


def _file_record(path):
    stat = os.stat(path)
    return {"file": os.path.basename(path), "bytes": stat.st_size, "sha256": _sha256_file(path)}


def run_once(out_dir, argv, cwd=None, env=None):
    """Launch ``argv`` exactly once in a new ``out_dir``; return the result record."""
    argv = [str(item) for item in argv]
    if not argv:
        raise LauncherError("empty command argv")
    overrides = dict(env or {})
    refused = sorted(set(overrides) - set(ALLOWED_ENV))
    if refused:
        raise LauncherError("env override not allowlisted (secret/inherited env is never recorded): "
                            + ", ".join(refused))
    out_dir = os.path.abspath(out_dir)
    parent = os.path.dirname(out_dir)
    try:
        if parent:
            os.makedirs(parent, exist_ok=True)  # only the given path's parents, no tree scan
        os.mkdir(out_dir)  # atomic exclusive: refuses dir/file/symlink including a broken link
    except FileExistsError:
        raise AttemptExists(f"attempt path already exists: {out_dir}") from None
    except OSError as exc:
        raise LauncherError(f"cannot create attempt directory {out_dir}: {exc}") from None

    started_utc = _utc()
    effective_cwd = os.path.abspath(cwd) if cwd is not None else os.getcwd()
    launcher = {"name": LAUNCHER_NAME, "version": VERSION,
                "sha256": _sha256_file(os.path.abspath(__file__))}
    started = {
        "status": "started",
        "launcher": launcher,
        "argv": argv,
        "cwd": effective_cwd,
        "env_override": overrides,
        "inherited_env_recorded": False,
        "env_note": "only explicit non-secret overrides are passed/recorded; inherited env is not serialised",
        "stdin": "DEVNULL",
        "shell": False,
        "timeout_seconds": None,
        "launcher_started_utc": started_utc,
        "timestamp_note": "launcher-observed UTC bounds, not a kernel spawn timestamp",
    }
    _new_json(os.path.join(out_dir, "started.json"), started)

    child_env = dict(os.environ)
    child_env.update(overrides)
    record = {
        "status": "spawn_failed", "attempt_dir": out_dir, "argv": argv, "cwd": effective_cwd,
        "launcher": launcher, "child_pid": None, "child_returncode": None, "child_signal": None,
        "spawn_error": None, "started_utc": started_utc, "finished_utc": None,
        "elapsed_seconds": None, "stdout": None, "stderr": None, "exit_record": "none",
        "launcher_exit": EXIT_SPAWN_FAILED, "shell": False, "timeout_seconds": None,
    }
    spawn_error = None
    child = None
    clock = time.monotonic()
    with ExitStack() as stack:
        # Exclusive binary fds handed straight to the child; a context manager
        # cannot own them across spawn, so they close right after wait().
        stdout_fd = stack.enter_context(open(os.path.join(out_dir, "stdout.bin"), "xb"))
        stderr_fd = stack.enter_context(open(os.path.join(out_dir, "stderr.bin"), "xb"))
        try:
            child = subprocess.Popen(argv, cwd=cwd, env=child_env, stdin=subprocess.DEVNULL,
                                     stdout=stdout_fd, stderr=stderr_fd, shell=False, close_fds=True)
        except OSError as exc:  # child never started: no child exit code exists, do not invent one
            spawn_error = {"type": type(exc).__name__, "message": _bounded(exc)}
        returncode = child.wait() if child is not None else None
    elapsed = round(time.monotonic() - clock, 6)
    for name in ("stdout", "stderr"):
        record[name] = _file_record(os.path.join(out_dir, name + ".bin"))

    if child is None:
        record.update(spawn_error=spawn_error, finished_utc=_utc(), elapsed_seconds=elapsed)
        record["exit_note"] = "no child process was started; exit_record is 'none', not a child exit"
    else:
        code = returncode
        assert code is not None  # child exists => wait() returned an int; type narrowing only
        record.update(child_pid=child.pid, child_returncode=code,
                      elapsed_seconds=elapsed, finished_utc=_utc(), exit_record=str(code))
        if code < 0:
            record["status"] = "child_signalled_by_signal"
            record["child_signal"] = -code
            record["launcher_exit"] = 128 - code
            record["exit_note"] = "record keeps the negative child returncode; launcher exit is 128+signal"
        elif code == 0:
            record["status"] = "child_exit_zero"
            record["launcher_exit"] = 0
        else:
            record["status"] = "child_exit_nonzero"
            record["launcher_exit"] = code

    try:
        _new_json(os.path.join(out_dir, "result.json"), record)
        with open(os.path.join(out_dir, "exit.txt"), "x", encoding="utf-8") as handle:
            handle.write(record["exit_record"] + "\n")
    except OSError as exc:
        raise LauncherError(f"attempt left without an outcome record (unknown, do not reuse): {exc}") from exc
    return record


def parse_cli(argv):
    """Split launcher options from the exact command argv; '--' is mandatory."""
    if "--" not in argv:
        raise LauncherError("missing '--'; usage: evidence_run.py --out NEW_ATTEMPT_DIR "
                            "[--cwd ROOT] [--env NAME=VALUE] -- command argv...")
    cut = argv.index("--")
    head, command = argv[:cut], argv[cut + 1:]
    if not command:
        raise LauncherError("missing command argv after '--'")
    options = {"out": None, "cwd": None, "env": {}}
    index = 0
    while index < len(head):
        flag = head[index]
        if flag not in ("--out", "--cwd", "--env"):
            raise LauncherError(f"unknown or misplaced option before '--': {flag}")
        if index + 1 >= len(head):
            raise LauncherError(f"{flag} needs a value")
        value = head[index + 1]
        index += 2
        if flag == "--out":
            options["out"] = value
        elif flag == "--cwd":
            options["cwd"] = value
        else:
            name, sep, text = value.partition("=")
            if not name or not sep:
                raise LauncherError(f"--env needs NAME=VALUE, got {value!r}")
            options["env"][name] = text
    if not options["out"]:
        raise LauncherError("--out NEW_ATTEMPT_DIR is required")
    return options, command


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    try:
        options, command = parse_cli(argv)
        record = run_once(options["out"], command, cwd=options["cwd"], env=options["env"])
    except AttemptExists as exc:
        print(f"error: refusing to reuse an attempt: {exc}", file=sys.stderr)
        return EXIT_ATTEMPT_EXISTS
    except LauncherError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return EXIT_LAUNCHER_ERROR
    print(f"status={record['status']} child_returncode={record['child_returncode']} "
          f"launcher_exit={record['launcher_exit']} attempt={record['attempt_dir']}", file=sys.stderr)
    return record["launcher_exit"]


if __name__ == "__main__":
    sys.exit(main())
