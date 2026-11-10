#!/usr/bin/env python3
"""Pack the MHGU 1.4.0 resources *and* the ETC1 conversion store into one installable bundle (v2).

v2 is v1 (tools/vita/make_resource_package.py, imported here so the tree checks are literally the
same code and the same runtime bounds) plus one more delivery: the offline texture converter's output
(tools/mhxx/etc1_convert.py --from-store).  The device decodes nothing, so the converted blobs and the
manifest that carries their exact byte counts travel in the same zip as the resources they came from:

    data/mhxx/data/{main,...,romfs/...}   the guest's inputs, unchanged v1 layout
    etc1store/manifest.jsonl              one row per unique tex blob: sha256, status, exact bytes
    etc1store/report.json                 the ledger totals (merged from the four shard reports)
    etc1store/blobs/<sha16>.etc1(.a)      the converted images

Why one bundle: the etc1 manifest is the build-time VRAM ledger's input and the runtime's lookup table
(content hash -> blob), so a blob without its row is unusable and a row without its blob is a lie.
Packing them together means the pairing cannot be lost in a copy, and the count gates below are run on
the machine that still has the source.

The checks added here are the ones that make the etc1 half trustworthy:

  * the store is merged: a shard-*/blobs/ that still holds files would be left out of the bundle
    without a word, so it is refused;
  * blobs/ holds no .rgba temp file (a crash mid-encode) and is flat;
  * every status=="ok" row has its .etc1 (and .a.etc1 when it says alpha) on disk, and a row's blob is
    never missing;
  * report.json equals what the rows actually say -- members_seen, converted, unresolved, color_bytes,
    alpha_bytes, total_bytes -- because the ledger is the rows, not a second opinion;
  * TITLE_ID exists: it is read here from the paired VPK's sce_sys/param.sfo (the device bundle and the
    VPK it pairs with are one install) and re-read from inside the finished zip.

After writing, the bundle is opened again and checked from the inside: CRC (testzip), the exact member
count, no duplicate names, etc1store/manifest.jsonl re-parsed with its summed bytes compared against
etc1store/report.json's total_bytes *as stored in the zip*, every ok/alpha row's blob present as a
member, and the TITLE_ID read back from the bundle manifest.

Compression is STORED for the same reason as v1: the payload is already compressed, so deflating costs
minutes and buys nothing.  Every failure is one loud line naming the step; exit 90; no partial success
and no silent skip.
"""

from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import zipfile
from pathlib import Path
from typing import NoReturn

_HERE = Path(__file__).resolve().parent


