"""Finalize the audited boot subset as loose Vita resources, with index-only ARCs."""
from argparse import ArgumentParser
import hashlib
import json
from pathlib import Path
import shutil
import struct
from zipfile import ZipFile, ZipInfo

import lz4.block


def check(ok, what):
    if not ok:
        raise ValueError(what)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def expand_nso(data):
    check(data[:4] == b"NSO0" and len(data) >= 256, "NSO header")
    flags, = struct.unpack_from("<I", data, 12)
    check(flags & 63 == 63, "expected three compressed, hashed segments")
    pos, = struct.unpack_from("<I", data, 16)
    check(256 <= pos <= len(data), "NSO prefix")
    out = bytearray(data[:pos])
    struct.pack_into("<I", out, 12, flags & ~7)
    for i in range(3):
        header = 16 + 16*i
        offset, _, length = struct.unpack_from("<III", data, header)
        compressed, = struct.unpack_from("<I", data, 96 + 4*i)
        check(offset == pos and pos + compressed <= len(data), "NSO segment bounds")
        raw = lz4.block.decompress(data[pos:pos+compressed], uncompressed_size=length)
        check(len(raw) == length and hashlib.sha256(raw).digest() ==
              data[160+32*i:192+32*i], f"NSO segment {i} hash")
        struct.pack_into("<I", out, header, len(out))
        struct.pack_into("<I", out, 96 + 4*i, length)
        out.extend(raw)
        pos += compressed
    check(pos == len(data), "unexpected NSO suffix")
    return out


def write_package(src, dst):
    with ZipFile(src) as z:
        names = set(z.namelist())
        check(len(names) == len(z.infolist()), "duplicate paths")
        manifest = json.loads(z.read("boot-resource.json"))
        cpu = manifest["nativeCpu"]
        keys = set()
        for table, count, expected in [
            ("catalog", 425, "eb8132497ce5060608ba341417707babf82199f28e198c5fdd4c97ef40b2afdf"),
            ("player", 1081, "e2baadd19fcbc3f1cb1c73bf0509ccf5c24fe6b13541994073c991ef3b0a0314"),
        ]:
            data = z.read(f"native/cpu/{table}.mrsc")
            check(sha(data) == expected and len(data) == 16 + 128*count, table)
            for off in range(16, len(data), 128):
                key = data[off:off+80]
                keys.add(key)
                member = "native/cpu/members/" + data[off+80:off+112].hex() + ".cpu"
                check(member in names and z.getinfo(member).file_size ==
                      struct.unpack_from("<Q", data, off+112)[0], member)
        final = {k: manifest[k] for k in ("topLevel", "installRoot", "nativeMedia", "inputManifests")}
        final.update(schema="mhgu-vita-offline/1", tool="tools/vita/offline_boot.py",
                     nativeCpu={k: cpu[k] for k in ("catalog", "playerCatalog")},
                     arcIndexes={}, memberCount=len(names), resourceBytes=0)
        with ZipFile(dst, "x") as out:
            for name in sorted(names - {"boot-resource.json"}):
                check(not name.startswith("/") and ".." not in Path(name).parts, name)
                if name in ("main", "sdk"):
                    data = expand_nso(z.read(name))
                    row = final["topLevel"][name]
                    check(data[64:96].hex() == row["buildId"], name)
                    row.update(bytes=len(data), sha256=sha(data), compression="none")
                elif name.endswith(".arc"):
                    raw = z.read(name)
                    count, = struct.unpack_from("<H", raw, 6)
                    size = 12 + count*80
                    check(raw[:6] == b"ARC\0\x11\0" and size <= len(raw), name)
                    data = raw[:size]
                    for off in range(12, size, 80):
                        key = data[off:off+80]
                        check(key in keys or f"native/title/{sha(key)}.ttx" in names, name)
                    final["arcIndexes"][name] = dict(rows=count, bytes=size, sha256=sha(data))
                    if len(raw) != size:
                        print(name, len(raw), "->", size)
                else:
                    with z.open(name) as reader, out.open(ZipInfo(name), "w") as writer:
                        shutil.copyfileobj(reader, writer, 1024*1024)
                    final["resourceBytes"] += z.getinfo(name).file_size
                    continue
                out.writestr(ZipInfo(name), data)
                final["resourceBytes"] += len(data)
            out.writestr(ZipInfo("boot-resource.json"), json.dumps(final, sort_keys=True, indent=2))
    with dst.open("rb") as stream:
        print(dst, hashlib.file_digest(stream, "sha256").hexdigest())


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="pack_v243_boot_resources.py output with player catalog")
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    write_package(args.source, args.destination)
