#!/usr/bin/env python3
"""Stage an explicit MHGU RomFS deployment tree for the Vita-side loader.

This is a host-side staging tool, not a runtime and not a new asset converter.
Every input is named explicitly on the command line; there is no implicit tree
scan.  Two deployment forms are produced:

* ``--direct``: a file such as ``nativeNX/system/texture/foo.tex`` is copied
  byte for byte from the RomFS to the same relative path below ``--out``.  The
  original bytes are what the existing parser consumes, so no conversion is
  performed.  The source file is opened read-only and its size, mtime_ns and
  SHA-256 are re-checked after the read; a change aborts the run.

* ``--arc-index``: an ARC0 container is opened with the shared
  ``tools/mhxx/arc.py`` reader.  Only the original ``12 + 80*count`` header and
  entry-table prefix is written, unchanged, at the same relative path.  The
  member payloads are deliberately not deployed and are not inflated by this
  tool.  A full-member bridge is therefore required at runtime.  If any member
  type hash is outside the known bridge set (LMT 0x76820d81, SPK 0x02358e1a),
  the archive is rejected unless ``--allow-unbridged`` is passed; that path is
  recorded as an explicit warning, never as support.

* ``--store``: an already-staged native store's ``catalog.mrsc`` and
  ``members/`` are copied byte-identically into the deploy root.  The MRSC
  header/row count is checked against the ``members/<sha256>.cpu`` files and
  every member's content SHA-256 must equal its filename and its catalog row.

All output files are created exclusively (``O_EXCL``/``x``), read back and
verified, and the run stops at the first failure without retrying.  The deploy
manifest always records ``rootReady: false`` and never claims runtime, active,
device or VPK readiness.  No runtime, device or VPK output is produced, and the
project ``references`` tree is never modified.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import struct
from pathlib import Path, PurePosixPath

try:  # package form: python3 -m tools.mhxx.vita_deploy_tree
    from . import arc as arc_module
except ImportError:  # direct script form
    import arc as arc_module  # type: ignore[no-redef]

TOOL_PATH = Path(__file__).resolve()
REPO_ROOT = TOOL_PATH.parents[2]
SCHEMA = 'mhgu-vita-deploy-tree-v1'

ARC_HEADER = arc_module.HEADER
ARC_ENTRY = arc_module.ENTRY
ARC_MAGIC = arc_module.MAGIC
ARC_VERSION = 0x11
ARC_MAX_MEMBER_SIZE = 1 << 40
ARC_MAX_COMPRESSED_SIZE = 1 << 40

KNOWN_BRIDGE_TYPES = {
    0x76820D81: 'LMT',
    0x02358E1A: 'SPK',
}

DIRECT_ABI_POLICY = 'IDENTITY_ORIGINAL_BYTES_DIRECT_FILE'
ARC_INDEX_ABI_POLICY = 'ORIGINAL_ARC_HEADER_AND_ENTRY_TABLE_BYTES'
STORE_ABI_POLICY = 'IDENTITY_ORIGINAL_BYTES_NATIVE_STORE'

MRSC_MAGIC = b'MRSC'
MRSC_VERSION = 1
MRSC_RECORD_SIZE = 128
MRSC_HEADER = struct.Struct('<4sHHII')
MRSC_KEY_SIZE = 80
MRSC_SHA_SIZE = 32
MRSC_ROW_TAIL = struct.Struct('<QII')

HEX_DIGITS = frozenset('0123456789abcdef')
RESERVED_OUTPUTS = ('deploy-manifest.json',)


class CliError(Exception):
    pass


class SourceError(Exception):
    pass


class OutputError(Exception):
    pass


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def display_path(path: Path) -> str:
    try:
        return path.resolve().relative_to(REPO_ROOT).as_posix()
    except (OSError, ValueError):
        return str(path.resolve())


def file_identity(path: Path, role: str) -> dict:
    record: dict[str, object] = {'role': role, 'path': display_path(path)}
    try:
        raw = path.read_bytes()
    except OSError as exc:
        record.update(bytes=None, sha256=None, error=str(exc))
    else:
        record.update(bytes=len(raw), sha256=sha256_hex(raw))
    return record


def dependency_identity(module, role: str) -> dict:
    filename = getattr(module, '__file__', None)
    if not filename:
        return {'role': role, 'path': None, 'bytes': None, 'sha256': None,
                'error': 'module has no source file'}
    return file_identity(Path(filename).resolve(), role)


def normalize_rel(arg: str, flag: str) -> str:
    if not arg or '\0' in arg or '\\' in arg:
        raise CliError(f'{flag} {arg!r}: path must be non-empty, NUL-free, '
                       'and use "/" separators')
    path = PurePosixPath(arg)
    if path.is_absolute() or '..' in path.parts:
        raise CliError(f'{flag} {arg!r}: absolute or ".." path is not allowed')
    rel = path.as_posix()
    if rel in ('', '.'):
        raise CliError(f'{flag} {arg!r}: empty path')
    return rel


def resolve_source(romfs: Path, rel: str, flag: str) -> Path:
    candidate = romfs.joinpath(*PurePosixPath(rel).parts)
    try:
        source = candidate.resolve(strict=True)
    except OSError as exc:
        raise CliError(f'{flag} {rel!r}: does not resolve: {exc}') from exc
    if not source.is_relative_to(romfs):
        raise CliError(f'{flag} {rel!r}: resolves outside --romfs')
    if not source.is_file():
        raise CliError(f'{flag} {rel!r}: not a regular file')
    return source


def source_token(stat_result: os.stat_result) -> tuple[int, int, int, int]:
    return (stat_result.st_dev, stat_result.st_ino,
            stat_result.st_size, stat_result.st_mtime_ns)


def _hash_stream(path: Path, rel: str, role: str) -> str:
    digest = hashlib.sha256()
    try:
        with path.open('rb') as stream:
            while True:
                chunk = stream.read(1 << 20)
                if not chunk:
                    break
                digest.update(chunk)
    except OSError as exc:
        raise SourceError(f'{role} {rel}: read failed: {exc}') from exc
    return digest.hexdigest()


def read_stable(path: Path, rel: str, role: str) -> tuple[bytes, str, dict]:
    """Read one source twice and assert size, mtime_ns and SHA-256 stability."""
    try:
        before = path.stat()
        data = path.read_bytes()
        after = path.stat()
    except OSError as exc:
        raise SourceError(f'{role} {rel}: read failed: {exc}') from exc
    if source_token(before) != source_token(after) or len(data) != before.st_size:
        raise SourceError(f'{role} {rel}: changed while reading (size/mtime)')
    digest = sha256_hex(data)
    second = _hash_stream(path, rel, role)
    try:
        final = path.stat()
    except OSError as exc:
        raise SourceError(f'{role} {rel}: stat failed after read: {exc}') from exc
    if source_token(before) != source_token(final) or second != digest:
        raise SourceError(f'{role} {rel}: changed while reading (sha256/mtime)')
    return data, digest, {
        'bytesBefore': before.st_size,
        'bytesAfter': final.st_size,
        'mtimeNsBefore': before.st_mtime_ns,
        'mtimeNsAfter': final.st_mtime_ns,
        'sha256FirstRead': digest,
        'sha256SecondRead': second,
        'sizeUnchanged': True,
        'mtimeNsUnchanged': True,
        'sha256Unchanged': True,
        'sourceOpenedReadOnly': True,
    }


def hash_stable_once(path: Path, rel: str, role: str) -> tuple[str, int, dict]:
    """Hash a source once, asserting that size/mtime did not move around it."""
    try:
        before = path.stat()
    except OSError as exc:
        raise SourceError(f'{role} {rel}: stat failed: {exc}') from exc
    digest = _hash_stream(path, rel, role)
    try:
        after = path.stat()
    except OSError as exc:
        raise SourceError(f'{role} {rel}: stat failed after read: {exc}') from exc
    if source_token(before) != source_token(after):
        raise SourceError(f'{role} {rel}: changed while reading (size/mtime)')
    return digest, after.st_size, {
        'bytesBefore': before.st_size,
        'bytesAfter': after.st_size,
        'mtimeNsBefore': before.st_mtime_ns,
        'mtimeNsAfter': after.st_mtime_ns,
        'sha256': digest,
        'sizeUnchanged': True,
        'mtimeNsUnchanged': True,
        'sourceOpenedReadOnly': True,
    }


class OutputLayout:
    """Exclusive writes below one fresh root, with read-back verification."""

    def __init__(self, root: Path):
        self.root = root
        self.claims: list[str] = list(RESERVED_OUTPUTS)

    def path(self, rel: str) -> Path:
        if not rel or '\0' in rel:
            raise OutputError(f'unsafe empty/NUL output path {rel!r}')
        path = PurePosixPath(rel)
        if path.is_absolute() or '..' in path.parts:
            raise OutputError(f'unsafe output path {rel!r}')
        target = self.root.joinpath(*path.parts)
        try:
            resolved = target.resolve(strict=False)
        except OSError as exc:
            raise OutputError(f'cannot resolve output path {rel!r}: {exc}') from exc
        if not resolved.is_relative_to(self.root):
            raise OutputError(f'output path escapes root: {rel!r}')
        return target

    def claim(self, rel: str) -> None:
        path = PurePosixPath(rel)
        if not rel or '\0' in rel or path.is_absolute() or '..' in path.parts:
            raise CliError(f'unsafe output path {rel!r}')
        for other in self.claims:
            if (rel == other or rel.startswith(other + '/')
                    or other.startswith(rel + '/')):
                raise CliError(f'output path collision: {rel!r} conflicts '
                               f'with {other!r}')
        self.claims.append(rel)

    def ensure_dir(self, rel: str) -> Path:
        target = self.path(rel)
        try:
            target.mkdir(parents=True, exist_ok=True)
        except OSError as exc:
            raise OutputError(f'cannot create output directory {target}: '
                              f'{exc}') from exc
        if not target.is_dir():
            raise OutputError(f'output directory is not a directory: {target}')
        return target

    def write_once(self, rel: str, data: bytes,
                   expected_sha256: str | None = None) -> dict:
        target = self.path(rel)
        digest = sha256_hex(data)
        if expected_sha256 is not None and digest != expected_sha256:
            raise OutputError(f'{rel}: data digest {digest} != expected '
                              f'{expected_sha256}')
        try:
            target.parent.mkdir(parents=True, exist_ok=True)
        except OSError as exc:
            raise OutputError(f'{rel}: cannot create parent: {exc}') from exc
        try:
            fd = os.open(os.fspath(target),
                         os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
        except OSError as exc:
            raise OutputError(f'{rel}: refuses to create/overwrite: {exc}') from exc
        try:
            with os.fdopen(fd, 'wb') as stream:
                stream.write(data)
                stream.flush()
                os.fsync(stream.fileno())
        except Exception as exc:
            raise OutputError(f'{rel}: write failed: {exc}') from exc
        try:
            back = target.read_bytes()
        except OSError as exc:
            raise OutputError(f'{rel}: read-back failed: {exc}') from exc
        if len(back) != len(data) or sha256_hex(back) != digest:
            raise OutputError(f'{rel}: read-back mismatch (wrote {digest})')
        return {'path': rel, 'bytes': len(data), 'sha256': digest}


def parse_mrsc(raw: bytes, label: str) -> dict:
    if len(raw) < MRSC_HEADER.size:
        raise CliError(f'{label}: short MRSC header ({len(raw)} bytes)')
    magic, version, record_size, count, flags = MRSC_HEADER.unpack_from(raw, 0)
    if magic != MRSC_MAGIC:
        raise CliError(f'{label}: bad MRSC magic {magic!r}')
    if version != MRSC_VERSION:
        raise CliError(f'{label}: unsupported MRSC version {version}')
    if record_size != MRSC_RECORD_SIZE:
        raise CliError(f'{label}: unsupported MRSC record size {record_size}')
    expected = MRSC_HEADER.size + count * MRSC_RECORD_SIZE
    if len(raw) != expected:
        raise CliError(f'{label}: size {len(raw)} != header + {count} rows '
                       f'({expected})')
    rows = []
    seen_keys: set[bytes] = set()
    previous_key: bytes | None = None
    for index in range(count):
        base = MRSC_HEADER.size + index * MRSC_RECORD_SIZE
        key_raw = raw[base:base + MRSC_KEY_SIZE]
        sha_raw = raw[base + MRSC_KEY_SIZE:
                      base + MRSC_KEY_SIZE + MRSC_SHA_SIZE]
        nbytes, kind, row_flags = MRSC_ROW_TAIL.unpack_from(
            raw, base + MRSC_KEY_SIZE + MRSC_SHA_SIZE)
        key = key_raw.split(b'\0', 1)[0].decode('ascii', 'replace')
        sha = sha_raw.hex()
        # The bridge (native_cpu_store.c find_key) compares the FULL 80-byte
        # key with memcmp and binary-searches rows sorted memcmp-ascending:
        # variant arcs carry the same member NAME at different offsets, and
        # several rows may share one content-addressed payload.  Uniqueness
        # and sort order are therefore checked on the raw key bytes, never on
        # the name or the payload sha.
        if key_raw in seen_keys:
            raise CliError(f'{label}: duplicate row key {key!r}')
        if previous_key is not None and previous_key >= key_raw:
            raise CliError(f'{label}: row {index} key is not memcmp-ascending')
        seen_keys.add(key_raw)
        previous_key = key_raw
        rows.append({
            'rowIndex': index,
            'key': key,
            'sha256': sha,
            'bytes': nbytes,
            'kind': kind,
            'flags': row_flags,
        })
    return {
        'format': 'MRSC',
        'magic': magic.decode('ascii'),
        'version': version,
        'recordSize': record_size,
        'count': count,
        'flags': flags,
        'rows': rows,
    }


def preflight_arc(source: Path, rel: str, allow_unbridged: bool) -> dict:
    try:
        before = source.stat()
        arc = arc_module.Arc(source,
                             max_member_size=ARC_MAX_MEMBER_SIZE,
                             max_compressed_size=ARC_MAX_COMPRESSED_SIZE)
        entries = arc.entries
        data = arc.data
        after = source.stat()
    except (arc_module.ArcError, OSError, ValueError, struct.error) as exc:
        raise CliError(f'--arc-index {rel!r}: cannot read ARC: {exc}') from exc
    if source_token(before) != source_token(after):
        raise SourceError(f'--arc-index {rel!r}: source changed while reading')
    if len(data) < ARC_HEADER.size:
        raise CliError(f'--arc-index {rel!r}: short ARC header')
    magic, version, count, reserved = ARC_HEADER.unpack_from(data, 0)
    if magic != ARC_MAGIC:
        raise CliError(f'--arc-index {rel!r}: bad ARC magic {magic!r}')
    if version != ARC_VERSION:
        raise CliError(f'--arc-index {rel!r}: ARC version {version:#x} != '
                       f'{ARC_VERSION:#x}')
    if count != len(entries):
        raise CliError(f'--arc-index {rel!r}: header count {count} != parsed '
                       f'{len(entries)}')
    index_bytes = ARC_HEADER.size + count * ARC_ENTRY.size
    if index_bytes > len(data):
        raise CliError(f'--arc-index {rel!r}: index end {index_bytes} beyond '
                       f'file')
    unsupported = sorted({entry.type_hash for entry in entries
                          if entry.type_hash not in KNOWN_BRIDGE_TYPES})
    if unsupported and not allow_unbridged:
        values = ', '.join(f'{value:08x}' for value in unsupported)
        raise CliError(f'--arc-index {rel!r}: unbridged member type hash(es) '
                       f'{values}; refusing by default. Pass --allow-unbridged '
                       'to write an index-only receipt with an explicit warning.')
    return {
        'source': source,
        'rel': rel,
        'arc': arc,
        'entries': entries,
        'data': data,
        'before': before,
        'count': count,
        'version': version,
        'reserved': reserved,
        'index_bytes': index_bytes,
        'unsupported': unsupported,
    }


def preflight_store(store_arg: str) -> dict:
    try:
        root = Path(store_arg).resolve(strict=True)
    except OSError as exc:
        raise CliError(f'--store {store_arg!r}: does not resolve: {exc}') from exc
    if not root.is_dir():
        raise CliError(f'--store {store_arg!r}: not a directory')
    catalog_path = root / 'catalog.mrsc'
    members_dir = root / 'members'
    if catalog_path.is_symlink() or not catalog_path.is_file():
        raise CliError(f'--store {store_arg!r}: catalog.mrsc is not a regular '
                       'non-symlink file')
    if members_dir.is_symlink() or not members_dir.is_dir():
        raise CliError(f'--store {store_arg!r}: members/ is not a regular '
                       'non-symlink directory')
    catalog_raw, catalog_sha, catalog_stability = read_stable(
        catalog_path, 'catalog.mrsc', '--store catalog')
    catalog = parse_mrsc(catalog_raw, '--store catalog.mrsc')
    try:
        entries = sorted(members_dir.iterdir(), key=lambda item: item.name)
    except OSError as exc:
        raise CliError(f'--store members/: cannot list: {exc}') from exc
    members = []
    for entry in entries:
        if entry.is_symlink() or not entry.is_file():
            raise CliError(f'--store members/{entry.name}: not a regular '
                           'non-symlink file')
        name = entry.name
        stem, dot, suffix = name.partition('.')
        if (dot != '.' or suffix != 'cpu' or len(stem) != 64
                or any(char not in HEX_DIGITS for char in stem)):
            raise CliError(f'--store members/{name}: expected '
                           '<lowercase sha256>.cpu')
        digest, size, stability = hash_stable_once(
            entry, f'members/{name}', '--store member')
        if digest != stem:
            raise CliError(f'--store members/{name}: content sha256 {digest} '
                           '!= filename')
        members.append({
            'path': entry,
            'name': name,
            'sha256': digest,
            'bytes': size,
            'stability': stability,
        })
    # Rows may share one content-addressed payload (the stager dedups payload
    # bytes by sha); members/ holds the UNIQUE referenced payloads.  Every row's
    # payload must exist as a member file and every member file must be
    # referenced by at least one row.
    rows_by_sha: dict[str, list[dict]] = {}
    for row in catalog['rows']:
        rows_by_sha.setdefault(row['sha256'], []).append(row)
    member_shas = {member['sha256'] for member in members}
    referenced = set(rows_by_sha)
    if referenced != member_shas:
        missing = sorted(referenced - member_shas)
        unreferenced = sorted(member_shas - referenced)
        detail = []
        if missing:
            detail.append(f'{len(missing)} referenced payload(s) missing from '
                          f'members/ (first {missing[0]})')
        if unreferenced:
            detail.append(f'{len(unreferenced)} member file(s) referenced by no '
                          f'row (first {unreferenced[0]})')
        raise CliError('--store: catalog rows and members/ files disagree: '
                       + '; '.join(detail))
    for member in members:
        rows = rows_by_sha[member['sha256']]
        row = rows[0]
        if row['bytes'] != member['bytes']:
            raise CliError(f'--store members/{member["name"]}: catalog bytes '
                           f'{row["bytes"]} != file size {member["bytes"]}')
        member['row'] = row
        member['sharing_rows'] = len(rows)
    try:
        extra = sorted(item.name for item in root.iterdir()
                       if item.name not in ('catalog.mrsc', 'members'))
    except OSError as exc:
        raise CliError(f'--store {store_arg!r}: cannot list root: {exc}') from exc
    return {
        'root': root,
        'catalog_path': catalog_path,
        'catalog_raw': catalog_raw,
        'catalog_sha': catalog_sha,
        'catalog_stability': catalog_stability,
        'catalog': catalog,
        'members': members,
        'ignored_top_level': extra,
    }


def build_plan(args: argparse.Namespace) -> dict:
    romfs_arg = Path(args.romfs)
    try:
        romfs = romfs_arg.resolve(strict=True)
    except OSError as exc:
        raise CliError(f'--romfs {args.romfs!r}: does not resolve: {exc}') from exc
    if not romfs.is_dir():
        raise CliError(f'--romfs is not a directory: {romfs}')
    if not args.direct and not args.arc_index and args.store is None:
        raise CliError('no inputs: pass at least one --direct, --arc-index, or '
                       '--store; there is no implicit tree scan')

    out_arg = Path(args.out)
    if not out_arg.parts or '..' in out_arg.parts:
        raise CliError('--out must be a non-empty path without ".."')
    out_abs = out_arg if out_arg.is_absolute() else Path.cwd() / out_arg
    out_abs = Path(os.path.abspath(os.fspath(out_abs)))
    if os.path.lexists(os.fspath(out_abs)):
        raise CliError(f'--out already exists (refusing reuse): {out_abs}')
    try:
        out_resolved = out_abs.resolve(strict=False)
    except OSError as exc:
        raise CliError(f'--out cannot resolve: {exc}') from exc
    if out_resolved.is_relative_to(romfs):
        raise CliError('--out is inside --romfs')
    if romfs.is_relative_to(out_resolved):
        raise CliError('--out would contain --romfs')
    references = (REPO_ROOT / 'references').resolve(strict=False)
    if out_resolved.is_relative_to(references):
        raise CliError('--out is inside the project references tree')

    layout = OutputLayout(out_resolved)
    direct_jobs = []
    seen_direct: set[str] = set()
    for arg in args.direct:
        rel = normalize_rel(arg, '--direct')
        if rel in seen_direct:
            raise CliError(f'duplicate --direct {rel!r}')
        seen_direct.add(rel)
        source = resolve_source(romfs, rel, '--direct')
        layout.claim(rel)
        direct_jobs.append({'rel': rel, 'source': source})

    arc_jobs = []
    seen_arc: set[str] = set()
    for arg in args.arc_index:
        rel = normalize_rel(arg, '--arc-index')
        if rel in seen_arc:
            raise CliError(f'duplicate --arc-index {rel!r}')
        seen_arc.add(rel)
        source = resolve_source(romfs, rel, '--arc-index')
        layout.claim(rel)
        arc_jobs.append({'rel': rel, 'source': source})

    for job in arc_jobs:
        job.update(preflight_arc(job['source'], job['rel'],
                                 bool(args.allow_unbridged)))

    store_job = preflight_store(args.store) if args.store is not None else None
    if store_job is not None:
        layout.claim('catalog.mrsc')
        for member in store_job['members']:
            layout.claim(f'members/{member["name"]}')
        for job in direct_jobs + arc_jobs:
            if job['rel'] == 'members' or job['rel'].startswith('members/'):
                raise CliError(f'output {job["rel"]!r} is inside the --store '
                               'members/ namespace')

    return {
        'romfs': romfs,
        'out': out_resolved,
        'layout': layout,
        'direct_jobs': direct_jobs,
        'arc_jobs': arc_jobs,
        'store_job': store_job,
        'allow_unbridged': bool(args.allow_unbridged),
    }


def stage_store(layout: OutputLayout, job: dict) -> dict:
    catalog = job['catalog']
    written_catalog = layout.write_once('catalog.mrsc', job['catalog_raw'],
                                        job['catalog_sha'])
    member_receipts = []
    for member in job['members']:
        data, digest, stability = read_stable(
            member['path'], f'members/{member["name"]}', '--store member')
        if digest != member['sha256'] or len(data) != member['bytes']:
            raise SourceError(f'--store members/{member["name"]}: source '
                              'changed after preflight')
        written = layout.write_once(f'members/{member["name"]}', data, digest)
        row = member['row']
        member_receipts.append({
            'name': member['name'],
            'sourcePath': display_path(member['path']),
            'destPath': f'members/{member["name"]}',
            'bytes': written['bytes'],
            'sha256': written['sha256'],
            'fileNameSha256': member['name'][:-4],
            'fileShaMatchesName': True,
            'catalogRowMatched': True,
            'catalogRowsSharingPayload': member['sharing_rows'],
            'catalogKey': row['key'],
            'catalogBytes': row['bytes'],
            'catalogKind': row['kind'],
            'catalogFlags': row['flags'],
            'sourceStability': stability,
            'byteIdentity': True,
            'abiPolicy': STORE_ABI_POLICY,
            'isConversion': False,
            'notAConversionClaim': True,
            'destinationVerified': True,
        })
    if not job['members']:
        layout.ensure_dir('members')
    return {
        'kind': 'nativeStore',
        'sourceRoot': display_path(job['root']),
        'catalog': {
            'sourcePath': display_path(job['catalog_path']),
            'destPath': 'catalog.mrsc',
            'bytes': written_catalog['bytes'],
            'sha256': written_catalog['sha256'],
            'format': catalog['format'],
            'magic': catalog['magic'],
            'version': catalog['version'],
            'recordSize': catalog['recordSize'],
            'declaredCount': catalog['count'],
            'headerFlags': catalog['flags'],
            'rows': catalog['rows'],
            'sourceStability': job['catalog_stability'],
            'byteIdentity': True,
            'abiPolicy': STORE_ABI_POLICY,
            'notAConversionClaim': True,
            'destinationVerified': True,
        },
        'members': member_receipts,
        'memberCount': len(member_receipts),
        'catalogRowCount': catalog['count'],
        'rowCount': catalog['count'],
        'uniquePayloadFiles': len(member_receipts),
        'everyRowPayloadPresent': True,
        'rowsMaySharePayloads': True,
        'memberFileNameMustEqualContentSha256': True,
        'ignoredTopLevelEntries': job['ignored_top_level'],
        'abiPolicy': STORE_ABI_POLICY,
        'isConversion': False,
        'notAConversionClaim': True,
    }


def build_manifest(plan: dict, direct_receipts: list[dict],
                   arc_receipts: list[dict], store_receipt: dict | None) -> dict:
    direct_bytes = sum(receipt['bytes'] for receipt in direct_receipts)
    arc_members = sum(receipt['count'] for receipt in arc_receipts)
    arc_index_bytes = sum(receipt['indexBytes'] for receipt in arc_receipts)
    store_members = len(store_receipt['members']) if store_receipt else 0
    store_member_bytes = (sum(member['bytes']
                              for member in store_receipt['members'])
                          if store_receipt else 0)
    total_files = (len(direct_receipts) + len(arc_receipts)
                   + (1 + store_members if store_receipt else 0) + 1)
    bridge_types = [
        {'name': name, 'typeHash': f'{value:08x}'}
        for value, name in sorted(KNOWN_BRIDGE_TYPES.items())
    ]
    return {
        'schema': SCHEMA,
        'tool': file_identity(TOOL_PATH, 'deployTreeBuilder'),
        'dependencies': [dependency_identity(arc_module, 'arcReader')],
        'inputRomfsRoot': str(plan['romfs']),
        'outputDeployRoot': str(plan['out']),
        'deployManifest': 'deploy-manifest.json',
        'explicitOnly': True,
        'implicitTreeScan': False,
        'rootReady': False,
        'nativeRootReady': False,
        'rootStatus': 'NOT_READY',
        'rootReadinessPolicy': ('this host staging tool never sets rootReady '
                                'true and writes no active/ready claim'),
        'statusScope': ('host-side staging only; no runtime, device, or VPK '
                        'output'),
        'policy': {
            'directFile': {
                'abiPolicy': DIRECT_ABI_POLICY,
                'isConversion': False,
                'notAConversionClaim': True,
                'implementation': ('byte-identical copy from <romfs>/<rel> to '
                                   '<out>/<rel>'),
                'sourceReadOnly': True,
                'sourceStabilityAssertion': ('size, mtime_ns and SHA-256 are '
                                             're-checked after the read; any '
                                             'mismatch aborts'),
                'destinationExclusiveCreate': True,
            },
            'arcIndex': {
                'abiPolicy': ARC_INDEX_ABI_POLICY,
                'indexBytesFormula': '12 + 80 * count',
                'payloadNotDeployed': True,
                'payloadDecompressedByHost': False,
                'requiresFullMemberBridging': True,
                'knownBridgeTypes': bridge_types,
                'unknownTypeHashDefault': (
                    'REJECT_ARC_INDEX_UNLESS_ALLOW_UNBRIDGED'),
                'allowUnbridgedRequested': plan['allow_unbridged'],
                'unsupportedIsReportedNotClaimedSupported': True,
            },
            'nativeStore': {
                'abiPolicy': STORE_ABI_POLICY,
                'layout': ('catalog.mrsc plus members/<sha256>.cpu copied to '
                           'the deploy root'),
                'rowCountKeyUniqueness': 'raw 80-byte memcmp, strictly ascending',
                'rowsMaySharePayloads': True,
                'memberFileNameMustEqualContentSha256': True,
                'isConversion': False,
                'notAConversionClaim': True,
            },
            'outputs': {
                'exclusiveCreate': True,
                'retryOnFailure': False,
                'implicitTreeScan': False,
                'runtimeOutput': False,
                'deviceOutput': False,
                'vpkOutput': False,
            },
            'unsupported': {
                'unknownArcMemberTypeHashes': ('reported per archive; rejected '
                                               'by default'),
                'unknownDirectOrStoreInputs': ('never inferred; only '
                                               'explicitly listed paths are '
                                               'staged'),
            },
        },
        'counts': {
            'directFiles': len(direct_receipts),
            'directBytes': direct_bytes,
            'arcIndices': len(arc_receipts),
            'arcMembers': arc_members,
            'arcIndexBytes': arc_index_bytes,
            'storeCatalogs': 1 if store_receipt else 0,
            'storeMembers': store_members,
            'storeMemberBytes': store_member_bytes,
            'manifestFiles': 1,
            'totalFilesWritten': total_files,
        },
        'receipts': {
            'directFiles': direct_receipts,
            'arcIndices': arc_receipts,
            'nativeStore': store_receipt,
        },
        'claims': {
            'rootReady': False,
            'nativeRootReady': False,
            'runtimeReady': False,
            'activeIndexDeclared': False,
            'conversionPerformed': False,
            'deviceOutput': False,
            'vpkProduced': False,
            'arcPayloadDeploymentClaimed': False,
        },
    }


def run(plan: dict) -> dict:
    out_root = plan['out']
    try:
        os.makedirs(os.fspath(out_root), mode=0o755, exist_ok=False)
    except OSError as exc:
        raise OutputError(f'cannot create fresh output root {out_root}: '
                          f'{exc}') from exc
    layout = plan['layout']

    direct_receipts = []
    for job in plan['direct_jobs']:
        data, digest, stability = read_stable(job['source'], job['rel'],
                                              '--direct')
        written = layout.write_once(job['rel'], data, digest)
        direct_receipts.append({
            'kind': 'directFile',
            'relativePath': job['rel'],
            'sourcePath': display_path(job['source']),
            'destPath': job['rel'],
            'bytes': written['bytes'],
            'sha256': written['sha256'],
            'byteIdentity': True,
            'abiPolicy': DIRECT_ABI_POLICY,
            'isConversion': False,
            'notAConversionClaim': True,
            'sourceStability': stability,
            'destinationVerified': True,
        })

    arc_receipts = []
    for job in plan['arc_jobs']:
        data = job['data']
        index_bytes = job['index_bytes']
        expected_index = ARC_HEADER.size + job['count'] * ARC_ENTRY.size
        if index_bytes != expected_index:
            raise OutputError(f'--arc-index {job["rel"]}: index formula '
                              f'{index_bytes} != {expected_index}')
        if len(data) < index_bytes:
            raise OutputError(f'--arc-index {job["rel"]}: short ARC data')
        try:
            after = job['source'].stat()
        except OSError as exc:
            raise SourceError(f'--arc-index {job["rel"]}: stat failed: '
                              f'{exc}') from exc
        if source_token(job['before']) != source_token(after):
            raise SourceError(f'--arc-index {job["rel"]}: source changed after '
                              'preflight read')
        prefix = data[:index_bytes]
        digest = sha256_hex(prefix)
        written = layout.write_once(job['rel'], prefix, digest)
        entries = []
        for entry in job['entries']:
            entries.append({
                'name': entry.name,
                'typeHash': entry.type_hash,
                'typeHashHex': f'{entry.type_hash:08x}',
                'declared': entry.declared_size,
                'compressed': entry.compressed_size,
                'declaredSize': entry.declared_size,
                'compressedSize': entry.compressed_size,
                'offset': entry.offset,
                'flags': entry.flags,
                'knownBridgeType': KNOWN_BRIDGE_TYPES.get(entry.type_hash),
            })
        warnings = []
        if job['unsupported']:
            warnings.append(
                'UNBRIDGED_MEMBER_TYPE_HASHES_PRESENT: payload not deployed; '
                'runtime bridging is unavailable for these types')
        arc_receipts.append({
            'kind': 'arcIndex',
            'relativePath': job['rel'],
            'sourcePath': display_path(job['source']),
            'destPath': job['rel'],
            'sourceSizeBytes': job['before'].st_size,
            'sourceMtimeNs': job['before'].st_mtime_ns,
            'containerMagicHex': data[:4].hex(),
            'containerVersion': job['version'],
            'containerVersionHex': f'{job["version"]:04x}',
            'headerReserved': job['reserved'],
            'count': job['count'],
            'entries': entries,
            'indexBytes': written['bytes'],
            'expectedIndexBytes': expected_index,
            'indexFormula': '12 + 80 * count',
            'sha256': written['sha256'],
            'byteIdentityOfOriginalIndexPrefix': True,
            'indexOnly': True,
            'payloadNotDeployed': True,
            'payloadBytesDeployed': 0,
            'requiresFullMemberBridging': True,
            'knownBridgeTypes': [f'{value:08x}'
                                 for value in sorted(KNOWN_BRIDGE_TYPES)],
            'unsupportedTypeHashes': [f'{value:08x}'
                                      for value in job['unsupported']],
            'allowUnbridgedUsed': bool(job['unsupported']
                                       and plan['allow_unbridged']),
            'warnings': warnings,
            'abiPolicy': ARC_INDEX_ABI_POLICY,
            'notAConversionClaim': True,
            'destinationVerified': True,
        })

    store_receipt = (stage_store(layout, plan['store_job'])
                     if plan['store_job'] else None)

    manifest = build_manifest(plan, direct_receipts, arc_receipts,
                              store_receipt)
    manifest_bytes = (json.dumps(manifest, indent=2, sort_keys=True,
                                 ensure_ascii=True) + '\n').encode('utf-8')
    written_manifest = layout.write_once('deploy-manifest.json', manifest_bytes)
    counts = manifest['counts']
    return {
        'schema': SCHEMA,
        'romfsRoot': str(plan['romfs']),
        'deployRoot': str(out_root),
        'deployManifest': 'deploy-manifest.json',
        'deployManifestSha256': written_manifest['sha256'],
        'directFiles': counts['directFiles'],
        'directBytes': counts['directBytes'],
        'arcIndices': counts['arcIndices'],
        'arcMembers': counts['arcMembers'],
        'arcIndexBytes': counts['arcIndexBytes'],
        'storeMembers': counts['storeMembers'],
        'storeMemberBytes': counts['storeMemberBytes'],
        'rootReady': False,
        'conversionPerformed': False,
        'exitCode': 0,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog='python3 -m tools.mhxx.vita_deploy_tree',
        description='Stage an explicit MHGU deployment tree: identity direct '
                    'files, original ARC header/table indices, and an existing '
                    'native MRSC store. No implicit tree scan.')
    parser.add_argument('--romfs', required=True,
                        help='RomFS root; every input must resolve inside it')
    parser.add_argument('--out', required=True,
                        help='fresh deploy root; must not exist')
    parser.add_argument('--arc-index', action='append', default=[],
                        metavar='REL',
                        help='ARC path relative to --romfs; write only the '
                             'original 12 + 80*count index bytes; repeatable')
    parser.add_argument('--direct', action='append', default=[],
                        metavar='REL',
                        help='direct file path relative to --romfs; copy '
                             'byte-identically; repeatable')
    parser.add_argument('--store', default=None, metavar='DIR',
                        help='existing staged native store with catalog.mrsc '
                             'and members/')
    parser.add_argument('--allow-unbridged', action='store_true',
                        help='allow an ARC index whose member types are outside '
                             'the known bridge set; recorded as a warning')
    args = parser.parse_args(argv)
    try:
        plan = build_plan(args)
    except CliError as exc:
        os.write(2, f'error: {exc}\n'.encode('utf-8', 'replace'))
        return 2
    try:
        summary = run(plan)
    except Exception as exc:  # fail-stop staging; never retried
        os.write(2, f'ERROR: {type(exc).__name__}: {exc}\n'
                    .encode('utf-8', 'replace'))
        return 1
    print(json.dumps(summary, sort_keys=True))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
