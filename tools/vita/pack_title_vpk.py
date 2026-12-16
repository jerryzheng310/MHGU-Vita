"""Package a production title ELF with the v320 layout. No asset inputs."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import zipfile


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(stream):
    return hashlib.file_digest(stream, "sha256").hexdigest()


def digest(path):
    with path.open("rb") as stream:
        return sha(stream)


def check_sfo(path, title, version):
    data = path.read_bytes()
    magic, _, keys, values, count = struct.unpack_from("<4s4I", data)
    require(magic == b"\0PSF", "invalid SFO")
    fields = {}
    for i in range(count):
        offset, _, length, _, start = struct.unpack_from("<HHIII", data, 20 + i * 16)
        key = data[keys + offset:data.index(b"\0", keys + offset)].decode()
        fields[key] = data[values + start:values + start + length]
    for key, label in dict(TITLE=title, STITLE=title, TITLE_ID="MHGU00071",
                           APP_VER=version, CATEGORY="gd").items():
        require(fields[key] == label.encode() + b"\0", key)
    for key in ("ATTRIBUTE2", "EBOOT_APP_MEMSIZE", "EBOOT_PHY_MEMSIZE"):
        require(fields[key] == bytes(4), f"unexpected expansion field {key}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--vitasdk", type=Path, default=os.getenv("VITASDK", "/usr/local/vitasdk"))
    args = parser.parse_args()
    tools = args.vitasdk.resolve() / "bin"
    elf = args.elf.resolve(strict=True)
    out = args.out.resolve()
    out.mkdir()
    title = "MHGU Vita AOT v320"
    version = "01.77"
    vpk = out / "MHGU-Vita-AOT-v320.vpk"
    velf, boot, sfo = (out / name for name in ("mhgugame-native.velf", "eboot.bin", "param.sfo"))
    license_path = out / "lz4.txt"
    text = Path("references/tools/hactool/lz4.c").read_text().split("*/", 1)[0]
    require(text.startswith("/*") and "BSD 2-Clause" in text, "expected LZ4 license")
    license_path.write_text(text[2:])
    header = subprocess.check_output([tools / "arm-vita-eabi-readelf", "-hA", elf], text=True)
    for tag in ("ELF32", "ARM", "hard-float ABI", "Tag_CPU_arch: v7"):
        require(tag in header, tag)
    undefined = subprocess.check_output([tools / "arm-vita-eabi-nm", "-u", elf], text=True)
    require(all(line.split()[0] in ("w", "v") for line in undefined.splitlines() if line.strip()),
            "unexpected unresolved symbols")
    symbols = subprocess.check_output([tools / "arm-vita-eabi-nm", "--defined-only", elf], text=True)
    names = {line.split()[-1] for line in symbols.splitlines() if line.strip()}
    require({"main", "mhgugame_tables", "title_player_capture", "native_cpu_store_open_key",
             "native_cpu_store_rewind_verified_window", "mhgu_aot_cached_span"} <= names,
            "missing production symbols")
    subprocess.run([tools / "vita-elf-create", elf, velf], check=True)
    subprocess.run([tools / "vita-make-fself", "-s", velf, boot], check=True)
    subprocess.run([tools / "vita-mksfoex", "-s", "TITLE_ID=MHGU00071", "-s", "CATEGORY=gd",
                    "-s", "APP_VER=" + version, "-s", "STITLE=" + title, title, sfo], check=True)
    check_sfo(sfo, title, version)
    subprocess.run([tools / "vita-pack-vpk", "-s", sfo, "-b", boot, "-a",
                    str(license_path) + "=licenses/lz4.txt", vpk], check=True)
    entries = {"eboot.bin": boot, "sce_sys/param.sfo": sfo, "licenses/lz4.txt": license_path}
    with zipfile.ZipFile(vpk) as z:
        require(sorted(i.filename for i in z.infolist() if not i.is_dir()) == sorted(entries),
                "unexpected VPK content")
        for name, path in entries.items():
            with z.open(name) as stream:
                require(sha(stream) == digest(path), name)
    report = {path.name: digest(path) for path in (elf, velf, boot, sfo, vpk, license_path)}
    with (out / "sha256.json").open("x") as stream:
        json.dump(report, stream, indent=2)
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
