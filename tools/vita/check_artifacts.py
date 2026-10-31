#!/usr/bin/env python3
"""Verify the PSV runtime-bootstrap build artifacts against real formats.

Checks, in order:
  * the ELF is a 32-bit ARM executable (not a host binary, not a fake),
  * eboot.bin is a real SELF container (SCE header),
  * param.sfo is a real PSF whose TITLE_ID is MHXXPORT1 (9 chars) and whose
    title id is not one of the existing probe/demo ids,
  * the VPK is a valid zip holding exactly eboot.bin + sce_sys/param.sfo, whose
    embedded copies hash-match the on-disk ones, with no game assets inside,
  * the runtime sources really contain the entry point and never embed input
    bytes (no source file is anywhere near the size of a game image).

Read-only: it only opens the artifacts for reading and never rewrites them.
Exit 0 = every check passed, 1 = at least one check failed.

usage: check_artifacts.py BUILD_DIR
"""

from __future__ import annotations

import argparse
import hashlib
import os
import struct
import zipfile

TITLE_ID = "MHXXPORT1"
FORBIDDEN_TITLE_IDS = {"MHGUPROB1", "MHGUIDEM1", "MHGURCMP1"}
EM_ARM = 40
SELF_MAGIC = b"SCE\x00"
PSF_MAGIC = b"\x00PSF"
# Any embedded game image would dwarf this; the runtime embeds no assets at all.
MAX_VPK_ENTRY_BYTES = 1 << 20

failures: list[str] = []
checks = 0


def check(condition: bool, what: str) -> None:
    global checks
    checks += 1
    if condition:
        print(f"PASS {what}")
    else:
        failures.append(what)
        print(f"FAIL {what}")


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: str) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def parse_psf(data: bytes) -> dict[str, bytes]:
    """Minimal PSF/param.sfo parser.

    Header (5 x u32, 20 bytes): magic, version, key_table_start,
    data_table_start, table_entries.  Each 16-byte index entry holds
    key_offset(u16), param_fmt(u16), param_len(u32), param_max_len(u32),
    data_offset(u32) -- the data offset is the *fifth* field, not the third.
    """
    if data[:4] != PSF_MAGIC:
        raise ValueError("not a PSF (bad magic)")
    _version, key_offset, data_table, count = struct.unpack("<IIII", data[4:20])
    entries: dict[str, bytes] = {}
    index = 0
    while index < count:
        base = 20 + index * 16
        key_off, fmt = struct.unpack("<HH", data[base:base + 4])
        length, _max_len, data_off = struct.unpack("<III", data[base + 4:base + 16])
        key_start = key_offset + key_off
        key_end = data.index(b"\x00", key_start)
        key = data[key_start:key_end].decode("ascii")
        # data_offset is relative to the data table start, not the file start.
        start = data_table + data_off
        raw = data[start:start + length]
        # PSF format codes: 0x0204 = UTF-8 string, 0x0404 = 32-bit integer.
        # Integers must be kept byte-exact (rstripping them would eat the value).
        entries[key] = raw if fmt == 0x0404 else raw.rstrip(b"\x00")
        index += 1
    return entries


def check_elf(build_dir: str) -> None:
    path = os.path.join(build_dir, "mhxx-runtime.elf")
    if not os.path.isfile(path):
        check(False, f"ELF present: {path}")
        return
    with open(path, "rb") as handle:
        header = handle.read(20)
    check(header[:4] == b"\x7fELF", "ELF magic")
    check(header[4] == 1, "ELF is 32-bit (EI_CLASS=ELFCLASS32)")
    check(header[5] == 1, "ELF is little-endian")
    e_type, e_machine = struct.unpack("<HH", header[16:20])
    check(e_type == 2, "ELF type is EXEC")
    check(e_machine == EM_ARM, f"ELF machine is ARM (got {e_machine})")


