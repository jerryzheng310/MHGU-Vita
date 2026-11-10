#!/usr/bin/env python3
"""Pack a diagnostic eboot.bin + param.sfo into a VPK, with content gates.

Why this exists: the diagnostic packages are byte-checked before a user is asked to install
one.  A package that lacks the expected stamp string, or whose VPK entry is not the file
that was just built, wastes a hardware round trip -- and that has happened before.  So this
tool gates three times: on the eboot before packing, on the zip members after packing, and
by re-reading eboot.bin out of the finished VPK.

The param.sfo comes from an earlier accepted diagnostic package (the TITLE_ID must stay the
same so the console overwrites the previous install instead of asking for an uninstall).
Only the TITLE / STITLE strings are rewritten, and only when the new title has exactly the
same byte length as the old one, so no SFO offset moves.
"""
from __future__ import annotations

import argparse
import hashlib
import zipfile
from pathlib import Path

EXIT_REFUSED = 3


def die(msg: str) -> int:
    print(f'pack-diagnostic: {msg}')
    return EXIT_REFUSED


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--eboot', required=True, help='the eboot.bin just produced by vita-make-fself')
    ap.add_argument('--sfo', required=True, help='param.sfo template from an accepted package')
    ap.add_argument('--old-title', required=True, help='the TITLE byte string inside that template')
    ap.add_argument('--new-title', required=True, help='replacement; must be the same byte length')
    ap.add_argument('--out', required=True, help='the .vpk to write (must not exist)')
    ap.add_argument('--gate', action='append', default=[],
                    help='string that must appear at least once in eboot.bin (repeatable)')
    ap.add_argument('--gate-in-all', action='append', default=[],
                    help='string that must appear in the so-built eboot AND in the zip copy')
    args = ap.parse_args()

    eboot = Path(args.eboot)
    sfo_src = Path(args.sfo)
    out = Path(args.out)
    if not eboot.is_file():
        return die(f'{eboot}: missing')
    if not sfo_src.is_file():
        return die(f'{sfo_src}: missing')
    if out.exists():
        return die(f'{out}: already exists; a fresh package path is required')

    eboot_bytes = eboot.read_bytes()
    gates = list(args.gate) + list(args.gate_in_all)
    for text in gates:
        n = eboot_bytes.count(text.encode())
        if n < 1:
            return die(f'gate {text!r}: absent from {eboot}')
        print(f'gate {text!r}: {n}')

    sfo = sfo_src.read_bytes()
    old = args.old_title.encode()
    new = args.new_title.encode()
    if len(old) != len(new):
        return die(f'title length {len(new)} != {len(old)}; a same-length patch is required')
    hits = sfo.count(old)
    if hits < 1:
        return die(f'{old!r}: not in {sfo_src}')
    sfo = sfo.replace(old, new)
    print(f'title patched: {args.old_title!r} -> {args.new_title!r} ({hits} entries)')

    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_suffix('.vpk.part')
    with zipfile.ZipFile(tmp, 'w', compression=zipfile.ZIP_DEFLATED) as zf:
        zf.writestr(zipfile.ZipInfo('sce_sys/param.sfo', (2026, 1, 1, 0, 0, 0)), sfo,
                    compress_type=zipfile.ZIP_DEFLATED)
        zf.writestr(zipfile.ZipInfo('eboot.bin', (2026, 1, 1, 0, 0, 0)), eboot_bytes,
                    compress_type=zipfile.ZIP_DEFLATED)
    with zipfile.ZipFile(tmp) as zf:
        bad = zf.testzip()
        if bad is not None:
            return die(f'{tmp}: corrupt member {bad}')
        inner = zf.read('eboot.bin')
        inner_sfo = zf.read('sce_sys/param.sfo')
    if inner != eboot_bytes:
        return die('eboot.bin read back from the zip differs from the file on disk')
    for text in gates:
        if text.encode() not in inner:
            return die(f'gate {text!r}: absent from the eboot inside the zip')
    if new not in inner_sfo:
        return die(f'{args.new_title!r}: absent from the sfo inside the zip')
    tmp.rename(out)

    data = out.read_bytes()
    print(f'vpk {out} {len(data)} bytes')
    print(f'sha256 {hashlib.sha256(data).hexdigest()}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
