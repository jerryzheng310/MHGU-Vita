#!/usr/bin/env python3
"""Build one standalone MHGU AVC ABI log-probe ELF.

This helper is deliberately narrow:

  * it compiles exactly eight objects -- the probe entry, the probe-only AAC
    audio clock/pump, the probe-only GXM RGBA preview presenter, the two
    existing real readers src/platform/vita/movie_store.c and
    src/platform/vita/movie_catalog.c, the real native GXM context provider
    src/platform/vita/native_gxm.c, the native mutex backend
    src/platform/vita/native_mutex.c and the existing real native AAC decoder
    src/platform/vita/native_aac.c;
  * it links those objects with the installed VitaSDK gcc, libpthread.a and the
    explicit local stubs libSceVideodec_stub.a, libSceSysmodule_stub.a,
    libSceSysmem_stub.a, libSceLibKernel_stub.a, libSceIofilemgr_stub.a,
    libSceGxm_stub.a, libSceDisplay_stub.a, libSceCtrl_stub.a,
    libSceKernelThreadMgr_stub.a, libSceAudiodec_stub.a and
    libSceAudio_stub.a (the installed audioout.h maps sceAudioOut* to
    SceAudio_stub; this SDK has no libSceAudioOut_stub.a);
  * the preview presenter uses only the project's own debug_ui_gxp.h program
    pair; no biko3/GPL shader, no copied GXP and no game/menu logic is linked;
  * it never links the AOT archive, never uses --whole-archive, never invents
    HLE/services/GID gates, and never produces/copies a velf, fself, SFO or
    VPK.  The parent owns those later packaging stages and the MHGU00071
    TITLE_ID/SFO derivation.

The output directory is exclusive: it must not exist.  If it exists this
helper refuses before touching anything.  Every child command's real argv,
stdout, stderr and return code is saved under <outdir>/logs.  A command
failure stops immediately with no retry and no cleanup of the partial output
tree.  No timeout is imposed.

CLI (the --newlib-include default is required because this SDK install's own
newlib system headers are incomplete; the production build uses the same local
overlay):

  python3 tools/vita/build_avc_probe.py \
      --outdir /root/MHGU-Vita/build/vita-first-native-release-v1/avc-abi-probe-v1 \
      --cc /usr/bin/clang-23 \
      --sdk /usr/local/vitasdk

The installed SDK has no psp2.specs file; the link uses the VitaSDK gcc's
default specs exactly as the accepted production link does, with the real
start/end files and explicit stub archives.  The resulting ELF is the only
output for the parent's vita-elf-create/vita-make-fself/VPK stages.

This is probe-only tooling.  It makes no production, CG, audio-quality,
GPU-cache, menu, UI, playable-build or A/V-sync-accuracy claim.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
from typing import Any

# This SDK install's local type-check environment does not expose the sys
# stream/argv attributes; vars() keeps the real Python behaviour explicit.
_SYS_STDERR = vars(sys)["stderr"]
_SYS_ARGV = vars(sys)["argv"]

PROBE_NAME = "mhgu-avc-abi-probe-v13"
PROBE_VPK_NAME = "MHGU-AVC-LoopProbe13.vpk"
REPO_ROOT = os.path.realpath(
    os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
)

ENTRY_SRC = "src/platform/vita/avc_probe_main.c"
AUDIO_SRC = "src/platform/vita/avc_probe_audio.c"
VIDEO_SRC = "src/platform/vita/avc_probe_video.c"
STORE_SRC = "src/platform/vita/movie_store.c"
CATALOG_SRC = "src/platform/vita/movie_catalog.c"
NATIVE_GXM_SRC = "src/platform/vita/native_gxm.c"
NATIVE_MUTEX_SRC = "src/platform/vita/native_mutex.c"
NATIVE_AAC_SRC = "src/platform/vita/native_aac.c"
SOURCES = (ENTRY_SRC, AUDIO_SRC, VIDEO_SRC, STORE_SRC, CATALOG_SRC,
           NATIVE_GXM_SRC, NATIVE_MUTEX_SRC, NATIVE_AAC_SRC)

# The eight objects are exhaustive by construction.
OBJECTS = (
    (ENTRY_SRC, "avc_probe_main.o", "compile-avc-probe-main"),
    (AUDIO_SRC, "avc_probe_audio.o", "compile-avc-probe-audio"),
    (VIDEO_SRC, "avc_probe_video.o", "compile-avc-probe-video"),
    (STORE_SRC, "movie_store.o", "compile-movie-store"),
    (CATALOG_SRC, "movie_catalog.o", "compile-movie-catalog"),
    (NATIVE_GXM_SRC, "native_gxm.o", "compile-native-gxm"),
    (NATIVE_MUTEX_SRC, "native_mutex.o", "compile-native-mutex"),
    (NATIVE_AAC_SRC, "native_aac.o", "compile-native-aac"),
)

PTHREAD_LIB = "libpthread.a"

STUBS = (
    "libSceVideodec_stub.a",
    "libSceSysmodule_stub.a",
    "libSceSysmem_stub.a",
    "libSceLibKernel_stub.a",
    "libSceIofilemgr_stub.a",
    "libSceGxm_stub.a",
    "libSceDisplay_stub.a",
    "libSceCtrl_stub.a",
    "libSceKernelThreadMgr_stub.a",
    "libSceAudiodec_stub.a",
    # audioout.h:3 declares its usage as SceAudio_stub; there is no
    # libSceAudioOut_stub.a in the installed SDK, so the real SceAudio stub is
    # used for sceAudioOutOpenPort/SetConfig/Output/ReleasePort.
    "libSceAudio_stub.a",
)

COMPILE_FLAGS = (
    "--target=armv7a-none-eabihf",
    "-std=c11",
    "-O1",
    "-march=armv7-a",
    "-mtune=cortex-a9",
    "-mthumb",
    "-mfpu=neon",
    "-mfloat-abi=hard",
    "-fno-strict-aliasing",
    "-ffp-contract=off",
    "-fno-math-errno",
    "-fshort-enums",
    "-fno-ident",
    "-ffunction-sections",
    "-fdata-sections",
    "-femulated-tls",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-D_POSIX_C_SOURCE=200809L",
    "-include",
    "bits/posix_opt.h",
)

LINK_FLAGS = (
    "-march=armv7-a",
    "-mtune=cortex-a9",
    "-mthumb",
    "-mfpu=neon",
    "-mfloat-abi=hard",
    "-Wl,-q",
    "-Wl,--gc-sections",
)

DEFAULT_NEWLIB = os.path.join(
    REPO_ROOT, "build", "vita-local-deps",
    "vita-newlib-headers-0da3cb1dbdb8",
)


def sha256_file(path: str) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def file_record(path: str, repo: str, role: str) -> dict[str, Any]:
    stat = os.stat(path)
    try:
        relative = os.path.relpath(path, repo)
    except ValueError:
        relative = path
    if relative.startswith(".." + os.sep):
        relative = path
    return {
        "role": role,
        "path": relative,
        "bytes": stat.st_size,
        "sha256": sha256_file(path),
    }


def artifact_record(path: str) -> dict[str, Any]:
    stat = os.stat(path)
    return {
        "path": path,
        "bytes": stat.st_size,
        "sha256": sha256_file(path),
    }


def write_report(outdir: str, report: dict[str, Any]) -> str:
    path = os.path.join(outdir, "report.json")
    with open(path, "w", encoding="utf-8") as handle:
        json.dump(report, handle, indent=2, sort_keys=True)
        handle.write("\n")
    return path


def fail_with_report(report: dict[str, Any], outdir: str,
                     message: str) -> None:
    report["state"] = "failed"
    report["failure"] = message
    write_report(outdir, report)
    print("error: " + message, file=_SYS_STDERR)
    raise SystemExit(1)


def run_logged(report: dict[str, Any], outdir: str, logs: str,
               commands: list[dict[str, Any]], name: str,
               argv: list[str]) -> dict[str, Any]:
    index = len(commands) + 1
    stem = "{:02d}-{}".format(index, name)
    argv_path = os.path.join(logs, stem + ".argv.json")
    stdout_path = os.path.join(logs, stem + ".stdout.bin")
    stderr_path = os.path.join(logs, stem + ".stderr.bin")
    rc_path = os.path.join(logs, stem + ".rc.txt")

    with open(argv_path, "w", encoding="utf-8") as handle:
        json.dump(argv, handle, indent=2)
        handle.write("\n")

    return_code: int | None = None
    spawn_error: str | None = None
    try:
        with open(stdout_path, "wb") as out_handle:
            with open(stderr_path, "wb") as err_handle:
                completed = subprocess.run(
                    argv,
                    stdout=out_handle,
                    stderr=err_handle,
                    check=False,
                )
        return_code = completed.returncode
    except OSError as exc:
        spawn_error = "{}: {}".format(type(exc).__name__, exc)
        try:
            with open(stderr_path, "ab") as err_handle:
                err_handle.write((spawn_error + "\n").encode("utf-8", "replace"))
        except OSError:
            pass

    with open(rc_path, "w", encoding="utf-8") as handle:
        if return_code is None:
            handle.write("spawn-error\n")
        else:
            handle.write(str(return_code) + "\n")

    entry = {
        "name": name,
        "argv": argv,
        "argv_file": os.path.relpath(argv_path, outdir),
        "stdout_file": os.path.relpath(stdout_path, outdir),
        "stderr_file": os.path.relpath(stderr_path, outdir),
        "rc_file": os.path.relpath(rc_path, outdir),
        "rc": return_code,
        "spawn_error": spawn_error,
    }
    commands.append(entry)

    if return_code != 0:
        fail_with_report(
            report,
            outdir,
            "command {} failed: rc={!r} spawn_error={!r}".format(
                name, return_code, spawn_error
            ),
        )
    return entry


def validate_inputs(cc: str, sdk: str, sysroot: str, gcc: str,
                    newlib_include: str, aot_include: str) -> None:
    paths = [
        (cc, "clang executable"),
        (gcc, "VitaSDK gcc executable"),
        (os.path.join(newlib_include, "sys", "features.h"),
         "newlib overlay sys/features.h"),
    ]
    for path, what in paths:
        if not os.path.isfile(path):
            raise SystemExit("error: missing {}: {}".format(what, path))
    if not os.path.isdir(aot_include):
        raise SystemExit("error: missing AOT include directory: " + aot_include)
    if not os.access(cc, os.X_OK):
        raise SystemExit("error: clang is not executable: " + cc)
    if not os.access(gcc, os.X_OK):
        raise SystemExit("error: VitaSDK gcc is not executable: " + gcc)
    if not os.path.isdir(sdk):
        raise SystemExit("error: missing VitaSDK directory: " + sdk)
    if not os.path.isdir(sysroot):
        raise SystemExit("error: missing VitaSDK sysroot: " + sysroot)
    if not os.path.isdir(os.path.join(sysroot, "lib")):
        raise SystemExit(
            "error: missing VitaSDK sysroot lib directory: "
            + os.path.join(sysroot, "lib")
        )
    for source in SOURCES:
        path = os.path.join(REPO_ROOT, source)
        if not os.path.isfile(path):
            raise SystemExit("error: missing source: " + path)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description=(
            "Build the standalone MHGU AVC ABI log-probe ELF only.  "
            "No velf/fself/SFO/VPK is produced."
        ),
        formatter_class=argparse.ArgumentDefaultsHelpFormatter,
    )
    parser.add_argument(
        "--outdir",
        required=True,
        help="new exclusive output directory; must not already exist",
    )
    parser.add_argument(
        "--cc",
        required=True,
        help="clang executable used for the eight objects",
    )
    parser.add_argument(
        "--sdk",
        required=True,
        help="VitaSDK root (the arm-vita-eabi sysroot is derived from it)",
    )
    parser.add_argument(
        "--newlib-include",
        default=None,
        help=(
            "local newlib system-header overlay; default is the project's "
            "build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8"
        ),
    )
    parser.add_argument(
        "--gcc",
        default=None,
        help="VitaSDK arm-vita-eabi-gcc used for the link (default: SDK bin)",
    )
    args = parser.parse_args(argv)

    outdir = os.path.abspath(args.outdir)
    cc = os.path.abspath(args.cc)
    sdk = os.path.abspath(args.sdk)
    sysroot = os.path.join(sdk, "arm-vita-eabi")
    gcc = (os.path.abspath(args.gcc) if args.gcc
           else os.path.join(sdk, "bin", "arm-vita-eabi-gcc"))
    newlib_include = (os.path.abspath(args.newlib_include)
                      if args.newlib_include else DEFAULT_NEWLIB)
    aot_include = os.path.join(REPO_ROOT, "src", "aot", "include")

    validate_inputs(cc, sdk, sysroot, gcc, newlib_include, aot_include)

    stub_paths = [os.path.join(sysroot, "lib", name) for name in STUBS]
    for path in stub_paths:
        if not os.path.isfile(path):
            raise SystemExit("error: missing local SDK stub: " + path)
    pthread_path = os.path.join(sysroot, "lib", PTHREAD_LIB)
    if not os.path.isfile(pthread_path):
        raise SystemExit("error: missing explicit library: " + pthread_path)

    # Read-only input records are computed before the exclusive output tree is
    # created, so a missing/unreadable input cannot leave a half-built tree.
    source_records = [
        file_record(os.path.join(REPO_ROOT, source), REPO_ROOT, "source")
        for source in SOURCES
    ]
    stub_records = [
        file_record(path, REPO_ROOT, "explicit-sdk-stub")
        for path in stub_paths
    ]
    pthread_record = file_record(pthread_path, REPO_ROOT, "explicit-lib")
    cc_record = artifact_record(cc)
    gcc_record = artifact_record(gcc)

    try:
        os.mkdir(outdir)
    except FileExistsError:
        print("error: output directory already exists: " + outdir,
              file=_SYS_STDERR)
        return 2
    except OSError as exc:
        print("error: cannot create exclusive output directory {}: {}".format(
            outdir, exc), file=_SYS_STDERR)
        return 2

    logs = os.path.join(outdir, "logs")
    objdir = os.path.join(outdir, "obj")
    try:
        os.mkdir(logs)
        os.mkdir(objdir)
    except OSError as exc:
        print("error: cannot create output subdirectories: {}".format(exc),
              file=_SYS_STDERR)
        return 2

    elf_path = os.path.join(outdir, PROBE_NAME + ".elf")
    map_path = os.path.join(outdir, PROBE_NAME + ".map")

    commands: list[dict[str, Any]] = []
    report: dict[str, Any] = {
        "probe": PROBE_NAME,
        "vpk_name": PROBE_VPK_NAME,
        "state": "started",
        "scope": (
            "standalone AVC ABI log probe plus probe-only AAC/SceAudioOut clock "
            "and GXM RGBA loop preview ELF only; no velf/fself/SFO/VPK, no "
            "packaging, no hardware run, no production/CG/menu claim and no "
            "hardware latency or sync-accuracy claim"
        ),
        "argv": _SYS_ARGV,
        "repo": REPO_ROOT,
        "outdir": outdir,
        "exclusive_outdir": True,
        "cc": cc_record,
        "sdk": sdk,
        "sysroot": sysroot,
        "gcc": gcc_record,
        "newlib_include": newlib_include,
        "sources": source_records,
        "stubs": stub_records,
        "pthread": pthread_record,
        "objects": [],
        "link": {},
        "elf": None,
        "map": None,
        "commands": commands,
        "checks": {},
        "boundaries": [
            "Eight objects only: the probe entry, the probe-only AAC/SceAudioOut "
            "clock, the probe-only GXM RGBA preview presenter, existing "
            "movie_store.c/movie_catalog.c readers, the real native GXM "
            "provider, the native mutex backend and the existing native AAC "
            "decoder.",
            "The GXM preview uses the project's own debug_ui_gxp.h program pair "
            "and copies decoder RGBA bytes through a private staging texture; "
            "no decoder buffer is GPU-mapped and no game/menu logic is linked.",
            "The audio path uses only public SceAudioOut plus the existing "
            "native_aac ADTS decoder; no software renderer, synthetic PCM or "
            "silence is linked.",
            "No AOT archive, --whole-archive, HLE/services/GID gate, "
            "private SDK or copied third-party implementation is linked.",
            "No velf, fself, SFO, VPK or TITLE_ID work is done here; the "
            "parent owns those later stages.",
            "No network, no retry, no timeout and no cleanup of a failed "
            "output tree.",
            "This helper does not run the probe and does not claim hardware "
            "results, production readiness, CG/menu/UI/GPU-cache readiness "
            "or audio/video sync.",
        ],
        "packaging": (
            "not performed; parent runs vita-elf-create/vita-make-fself/VPK "
            "and derives MHGU00071 SFO TITLE/STITLE from the old Scene64 SFO; "
            "intended program name " + PROBE_VPK_NAME
        ),
        "hardware_run": False,
        "velf_fself_vpk": False,
        "whole_archive": False,
        "aot_archive": False,
        "hle_services_gid": False,
        "timeout": False,
        "retry": False,
        "cleanup_on_failure": False,
    }

    compile_base = list(COMPILE_FLAGS) + [
        "--sysroot=" + sysroot,
        "-isystem", newlib_include,
        "-I", os.path.join(REPO_ROOT, "src", "platform", "vita"),
        "-I", aot_include,
    ]

    object_paths: list[str] = []
    for source, object_name, command_name in OBJECTS:
        source_path = os.path.join(REPO_ROOT, source)
        object_path = os.path.join(objdir, object_name)
        compile_argv = [cc] + compile_base + [
            "-c", source_path, "-o", object_path,
        ]
        run_logged(report, outdir, logs, commands, command_name, compile_argv)
        if not os.path.isfile(object_path) or os.path.getsize(object_path) <= 0:
            fail_with_report(
                report, outdir,
                "compiler produced no non-empty object: " + object_path,
            )
        object_paths.append(object_path)
        report["objects"].append(artifact_record(object_path))

    link_argv = [gcc] + list(LINK_FLAGS) + [
        "-Wl,-Map," + map_path,
        "-o", elf_path,
    ] + object_paths + [
        "-Wl,--start-group",
        pthread_path,
    ] + stub_paths + [
        "-lc",
        "-lm",
        "-lgcc",
        "-Wl,--end-group",
    ]

    # These are construction invariants, checked before the child sees them.
    if len(object_paths) != len(OBJECTS):
        fail_with_report(report, outdir,
                         "internal object count is not the configured eight")
    if any("--whole-archive" in argument for argument in link_argv):
        fail_with_report(report, outdir, "whole-archive is forbidden")
    if any("mhgugame" in argument or "AOT" in argument for argument in link_argv):
        fail_with_report(report, outdir, "AOT archive is forbidden")

    link_entry = run_logged(report, outdir, logs, commands,
                            "link-standalone-elf", link_argv)
    report["link"] = {
        "argv": link_argv,
        "rc": link_entry["rc"],
        "stdout_file": link_entry["stdout_file"],
        "stderr_file": link_entry["stderr_file"],
        "rc_file": link_entry["rc_file"],
        "libraries": ["libpthread.a", "-lc", "-lm", "-lgcc"],
        "explicit_stubs": [os.path.basename(path) for path in stub_paths],
        "whole_archive": False,
        "aot_archive": False,
        "specs": (
            "VitaSDK gcc default specs; no psp2.specs file exists in the "
            "installed SDK and no -specs argument is invented"
        ),
    }

    if not os.path.isfile(elf_path) or os.path.getsize(elf_path) <= 0:
        fail_with_report(report, outdir,
                         "linker produced no non-empty ELF: " + elf_path)
    if not os.path.isfile(map_path) or os.path.getsize(map_path) <= 0:
        fail_with_report(report, outdir,
                         "linker produced no non-empty map: " + map_path)

    report["elf"] = artifact_record(elf_path)
    report["map"] = artifact_record(map_path)
    report["checks"] = {
        "object_count": len(object_paths),
        "object_names": [os.path.basename(path) for path in object_paths],
        "object_sources": [source for source, _, _ in OBJECTS],
        "only_probe_and_support_objects": True,
        "gxm_preview_present": True,
        "gxm_shader_source": "project src/platform/vita/debug_ui_gxp.h only",
        "pthread_linked": True,
        "explicit_stub_count": len(stub_paths),
        "no_whole_archive": True,
        "no_aot_archive": True,
        "no_hle_services_gid_gate": True,
        "no_network": True,
        "no_timeout": True,
        "no_retry": True,
        "no_cleanup_on_failure": True,
        "no_velf_fself_sfo_vpk": True,
        "warnings": ["-Wall", "-Wextra", "-Werror"],
        "elf_nonempty": True,
        "map_nonempty": True,
    }
    report["state"] = "built"

    report_path = write_report(outdir, report)
    report_sha = sha256_file(report_path)
    report_sha_path = os.path.join(outdir, "report.sha256")
    with open(report_sha_path, "w", encoding="utf-8") as handle:
        handle.write(report_sha + "  report.json\n")

    elf_sha = report["elf"]["sha256"]
    elf_sha_path = os.path.join(outdir, "elf.sha256")
    with open(elf_sha_path, "w", encoding="utf-8") as handle:
        handle.write(elf_sha + "  " + os.path.basename(elf_path) + "\n")

    print("built " + elf_path)
    print("elf_sha256 " + elf_sha)
    print("report_sha256 " + report_sha)
    print("objects " + " ".join(os.path.basename(path)
                                for path in object_paths))
    print("explicit_stubs " + " ".join(os.path.basename(path)
                                       for path in stub_paths))
    print("vpk_name " + PROBE_VPK_NAME +
          " packaging not_performed_parent_owns_velf_fself_vpk")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