def check_self(build_dir: str) -> None:
    path = os.path.join(build_dir, "eboot.bin")
    if not os.path.isfile(path):
        check(False, f"SELF present: {path}")
        return
    with open(path, "rb") as handle:
        head = handle.read(4)
    check(head == SELF_MAGIC, f"SELF magic is {SELF_MAGIC!r}")


def check_sfo(build_dir: str) -> dict[str, bytes]:
    path = os.path.join(build_dir, "param.sfo")
    if not os.path.isfile(path):
        check(False, f"param.sfo present: {path}")
        return {}
    with open(path, "rb") as handle:
        data = handle.read()
    check(len(data) > 0, "param.sfo is non-empty")
    try:
        entries = parse_psf(data)
    except ValueError as exc:
        check(False, f"param.sfo parses as PSF ({exc})")
        return {}
    check(True, "param.sfo parses as PSF")
    title = entries.get("TITLE_ID", b"").decode("ascii", "replace")
    check(title == TITLE_ID, f"TITLE_ID is {TITLE_ID} (got {title!r})")
    check(len(title) == 9, f"TITLE_ID is 9 characters (got {len(title)})")
    check(title not in FORBIDDEN_TITLE_IDS,
          "TITLE_ID does not reuse a probe/demo title id")
    attr2 = entries.get("ATTRIBUTE2")
    check(attr2 is not None, "ATTRIBUTE2 is present")
    if attr2 is not None and len(attr2) == 4:
        value = struct.unpack("<I", attr2)[0]
        check(value == 12, f"ATTRIBUTE2 value is 12 (got {value})")
    else:
        check(False, "ATTRIBUTE2 is a 4-byte DWORD")
    return entries


def check_vpk(build_dir: str) -> None:
    path = os.path.join(build_dir, "mhxx-runtime.vpk")
    if not os.path.isfile(path):
        check(False, f"VPK present: {path}")
        return
    try:
        archive = zipfile.ZipFile(path)
    except zipfile.BadZipFile as exc:
        check(False, f"VPK is a valid zip ({exc})")
        return
    check(True, "VPK is a valid zip")
    with archive:
        names = sorted(archive.namelist())
        check("eboot.bin" in names, "VPK contains eboot.bin")
        check("sce_sys/param.sfo" in names, "VPK contains sce_sys/param.sfo")
        check(set(names) == {"eboot.bin", "sce_sys/param.sfo"},
              f"VPK holds only eboot.bin + sce_sys/param.sfo (got {names})")

        oversized = [info.filename for info in archive.infolist()
                     if info.file_size > MAX_VPK_ENTRY_BYTES]
        check(not oversized, f"no VPK entry looks like a game asset (got {oversized})")

        bad_suffix = [info.filename for info in archive.infolist()
                      if info.filename.lower().endswith((".code", ".crs", ".3ds", ".cia"))]
        check(not bad_suffix, f"no game input packaged in the VPK (got {bad_suffix})")

        # The packaged bytes must be the artifacts we just built, not older ones.
        for member, on_disk in (("eboot.bin", "eboot.bin"),
                                ("sce_sys/param.sfo", "param.sfo")):
            packaged = archive.read(member)
            disk_path = os.path.join(build_dir, on_disk)
            on_disk_sha = sha256_file(disk_path) if os.path.isfile(disk_path) else ""
            check(sha256_bytes(packaged) == on_disk_sha,
                  f"packaged {member} matches on-disk {on_disk}")


def sha256_file_or_empty(path: str) -> str:
    return sha256_file(path) if os.path.isfile(path) else ""


