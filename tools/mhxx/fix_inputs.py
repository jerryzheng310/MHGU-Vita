#!/usr/bin/env python3
"""P0-01: produce a verifiable 3DS input copy from the CIA.

This tool never decrypts and never overwrites the original extraction. It:
  1. parses the CIA/TMD, hashes each content over its *declared* range, and
     compares the result with the TMD hash;
  2. writes content0.cxi / content1.cfa into a separate derived directory using
     the declared sizes (the old carve copied content0 to EOF, appending all of
     content1 -- see docs/mhxx-3ds-pack-analysis.md 2.1);
  3. rebuilds an ExeFS image from the verified member files and the verified
     0x200-byte ExeFS header, then re-verifies every member hash;
  4. re-derives the decompressed `.code` with a from-scratch BackwardLZ77
     implementation and checks the documented hash;
  5. writes a manifest with input hashes, output hashes and explicit
     verification levels.

Usage:
  python3 tools/mhxx/fix_inputs.py
  python3 tools/mhxx/fix_inputs.py --verify-only

Outputs (default):
  references/derived/3ds-baseline/content0.cxi
  references/derived/3ds-baseline/content1.cfa
  references/derived/3ds-baseline/exefs.bin
  references/derived/3ds-baseline/exefs/code.decompressed.bin
  references/derived/3ds-baseline/manifest.json
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import time
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[2]
DEFAULT_CIA = PROJECT / 'references/Monster Hunter Double Cross cn v2.cia'
DEFAULT_PACK = PROJECT / 'references/repacks/3ds_pack'
DEFAULT_OUT = PROJECT / 'references/derived/3ds-baseline'
CHUNK = 1 << 22
SIG_SIZES = {0x10000: 0x240, 0x10001: 0x140, 0x10002: 0x80,
             0x10003: 0x240, 0x10004: 0x140, 0x10005: 0x80}
CODE_SHA256 = '961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018'
CODE_SIZE = 12_996_608


def align64(n: int) -> int:
    return (n + 63) & ~63


def sha256_file(path: Path) -> tuple[str, int]:
    h = hashlib.sha256()
    size = 0
    with path.open('rb') as f:
        while chunk := f.read(CHUNK):
            h.update(chunk)
            size += len(chunk)
    return h.hexdigest(), size


def copy_range_hashed(src: Path, offset: int, size: int, dst: Path) -> str:
    h = hashlib.sha256()
    dst.parent.mkdir(parents=True, exist_ok=True)
    with src.open('rb') as f, dst.open('wb') as out:
        f.seek(offset)
        left = size
        while left:
            chunk = f.read(min(CHUNK, left))
            if not chunk:
                raise OSError(f'short read at {offset + size - left:#x}')
            h.update(chunk)
            out.write(chunk)
            left -= len(chunk)
    if dst.stat().st_size != size:
        raise OSError(f'{dst}: size {dst.stat().st_size} != {size}')
    return h.hexdigest()


def decompress_backward_lz77(blob: bytes) -> bytes:
    size = len(blob)
    if size < 8:
        raise ValueError('file too small for a BLZ footer')
    top_and_bottom, original_bottom = struct.unpack_from('<II', blob, size - 8)
    top = top_and_bottom & 0xFFFFFF
    bottom = (top_and_bottom >> 24) & 0xFF
    if not (8 <= bottom <= 11 and bottom <= top <= size):
        raise ValueError(f'not a BackwardLZ77 stream: top={top:#x} bottom={bottom}')
    out = bytearray(size + original_bottom)
    out[:size] = blob
    dest = len(out)
    src = size - bottom
    end = size - top
    while src - end > 0:
        flag = out[src - 1]
        src -= 1
        for i in range(8):
            if not (flag << i) & 0x80:
                if dest - end < 1 or src - end < 1:
                    raise ValueError('literal underflow')
                dest -= 1
                src -= 1
                out[dest] = out[src]
            else:
                if src - end < 2:
                    raise ValueError('match underflow')
                src -= 1
                code = out[src]
                src -= 1
                offset = (((code & 0x0F) << 8) | out[src]) + 3
                length = ((code >> 4) & 0x0F) + 3
                data = dest + offset
                if data > len(out) or length > dest:
                    raise ValueError('match out of range')
                for _ in range(length):
                    dest -= 1
                    data -= 1
                    out[dest] = out[data]
            if src - end <= 0:
                break
    return bytes(out)


def parse_cia(f: Path) -> dict:
    with f.open('rb') as fh:
        head = fh.read(32)
        hs, _type, _ver, cert, ticket, tmd_size, meta, total = \
            struct.unpack('<IHHIIIIQ', head)
        fh.seek(0)
        bitmap = fh.read(hs)[0x20:0x20 + 0x2000]
        off_cert = align64(hs)
        off_ticket = align64(off_cert + cert)
        off_tmd = align64(off_ticket + ticket)
        off_content = align64(off_tmd + tmd_size)
        fh.seek(off_tmd)
        tmd = fh.read(tmd_size)
    sig_len = SIG_SIZES[int.from_bytes(tmd[:4], 'big')]
    body = sig_len
    title_id = '{:016x}'.format(int.from_bytes(tmd[body + 0x4C:body + 0x54], 'big'))
    tmd_version, count = struct.unpack_from('>HH', tmd, body + 0x9C)
    contents = []
    cursor = off_content
    for i in range(count):
        pos = body + 0x9C4 + i * 48
        cid, idx, ctype, size = struct.unpack_from('>IHHQ', tmd, pos)
        declared = tmd[pos + 16:pos + 48].hex()
        included = bool(bitmap[idx // 8] & (0x80 >> (idx % 8)))
        contents.append({'index': idx, 'content_id': f'{cid:08x}',
                         'type_flags': ctype, 'size': size,
                         'cia_offset': cursor, 'sha256_tmd': declared,
                         'included': included})
        cursor += size
    return {'header_size': hs, 'tmd_size': tmd_size, 'meta_size': meta,
            'total_content_bytes': total, 'off_content': off_content,
            'off_tmd': off_tmd, 'title_id': title_id,
            'title_version': tmd_version, 'content_count': count,
            'contents': contents,
            'file_slack': f.stat().st_size - (off_content + total + meta)}


def read_ncch(path: Path) -> dict:
    with path.open('rb') as f:
        head = f.read(0x200)
    if len(head) != 0x200 or head[0x100:0x104] != b'NCCH':
        raise ValueError(f'{path}: no NCCH header')
    flags = head[0x188:0x190]
    unit = 512 << flags[6]
    values = struct.unpack_from('<12I', head, 0x190)
    plain_off, plain_size, logo_off, logo_size, exefs_off, exefs_size, \
        exefs_hash, _, romfs_off, romfs_size, romfs_hash, _ = values
    return {
        'product_code': head[0x150:0x160].rstrip(b'\0').decode('ascii'),
        'content_size': struct.unpack_from('<I', head, 0x104)[0] * unit,
        'media_unit': unit,
        'sections': {
            'plain': {'offset': plain_off * unit, 'size': plain_size * unit},
            'logo': {'offset': logo_off * unit, 'size': logo_size * unit},
            'exefs': {'offset': exefs_off * unit, 'size': exefs_size * unit,
                      'hash': exefs_hash},
            'romfs': {'offset': romfs_off * unit, 'size': romfs_size * unit,
                      'hash': romfs_hash},
        },
        'exefs_superblock_hash': head[0x1C0:0x1E0].hex(),
        'romfs_superblock_hash': head[0x1E0:0x200].hex(),
    }


def find_exefs_header(image: bytes) -> tuple[int, bytes]:
    candidates = []
    start = max(0, len(image) - 0x1000)
    needle = b'.code\0\0\0'
    pos = image.find(needle, start)
    while pos >= 0:
        if pos + 0x200 <= len(image):
            header = image[pos:pos + 0x200]
            ok = True
            for i in range(10):
                name = header[i * 16:i * 16 + 8].rstrip(b'\0')
                off, size = struct.unpack_from('<II', header, i * 16 + 8)
                if not name:
                    if off or size:
                        ok = False
                    continue
                if off + size > 0x10000000:
                    ok = False
            if ok:
                candidates.append(pos)
        pos = image.find(needle, pos + 1)
    for pos in candidates:
        header = image[pos:pos + 0x200]
        hashes = [header[0x1E0 - 32 * i:0x200 - 32 * i] for i in range(3)]
        if any(any(h) for h in hashes):
            return pos, header
    raise ValueError('no plausible ExeFS header found')


def rebuild_exefs(pack: Path, out: Path, ncch: dict) -> dict:
    old = pack / 'decrypted/exefs.bin'
    image = old.read_bytes()
    header_pos, header = find_exefs_header(image)
    members = []
    for i in range(10):
        name = header[i * 16:i * 16 + 8].rstrip(b'\0').decode('ascii')
        off, size = struct.unpack_from('<II', header, i * 16 + 8)
        if not name:
            continue
        member_file = 'code' if name == '.code' else name
        member_path = pack / 'decrypted/exefs' / member_file
        if not member_path.exists():
            raise FileNotFoundError(member_path)
        data = member_path.read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        declared = header[0x1E0 - 32 * i:0x200 - 32 * i].hex()
        if len(data) != size:
            raise ValueError(f'{name}: size {len(data)} != header {size}')
        if digest != declared:
            raise ValueError(f'{name}: sha256 {digest} != header {declared}')
        members.append({'index': i, 'name': name, 'offset': off, 'size': size,
                        'sha256': digest, 'header_hash': declared,
                        'header_hash_matches': True})
    declared_size = ncch['sections']['exefs']['size']
    rebuilt = bytearray(declared_size)
    if len(header) != 0x200:
        raise ValueError('header is not 0x200 bytes')
    rebuilt[0:0x200] = header
    ranges = []
    for member in members:
        start = 0x200 + member['offset']
        end = start + member['size']
        if end > declared_size:
            raise ValueError(f'{member["name"]} exceeds declared ExeFS size')
        member_file = 'code' if member['name'] == '.code' else member['name']
        rebuilt[start:end] = (pack / 'decrypted/exefs' / member_file).read_bytes()
        ranges.append((start, end, member['name']))
    ranges.sort()
    for (_, prev_end, prev_name), (start, _, name) in zip(ranges, ranges[1:],
                                                          strict=False):
        if prev_end > start:
            raise ValueError(f'ExeFS overlap {prev_name} / {name}')
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(rebuilt)
    # Re-read the rebuilt image and verify each member from its final location.
    check = out.read_bytes()
    for member in members:
        start = 0x200 + member['offset']
        got = hashlib.sha256(check[start:start + member['size']]).hexdigest()
        member['rebuilt_sha256'] = got
        member['rebuilt_matches'] = got == member['sha256']
        if not member['rebuilt_matches']:
            raise ValueError(f'rebuilt {member["name"]} hash mismatch')
    return {
        'source': str(old), 'source_size': len(image),
        'header_offset_in_source': header_pos,
        'header_is_0x200': True,
        'declared_size': declared_size,
        'rebuilt_size': len(rebuilt),
        'header_sha256': hashlib.sha256(header).hexdigest(),
        'header_sha256_matches_ncch_superblock':
            hashlib.sha256(header).hexdigest() == ncch['exefs_superblock_hash'],
        'image_sha256': hashlib.sha256(rebuilt).hexdigest(),
        'members': members,
    }


def segment_map(pack: Path, code: bytes) -> dict:
    ex = (pack / 'decrypted/exheader.bin').read_bytes()
    text = struct.unpack_from('<3I', ex, 0x10)
    ro = struct.unpack_from('<3I', ex, 0x20)
    data = struct.unpack_from('<3I', ex, 0x30)
    bss_size = struct.unpack_from('<I', ex, 0x3C)[0]
    load = text[0]
    text_addr, text_pages, text_size = text
    ro_addr, ro_pages, ro_size = ro
    data_addr, data_pages, data_size = data
    bss_start = data_addr + data_size
    bss_end = bss_start + bss_size
    spans = text_pages * 0x1000 + ro_pages * 0x1000 + data_pages * 0x1000
    return {
        'load_address': hex(load),
        'text': {'address': hex(text_addr), 'pages': text_pages,
                 'file_size': text_size, 'file_offset': 0},
        'rodata': {'address': hex(ro_addr), 'pages': ro_pages,
                   'file_size': ro_size, 'file_offset': ro_addr - load},
        'data': {'address': hex(data_addr), 'pages': data_pages,
                 'file_size': data_size, 'file_offset': data_addr - load},
        'bss': {'start': hex(bss_start), 'size': bss_size, 'end': hex(bss_end),
                'note': 'starts at exact data end, not the page-rounded end'},
        'page_span_sum': spans,
        'decompressed_size': len(code),
        'spans_match_decompressed': spans == len(code),
        'image_span_to_bss_end': bss_end - load,
    }


def verify_existing(cia: Path, pack: Path, out: Path) -> int:
    """Read-only verification of the derived directory.

    Never creates, unlinks or writes anything. Every check recomputes the
    hash from the actual bytes on disk; manifest.json booleans are printed
    as cross-reference only and are never used as evidence. Scope: TMD
    declared-range hashes, NCCH/ExeFS header consistency, derived ExeFS
    member boundaries and reverse-table header hashes, decompressed .code
    size/hash constants. NOT verified here: IVFC/RomFS hierarchy, NCCH
    decryption, running the game.
    """
    print('verify-only: read-only pass (no mkdir, no unlink, no writes)')
    print('verify-only: no IVFC/RomFS verification and no runtime acceptance; '
          'hashes are recomputed from file bytes, manifest booleans ignored.')
    problems: list[str] = []
    if not out.is_dir():
        print(f'FAIL: derived directory missing: {out} '
              f'(verify-only will not create it)')
        return 1
    needed = [out / 'content0.cxi', out / 'content1.cfa', out / 'exefs.bin',
              out / 'exefs' / 'code.decompressed.bin']
    missing = [p for p in needed if not p.is_file()]
    if missing:
        for p in missing:
            print(f'FAIL: missing derived file: {p} (verify-only will not '
                  f'recreate it)')
        return 1
    if not cia.is_file():
        print(f'FAIL: source CIA missing: {cia}')
        return 1

    # 1. TMD declared sizes/hashes vs the actual derived content files.
    try:
        cia_meta = parse_cia(cia)
    except Exception as exc:
        print(f'FAIL: cannot parse CIA/TMD: {exc}')
        return 1
    for content in cia_meta['contents']:
        name = f"content{content['index']}.{'cxi' if content['index'] == 0 else 'cfa'}"
        target = out / name
        if not target.is_file():
            problems.append(f'{name}: derived file missing for TMD content '
                            f'{content["index"]}')
            continue
        digest, size = sha256_file(target)
        if size != content['size']:
            problems.append(f'{name}: actual size {size} != TMD declared '
                            f'{content["size"]}')
        if digest != content['sha256_tmd']:
            problems.append(f'{name}: sha256 {digest} != TMD declared '
                            f'{content["sha256_tmd"]}')
        print(f"  {name}: {size} B recomputed={digest[:16]}... "
              f"tmd_match={digest == content['sha256_tmd']}")

    # 2. NCCH header of content0.
    try:
        ncch = read_ncch(out / 'content0.cxi')
    except Exception as exc:
        print(f'FAIL: cannot parse content0 NCCH: {exc}')
        return 1

    # 3. Derived ExeFS image vs NCCH superblock and its own header table.
    try:
        image = (out / 'exefs.bin').read_bytes()
        declared_size = ncch['sections']['exefs']['size']
        if len(image) != declared_size:
            problems.append(f'exefs.bin: size {len(image)} != NCCH declared '
                            f'{declared_size}')
        if len(image) < 0x200:
            raise ValueError('derived exefs.bin smaller than a 0x200 header')
        # rebuild_exefs always writes the header at offset 0 of the derived
        # image, so read it there (find_exefs_header scans the *source*
        # image tail and would not apply).
        header = image[0:0x200]
        hashes = [header[0x1E0 - 32 * i:0x200 - 32 * i] for i in range(3)]
        if not any(any(h) for h in hashes):
            raise ValueError('derived exefs header at 0 has no member '
                             'hash slots set')
        header_hash = hashlib.sha256(header).hexdigest()
        if header_hash != ncch['exefs_superblock_hash']:
            problems.append(f'exefs header sha256 {header_hash} != NCCH '
                            f'superblock {ncch["exefs_superblock_hash"]}')
        print(f'  exefs.bin: {len(image)} B header_match_superblock='
              f'{header_hash == ncch["exefs_superblock_hash"]}')
        ranges = []
        for i in range(10):
            name = header[i * 16:i * 16 + 8].rstrip(b'\0').decode('ascii')
            off, size = struct.unpack_from('<II', header, i * 16 + 8)
            if not name:
                continue
            declared = header[0x1E0 - 32 * i:0x200 - 32 * i].hex()
            start, end = 0x200 + off, 0x200 + off + size
            if end > len(image):
                problems.append(f'{name}: range {start:#x}..{end:#x} exceeds '
                                f'derived image {len(image):#x}')
                continue
            got = hashlib.sha256(image[start:end]).hexdigest()
            if got != declared:
                problems.append(f'{name}: derived member sha256 {got} != '
                                f'header {declared}')
            member_file = 'code' if name == '.code' else name
            member_path = pack / 'decrypted' / 'exefs' / member_file
            if member_path.is_file():
                want = hashlib.sha256(member_path.read_bytes()).hexdigest()
                if want != got:
                    problems.append(f'{name}: derived member differs from '
                                    f'pack member {member_path}')
            else:
                problems.append(f'{name}: pack member missing for '
                                f'cross-check: {member_path}')
            print(f'    member {name}: {size} B header_match='
                  f'{got == declared}')
            ranges.append((start, end, name))
        ranges.sort()
        for (_, prev_end, prev_name), (start, _, name) in zip(
                ranges, ranges[1:], strict=False):
            if prev_end > start:
                problems.append(f'ExeFS overlap {prev_name} / {name}')
    except Exception as exc:
        problems.append(f'exefs.bin: {exc}')

    # 4. Derived decompressed .code against the documented constants.
    code_out = out / 'exefs' / 'code.decompressed.bin'
    digest, size = sha256_file(code_out)
    if size != CODE_SIZE:
        problems.append(f'code.decompressed.bin: size {size} != '
                        f'expected {CODE_SIZE}')
    if digest != CODE_SHA256:
        problems.append(f'code.decompressed.bin: sha256 {digest} != '
                        f'expected {CODE_SHA256}')
    print(f'  code.decompressed.bin: {size} B recomputed={digest[:16]}... '
          f'size_ok={size == CODE_SIZE} hash_ok={digest == CODE_SHA256}')

    # Manifest is printed for cross-reference only, never trusted.
    manifest_path = out / 'manifest.json'
    if manifest_path.is_file():
        print(f'  note: {manifest_path} exists; its boolean flags were read '
              f'as cross-reference only, not as evidence.')
    else:
        print(f'  note: {manifest_path} missing; not required by verify-only.')

    if problems:
        for p in problems:
            print(f'FAIL: {p}')
        print(f'verify-only: FAILED ({len(problems)} problem(s))')
        return 1
    print('verify-only: PASSED (TMD hashes, ExeFS header/members, code '
          'constants). IVFC/RomFS and runtime remain unverified.')
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description='P0-01 verifiable 3DS input copy')
    ap.add_argument('--cia', type=Path, default=DEFAULT_CIA)
    ap.add_argument('--pack', type=Path, default=DEFAULT_PACK)
    ap.add_argument('--out', type=Path, default=DEFAULT_OUT)
    ap.add_argument('--verify-only', action='store_true')
    ap.add_argument('--skip-source-hash', action='store_true')
    args = ap.parse_args(argv)
    if args.verify_only:
        # Read-only branch: must run before any mkdir / write / unlink.
        return verify_existing(args.cia, args.pack, args.out)
    started = time.time()
    args.out.mkdir(parents=True, exist_ok=True)
    manifest: dict = {
        'schema_version': 1,
        'date': time.strftime('%Y-%m-%d'),
        'tool': 'tools/mhxx/fix_inputs.py',
        'scope': ('declared-range carve, TMD verification, ExeFS rebuild from '
                  'verified members, BLZ re-decompression. No NCCH decryption.'),
        'verification_levels': {
            'hash_matches_declared': True,
            'format_parse': True,
            'container_byte_identical_to_original': False,
            'game_running': False,
        },
    }
    cia = args.cia
    stat = cia.stat()
    print(f'source CIA: {cia} ({stat.st_size} B)')
    if not args.skip_source_hash:
        digest, _ = sha256_file(cia)
        manifest['source_cia'] = {'path': str(cia), 'size': stat.st_size,
                                  'sha256': digest}
        print(f'  sha256 {digest}')
    cia_meta = parse_cia(cia)
    manifest['tmd'] = {k: cia_meta[k] for k in
                       ('title_id', 'title_version', 'content_count',
                        'off_tmd', 'off_content', 'total_content_bytes')}
    print(f"  title {cia_meta['title_id']} tmd_version={cia_meta['title_version']} "
          f"contents={cia_meta['content_count']}")

    records = []
    for content in cia_meta['contents']:
        if not content['included']:
            raise ValueError(f"content {content['index']} not in CIA bitmap")
        name = f"content{content['index']}.{'cxi' if content['index'] == 0 else 'cfa'}"
        target = args.out / name
        expected = content['sha256_tmd']
        digest = ''
        size = 0
        source = ''
        if target.exists() and target.stat().st_size == content['size']:
            digest, size = sha256_file(target)
            source = 'existing derived file'
        if digest != expected:
            digest = copy_range_hashed(cia, content['cia_offset'],
                                       content['size'], target)
            size = target.stat().st_size
            source = 'carved from CIA declared range'
        content_rec = {
            'index': content['index'], 'output': str(target),
            'declared_size': content['size'], 'written_size': size,
            'sha256': digest, 'sha256_declared_by_tmd': expected,
            'sha256_matches_tmd': digest == expected,
            'carve_source': source,
            'old_bug': ('old contents/content0.cxi had content1 appended; this copy '
                        'stops at the TMD declared size'),
        }
        records.append(content_rec)
        print(f"  content{content['index']}: {size} B sha={digest[:16]}... "
              f"match={content_rec['sha256_matches_tmd']} ({source})")
    manifest['contents'] = records

    failed = [r for r in records if not r['sha256_matches_tmd']]
    if failed:
        for r in failed:
            print(f"  FAIL content{r['index']}: sha="
                  f"{r['sha256'][:16] or 'empty'}... != TMD "
                  f"{r['sha256_declared_by_tmd'][:16]}...")
        raise SystemExit('content hash(es) do not match TMD; rebuild skipped')

    content0 = args.out / 'content0.cxi'
    ncch = read_ncch(content0)
    manifest['ncch'] = ncch

    exefs_out = args.out / 'exefs.bin'
    if exefs_out.exists():
        exefs_out.unlink()
    exefs = rebuild_exefs(args.pack, exefs_out, ncch)
    manifest['exefs'] = exefs
    print(f"  ExeFS rebuilt: {exefs['rebuilt_size']} B "
          f"sha={exefs['image_sha256'][:16]}... "
          f"members_ok={all(m['rebuilt_matches'] for m in exefs['members'])} "
          f"header_superblock_match={exefs['header_sha256_matches_ncch_superblock']}")

    code_src = args.pack / 'decrypted/exefs/code'
    stored = code_src.read_bytes()
    code = decompress_backward_lz77(stored)
    digest = hashlib.sha256(code).hexdigest()
    code_out = args.out / 'exefs/code.decompressed.bin'
    code_out.parent.mkdir(parents=True, exist_ok=True)
    code_out.write_bytes(code)
    manifest['code'] = {
        'stored_size': len(stored), 'stored_sha256': hashlib.sha256(stored).hexdigest(),
        'decompressed_size': len(code), 'decompressed_sha256': digest,
        'expected_size': CODE_SIZE, 'expected_sha256': CODE_SHA256,
        'size_matches': len(code) == CODE_SIZE,
        'hash_matches': digest == CODE_SHA256,
        'output': str(code_out),
        'reimplemented': 'BackwardLZ77 decoded by this tool, not copied from the old report',
    }
    print(f"  code: {len(code)} B sha={digest[:16]}... "
          f"expected_match={digest == CODE_SHA256}")
    segments = segment_map(args.pack, code)
    manifest['segments'] = segments
    print(f"  segments: text={segments['text']['address']} "
          f"bss={segments['bss']['start']}..{segments['bss']['end']} "
          f"span_to_bss_end={segments['image_span_to_bss_end']}")

    manifest['elapsed_seconds'] = round(time.time() - started, 1)
    manifest['outputs'] = sorted(
        str(p.relative_to(args.out)) for p in args.out.rglob('*') if p.is_file())
    target = args.out / 'manifest.json'
    target.write_text(json.dumps(manifest, indent=2) + '\n')
    ok = (all(r['sha256_matches_tmd'] for r in manifest['contents'])
          and exefs['header_sha256_matches_ncch_superblock']
          and all(m['rebuilt_matches'] for m in exefs['members'])
          and manifest['code']['size_matches']
          and manifest['code']['hash_matches'])
    print(f"manifest: {target} ({target.stat().st_size} B) ok={ok}")
    return 0 if ok else 1


if __name__ == '__main__':
    import sys
    raise SystemExit(main(sys.argv[1:]))
