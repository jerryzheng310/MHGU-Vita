#!/usr/bin/env python3
"""Stage original-AArch32-LE CPU bytes for the intended MHGU Switch ARC0/v17
CPU-data pipeline.

This is deliberately a narrow resource builder, not a game runtime and not a new
asset parser.  It reuses the project's shared ARC0/v17 reader (arc.Arc) for the
container/member inflate and lmt.parse_lmt for the LMT header/record-bound
structure check.  The source platform is not inferred from the container format;
the intended pipeline is MHGU Switch CPU data.  Only original ARC0 version 0x11
members matching a reviewed profile or a pinned boot stream are copied, byte for byte
after strict zlib inflate, to content-addressed ``members/<sha256>.cpu`` files:
type hash 0x76820d81 must really be an LMT container; 0x02358e1a is exact SPK
CPU bytes; 0x22948394 must have at least the 0x130-byte GUI header with GUI\0 and
version 0x00022715; 0x242bb29a must have at least the 40-byte GMD header with
GMD\0 and version 0x00010302; 0x2d462600 must be a GFD\0 rGUIFont with version
0x00010f06, flags 0, 1..10 pages and the exact name/20-byte-record extent; and
0x07f768af must be a GII\0 rGUIIconInfo with version 0x00010000 and the exact
count/string-table extent.  SPK, GUI, GMD, GFD and GII payloads are otherwise
unmodified and no GPU-instruction, glyph, icon-code or text decode is claimed.
The GFD/GII bytes are only input for the original generic resource factory; the
host constructs no rGUIFont/rGUIIconInfo and updates no guest layout.  A legacy
parse_lmt structural gap is reported as an unsupported member, not as absence of
an original AOT reader.  Track semantics are not decoded here; the original AOT
CPU reader remains responsible for them.

With --boot-streams the three pinned containers retain their original
deployment route. Their extra members are input streams for the original
Load functions. The complete set of kind 7 rows must match the reviewed SHA.

Otherwise a source archive gets an active metadata-only ARC0 index at its relative path only
when all N (N > 0) original entries are supported and staged.  Mixed or otherwise
incomplete archives get only an explicitly inactive ``indices/<arcsha>.arcmeta``
sidecar and remain ARC_NOTREADY.  The output root is never declared ready.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import struct
import sys
import time
from pathlib import Path, PurePosixPath

try:  # package form: python3 -m tools.mhxx.native_cpu_resources
    from . import arc as arc_module
    from . import asset_store as asset_store_module
    from . import lmt as lmt_module
except ImportError:  # direct script form
    import arc as arc_module  # type: ignore[no-redef]
    import asset_store as asset_store_module  # type: ignore[no-redef]
    import lmt as lmt_module  # type: ignore[no-redef]

Arc = arc_module.Arc
ArcError = arc_module.ArcError
ARC_HEADER = arc_module.HEADER
ARC_ENTRY = arc_module.ENTRY
ARC_MAGIC = arc_module.MAGIC
LmtError = lmt_module.LmtError
parse_lmt = lmt_module.parse_lmt
kind_of = asset_store_module.kind_of

TOOL_PATH = Path(__file__).resolve()
REPO_ROOT = TOOL_PATH.parents[2]
ARC_VERSION = 0x11
LMT_MAGIC = b'LMT\0'
LMT_TYPE_HASH = 0x76820D81
LMT_MAX_BYTES = 16 * 1024 * 1024
MAX_ARC_COMPRESSED = 32 * 1024 * 1024
ABI_POLICY = 'ORIGINAL_AARCH32_LE_CPU_MEMBER_BYTES_UNMODIFIED'
KIND_LMT_CPU_ORIGINAL_ABI = 1
KIND_SPK_CPU_ORIGINAL_ABI = 2
KIND_GUI_CPU_ORIGINAL_ABI = 3
KIND_GMD_CPU_ORIGINAL_ABI = 4
KIND_GFD_CPU_ORIGINAL_ABI = 5
KIND_GII_CPU_ORIGINAL_ABI = 6
KIND_BOOT_STREAM = 7
BOOT_STREAM_ROWS_SHA256 = 'de5ffe584b0550e53883077e3f88c79024595855abbf4cea8f999a0d8e48a5e4'
# SHA-256 of the whole input and the multi-level TEX slots. Single-level TEX
# stays exclusively on the native TTX path. See docs/formats/boot-member-streams.md.
BOOT_STREAM_ARCS = {
    'nativeNX/eng/arc/resident_eng.arc': ('b1ae36b1d17f18f80ade0c82cc29d6d4bab01c0153d37234055cbcf96fd7ab65', ()),
    'nativeNX/loc/arc/resident.arc': (
        '66b9b2e5cb201bc1cde3ed89a68e515d42dbbd97d8ab8f687a96101725a4261d', range(10)),
    'nativeNX/eng/arc/title_eng.arc': (
        '237abfc5379646d54e867bfafebf947fef5a886f51886c9ed4da0d04444342a4', (22, 25, 26)),
    'nativeNX/loc/arc/title.arc': (
        'ab8acf08b9580fa21b8e96fe4d764c09313679eb8494b6b2e0489b8e01c115f5', ()),
}


def boot_stream_rows_sha256(catalog: bytes) -> str:
    digest = hashlib.sha256()
    for offset in range(MRSC_HEADER.size, len(catalog), MRSC_RECORD_SIZE):
        if struct.unpack_from('<I', catalog, offset + 120)[0] == KIND_BOOT_STREAM:
            digest.update(catalog[offset:offset + MRSC_RECORD_SIZE])
    return digest.hexdigest()


# Diagnostics stream; the local stub lacks sys.stderr, so the ignore is explicit.
_STDERR = sys.stderr  # type: ignore[attr-defined]
SPK_TYPE_HASH = 0x02358E1A
SPK_MAX_BYTES = 64 * 1024 * 1024
GUI_TYPE_HASH = 0x22948394
GUI_MAX_BYTES = LMT_MAX_BYTES
GUI_MAGIC = b'GUI\0'
GUI_VERSION = 0x00022715
GUI_MIN_HEADER_BYTES = 0x130
GMD_TYPE_HASH = 0x242BB29A
GMD_MAX_BYTES = LMT_MAX_BYTES
GMD_MAGIC = b'GMD\0'
GMD_VERSION = 0x00010302
GMD_MIN_HEADER_BYTES = 40
GFD_TYPE_HASH = 0x2D462600
GFD_MAX_BYTES = 1 * 1024 * 1024
GFD_MAGIC = b'GFD\0'
GFD_VERSION = 0x00010F06
GFD_FIXED_HEADER_BYTES = 0x38
GFD_MAX_PAGES = 10
GFD_RECORD_BYTES = 20
GII_TYPE_HASH = 0x07F768AF
GII_MAX_BYTES = 1 * 1024 * 1024
GII_MAGIC = b'GII\0'
GII_VERSION = 0x00010000
GII_MIN_HEADER_BYTES = 16

MRSC_MAGIC = b'MRSC'
MRSC_VERSION = 1
MRSC_RECORD_SIZE = 128
MRSC_FLAG_STAGED_CPU_DATA = 1
MRSC_HEADER = struct.Struct('<4sHHII')
MRSC_ROW_TAIL = struct.Struct('<QII')
SCHEMA = 'mhgu-vita-native-cpu-resources-v1'
RESERVED_FILES = {'manifest.json', 'catalog.mrsc', 'events.ndjson'}
RESERVED_DIRS = {'members', 'indices'}
CPU_COMPLETE = 'CPU_CONVERSION_UNIT_COMPLETE'
ARC_NOTREADY = 'ARC_NOTREADY'


class CliError(Exception):
    pass


class OutputError(Exception):
    pass


class ProfileBoundsError(Exception):
    """One deterministic GFD/GII shape rejection with a stable reason code."""

    def __init__(self, reason: str, detail: str | None = None):
        super().__init__(reason if detail is None else f'{reason}: {detail}')
        self.reason = reason
        self.detail = detail


def gfd_bounds(payload: bytes, entry_name: str) -> dict:
    """Validate the reviewed GFD extent without interpreting any glyph record."""
    if len(payload) < GFD_FIXED_HEADER_BYTES + 4:
        raise ProfileBoundsError(
            'GFD_HEADER_TOO_SHORT',
            f'{len(payload)} < {GFD_FIXED_HEADER_BYTES + 4}')
    if payload[:4] != GFD_MAGIC:
        raise ProfileBoundsError('GFD_MAGIC_MISMATCH', payload[:4].hex())
    version = struct.unpack_from('<I', payload, 4)[0]
    if version != GFD_VERSION:
        raise ProfileBoundsError('GFD_VERSION_MISMATCH', f'0x{version:08x}')
    flags = struct.unpack_from('<I', payload, 8)[0]
    if flags != 0:
        raise ProfileBoundsError('GFD_SHAPE_FLAGS_UNSUPPORTED', f'{flags:#x}')
    pages = struct.unpack_from('<I', payload, 0x18)[0]
    if not 1 <= pages <= GFD_MAX_PAGES:
        raise ProfileBoundsError('GFD_PAGE_COUNT_RANGE', str(pages))
    count0 = struct.unpack_from('<I', payload, 0x1c)[0]
    count1 = struct.unpack_from('<I', payload, 0x20)[0]
    name_count = struct.unpack_from('<I', payload, 0x24)[0]
    if name_count > (len(payload) - GFD_FIXED_HEADER_BYTES) // 4:
        raise ProfileBoundsError('GFD_NAME_TABLE_BOUNDS', str(name_count))
    name_offset = GFD_FIXED_HEADER_BYTES + 4 * name_count
    if name_offset > len(payload) - 4:
        raise ProfileBoundsError('GFD_NAME_LENGTH_BOUNDS', f'{name_offset:#x}')
    name_length = struct.unpack_from('<I', payload, name_offset)[0]
    body = name_offset + 4 + name_length + 1
    if body > len(payload):
        raise ProfileBoundsError(
            'GFD_NAME_LENGTH_BOUNDS',
            f'{name_length} bytes at {name_offset + 4:#x}')
    try:
        expected_name = entry_name.encode('ascii') + b'\0'
    except UnicodeEncodeError as exc:
        raise ProfileBoundsError('GFD_ENTRY_NAME_NOT_ASCII', str(exc)) from exc
    if payload[name_offset + 4:body] != expected_name:
        raise ProfileBoundsError(
            'GFD_NAME_MISMATCH',
            f'{name_length} bytes at {name_offset + 4:#x}')
    record_bytes = GFD_RECORD_BYTES * (count0 + count1)
    if body + record_bytes != len(payload):
        raise ProfileBoundsError(
            'GFD_RECORD_BYTES_MISMATCH',
            f'{body:#x}+{record_bytes} != {len(payload)}')
    return {
        'byteForByteInflated': True,
        'strictDeclaredSize': True,
        'magicHex': GFD_MAGIC.hex(),
        'version': f'0x{GFD_VERSION:08x}',
        'flags': flags,
        'pages': pages,
        'fixedHeaderBytes': GFD_FIXED_HEADER_BYTES,
        'recordCount0': count0,
        'recordCount1': count1,
        'nameTableEntries': name_count,
        'nameLength': name_length,
        'recordBytes': record_bytes,
        'payloadModified': False,
        'glyphSemanticsDecodedByHost': False,
        'gpuReady': False,
        'rGUIFontConstructedByHost': False,
        'guestLayoutUpdated': False,
        'resourceRoutingWritten': False,
    }


def gii_bounds(payload: bytes) -> dict:
    """Validate the reviewed GII extent without interpreting key codes or text."""
    if len(payload) < GII_MIN_HEADER_BYTES:
        raise ProfileBoundsError(
            'GII_HEADER_TOO_SHORT', f'{len(payload)} < {GII_MIN_HEADER_BYTES}')
    if payload[:4] != GII_MAGIC:
        raise ProfileBoundsError('GII_MAGIC_MISMATCH', payload[:4].hex())
    version = struct.unpack_from('<I', payload, 4)[0]
    if version != GII_VERSION:
        raise ProfileBoundsError('GII_VERSION_MISMATCH', f'0x{version:08x}')
    count = struct.unpack_from('<I', payload, 8)[0]
    if count == 0:
        raise ProfileBoundsError('GII_ITEM_COUNT_EMPTY')
    if count > (len(payload) - GII_MIN_HEADER_BYTES) // 4:
        raise ProfileBoundsError('GII_CODE_TABLE_BOUNDS', str(count))
    string_offset = 12 + 4 * count
    string_bytes = struct.unpack_from('<I', payload, string_offset)[0]
    if string_offset + 4 + string_bytes != len(payload):
        raise ProfileBoundsError(
            'GII_STRING_BYTES_MISMATCH',
            f'{string_offset:#x}+4+{string_bytes} != {len(payload)}')
    parts = payload[string_offset + 4:].split(b'\0')
    if (len(parts) != count + 1 or parts[-1] != b'' or
            any(not part for part in parts[:-1])):
        raise ProfileBoundsError(
            'GII_STRING_SHAPE',
            f'{len(parts)} parts for {count} non-empty NUL strings')
    return {
        'byteForByteInflated': True,
        'strictDeclaredSize': True,
        'magicHex': GII_MAGIC.hex(),
        'version': f'0x{GII_VERSION:08x}',
        'itemCount': count,
        'codeTableBytes': 4 * count,
        'stringTableBytes': string_bytes,
        'stringsNonEmptyNulTerminated': True,
        'payloadModified': False,
        'keyCodesDecodedByHost': False,
        'textDecodedByHost': False,
        'gpuReady': False,
        'rGUIIconInfoConstructedByHost': False,
        'guestLayoutUpdated': False,
        'resourceRoutingWritten': False,
    }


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


class Journal:
    """Append-only JSON-lines journal; created exclusively and never rewritten."""

    def __init__(self, path: Path):
        fd = os.open(os.fspath(path),
                     os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_APPEND, 0o644)
        self._fh = os.fdopen(fd, 'ab', buffering=0)

    def event(self, event: str, **fields) -> None:
        record = {
            'ts': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
            'event': event,
        }
        record.update(fields)
        line = json.dumps(record, sort_keys=True, ensure_ascii=True) + '\n'
        self._fh.write(line.encode('utf-8'))

    def close(self) -> None:
        self._fh.close()


class OutputLayout:
    """Exclusive output writes below one fresh root, with read-back verification."""

    def __init__(self, root: Path, journal: Journal):
        self.root = root
        self.journal = journal
        self._dirs: set[Path] = set()

    def path(self, rel: str) -> Path:
        if not rel or '\0' in rel:
            raise OutputError(f'unsafe empty/NUL output path {rel!r}')
        pp = PurePosixPath(rel)
        if pp.is_absolute() or '..' in pp.parts:
            raise OutputError(f'unsafe output path {rel!r}')
        target = self.root.joinpath(*pp.parts)
        try:
            inside = target.resolve(strict=False).is_relative_to(self.root)
        except OSError as exc:
            raise OutputError(f'cannot resolve output path {rel!r}: {exc}') from exc
        if not inside:
            raise OutputError(f'output path escapes root: {rel!r}')
        return target

    def ensure_dir(self, rel: str) -> Path:
        target = self.path(rel)
        if target in self._dirs:
            return target
        try:
            target.mkdir(parents=True, exist_ok=True)
        except OSError as exc:
            raise OutputError(f'cannot create output directory {target}: {exc}') from exc
        if not target.is_dir():
            raise OutputError(f'output directory is not a directory: {target}')
        self._dirs.add(target)
        return target

    def ensure_parent(self, rel: str) -> None:
        parent = PurePosixPath(rel).parent
        if str(parent) not in ('', '.'):
            self.ensure_dir(str(parent))

    def write_once(self, rel: str, data: bytes,
                   expected_sha256: str | None = None) -> dict:
        target = self.path(rel)
        self.ensure_parent(rel)
        digest = sha256_hex(data)
        if expected_sha256 is not None and digest != expected_sha256:
            raise OutputError(f'{rel}: data digest {digest} != expected '
                              f'{expected_sha256}')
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
        return {'path': rel, 'sha256': digest, 'bytes': len(data)}

    def stage_addressed(self, rel: str, data: bytes) -> tuple[str, bool]:
        """Create a content-addressed file or verify an identical prior one."""
        digest = sha256_hex(data)
        target = self.path(rel)
        self.ensure_parent(rel)
        if os.path.lexists(os.fspath(target)):
            try:
                back = target.read_bytes()
            except OSError as exc:
                raise OutputError(f'{rel}: cannot read existing file: {exc}') from exc
            if len(back) != len(data) or sha256_hex(back) != digest:
                raise OutputError(f'{rel}: existing content does not match its '
                                  f'address/content')
            return digest, True
        info = self.write_once(rel, data, digest)
        return info['sha256'], False


class RunContext:
    def __init__(self, input_root: Path, out_root: Path,
                 layout: OutputLayout, journal: Journal, boot_streams: bool = False):
        self.boot_streams = boot_streams
        self.input_root = input_root
        self.out_root = out_root
        self.layout = layout
        self.journal = journal
        self.content_files: dict[str, dict] = {}
        self.occurrences: list[dict] = []
        self.archives: list[dict] = []
        self.failures: list[dict] = []
        self.fatal = False
        self.complete_units = 0

    def fail(self, failure_kind: str, **fields) -> None:
        self.fatal = True
        item = {'failureKind': failure_kind}
        item.update(fields)
        self.failures.append(item)
        self.journal.event('failure', **item)


def new_archive_result(requested: str, relative: str, source: Path) -> dict:
    return {
        'requestedArchive': requested,
        'relativeArc': relative,
        'sourcePath': str(source),
        'sourceArcIDSha256': None,
        'sourceSizeBytes': None,
        'status': ARC_NOTREADY,
        'statusScope': 'CPU conversion unit only; not runtime/root readiness',
        'reason': None,
        'error': None,
        'sourceContainer': None,
        'sourceTable': None,
        'entries': [],
        'unsupportedEntryIndices': [],
        'supportedEntryIndices': [],
        'unstagedSupportedEntryIndices': [],
        'stagedMemberCount': 0,
        'stagedMemberBytes': 0,
        'stagedKinds': {},
        'active': False,
        'indexOnly': False,
        'payloadBytes': 0,
        'activeIndex': None,
        'inactiveMetadataSidecar': None,
        'cpuConversionUnitComplete': False,
    }


def base_entry(entry, raw: bytes) -> dict:
    return {
        'entryIndex': entry.index,
        'rawMetadataBytes': len(raw),
        'rawMetadataHex': raw.hex(),
        'typeHash': entry.type_hash,
        'typeHashHex': f'{entry.type_hash:08x}',
        'name': entry.name,
        'sourceCompression': {
            'compressedSize': entry.compressed_size,
            'declaredSize': entry.declared_size,
            'flags': entry.flags,
            'payloadOffset': entry.offset,
            'flagsRewritten': False,
        },
        'supported': False,
        'staged': False,
        'payloadInflated': False,
        'rawCopy': False,
    }


def mark_unsupported(result: dict, record: dict, ctx: RunContext,
                     reason: str, detail: str | None = None) -> None:
    record['reason'] = reason
    if detail:
        record['reasonDetail'] = detail
    result['unsupportedEntryIndices'].append(record['entryIndex'])
    ctx.journal.event('entry_unsupported',
                      relativeArc=result['relativeArc'],
                      entryIndex=record['entryIndex'],
                      reason=reason, detail=detail)


def process_entry(entry, raw: bytes, arc, result: dict,
                  ctx: RunContext) -> None:
    record = base_entry(entry, raw)
    result['entries'].append(record)
    if entry.type_hash == LMT_TYPE_HASH:
        member_kind = KIND_LMT_CPU_ORIGINAL_ABI
        member_max_bytes = LMT_MAX_BYTES
        too_large_reason = 'LMT_TOO_LARGE'
    elif entry.type_hash == SPK_TYPE_HASH:
        member_kind = KIND_SPK_CPU_ORIGINAL_ABI
        member_max_bytes = SPK_MAX_BYTES
        too_large_reason = 'SPK_TOO_LARGE'
    elif entry.type_hash == GUI_TYPE_HASH:
        member_kind = KIND_GUI_CPU_ORIGINAL_ABI
        member_max_bytes = GUI_MAX_BYTES
        too_large_reason = 'GUI_TOO_LARGE'
    elif entry.type_hash == GMD_TYPE_HASH:
        member_kind = KIND_GMD_CPU_ORIGINAL_ABI
        member_max_bytes = GMD_MAX_BYTES
        too_large_reason = 'GMD_TOO_LARGE'
    elif entry.type_hash == GFD_TYPE_HASH:
        member_kind = KIND_GFD_CPU_ORIGINAL_ABI
        member_max_bytes = GFD_MAX_BYTES
        too_large_reason = 'GFD_TOO_LARGE'
    elif entry.type_hash == GII_TYPE_HASH:
        member_kind = KIND_GII_CPU_ORIGINAL_ABI
        member_max_bytes = GII_MAX_BYTES
        too_large_reason = 'GII_TOO_LARGE'
    elif (ctx.boot_streams and result['relativeArc'] in BOOT_STREAM_ARCS and
          (entry.type_hash != 0x241F5DEB or
           entry.index in BOOT_STREAM_ARCS[result['relativeArc']][1])):
        member_kind = KIND_BOOT_STREAM
        member_max_bytes = LMT_MAX_BYTES
        too_large_reason = 'BOOT_STREAM_TOO_LARGE'
    else:
        mark_unsupported(result, record, ctx, 'UNSUPPORTED_TYPE_HASH')
        return
    record['typeHashCandidate'] = True
    if entry.declared_size <= 0:
        mark_unsupported(result, record, ctx, 'EMPTY_PAYLOAD')
        return
    if entry.declared_size > member_max_bytes:
        mark_unsupported(result, record, ctx, too_large_reason,
                         f'{entry.declared_size} > {member_max_bytes}')
        return
    try:
        payload = arc.member_data(entry)
    except (ArcError, OSError, ValueError) as exc:
        mark_unsupported(result, record, ctx, 'MEMBER_INFLATE_FAILED', str(exc))
        return
    record['payloadInflated'] = True
    record['inspectedBytes'] = len(payload)
    record['inspectedSha256'] = sha256_hex(payload)
    if len(payload) != entry.declared_size:
        mark_unsupported(result, record, ctx, 'DECLARED_SIZE_MISMATCH',
                         f'{len(payload)} != {entry.declared_size}')
        return
    if not payload or len(payload) > member_max_bytes:
        mark_unsupported(result, record, ctx, 'PAYLOAD_SIZE_POLICY')
        return
    digest = sha256_hex(payload)
    if member_kind == KIND_LMT_CPU_ORIGINAL_ABI:
        kind = kind_of(payload[:4], entry.type_hash)
        record['kind'] = kind
        if kind != 'lmt' or payload[:4] != LMT_MAGIC:
            mark_unsupported(result, record, ctx, 'LMT_MAGIC_KIND_MISMATCH',
                             f'kind={kind!r} magic={payload[:4]!r}')
            return
        try:
            lmt = parse_lmt(payload, name=entry.name)
        except (LmtError, struct.error, ValueError, IndexError) as exc:
            mark_unsupported(result, record, ctx, 'LMT_PARSE_BOUNDS_FAILED',
                             str(exc))
            return
        record.update({
            'supported': True,
            'kind': 'lmt',
            'abiPolicy': ABI_POLICY,
            'nativeSha256': digest,
            'nativeBytes': len(payload),
            'nativeCpuFile': f'members/{digest}.cpu',
            'notDecodedByHost': True,
            'originalAOTReaderRequired': True,
            'functionalPlaybackClaimed': False,
            'lmt': {
                'version': lmt.version,
                'unknown': lmt.unknown,
                'flags': lmt.flags,
                'firstRecordOffset': lmt.first_record,
                'recordCount': len(lmt.records),
                'recordSize': lmt_module.RECORD_SIZE,
                'dataSize': lmt.data_size,
                'trackSchemaDecodedByHost': False,
            },
        })
    elif member_kind in (KIND_SPK_CPU_ORIGINAL_ABI, KIND_BOOT_STREAM):
        kind_name = 'spk' if member_kind == KIND_SPK_CPU_ORIGINAL_ABI else 'boot_stream'
        record.update({
            'supported': True,
            'kind': kind_name,
            'abiPolicy': ABI_POLICY,
            'nativeSha256': digest,
            'nativeBytes': len(payload),
            'nativeCpuFile': f'members/{digest}.cpu',
            'notDecodedByHost': True,
            'originalAOTReaderRequired': True,
            'functionalPlaybackClaimed': False,
            kind_name: {
                'byteForByteInflated': True,
                'strictDeclaredSize': True,
                'gpuInstructionsDecodedByHost': False,
                'payloadStructureDecodedByHost': False,
            },
        })
    elif member_kind in (KIND_GFD_CPU_ORIGINAL_ABI,
                         KIND_GII_CPU_ORIGINAL_ABI):
        if member_kind == KIND_GFD_CPU_ORIGINAL_ABI:
            kind_name = 'gfd'
            record['kind'] = kind_name
            try:
                bounds = gfd_bounds(payload, entry.name)
            except ProfileBoundsError as exc:
                mark_unsupported(result, record, ctx, exc.reason, exc.detail)
                return
        else:
            kind_name = 'gii'
            record['kind'] = kind_name
            try:
                bounds = gii_bounds(payload)
            except ProfileBoundsError as exc:
                mark_unsupported(result, record, ctx, exc.reason, exc.detail)
                return
        record.update({
            'supported': True,
            'kind': kind_name,
            'abiPolicy': ABI_POLICY,
            'nativeSha256': digest,
            'nativeBytes': len(payload),
            'nativeCpuFile': f'members/{digest}.cpu',
            'notDecodedByHost': True,
            'originalAOTReaderRequired': True,
            'functionalPlaybackClaimed': False,
            kind_name: bounds,
        })
    else:
        if member_kind == KIND_GUI_CPU_ORIGINAL_ABI:
            kind_name = 'gui'
            magic = GUI_MAGIC
            version = GUI_VERSION
            min_header = GUI_MIN_HEADER_BYTES
            header_reason = 'GUI'
        else:
            kind_name = 'gmd'
            magic = GMD_MAGIC
            version = GMD_VERSION
            min_header = GMD_MIN_HEADER_BYTES
            header_reason = 'GMD'
        record['kind'] = kind_name
        if len(payload) < min_header:
            mark_unsupported(result, record, ctx,
                             f'{header_reason}_HEADER_TOO_SHORT',
                             f'{len(payload)} < {min_header}')
            return
        if payload[:4] != magic:
            mark_unsupported(result, record, ctx,
                             f'{header_reason}_MAGIC_MISMATCH',
                             f'{payload[:4]!r} != {magic!r}')
            return
        actual_version = struct.unpack_from('<I', payload, 4)[0]
        if actual_version != version:
            mark_unsupported(result, record, ctx,
                             f'{header_reason}_VERSION_MISMATCH',
                             f'0x{actual_version:08x} != 0x{version:08x}')
            return
        observed_kind = kind_of(payload[:4], entry.type_hash)
        if observed_kind != kind_name:
            mark_unsupported(result, record, ctx,
                             f'{header_reason}_KIND_MISMATCH',
                             f'kind={observed_kind!r}')
            return
        record.update({
            'supported': True,
            'kind': kind_name,
            'abiPolicy': ABI_POLICY,
            'nativeSha256': digest,
            'nativeBytes': len(payload),
            'nativeCpuFile': f'members/{digest}.cpu',
            'notDecodedByHost': True,
            'originalAOTReaderRequired': True,
            'functionalPlaybackClaimed': False,
            kind_name: {
                'byteForByteInflated': True,
                'strictDeclaredSize': True,
                'magicHex': magic.hex(),
                'version': f'0x{version:08x}',
                'minimumHeaderBytes': min_header,
                'headerValidated': True,
                'payloadModified': False,
                'gpuReady': False,
                'gpuInstructionsDecodedByHost': False,
                'payloadStructureDecodedByHost': False,
            },
        })
    result['supportedEntryIndices'].append(entry.index)
    rel = f'members/{digest}.cpu'
    try:
        stored, deduplicated = ctx.layout.stage_addressed(rel, payload)
    except (OutputError, OSError) as exc:
        record['outputAttempt'] = rel
        record['outputError'] = str(exc)
        result['unstagedSupportedEntryIndices'].append(entry.index)
        ctx.fail('member_write_failed', relativeArc=result['relativeArc'],
                 entryIndex=entry.index, path=rel, error=str(exc))
        ctx.journal.event('entry_supported_unstaged',
                          relativeArc=result['relativeArc'],
                          entryIndex=entry.index, path=rel, error=str(exc))
        return
    if stored != digest:
        ctx.fail('member_digest_internal_mismatch',
                 relativeArc=result['relativeArc'], entryIndex=entry.index,
                 expected=digest, actual=stored)
        result['unstagedSupportedEntryIndices'].append(entry.index)
        return
    record['staged'] = True
    record['deduplicated'] = deduplicated
    result['stagedMemberCount'] += 1
    result['stagedMemberBytes'] += len(payload)
    kind_label = record.get('kind', str(member_kind))
    result['stagedKinds'][kind_label] = (
        result['stagedKinds'].get(kind_label, 0) + 1)
    prior = ctx.content_files.get(digest)
    if prior is None:
        ctx.content_files[digest] = {
            'sha256': digest, 'bytes': len(payload), 'path': rel,
        }
    elif prior['bytes'] != len(payload):
        ctx.fail('content_file_size_conflict', sha256=digest,
                 existingBytes=prior['bytes'], incomingBytes=len(payload))
        result['unstagedSupportedEntryIndices'].append(entry.index)
        return
    ctx.occurrences.append({
        'rawMetadata': raw,
        'nativeSha256': digest,
        'nativeBytes': len(payload),
        'kind': member_kind,
        'sourceArcIDSha256': result['sourceArcIDSha256'],
        'relativeArc': result['relativeArc'],
        'entryIndex': entry.index,
        'nativeCpuFile': rel,
    })
    ctx.journal.event('entry_staged', relativeArc=result['relativeArc'],
                      entryIndex=entry.index, sha256=digest,
                      bytes=len(payload), path=rel,
                      kind=record.get('kind'), kindId=member_kind,
                      deduplicated=deduplicated)


def process_archive(requested: str, source: Path, relative: str,
                    ctx: RunContext) -> None:
    result = new_archive_result(requested, relative, source)
    ctx.archives.append(result)
    try:
        arc = Arc(source, max_member_size=SPK_MAX_BYTES,
                  max_compressed_size=MAX_ARC_COMPRESSED)
        data = arc.data
    except (ArcError, OSError, ValueError) as exc:
        result['reason'] = 'SOURCE_READ_FAILED'
        result['error'] = str(exc)
        ctx.journal.event('archive_unreadable', relativeArc=relative,
                          error=str(exc))
        return
    source_sha = sha256_hex(data)
    result['sourceArcIDSha256'] = source_sha
    boot_arc = BOOT_STREAM_ARCS.get(relative) if ctx.boot_streams else None
    if boot_arc and source_sha != boot_arc[0]:
        result['reason'] = 'BOOT_STREAM_SOURCE_MISMATCH'
        ctx.fail('boot_stream_source_mismatch', relativeArc=relative, sha256=source_sha)
        return
    result['sourceSizeBytes'] = len(data)
    ctx.journal.event('archive_read', relativeArc=relative,
                      sourceArcIDSha256=source_sha, bytes=len(data))
    if len(data) < ARC_HEADER.size:
        result['reason'] = 'SHORT_ARC_HEADER'
        ctx.journal.event('archive_status', relativeArc=relative,
                          status=ARC_NOTREADY, reason=result['reason'])
        return
    magic, version, count, reserved = ARC_HEADER.unpack_from(data, 0)
    result['sourceContainer'] = {
        'magicHex': magic.hex(),
        'magicLatin1': magic.decode('latin-1'),
        'version': version,
        'versionHex': f'{version:#06x}',
        'reserved': reserved,
        'declaredEntryCount': count,
        'headerBytes': ARC_HEADER.size,
        'entryBytes': ARC_ENTRY.size,
    }
    if magic != ARC_MAGIC or version != ARC_VERSION:
        result['reason'] = ('ARCC_OR_ARCS_NOT_READY'
                            if magic in (b'ARCC', b'ARCS')
                            else 'UNSUPPORTED_ARC_PROFILE')
        result['error'] = (f'magic={magic!r} version={version:#x}; only '
                           f'ARC\\0/{ARC_VERSION:#x} is supported')
        ctx.journal.event('archive_status', relativeArc=relative,
                          status=ARC_NOTREADY, reason=result['reason'],
                          detail=result['error'])
        return
    table_end = ARC_HEADER.size + count * ARC_ENTRY.size
    if table_end > len(data):
        result['reason'] = 'ARC_ENTRY_TABLE_OUT_OF_BOUNDS'
        result['error'] = f'table end {table_end} > file size {len(data)}'
        ctx.journal.event('archive_status', relativeArc=relative,
                          status=ARC_NOTREADY, reason=result['reason'])
        return
    table = data[:table_end]
    result['sourceTable'] = {
        'bytes': len(table),
        'sha256': sha256_hex(table),
        'layout': 'verbatim original ARC0 12+80*N header+entry table',
        'entryCount': count,
        'payloadBytes': 0,
    }
    try:
        entries = arc.entries
    except (ArcError, OSError, ValueError) as exc:
        result['reason'] = 'ARC_TABLE_OR_RANGE_INVALID'
        result['error'] = str(exc)
        ctx.journal.event('archive_status', relativeArc=relative,
                          status=ARC_NOTREADY, reason=result['reason'],
                          detail=str(exc))
        return
    for index, entry in enumerate(entries):
        start = ARC_HEADER.size + index * ARC_ENTRY.size
        raw = table[start:start + ARC_ENTRY.size]
        process_entry(entry, raw, arc, result, ctx)
        if ctx.fatal:
            break
    unsupported = result['unsupportedEntryIndices']
    unstaged = result['unstagedSupportedEntryIndices']
    if ctx.fatal:
        fatal_kind = (ctx.failures[-1].get('failureKind')
                      if ctx.failures else 'FATAL_OUTPUT_ERROR')
        result['status'] = ARC_NOTREADY
        result['reason'] = ('OUTPUT_WRITE_FAILED'
                            if fatal_kind == 'member_write_failed'
                            else str(fatal_kind).upper())
        result['fatalFailureKind'] = fatal_kind
        result['error'] = ('stopped immediately on fatal output/state error; '
                           'no sidecar or active index published')
        result['active'] = False
        result['indexOnly'] = False
        result['payloadBytes'] = 0
        result['activeIndex'] = None
        result['inactiveMetadataSidecar'] = None
        result['cpuConversionUnitComplete'] = False
        ctx.journal.event('archive_status', relativeArc=relative,
                          status=result['status'], reason=result['reason'],
                          active=False, activeIndex=None, sidecar=None,
                          supportedEntries=len(result['supportedEntryIndices']),
                          unsupportedEntries=len(unsupported),
                          unstagedSupportedEntries=len(unstaged),
                          stagedKinds=result['stagedKinds'])
        return
    if count > 0 and not unsupported and not unstaged and not boot_arc:
        try:
            info = ctx.layout.write_once(relative, table)
        except (OutputError, OSError) as exc:
            result['reason'] = 'ACTIVE_INDEX_WRITE_FAILED'
            result['error'] = str(exc)
            ctx.fail('active_index_write_failed', relativeArc=relative,
                     path=relative, error=str(exc))
        else:
            result.update({
                'status': CPU_COMPLETE,
                'reason': None,
                'active': True,
                'indexOnly': True,
                'payloadBytes': 0,
                'cpuConversionUnitComplete': True,
                'activeIndex': {
                    **info, 'active': True, 'indexOnly': True,
                    'metadataOnly': True, 'payloadBytes': 0,
                    'entryCount': count,
                },
            })
            ctx.complete_units += 1
    else:
        result['status'] = ARC_NOTREADY
        if count == 0:
            result['reason'] = 'EMPTY_ARC'
        elif boot_arc and not unsupported and not unstaged:
            result['reason'] = 'VERBATIM_CONTAINER_ROUTE'
        elif unsupported:
            result['reason'] = 'MIXED_OR_UNSUPPORTED_ENTRIES'
        else:
            result['reason'] = 'SUPPORTED_MEMBER_STAGING_INCOMPLETE'
        if count > 0:
            sidecar_rel = f'indices/{source_sha}.arcmeta'
            try:
                sidecar_sha, deduplicated = ctx.layout.stage_addressed(
                    sidecar_rel, table)
            except (OutputError, OSError) as exc:
                ctx.fail('metadata_sidecar_write_failed',
                         relativeArc=relative, path=sidecar_rel, error=str(exc))
            else:
                result['indexOnly'] = True
                result['payloadBytes'] = 0
                result['inactiveMetadataSidecar'] = {
                    'path': sidecar_rel,
                    'sha256': sidecar_sha,
                    'bytes': len(table),
                    'entryCount': count,
                    'deduplicated': deduplicated,
                    'active': False,
                    'indexOnly': True,
                    'metadataOnly': True,
                    'payloadBytes': 0,
                }
    ctx.journal.event('archive_status', relativeArc=relative,
                      status=result['status'], reason=result['reason'],
                      active=result['active'],
                      activeIndex=(result['activeIndex'] or {}).get('path'),
                      sidecar=(result['inactiveMetadataSidecar'] or {}).get('path'),
                      supportedEntries=len(result['supportedEntryIndices']),
                      unsupportedEntries=len(unsupported),
                      unstagedSupportedEntries=len(unstaged),
                      stagedKinds=result['stagedKinds'])


def write_catalog(ctx: RunContext) -> dict:
    groups: dict[bytes, dict] = {}
    conflicts: list[dict] = []
    for occ in ctx.occurrences:
        key = occ['rawMetadata']
        if len(key) != ARC_ENTRY.size:
            ctx.fail('catalog_key_size_invalid', bytes=len(key))
            continue
        existing = groups.get(key)
        if existing is None:
            groups[key] = {
                'sha256': occ['nativeSha256'],
                'bytes': occ['nativeBytes'],
                'kind': occ['kind'],
                'occurrences': [occ],
            }
            continue
        if (existing['sha256'], existing['bytes'], existing['kind']) != (
                occ['nativeSha256'], occ['nativeBytes'], occ['kind']):
            conflicts.append({
                'metadataKeyHex': key.hex(),
                'metadataKeySha256': sha256_hex(key),
                'existing': {
                    'nativeSha256': existing['sha256'],
                    'nativeBytes': existing['bytes'],
                    'kind': existing['kind'],
                },
                'incoming': {
                    'nativeSha256': occ['nativeSha256'],
                    'nativeBytes': occ['nativeBytes'],
                    'kind': occ['kind'],
                },
            })
        existing['occurrences'].append(occ)
    provenance = []
    total_bytes = 0
    for key in sorted(groups):
        group = groups[key]
        total_bytes += group['bytes']
        provenance.append({
            'metadataKeySha256': sha256_hex(key),
            'rawMetadataHex': key.hex(),
            'nativeSha256': group['sha256'],
            'nativeBytes': group['bytes'],
            'kind': group['kind'],
            'occurrences': [{
                'sourceArcIDSha256': occ['sourceArcIDSha256'],
                'relativeArc': occ['relativeArc'],
                'entryIndex': occ['entryIndex'],
                'nativeCpuFile': occ['nativeCpuFile'],
            } for occ in group['occurrences']],
        })
    for conflict in conflicts:
        ctx.fail('catalog_80_byte_key_conflict', **conflict)
    kinds = sorted({group['kind'] for group in groups.values()})
    count = len(groups)
    overflow = False
    if count > 0xffffffff:
        ctx.fail('catalog_count_overflow', count=count, limit=0xffffffff)
        overflow = True
    if total_bytes > 0xffffffffffffffff:
        ctx.fail('catalog_total_bytes_overflow', totalBytes=total_bytes,
                 limit=0xffffffffffffffff)
        overflow = True
    info = {
        'path': 'catalog.mrsc',
        'format': 'MRSC',
        'magic': MRSC_MAGIC.decode('ascii'),
        'version': MRSC_VERSION,
        'recordSize': MRSC_RECORD_SIZE,
        'flags': MRSC_FLAG_STAGED_CPU_DATA,
        'flagsMeaning': 'STAGED_CPU_DATA',
        'rootReadyFlag': False,
        'residentReadyFlag': False,
        'residentReadyPolicy': ('never set by this CPU catalog; unsupported '
                                'entries or a missing GFD/GII profile keep '
                                'resident readiness false'),
        'kinds': kinds,
        'kindIds': {
            'LMT_CPU_ORIGINAL_ABI': KIND_LMT_CPU_ORIGINAL_ABI,
            'SPK_CPU_ORIGINAL_ABI': KIND_SPK_CPU_ORIGINAL_ABI,
            'GUI_CPU_ORIGINAL_ABI': KIND_GUI_CPU_ORIGINAL_ABI,
            'GMD_CPU_ORIGINAL_ABI': KIND_GMD_CPU_ORIGINAL_ABI,
            'GFD_CPU_ORIGINAL_ABI': KIND_GFD_CPU_ORIGINAL_ABI,
            'GII_CPU_ORIGINAL_ABI': KIND_GII_CPU_ORIGINAL_ABI,
            'BOOT_STREAM': KIND_BOOT_STREAM,
        },
        'kind': (None if len(kinds) > 1 else
                 (kinds[0] if kinds else KIND_LMT_CPU_ORIGINAL_ABI)),
        'kindMeaning': ('kind 1 LMT_CPU_ORIGINAL_ABI, kind 2 '
                        'SPK_CPU_ORIGINAL_ABI, kind 3 GUI_CPU_ORIGINAL_ABI, '
                        'kind 4 GMD_CPU_ORIGINAL_ABI, kind 5 '
                        'GFD_CPU_ORIGINAL_ABI, kind 6 GII_CPU_ORIGINAL_ABI, kind 7 BOOT_STREAM; '
                        'None when mixed'),
        'rowFlags': 0,
        'sort': 'raw 80-byte original entry metadata, memcmp ascending',
        'count': count,
        'totalBytes': total_bytes,
        'uniquePayloadBytes': sum(item['bytes']
                                  for item in ctx.content_files.values()),
        'written': False,
        'sha256': None,
        'bytes': None,
        'status': 'NOT_WRITTEN',
        'provenance': provenance,
        'conflicts': conflicts,
        'publicProjectData': True,
        'privateSdkObject': False,
        'ownership': 'MHGU-Vita project-owned public catalog data',
        'managerNameTypeCacheNamespaceRewritten': False,
    }
    if conflicts:
        info['status'] = 'CONFLICT_FAIL_CLOSED'
    elif overflow:
        info['status'] = 'OVERFLOW_FAIL_CLOSED'
    elif ctx.fatal:
        info['status'] = 'FAIL_CLOSED_OUTPUT_ERROR'
    elif count == 0:
        info['status'] = 'NOT_READY_NO_SUPPORTED_CPU_FILES'
    else:
        body = bytearray(MRSC_HEADER.pack(
            MRSC_MAGIC, MRSC_VERSION, MRSC_RECORD_SIZE, count,
            MRSC_FLAG_STAGED_CPU_DATA))
        for key in sorted(groups):
            group = groups[key]
            if group['bytes'] > 0xffffffffffffffff:
                raise OutputError('catalog nativeBytes does not fit u64')
            body += key
            body += bytes.fromhex(group['sha256'])
            body += MRSC_ROW_TAIL.pack(group['bytes'], group['kind'], 0)
        try:
            if ctx.boot_streams and boot_stream_rows_sha256(body) != BOOT_STREAM_ROWS_SHA256:
                raise OutputError('incomplete or changed boot stream row set')
            written = ctx.layout.write_once('catalog.mrsc', bytes(body))
        except (OutputError, OSError) as exc:
            info['status'] = 'WRITE_FAILED'
            ctx.fail('catalog_write_failed', error=str(exc))
        else:
            info.update(written=True, status='STAGED_CPU_DATA',
                        sha256=written['sha256'], bytes=written['bytes'])
            ctx.journal.event('catalog_written', count=count,
                              totalBytes=total_bytes,
                              sha256=written['sha256'],
                              bytes=written['bytes'])
    if not info['written']:
        ctx.journal.event('catalog_not_written', status=info['status'],
                          count=count, totalBytes=total_bytes,
                          conflicts=len(conflicts))
    return info


def resident_readiness(ctx: RunContext, supported: int, unsupported: int,
                       catalog: dict) -> dict:
    required = {
        'GFD_CPU_ORIGINAL_ABI': KIND_GFD_CPU_ORIGINAL_ABI,
        'GII_CPU_ORIGINAL_ABI': KIND_GII_CPU_ORIGINAL_ABI,
    }
    required_kinds = set(required.values())
    observed = {occ['kind'] for occ in ctx.occurrences
                if occ['kind'] in required_kinds}
    missing = sorted(required_kinds - observed)
    shape_eligible = bool(catalog['written'] and supported > 0 and
                          unsupported == 0 and not missing)
    return {
        'requiredProfiles': required,
        'observedProfileKinds': sorted(observed),
        'missingProfileKinds': missing,
        'supportedEntries': supported,
        'unsupportedEntries': unsupported,
        'catalogWritten': catalog['written'],
        'shapeEligible': shape_eligible,
        'ready': False,
        'readyPolicy': ('never true from this converter; unsupported entries '
                        'or a missing GFD/GII profile keep resident readiness '
                        'false, and even an eligible shape is only staged CPU '
                        'bytes, not an active ARC or a drawn font'),
    }


def build_manifest(ctx: RunContext, catalog: dict) -> dict:
    dependencies = []
    for role, module in (('arc', arc_module), ('lmt', lmt_module),
                         ('asset_store', asset_store_module)):
        filename = getattr(module, '__file__', None)
        if filename:
            dependencies.append(file_identity(Path(filename).resolve(), role))
        else:
            dependencies.append({'role': role, 'path': None,
                                 'sha256': None, 'bytes': None,
                                 'error': 'module has no source file'})
    supported = sum(len(a['supportedEntryIndices']) for a in ctx.archives)
    unsupported = sum(len(a['unsupportedEntryIndices']) for a in ctx.archives)
    return {
        'schema': SCHEMA,
        'tool': file_identity(TOOL_PATH, 'converter'),
        'dependencies': dependencies,
        'inputRoot': str(ctx.input_root),
        'outputRoot': str(ctx.out_root),
        'eventsJournal': 'events.ndjson',
        'nativeRootReady': False,
        'rootStatus': 'NOT_READY',
        'rootReadinessPolicy': 'this tool never sets nativeRootReady true',
        'statusScope': 'CPU resource conversion units only; not CG/Menu runtime',
        'sourceArcIDDefinition': 'SHA-256 of the entire original ARC file bytes',
        'sourceArcProfiles': {
            'accepted': 'ARC\\0 magic, version 0x11, compressed-zlib members',
            'rejected': 'ARCC/ARCS and every other container/version as ARC_NOTREADY',
            'sourceFlagsRewritten': False,
            'sourceRecompressed': False,
            'sourceModified': False,
        },
        'cpuPolicy': {
            'supportedKind': ('PINNED_BOOT_AND_CPU_PER_ENTRY' if ctx.boot_streams else
                              'LMT_SPK_GUI_GMD_GFD_GII_PER_ENTRY'),
            'supportedKinds': (['LMT', 'SPK', 'GUI', 'GMD', 'GFD', 'GII'] +
                               (['BOOT_STREAM'] if ctx.boot_streams else [])),
            'bootStreamRowsSha256': BOOT_STREAM_ROWS_SHA256 if ctx.boot_streams else None,
            'typeHashCandidates': {
                'LMT': f'{LMT_TYPE_HASH:08x}',
                'SPK': f'{SPK_TYPE_HASH:08x}',
                'GUI': f'{GUI_TYPE_HASH:08x}',
                'GMD': f'{GMD_TYPE_HASH:08x}',
                'GFD': f'{GFD_TYPE_HASH:08x}',
                'GII': f'{GII_TYPE_HASH:08x}',
            },
            'candidateIsNotEnough': ('LMT magic/kind and parse_lmt bounds are '
                                     'checked after inflate; SPK is exact '
                                     'inflated bytes with no GPU decode; '
                                     'GUI/GMD require their minimum header, '
                                     'magic and version; GFD/GII require exact '
                                     'magic, version, name and record/string '
                                     'bounds; none are GPU-ready'),
            'guiHeader': {
                'magicHex': GUI_MAGIC.hex(),
                'version': f'0x{GUI_VERSION:08x}',
                'minimumHeaderBytes': GUI_MIN_HEADER_BYTES,
                'payloadModified': False,
                'gpuReady': False,
            },
            'gmdHeader': {
                'magicHex': GMD_MAGIC.hex(),
                'version': f'0x{GMD_VERSION:08x}',
                'minimumHeaderBytes': GMD_MIN_HEADER_BYTES,
                'payloadModified': False,
                'gpuReady': False,
            },
            'gfdBounds': {
                'magicHex': GFD_MAGIC.hex(),
                'version': f'0x{GFD_VERSION:08x}',
                'flagsOffset': 8,
                'acceptedFlags': 0,
                'pagesOffset': 0x18,
                'pagesMin': 1,
                'pagesMax': GFD_MAX_PAGES,
                'fixedHeaderBytes': GFD_FIXED_HEADER_BYTES,
                'recordCountOffsets': [0x1c, 0x20],
                'recordBytes': GFD_RECORD_BYTES,
                'nameTableCountOffset': 0x24,
                'nameLengthField': '0x38 + 4*nameTableCount',
                'nameBytes': ('u32 length (NUL excluded), then original '
                              'entry name ASCII+NUL'),
                'bodyRule': 'body = nameField + 4 + nameLength + 1',
                'exactExtent': 'body + 20*(recordCount0+recordCount1) == payloadBytes',
                'payloadModified': False,
                'rGUIFontConstructedByHost': False,
                'guestLayoutUpdated': False,
                'resourceRoutingWritten': False,
                'glyphSemanticsDecodedByHost': False,
                'gpuReady': False,
            },
            'giiBounds': {
                'magicHex': GII_MAGIC.hex(),
                'version': f'0x{GII_VERSION:08x}',
                'itemCountOffset': 8,
                'itemCountMin': 1,
                'codeTableBytesPerItem': 4,
                'stringTableOffset': '12 + 4*itemCount',
                'stringTableLength': 'u32 byte count at stringTableOffset',
                'exactExtent': ('stringTableOffset + 4 + stringTableBytes '
                                '== payloadBytes'),
                'strings': 'itemCount non-empty NUL-terminated strings, no extra tail',
                'payloadModified': False,
                'keyCodeOrTextDecodedByHost': False,
                'rGUIIconInfoConstructedByHost': False,
                'guestLayoutUpdated': False,
                'resourceRoutingWritten': False,
                'gpuReady': False,
            },
            'lmtStructuralParseFailures': ('reported as unsupported entries; '
                                           'not evidence that original AOT has '
                                           'no LMT reader'),
            'maxMemberBytes': {
                'LMT': LMT_MAX_BYTES,
                'SPK': SPK_MAX_BYTES,
                'GUI': GUI_MAX_BYTES,
                'GMD': GMD_MAX_BYTES,
                'GFD': GFD_MAX_BYTES,
                'GII': GII_MAX_BYTES,
                **({'BOOT_STREAM': LMT_MAX_BYTES} if ctx.boot_streams else {}),
            },
            'memberOutput': 'members/<sha256ofpayload>.cpu, original bytes',
            'abiPolicy': ABI_POLICY,
            'rawUnknownCopy': False,
            'gpuOrOtherTypeInflate': ctx.boot_streams,
            'notDecodedByHost': True,
            'originalAOTReaderRequired': True,
            'trackSchemaDecodedByHost': False,
            'functionalPlaybackClaimed': False,
        },
        'metadataPolicy': {
            'originalEntryBytes': ARC_ENTRY.size,
            'entryCountPreserved': True,
            'entryOrderPreserved': True,
            'rawNamePaddingPreserved': True,
            'payloadOffsetsRewritten': False,
            'activeIndexBytes': '12 + 80*N, metadata only, payloadBytes=0',
            'inactiveSidecarBytes': '12 + 80*N, explicitly inactive',
        },
        'catalog': catalog,
        'archives': ctx.archives,
        'contentFiles': sorted(ctx.content_files.values(),
                               key=lambda item: item['path']),
        'stagedCPUFiles': len(ctx.content_files),
        'stagedCPUBytes': sum(item['bytes']
                              for item in ctx.content_files.values()),
        'stagedEntries': sum(a['stagedMemberCount'] for a in ctx.archives),
        'supportedEntries': supported,
        'unsupportedEntries': unsupported,
        'completeCPUConversionUnits': ctx.complete_units,
        'archiveCount': len(ctx.archives),
        'catalogWritten': catalog['written'],
        'residentReadiness': resident_readiness(ctx, supported, unsupported,
                                                catalog),
        'failures': ctx.failures,
        'fatalOutputError': ctx.fatal,
        'claims': {
            'nativeRootReady': False,
            'residentFontReady': False,
            'rGUIFontConstructedByHost': False,
            'guestLayoutUpdated': False,
            'resourceRoutingWritten': False,
            'cgMenuReady': False,
            'runtimePlaybackVerified': False,
            'nativeGpuConversion': False,
            'privateSdkObject': False,
        },
    }


def validate_output_relative(rel: str) -> None:
    if not rel or '\0' in rel:
        raise CliError('empty/NUL archive relative path')
    pp = PurePosixPath(rel)
    if pp.is_absolute() or '..' in pp.parts:
        raise CliError(f'archive relative path escapes input root: {rel!r}')
    if rel in RESERVED_FILES or pp.parts[0] in RESERVED_DIRS:
        raise CliError(f'archive relative path collides with output layout: {rel!r}')


def validate_cli(args: argparse.Namespace) -> tuple[Path, Path, list[tuple]]:
    input_arg = Path(args.input_root)
    if not input_arg.is_absolute():
        raise CliError('--input-root must be an absolute directory')
    try:
        input_root = input_arg.resolve(strict=True)
    except OSError as exc:
        raise CliError(f'--input-root does not resolve: {exc}') from exc
    if not input_root.is_dir():
        raise CliError(f'--input-root is not a directory: {input_root}')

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
    if out_resolved.is_relative_to(input_root):
        raise CliError('--out is inside --input-root')
    if input_root.is_relative_to(out_resolved):
        raise CliError('--out would contain --input-root')
    references = (REPO_ROOT / 'references').resolve(strict=False)
    if out_resolved.is_relative_to(references):
        raise CliError('--out is inside the project references tree')

    sources: list[tuple] = []
    seen: set[Path] = set()
    for archive_arg in args.archive:
        path_arg = Path(archive_arg)
        if not path_arg.parts or '..' in path_arg.parts:
            raise CliError(f'--archive path contains escape: {archive_arg!r}')
        candidate = path_arg if path_arg.is_absolute() else input_root / path_arg
        try:
            source = candidate.resolve(strict=True)
        except OSError as exc:
            raise CliError(f'--archive does not resolve: {archive_arg!r}: '
                           f'{exc}') from exc
        if not source.is_relative_to(input_root):
            raise CliError(f'--archive resolves outside --input-root: '
                           f'{archive_arg!r}')
        if not source.is_file():
            raise CliError(f'--archive is not a file: {archive_arg!r}')
        if source in seen:
            raise CliError(f'duplicate --archive resolves to same source: '
                           f'{archive_arg!r}')
        relative = source.relative_to(input_root).as_posix()
        validate_output_relative(relative)
        seen.add(source)
        sources.append((archive_arg, source, relative))
    return input_root, out_abs, sources


def run(input_root: Path, out_abs: Path, sources: list[tuple],
        boot_streams: bool = False) -> int:
    try:
        os.makedirs(os.fspath(out_abs), mode=0o755, exist_ok=False)
    except OSError as exc:
        print(f'ERROR: cannot create fresh output root {out_abs}: {exc}',
              file=_STDERR)
        return 1
    try:
        out_root = out_abs.resolve(strict=True)
    except OSError as exc:
        print(f'ERROR: output root does not resolve after creation: {exc}',
              file=_STDERR)
        return 1
    journal = Journal(out_root / 'events.ndjson')
    layout = OutputLayout(out_root, journal)
    ctx = RunContext(input_root, out_root, layout, journal, boot_streams)
    try:
        ctx.journal.event('output_created', inputRoot=str(input_root),
                          outputRoot=str(out_root),
                          nativeRootReady=False)
        for requested, source, relative in sources:
            if ctx.fatal:
                break
            try:
                process_archive(requested, source, relative, ctx)
            except Exception as exc:
                was_fatal = ctx.fatal
                if not ctx.archives:
                    ctx.archives.append(new_archive_result(
                        requested, relative, source))
                result = ctx.archives[-1]
                retained_index = (result.get('activeIndex') or {}).get('path')
                if (result.get('active') or result.get('activeIndex')
                        or result.get('cpuConversionUnitComplete')):
                    if (result.get('cpuConversionUnitComplete')
                            and ctx.complete_units > 0):
                        ctx.complete_units -= 1
                    result['active'] = False
                    result['activeIndex'] = None
                    result['indexOnly'] = False
                    result['payloadBytes'] = 0
                    result['cpuConversionUnitComplete'] = False
                    if retained_index:
                        result['retainedButDeactivatedIndexPath'] = retained_index
                result['status'] = ARC_NOTREADY
                if retained_index:
                    result['reason'] = 'POST_ACTIVE_INDEX_ERROR'
                elif not was_fatal or not result.get('reason'):
                    result['reason'] = 'INTERNAL_ARCHIVE_ERROR'
                result['error'] = f'{type(exc).__name__}: {exc}'
                ctx.fail('post_active_index_error' if retained_index
                         else 'archive_internal_error',
                         relativeArc=relative, error=result['error'])
            if ctx.fatal:
                break
        catalog = write_catalog(ctx)
        manifest = build_manifest(ctx, catalog)
        manifest_bytes = (json.dumps(manifest, indent=2, sort_keys=True,
                                     ensure_ascii=True) + '\n').encode('utf-8')
        ctx.journal.event('finalizing',
                          stagedCPUFiles=len(ctx.content_files),
                          completeCPUConversionUnits=ctx.complete_units,
                          catalogWritten=catalog['written'],
                          fatal=ctx.fatal)
        try:
            written = ctx.layout.write_once('manifest.json', manifest_bytes)
        except (OutputError, OSError) as exc:
            try:
                ctx.journal.event('manifest_write_failed', error=str(exc))
            except Exception as journal_exc:
                print(f'WARN: could not append manifest failure receipt: '
                      f'{type(journal_exc).__name__}: {journal_exc}',
                      file=_STDERR)
            print(f'ERROR: final manifest write failed: {exc}', file=_STDERR)
            return 1
        ctx.journal.event('manifest_written', path=written['path'],
                          sha256=written['sha256'], bytes=written['bytes'])
        code = 0 if (ctx.content_files and not ctx.fatal) else 1
        print(json.dumps({
            'inputRoot': str(input_root),
            'outputRoot': str(out_root),
            'nativeRootReady': False,
            'rootStatus': 'NOT_READY',
            'stagedCPUFiles': len(ctx.content_files),
            'stagedCPUBytes': sum(item['bytes']
                                  for item in ctx.content_files.values()),
            'completeCPUConversionUnits': ctx.complete_units,
            'catalogWritten': catalog['written'],
            'fatalOutputError': ctx.fatal,
            'exitCode': code,
        }, sort_keys=True))
        return code
    finally:
        journal.close()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog='python3 -m tools.mhxx.native_cpu_resources',
        description='Stage original-AArch32-LE LMT/SPK/GUI/GMD/GFD/GII CPU members for '
                    'the intended MHGU Switch ARC0/v17 CPU-data pipeline; reuses '
                    'the shared ARC reader.')
    parser.add_argument('--input-root', required=True,
                        help='absolute RomFS root; archives must resolve inside it')
    parser.add_argument('--archive', required=True, action='append',
                        help='ARC path relative to --input-root (or absolute inside it); '
                             'repeat for multiple archives; no implicit tree scan')
    parser.add_argument('--out', required=True,
                        help='fresh output root; must not exist or be inside source')
    parser.add_argument('--boot-streams', action='store_true',
                        help='require and stage the pinned resident, resident_eng, title_eng and title streams')
    args = parser.parse_args(argv)
    try:
        input_root, out_abs, sources = validate_cli(args)
    except CliError as exc:
        print(f'error: {exc}', file=_STDERR)
        return 2
    try:
        return run(input_root, out_abs, sources, args.boot_streams)
    except Exception as exc:
        print(f'ERROR: {type(exc).__name__}: {exc}', file=_STDERR)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