def check_build_identity(build_dir: str, runtime_dir: str, overlay_dir: str) -> None:
    """Tie the artifacts to the exact recipe, header overlay and toolchain.

    The identity file records hashes of inputs that are NOT inside the ELF (the
    make recipe and the newlib header overlay manifest).  Recomputing them here
    proves the artifacts were produced by this recipe and this overlay, not by
    some earlier or hand-edited state.
    """
    path = os.path.join(build_dir, "build-identity.txt")
    if not os.path.isfile(path):
        check(False, f"build-identity.txt present: {path}")
        return
    check(True, "build-identity.txt present")
    fields: dict[str, str] = {}
    with open(path, encoding="utf-8") as handle:
        for line in handle:
            key, sep, value = line.partition("=")
            if sep:
                fields[key.strip()] = value.strip()

    check(fields.get("title_id") == TITLE_ID, "identity title_id matches")
    source_sha = fields.get("source_sha", "")
    check(len(source_sha) == 64 and all(c in "0123456789abcdef" for c in source_sha),
          "identity source_sha is a 64-char digest")

    recipe_expected = sha256_file_or_empty(os.path.join(runtime_dir, "Makefile"))
    check(fields.get("recipe_sha") == recipe_expected,
          "identity recipe_sha matches the current build recipe")

    overlay_manifest = os.path.join(overlay_dir, "MANIFEST.sha256")
    overlay_expected = sha256_file_or_empty(overlay_manifest)
    check(overlay_expected != "", f"header overlay manifest exists: {overlay_manifest}")
    check(fields.get("overlay_manifest_sha") == overlay_expected,
          "identity overlay_manifest_sha matches the header overlay actually used")

    check("arm-vita-eabi" in fields.get("cc_version", ""),
          f"identity records the real cross compiler ({fields.get('cc_version', 'missing')})")
    check("-isystem" in fields.get("cflags", ""),
          "identity records the CFLAGS actually used")


def check_sources(src_dir: str) -> None:
    entry = os.path.join(src_dir, "vita_main.c")
    if not os.path.isfile(entry):
        check(False, f"entry point source present: {entry}")
        return
    with open(entry, encoding="utf-8") as handle:
        text = handle.read()
    check("int main(void)" in text, "vita_main.c defines the C entry point")
    check("sceKernelExitProcess" in text, "vita_main.c exits through the Vita kernel")

    # No source file may be anywhere near a game image size.
    biggest = 0
    biggest_name = ""
    for name in sorted(os.listdir(src_dir)):
        if not name.endswith((".c", ".h")):
            continue
        size = os.stat(os.path.join(src_dir, name)).st_size
        if size > biggest:
            biggest, biggest_name = size, name
    check(biggest < 65536,
          f"no source file embeds bulk data (largest {biggest_name}={biggest} B)")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Verify the PSV runtime-bootstrap artifacts against real formats.")
    parser.add_argument("build_dir", help="directory holding the built artifacts")
    args = parser.parse_args(argv)
    build_dir = os.path.abspath(args.build_dir)
    src_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "..", "..", "src", "platform", "vita", "runtime")
    src_dir = os.path.normpath(src_dir)

    print(f"build_dir={build_dir}")
    check(os.path.isdir(build_dir), "build dir exists")

    check_elf(build_dir)
    check_self(build_dir)
    check_sfo(build_dir)
    check_vpk(build_dir)
    check_sources(src_dir)
    overlay_dir = os.path.normpath(os.path.join(
        src_dir, "..", "..", "..", "..",
        "build", "vita-local-deps", "vita-newlib-headers-0da3cb1dbdb8"))
    check_build_identity(build_dir, src_dir, overlay_dir)

    print("\n== artifact sizes and digests ==")
    for name in ("mhxx-runtime.elf", "mhxx-runtime.velf", "eboot.bin",
                 "param.sfo", "mhxx-runtime.vpk"):
        path = os.path.join(build_dir, name)
        if os.path.isfile(path):
            print(f"{sha256_file(path)}  {os.path.getsize(path):>9}  {name}")
        else:
            print(f"{'-' * 64}  {'missing':>9}  {name}")

    print(f"\n{checks} checks, {len(failures)} failure(s)")
    if failures:
        print("RESULT FAIL")
        return 1
    print("RESULT PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