def _sibling(name: str):
    """Import a sibling tool by path: tools/vita is a directory of scripts, not a package.

    Loading the file directly also keeps this tool independent of sys.path order, which is how the
    v1 packager (base) and its PSF parser (check_artifacts) stay the *same* code v1 runs.
    """
    spec = importlib.util.spec_from_file_location(f'_mhgu_vita_{name}', _HERE / f'{name}.py')
    if spec is None or spec.loader is None:
        raise SystemExit(f'make_resource_package_v2: cannot load tools/vita/{name}.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


check_artifacts = _sibling('check_artifacts')       # the proven PSF parser
base = _sibling('make_resource_package')            # v1: same flags, same bounds, same gate style

EXIT_REFUSED = base.EXIT_REFUSED
CHUNK = base.CHUNK
EXEFS_SIZES = base.EXEFS_SIZES
ZIP_PREFIX = base.ZIP_PREFIX
MANIFEST = base.MANIFEST
MAX_DEPTH = base.MAX_DEPTH
MAX_COMPONENT = base.MAX_COMPONENT
MAX_HOST_PATH = base.MAX_HOST_PATH

# The etc1 half: a fixed place inside the zip, spelled the way the runtime will look it up.
ETC1_PREFIX = 'etc1store/'
ETC1_MANIFEST = 'manifest.jsonl'
ETC1_REPORT = 'report.json'
ETC1_BLOBS = 'blobs'
STATUS_OK = 'ok'
REPORT_KEYS = ('members_seen', 'converted', 'unresolved', 'color_bytes', 'alpha_bytes', 'total_bytes')

ROOT = Path(__file__).resolve().parent.parent.parent
# The VPK this bundle is delivered with (the diagnostic build it was cut from).  Its param.sfo TITLE_ID is the
# only non-invented source of the pairing identity; --vpk points at a later build without code change.
DEFAULT_VPK = ROOT / 'build' / 'vita-vpk' / 'experimental-v54' / 'MHGU-Diagnostic54.vpk'


def die(msg: str) -> NoReturn:
    os.write(2, f'make_resource_package_v2: {msg}\n'.encode())
    raise SystemExit(EXIT_REFUSED)


def io_die(what: str, exc: BaseException) -> NoReturn:
    die(f'{what}: {exc}')


def sha256_of(path: Path) -> tuple[int, str]:
    h = hashlib.sha256()
    size = 0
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


def check_etc1_store(store: Path) -> dict:
    """The store as it must be to be usable: merged, complete, and equal to its own report.json."""
    for path, what in ((store, 'etc1 store'), (store / ETC1_MANIFEST, 'etc1 manifest'),
                       (store / ETC1_REPORT, 'etc1 report'), (store / ETC1_BLOBS, 'etc1 blobs dir')):
        if not path.exists():
            die(f'{what} not found: {path}')
    blobs = store / ETC1_BLOBS
    if not blobs.is_dir():
        die(f'etc1 blobs is not a directory: {blobs}')

    # A shard that still holds its blobs means the merge step was skipped: packing blobs/ alone would
    # silently ship a partial store (22k files would just not be there).
    stranded = sorted(d.name for d in store.glob('shard-*')
                      if (d / ETC1_BLOBS).is_dir() and any((d / ETC1_BLOBS).iterdir()))
    if stranded:
        die(f'unmerged shard blobs under {store}: {", ".join(stranded[:6])} -- move every shard-*/blobs/ '
            f'file into {blobs} first (the shards are mutually exclusive, so names cannot collide)')

    temps = sorted(p.name for p in blobs.glob('*.rgba'))
    if temps:
        die(f'{len(temps)} .rgba temp file(s) left in {blobs}: {", ".join(temps[:5])}')
    subdirs = sorted(p.name for p in blobs.iterdir() if p.is_dir())
    if subdirs:
        die(f'blobs is not flat: {", ".join(subdirs[:5])}')

    manifest_path = store / ETC1_MANIFEST
    try:
        lines = manifest_path.read_text('utf-8').splitlines()
    except OSError as exc:
        io_die(f'cannot read {manifest_path}', exc)

    statuses: dict[str, int] = {}
    rows = color = alpha = 0
    referenced: set[str] = set()
    for number, line in enumerate(lines, 1):
        if not line.strip():
            die(f'{manifest_path} line {number} is blank (a torn row is not a converted texture)')
        try:
            row = json.loads(line)
        except ValueError as exc:
            die(f'{manifest_path} line {number} is not JSON: {exc}')
        status = str(row.get('status'))
        statuses[status] = statuses.get(status, 0) + 1
        rows += 1
        if status != STATUS_OK:
            continue
        sha = str(row.get('sha256') or '')
        if len(sha) < 16:
            die(f'{manifest_path} line {number} is ok but carries no sha256: {sha!r}')
        blob = blobs / f'{sha[:16]}.etc1'
        if not blob.is_file():
            die(f'{manifest_path} line {number} says ok but the blob is missing: {blob}')
        referenced.add(blob.name)
        if int(row.get('alpha') or 0):
            alpha_blob = blobs / f'{sha[:16]}.a.etc1'
            if not alpha_blob.is_file():
                die(f'{manifest_path} line {number} has alpha but the image is missing: {alpha_blob}')
            referenced.add(alpha_blob.name)
        color += int(row.get('color_bytes') or 0)
        alpha += int(row.get('alpha_bytes') or 0)

    report_path = store / ETC1_REPORT
    try:
        report = json.loads(report_path.read_text('utf-8'))
    except OSError as exc:
        io_die(f'cannot read {report_path}', exc)
    except ValueError as exc:
        die(f'{report_path} is not JSON: {exc}')
    missing = [k for k in REPORT_KEYS if k not in report]
    if missing:
        die(f'{report_path} is missing key(s): {", ".join(missing)}')
    ok = statuses.get(STATUS_OK, 0)
    derived = {'members_seen': rows, 'converted': ok, 'unresolved': rows - ok,
               'color_bytes': color, 'alpha_bytes': alpha, 'total_bytes': color + alpha}
    for key in REPORT_KEYS:
        if int(report[key]) != derived[key]:
            die(f'{report_path} {key} is {report[key]}, the manifest rows say {derived[key]} '
                '(the ledger must be the rows; a re-count is not accepted)')

    on_disk = {p.name for p in blobs.iterdir() if p.is_file()}
    orphans = sorted(on_disk - referenced)
    blob_bytes = 0
    for name in on_disk:
        try:
            blob_bytes += (blobs / name).stat().st_size
        except OSError as exc:
            io_die(f'cannot stat {blobs / name}', exc)
    return {'rows': rows, 'status_counts': statuses, 'report': {k: derived[k] for k in REPORT_KEYS},
            'blob_files': len(on_disk), 'blob_bytes': blob_bytes,
            'blob_names': sorted(on_disk), 'referenced': referenced,
            'unreferenced_blobs': orphans[:5], 'unreferenced_blob_count': len(orphans)}


def read_title_id(vpk: Path) -> dict:
    """TITLE_ID of the accompanying VPK, read out of its own sce_sys/param.sfo -- never typed in here."""
    if not vpk.is_file():
        die(f'paired VPK not found, so TITLE_ID cannot be established: {vpk}')
    try:
        with zipfile.ZipFile(vpk) as zf:
            sfo = zf.read('sce_sys/param.sfo')
    except KeyError:
        die(f'{vpk} has no sce_sys/param.sfo, so it declares no TITLE_ID')
    except (OSError, zipfile.BadZipFile) as exc:
        io_die(f'cannot read {vpk}', exc)
    try:
        entries = check_artifacts.parse_psf(sfo)
    except ValueError as exc:
        die(f'{vpk}: param.sfo does not parse as PSF: {exc}')
    title_id = entries.get('TITLE_ID', b'').decode('ascii', 'replace')
    if len(title_id) != 9 or not all(c.isascii() and c.isalnum() for c in title_id):
        die(f'{vpk}: TITLE_ID is {title_id!r}, expected 9 ASCII alphanumerics')
    size, digest = sha256_of(vpk)
    title = entries.get('TITLE', b'').decode('utf-8', 'replace')
    print(f'make_resource_package_v2: TITLE_ID {title_id} ({title!r}) from {vpk}')
    return {'vpk': str(vpk), 'bytes': size, 'sha256': digest, 'title_id': title_id, 'title': title}


def add_streamed(zf: zipfile.ZipFile, src: Path, arcname: str) -> int:
    """One member, streamed (the payload is 12 GB and must never be held in memory)."""
    try:
        with src.open('rb') as fin, zf.open(arcname, 'w', force_zip64=True) as fout:
            written = 0
            while True:
                block = fin.read(CHUNK)
                if not block:
                    break
                fout.write(block)
                written += len(block)
    except OSError as exc:
        io_die(f'cannot pack {src} as {arcname}', exc)
    except ValueError as exc:   # a duplicate member name lands here
        die(f'cannot pack {arcname}: {exc}')
    try:
        size = src.stat().st_size
    except OSError as exc:
        io_die(f'cannot stat {src}', exc)
    if written != size:
        die(f'short copy while packing {arcname}: {written} of {size}')
    return written


def verify_bundle(bundle: Path, expected_entries: int, etc1: dict, title_id: str) -> dict:
    """Read the finished zip back from the inside and prove the payload is what the source said."""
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
            try:
                inner_lines = zf.read(ETC1_PREFIX + ETC1_MANIFEST).decode('utf-8').splitlines()
                inner_report = json.loads(zf.read(ETC1_PREFIX + ETC1_REPORT).decode('utf-8'))
                inner_manifest = json.loads(zf.read(MANIFEST).decode('utf-8'))
            except KeyError as exc:
                die(f'the bundle is missing a gate input: {exc}')
            except ValueError as exc:
                die(f'a gate input inside the bundle does not parse: {exc}')

            etc1_members = sum(1 for n in names if n.startswith(ETC1_PREFIX))
            if etc1_members != 2 + etc1['blob_files']:
                die(f'{etc1_members} etc1store members, expected {2 + etc1["blob_files"]} '
                    f'({ETC1_MANIFEST} + {ETC1_REPORT} + {etc1["blob_files"]} blobs)')

            total = rows = 0
            for number, line in enumerate(inner_lines, 1):
                if not line.strip():
                    die(f'{ETC1_PREFIX}{ETC1_MANIFEST} line {number} inside the bundle is blank')
                try:
                    row = json.loads(line)
                except ValueError as exc:
                    die(f'{ETC1_PREFIX}{ETC1_MANIFEST} line {number} inside the bundle is not JSON: {exc}')
                rows += 1
                if str(row.get('status')) != STATUS_OK:
                    continue
                total += int(row.get('color_bytes') or 0) + int(row.get('alpha_bytes') or 0)
                stem = str(row.get('sha256') or '')[:16]
                for blob in ([f'{ETC1_PREFIX}{ETC1_BLOBS}/{stem}.etc1']
                             + ([f'{ETC1_PREFIX}{ETC1_BLOBS}/{stem}.a.etc1'] if int(row.get('alpha') or 0) else [])):
                    if blob not in members:
                        die(f'manifest row {number} points at {blob}, which is not in the bundle')
            inner_total = int(inner_report.get('total_bytes', -1))
            if total != inner_total:
                die(f're-summed manifest bytes {total} != {ETC1_PREFIX}{ETC1_REPORT} total_bytes {inner_total}')
            if inner_total != int(etc1['report']['total_bytes']):
                die(f'bundle etc1 total_bytes {inner_total} != the store report '
                    f'{etc1["report"]["total_bytes"]}')
            if rows != etc1['rows']:
                die(f'{rows} etc1 manifest rows inside the bundle, the store has {etc1["rows"]}')
            if inner_manifest.get('title_id') != title_id:
                die(f'bundle manifest title_id {inner_manifest.get("title_id")!r} != paired VPK TITLE_ID '
                    f'{title_id!r}')
            if int(inner_manifest.get('files_total', 0)) != len(names):
                die(f'bundle manifest files_total {inner_manifest.get("files_total")} != '
                    f'{len(names)} members')
    except (OSError, zipfile.BadZipFile) as exc:
        io_die(f'cannot re-read {bundle}', exc)
    return {'crc_verified': True, 'members': len(names), 'entries_expected': expected_entries,
            'etc1_members': etc1_members, 'etc1_rows': rows, 'etc1_total_bytes': total,
            'title_id': title_id}


def main() -> None:
    ap = argparse.ArgumentParser(description='Pack the 1.4.0 resources plus the ETC1 store into one zip.')
    ap.add_argument('--source', required=True, help='the unpacked update directory holding exefs/ and romfs/')
    ap.add_argument('--out', required=True, help='directory for the bundle (must not exist yet)')
    ap.add_argument('--name', default='MHGU-resources-1.4.0-etc1-v1.zip')
    ap.add_argument('--only', help='file of romfs/... prefixes: pack a subset (exefs always ships in full)')
    ap.add_argument('--etc1-store', required=True,
                    help='the merged etc1 corpus (manifest.jsonl, report.json, blobs/**), packed at etc1store/')
    ap.add_argument('--vpk', default=str(DEFAULT_VPK),
                    help='the VPK this bundle pairs with; its param.sfo TITLE_ID goes into the manifest')
    args = ap.parse_args()

    source = Path(args.source).resolve()
    out = Path(args.out).resolve()
    etc1_store = Path(args.etc1_store).resolve()
    exefs, romfs = source / 'exefs', source / 'romfs'
    for d, what in ((source, 'source'), (exefs, 'exefs'), (romfs, 'romfs')):
        if not d.is_dir():
            die(f'{what} directory not found: {d}')
    if out.exists():
        die(f'refusing to reuse an output directory: {out}')
    if out == etc1_store or etc1_store.is_relative_to(out):
        die(f'the etc1 store {etc1_store} is inside the output directory {out}; packing would eat itself')

    # 1. the etc1 half first: if the store is not a ledger, nothing else matters.
    etc1 = check_etc1_store(etc1_store)
    pairing = read_title_id(Path(args.vpk).resolve())
    print(f'make_resource_package_v2: etc1 store {etc1_store}: {etc1["rows"]} rows, '
          f'{etc1["blob_files"]} blobs ({etc1["blob_bytes"]} bytes), '
          f'{etc1["report"]["converted"]} converted / {etc1["report"]["unresolved"]} unresolved, '
          f'total {etc1["report"]["total_bytes"]} bytes, '
          f'{etc1["unreferenced_blob_count"]} unreferenced blob(s)')

    try:
        out.mkdir(parents=True)
    except OSError as exc:
        io_die(f'cannot create {out}', exc)

    # 2. exefs identity: exact byte sizes first (cheap), hashes recorded for the manifest.
    exefs_rows = []
    for name, expected in EXEFS_SIZES:
        p = exefs / name
        if not p.is_file():
            die(f'exefs blob missing: {p}')
        size, digest = sha256_of(p)
        if size != expected:
            die(f'{name} is {size} bytes, the 1.4.0 dump needs {expected}')
        exefs_rows.append({'name': name, 'bytes': size, 'sha256': digest})

    # 3. romfs structure (v1's own checker and bounds), then the tree itself.
    if not (romfs / 'nativeNX').is_dir():
        die(f'romfs root has no nativeNX directory: {romfs}')
    rels = base.check_tree(romfs)

    only: list[str] = []
    only_sha = ''
    if args.only:
        only_path = Path(args.only).resolve()
        if not only_path.is_file():
            die(f'only list not found: {only_path}')
        only = base.read_only(only_path)
        _only_bytes, only_sha = sha256_of(only_path)
        entries = [e[len('romfs/'):] for e in only]
        kept: list[tuple[str, int]] = []
        for rel, size in rels:
            for entry in entries:
                if rel == entry or rel.startswith(entry + '/'):
                    kept.append((rel, size))
                    break
        for entry in entries:  # a prefix that matched nothing is a typo in the list, not an empty subtree
            if not any(rel == entry or rel.startswith(entry + '/') for rel, _s in rels):
                die(f'only-list entry matches no file in the tree: romfs/{entry}')
        dropped = len(rels) - len(kept)
        dropped_bytes = sum(s for _r, s in rels) - sum(s for _r, s in kept)
        rels = kept
        print(f'make_resource_package_v2: subset from {args.only}: {len(rels)} romfs files kept, '
              f'{dropped} files ({dropped_bytes} bytes) left out')

    blob_names = etc1['blob_names']
    etc1_files = {ETC1_PREFIX + ETC1_MANIFEST: etc1_store / ETC1_MANIFEST,
                  ETC1_PREFIX + ETC1_REPORT: etc1_store / ETC1_REPORT}
    for name in blob_names:
        etc1_files[f'{ETC1_PREFIX}{ETC1_BLOBS}/{name}'] = etc1_store / ETC1_BLOBS / name
    expected_entries = len(exefs_rows) + len(rels) + len(etc1_files) + 1

    bundle = out / args.name
    files = 0
    payload = 0
    manifest: dict = {}
    try:
        with zipfile.ZipFile(bundle, 'w', zipfile.ZIP_STORED, allowZip64=True) as zf:
            for row in exefs_rows:
                payload += add_streamed(zf, exefs / row['name'], ZIP_PREFIX + row['name'])
                files += 1
            for rel, _size in rels:
                payload += add_streamed(zf, romfs / rel, ZIP_PREFIX + 'romfs/' + rel)
                files += 1
            for arcname in sorted(etc1_files):
                payload += add_streamed(zf, etc1_files[arcname], arcname)
                files += 1
            manifest = {
                'title': 'MHGU 1.4.0 Switch resources for the Vita port, plus the ETC1 conversion store',
                'title_id': pairing['title_id'],
                'title_id_source': {
                    'vpk': pairing['vpk'], 'vpk_bytes': pairing['bytes'],
                    'vpk_sha256': pairing['sha256'], 'vpk_title': pairing['title'],
                    'rule': 'read from the paired VPK sce_sys/param.sfo at pack time; the resource '
                            'bundle and the VPK it pairs with ship as one install'},
                'source': str(source),
                'extract_to': '<Vita3K>/Vita3K/ux0  (member names are ux0-relative, keep the tree as-is)',
                'root_in_zip': ZIP_PREFIX.rstrip('/'),
                'exefs': exefs_rows,
                'romfs_files': len(rels),
                'romfs_bytes': sum(size for _rel, size in rels),
                'subset': bool(only),
                'only_list': only,
                'only_list_sha256': only_sha,
                'subset_note': ('exefs is always complete (resource_check.c sizes); the romfs tree is '
                                'filtered, so a file outside this list fails at open with a real error'
                                if only else 'full 1.4.0 romfs; the etc1 store is never filtered'),
                'etc1store': {
                    'path': str(etc1_store),
                    'prefix': ETC1_PREFIX,
                    'manifest': ETC1_PREFIX + ETC1_MANIFEST,
                    'report': ETC1_PREFIX + ETC1_REPORT,
                    'rows': etc1['rows'],
                    'status_counts': etc1['status_counts'],
                    'blob_files': etc1['blob_files'],
                    'blob_bytes': etc1['blob_bytes'],
                    'unreferenced_blob_count': etc1['unreferenced_blob_count'],
                    'unreferenced_blobs': etc1['unreferenced_blobs'],
                    'report_values': etc1['report'],
                },
                'files_total': files + 1,
                'payload_bytes': payload,
                'runtime_checks': {'max_depth': MAX_DEPTH, 'max_component': MAX_COMPONENT,
                                   'max_host_path': MAX_HOST_PATH, 'stored_uncompressed': True},
            }
            zf.writestr(MANIFEST, json.dumps(manifest, indent=2, sort_keys=True) + '\n')
            files += 1
    except OSError as exc:
        io_die(f'cannot write {bundle}', exc)

    # 4. the bundle, read back from its own bytes: CRC, entry count, the ledger re-summed, TITLE_ID.
    gates = verify_bundle(bundle, expected_entries, etc1, pairing['title_id'])
    bundle_bytes, bundle_sha = sha256_of(bundle)
    report = dict(manifest)
    report.update({'bundle': str(bundle), 'bundle_bytes': bundle_bytes, 'bundle_sha256': bundle_sha,
                   'members': gates['members'], 'crc_verified': gates['crc_verified'],
                   'gates': gates})
    try:
        (out / 'report.json').write_text(json.dumps(report, indent=2, sort_keys=True) + '\n', 'utf-8')
    except OSError as exc:
        io_die('cannot write report.json', exc)
    print(json.dumps(report, indent=2, sort_keys=True))


if __name__ == '__main__':
    main()
