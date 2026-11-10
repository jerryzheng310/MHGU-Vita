#!/usr/bin/env python3
"""Pack ONLY the ETC1 conversion store into the v15 installable bundle (v3).

v2 (make_resource_package_v2.py) shipped the 1.4.0 resources *and* the ETC1 store in one
12 GiB zip.  Diagnostic v15 needs the conversion store alone, because the RomFS layer is
deleted from the build: what the device consumes now is exactly

    etc1store/manifest.jsonl              one row per unique tex blob (the ledger)
    etc1store/report.json                 members_seen / converted / unresolved / bytes
    etc1store/blobs/<shard>/<sha16>.etc1(.a)   the converted images, two-hex sharded

extracted into ux0:/data/mhxx/, i.e. the archive's member names are ux0-relative with
etc1store/ already at the top.  There is no exefs and no romfs in this bundle, and no
extra package manifest member: the entry count gate is exactly
2 top-level files + 33,059 blobs.

The gates are the ones the corpus ledger was accepted with, re-run on the finished zip:

  * the source store is checked by v2's own check_etc1_store (merged shards, flat blobs,
    no .rgba temp, every ok row's blob/twin present, report == rows);
  * the blob count and the byte total must be the v15 corpus's numbers (33,059 and
    2,216,625,608), not merely self-consistent;
  * after writing: testzip (CRC), exact member count, no duplicate names, no member
    outside etc1store/, manifest.jsonl and report.json re-read from *inside* the zip,
    their sha256 equal to the source files, every ok row's blob present as a member, and
    the manifest re-summed to report.json's total_bytes == the source total.

Compression is STORED: the payload is already encoded and deflating 2.2 GiB buys nothing.
Every failure is one loud line naming the step; exit 90; no partial success, no silent skip.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
import zipfile
from pathlib import Path
from typing import NoReturn

_HERE = Path(__file__).resolve().parent


def _sibling(name: str):
    """Load a sibling tool by path: tools/vita is a directory of scripts, not a package."""
    spec = importlib.util.spec_from_file_location(f'_mhgu_vita_{name}', _HERE / f'{name}.py')
    if spec is None or spec.loader is None:
        raise SystemExit(f'make_resource_package_v3: cannot load tools/vita/{name}.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


v2 = _sibling('make_resource_package_v2')  # the accepted source-store checks and the streamed writer

EXIT_REFUSED = v2.EXIT_REFUSED
CHUNK = v2.CHUNK
PREFIX = 'etc1store/'
MANIFEST = 'manifest.jsonl'
REPORT = 'report.json'
BLOBS = 'blobs'
STATUS_OK = 'ok'

# The v15 corpus identity (docs/mainline-resume.md, the full-corpus ledger).  These are
# gates, not defaults: a different store is refused rather than packed under this name.
EXPECTED_ROWS = 22_289
EXPECTED_CONVERTED = 22_163
EXPECTED_UNRESOLVED = 126
EXPECTED_BLOBS = 33_059
EXPECTED_TOTAL_BYTES = 2_216_625_608
TOP_LEVEL = 2  # manifest.jsonl + report.json

ROOT = Path(__file__).resolve().parent.parent.parent
DEFAULT_SOURCE = ROOT / 'build' / 'mhgu-etc1' / 'corpus-v1'
DEFAULT_OUT = ROOT / 'build' / 'vita-deploy' / 'mhxx-etc1store-v1'
DEFAULT_NAME = 'MHGU-etc1store-1.4.0-v1.zip'


def die(msg: str) -> NoReturn:
    os.write(2, f'make_resource_package_v3: {msg}\n'.encode())
    raise SystemExit(EXIT_REFUSED)


def io_die(what: str, exc: BaseException) -> NoReturn:
    die(f'{what}: {exc}')


def sha256_of(path: Path) -> tuple[int, str]:
    size = 0
    import hashlib  # local: the only hash use in this tool
    h = hashlib.sha256()
    try:
        with path.open('rb') as stream:
            while True:
                block = stream.read(CHUNK)
                if not block:
                    break
                size += len(block)
                h.update(block)
    except OSError as exc:
        io_die(f'cannot read {path}', exc)
    return size, h.hexdigest()


def verify_bundle(bundle: Path, expected_entries: int, store: dict,
                  source_manifest_sha: str, source_report_sha: str) -> dict:
    """Read the finished zip from the inside and prove the payload is the source ledger."""
    try:
        with zipfile.ZipFile(bundle) as zf:
            bad = zf.testzip()
            if bad is not None:
                die(f'CRC check failed on {bad}')
            names = zf.namelist()
            if len(names) != expected_entries:
                die(f'the bundle holds {len(names)} entries, packing wrote {expected_entries}')
            duplicates = len(names) - len(set(names))
            if duplicates:
                die(f'{duplicates} duplicate member name(s) in the bundle')
            members = set(names)
            stray = sorted(n for n in names if not n.startswith(PREFIX))
            if stray:
                die(f'{len(stray)} member(s) outside {PREFIX}: {", ".join(stray[:5])}')
            blobs_members = [n for n in names if n.startswith(PREFIX + BLOBS + '/')]
            top_members = [n for n in names if n in (PREFIX + MANIFEST, PREFIX + REPORT)]
            if len(top_members) != TOP_LEVEL or len(blobs_members) != store['blob_files']:
                die(f'entry split inside the bundle is {len(top_members)} top-level + '
                    f'{len(blobs_members)} blobs, expected {TOP_LEVEL} + {store["blob_files"]}')

            inner_manifest_bytes = zf.read(PREFIX + MANIFEST)
            inner_report_bytes = zf.read(PREFIX + REPORT)
            import hashlib  # local: the only hash use in this tool
            inner_manifest_sha = hashlib.sha256(inner_manifest_bytes).hexdigest()
            inner_report_sha = hashlib.sha256(inner_report_bytes).hexdigest()
            if inner_manifest_sha != source_manifest_sha:
                die(f'{PREFIX}{MANIFEST} inside the bundle differs from the source file')
            if inner_report_sha != source_report_sha:
                die(f'{PREFIX}{REPORT} inside the bundle differs from the source file')
            try:
                inner_lines = inner_manifest_bytes.decode('utf-8').splitlines()
                inner_report = json.loads(inner_report_bytes.decode('utf-8'))
            except ValueError as exc:
                die(f'a gate input inside the bundle does not parse: {exc}')

            total = rows = converted = 0
            for number, line in enumerate(inner_lines, 1):
                if not line.strip():
                    die(f'{PREFIX}{MANIFEST} line {number} inside the bundle is blank')
                try:
                    row = json.loads(line)
                except ValueError as exc:
                    die(f'{PREFIX}{MANIFEST} line {number} inside the bundle is not JSON: {exc}')
                rows += 1
                if str(row.get('status')) != STATUS_OK:
                    continue
                converted += 1
                total += int(row.get('color_bytes') or 0) + int(row.get('alpha_bytes') or 0)
                stem = str(row.get('sha256') or '')[:16]
                shard = stem[:2]
                twins = [f'{PREFIX}{BLOBS}/{shard}/{stem}.etc1']
                if int(row.get('alpha') or 0):
                    twins.append(f'{PREFIX}{BLOBS}/{shard}/{stem}.a.etc1')
                for blob in twins:
                    if blob not in members:
                        die(f'manifest row {number} points at {blob}, which is not in the bundle')
            inner_total = int(inner_report.get('total_bytes', -1))
            if total != inner_total:
                die(f're-summed manifest bytes {total} != {PREFIX}{REPORT} total_bytes {inner_total}')
            if inner_total != int(store['report']['total_bytes']):
                die(f'bundle etc1 total_bytes {inner_total} != the source report '
                    f'{store["report"]["total_bytes"]}')
            if rows != EXPECTED_ROWS or converted != EXPECTED_CONVERTED:
                die(f'bundle rows/converted is {rows}/{converted}, expected '
                    f'{EXPECTED_ROWS}/{EXPECTED_CONVERTED}')
            if len(blobs_members) != EXPECTED_BLOBS:
                die(f'bundle holds {len(blobs_members)} blobs, expected {EXPECTED_BLOBS}')
            if inner_total != EXPECTED_TOTAL_BYTES:
                die(f'bundle total_bytes is {inner_total}, expected {EXPECTED_TOTAL_BYTES}')
    except (OSError, zipfile.BadZipFile) as exc:
        io_die(f'cannot re-read {bundle}', exc)
    return {'crc_verified': True, 'members': len(names),
            'entries_expected': expected_entries, 'blobs': len(blobs_members),
            'top_level': len(top_members), 'rows': rows, 'converted': converted,
            'total_bytes': total,
            'manifest_sha256_inside': inner_manifest_sha,
            'report_sha256_inside': inner_report_sha}


def main() -> None:
    ap = argparse.ArgumentParser(description='Pack only the ETC1 store for ux0:/data/mhxx.')
    ap.add_argument('--source', default=str(DEFAULT_SOURCE),
                    help='the merged etc1 corpus (manifest.jsonl, report.json, blobs/**)')
    ap.add_argument('--out', default=str(DEFAULT_OUT),
                    help='directory for the bundle and its report.json (must not exist yet)')
    ap.add_argument('--name', default=DEFAULT_NAME)
    args = ap.parse_args()

    source = Path(args.source).resolve()
    out = Path(args.out).resolve()
    if not source.is_dir():
        die(f'source store not found: {source}')
    if out.exists():
        die(f'refusing to reuse an output directory: {out}')

    # 1. the store must be the accepted ledger before a single byte is packed.
    store = v2.check_etc1_store(source)
    if store['rows'] != EXPECTED_ROWS:
        die(f'source manifest has {store["rows"]} rows, expected {EXPECTED_ROWS}')
    if store['blob_files'] != EXPECTED_BLOBS:
        die(f'source blobs/ holds {store["blob_files"]} files, expected {EXPECTED_BLOBS}')
    if int(store['report']['total_bytes']) != EXPECTED_TOTAL_BYTES:
        die(f'source report total_bytes is {store["report"]["total_bytes"]}, '
            f'expected {EXPECTED_TOTAL_BYTES}')
    if int(store['report']['converted']) != EXPECTED_CONVERTED:
        die(f'source report converted is {store["report"]["converted"]}, '
            f'expected {EXPECTED_CONVERTED}')
    if store['unreferenced_blob_count']:
        die(f'{store["unreferenced_blob_count"]} blob(s) are not referenced by any ok row: '
            f'{", ".join(store["unreferenced_blobs"][:5])}')
    manifest_bytes, manifest_sha = sha256_of(source / MANIFEST)
    report_bytes, report_sha = sha256_of(source / REPORT)
    print(f'make_resource_package_v3: store {source}: {store["rows"]} rows, '
          f'{store["blob_files"]} blobs ({store["blob_bytes"]} bytes), '
          f'{store["report"]["converted"]} converted / {store["report"]["unresolved"]} unresolved, '
          f'total {store["report"]["total_bytes"]} bytes')

    try:
        out.mkdir(parents=True)
    except OSError as exc:
        io_die(f'cannot create {out}', exc)

    # 2. pack: exactly the two top-level files and the flat blobs/ tree, STORED.
    bundle = out / args.name
    expected_entries = TOP_LEVEL + store['blob_files']
    payload = 0
    files = 0
    try:
        with zipfile.ZipFile(bundle, 'w', zipfile.ZIP_STORED, allowZip64=True) as zf:
            payload += v2.add_streamed(zf, source / MANIFEST, PREFIX + MANIFEST)
            files += 1
            payload += v2.add_streamed(zf, source / REPORT, PREFIX + REPORT)
            files += 1
            for name in store['blob_names']:
                # two-hex shard directory: a flat 33k-entry directory made FAT metadata
                # lookups pathological on real cards; the C store reader derives the
                # same path (etc1_store.c: blobs/<sha16[:2]>/<sha16>.etc1).
                payload += v2.add_streamed(zf, source / BLOBS / name,
                                           f'{PREFIX}{BLOBS}/{name[:2]}/{name}')
                files += 1
    except OSError as exc:
        io_die(f'cannot write {bundle}', exc)
    if files != expected_entries:
        die(f'packed {files} members, expected {expected_entries}')

    # 3. the bundle, read back from its own bytes: CRC, entry split, ledger, hashes.
    gates = verify_bundle(bundle, expected_entries, store, manifest_sha, report_sha)
    bundle_bytes, bundle_sha = sha256_of(bundle)
    install = {'extract_to': 'ux0:/data/mhxx',
               'result': 'ux0:/data/mhxx/etc1store/ (manifest.jsonl, report.json, blobs/**)',
               'note': 'member names are ux0-relative: unzip this archive into '
                       'ux0:/data/mhxx/ and the etc1store/ tree lands exactly where '
                       'ETC1_STORE_ROOT reads it; no romfs and no exefs are in this bundle'}
    report = {
        'title': 'MHGU 1.4.0 ETC1 conversion store (converted storage only)',
        'title_id_note': 'no VPK pairing: this bundle carries no executable and no TITLE_ID',
        'source': str(source),
        'source_manifest': {'name': MANIFEST, 'bytes': manifest_bytes, 'sha256': manifest_sha},
        'source_report': {'name': REPORT, 'bytes': report_bytes, 'sha256': report_sha},
        'compression': 'ZIP_STORED',
        'members': {'blobs': store['blob_files'], 'top_level': TOP_LEVEL,
                    'total': expected_entries},
        'payload_bytes': payload,
        'rows': store['rows'],
        'status_counts': store['status_counts'],
        'report_values': store['report'],
        'install': install,
        'bundle': str(bundle),
        'bundle_bytes': bundle_bytes,
        'bundle_sha256': bundle_sha,
        'gates': gates,
    }
    try:
        (out / 'report.json').write_text(json.dumps(report, indent=2, sort_keys=True) + '\n', 'utf-8')
    except OSError as exc:
        io_die('cannot write report.json', exc)
    print(json.dumps(report, indent=2, sort_keys=True))


if __name__ == '__main__':
    main()
