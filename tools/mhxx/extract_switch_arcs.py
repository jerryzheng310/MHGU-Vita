"""Read every Switch MHGU 1.4.0 ARC. Keep package and member identities separate."""
import argparse
import hashlib
import json
from pathlib import Path

from tools.mhxx.arc import Arc, ENTRY, HEADER

# updated/romfs, including files outside the ARC containers.
EXPECTED = (35531, 12311983212, 14511, 258272, 19048021304)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("romfs", type=Path, help="merged updated/romfs directory")
    parser.add_argument("out", type=Path, help="new output directory outside romfs")
    parser.add_argument("--verify-only", action="store_true", help="hash all members without saving payloads")
    args = parser.parse_args()
    source = args.romfs.resolve(strict=True)
    dest = args.out.resolve()
    if dest.is_relative_to(source) or not (source / "nativeNX").is_dir():
        parser.error("expected romfs with nativeNX and a separate destination")
    dest.mkdir()
    count = size = packages = members = expanded = 0
    with (dest / "members.jsonl").open("x", encoding="utf-8") as index:
        for path in sorted(source.rglob("*")):
            if path.is_symlink():
                raise ValueError(f"symlink in input: {path}")
            if not path.is_file():
                continue
            count += 1
            size += path.stat().st_size
            if path.suffix != ".arc":
                continue
            packages += 1
            rel = path.relative_to(source)
            arc = Arc(path, max_member_size=64 * 1024 * 1024)
            if arc.data[:6] != b"ARC\x00\x11\x00":
                raise ValueError(f"unexpected ARC version: {path}")
            if not args.verify_only:
                (dest / rel).mkdir(parents=True)
            for entry, data in arc.iter_members():
                start = HEADER.size + ENTRY.size * entry.index
                key = arc.data[start:start + ENTRY.size]
                # Never use an internal name as a path. Two rows may name
                # the same object or even have identical payloads.
                target = rel / f"{entry.index:05d}.{entry.type_hash:08x}.bin"
                digest = hashlib.sha256(data).hexdigest()
                if not args.verify_only:
                    with (dest / target).open("xb") as stream:
                        stream.write(data)
                    with (dest / target).open("rb") as stream:
                        if hashlib.file_digest(stream, "sha256").hexdigest() != digest:
                            raise OSError(f"readback mismatch: {target}")
                index.write(json.dumps(dict(archive=rel.as_posix(), ordinal=entry.index,
                    name=entry.name, key=key.hex(), sha256=digest, bytes=len(data),
                    file=None if args.verify_only else target.as_posix())) + "\n")
                expanded += len(data)
                members += 1
    totals = count, size, packages, members, expanded
    if totals != EXPECTED:
        raise ValueError(f"unexpected 1.4.0 inventory: {totals}, expected {EXPECTED}")
    summary = dict(files=count, bytes=size, archives=packages, members=members,
                   expanded_bytes=expanded, payloads_written=not args.verify_only)
    with (dest / "complete.json").open("x") as stream:
        json.dump(summary, stream, indent=2)
    print(summary)


if __name__ == "__main__":
    main()
