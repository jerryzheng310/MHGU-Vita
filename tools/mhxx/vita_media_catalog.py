#!/usr/bin/env python3
"""Build the offline native movie resource-key catalog.

The input is the successful producer set written by
tools/mhxx/vita_movie_store.py:

    <stores>/status.json
    <stores>/<clip>/status.json
    <stores>/<clip>/provenance.json
    <stores>/<clip>/clip.idx
    <stores>/<clip>/video.h264
    <stores>/<clip>/audio.aac

Only those three native files per clip are copied.  The tool never opens an
MP4/ROMFS/exefs input, never calls ffmpeg/ffprobe, never builds a ZIP/VPK and
never claims decoder, Extractor, audio-output, GXM, A/V-sync or playback
support.

The published media subtree is:

    <out>/catalog.bin                 MVMC v1, 16-byte header + 160-byte records
    <out>/clips/<sha256(key)>/        clip.idx, video.h264, audio.aac
    <out>/manifest.json               provenance and real copied-byte facts
    <out>/status.json                 same complete manifest

The catalog binds one canonical relative resource key to one clip directory.
It is not a media file and contains no host path or original media bytes.  A
failed run keeps the staged <out>.partial directory and writes a failure status
with the stage and the concrete reason; it never retries, deletes or overwrites.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import re
import stat as stat_module
import struct
from pathlib import Path

UINT32_MAX = (1 << 32) - 1
INT64_MAX = (1 << 63) - 1

SET_SCHEMA = 'mhgu-vita-movie-store-set/1'
CATALOG_SCHEMA = 'mhgu-vita-movie-catalog/1'
CATALOG_STATUS_SCHEMA = 'mhgu-vita-movie-catalog-status/1'

CATALOG_MAGIC = b'MVMC'
CATALOG_VERSION = 1
CATALOG_HEADER_BYTES = 16
CATALOG_RECORD_BYTES = 160
CATALOG_KEY_BYTES = 64
CATALOG_DIR_BYTES = 96
CATALOG_DIR_VALUE_BYTES = 70
CATALOG_MIN_ENTRIES = 1
CATALOG_MAX_ENTRIES = 4096
CATALOG_KEY_PREFIX = 'nativeNX/movie/'
CATALOG_DIR_PREFIX = 'clips/'

CATALOG_HEADER_STRUCT = struct.Struct('<4sHHII')

_KEY_NAME_RE = re.compile(r'[A-Za-z0-9._-]+\Z')
_SHA256_RE = re.compile(r'[0-9a-f]{64}\Z')


class ConfigError(Exception):
    pass


class Unsupported(Exception):
    pass


class CatalogFailure(Exception):
    pass


def _error(message: str) -> None:
    os.write(2, (message + '\n').encode('utf-8', 'replace'))


def _load_producer():
    producer_path = Path(__file__).resolve().parent / 'vita_movie_store.py'
    spec = importlib.util.spec_from_file_location(
        '_mhgu_vita_movie_store_producer', producer_path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f'cannot load producer module: {producer_path}')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module, producer_path


try:
    _PRODUCER, _PRODUCER_PATH = _load_producer()
except Exception as _producer_exc:  # pragma: no cover - import setup failure
    _error(f'vita_media_catalog: cannot import producer constants: '
           f'{_producer_exc}')
    raise SystemExit(4) from _producer_exc

STORE_HEADER_STRUCT = _PRODUCER.HEADER_STRUCT
STORE_MAGIC = _PRODUCER.MAGIC
STORE_VERSION = _PRODUCER.VERSION
STORE_HEADER_BYTES = _PRODUCER.HEADER_BYTES
STORE_RECORD_BYTES = _PRODUCER.RECORD_BYTES
SCHEMA_STORE_STATUS = _PRODUCER.SCHEMA_STORE_STATUS
SCHEMA_STORE_PROVENANCE = _PRODUCER.SCHEMA_STORE_PROVENANCE


def _json_text(value) -> str:
    return json.dumps(value, ensure_ascii=False, indent=2,
                      sort_keys=True) + '\n'


def _write_json(path: Path, value, mode: str = 'x') -> None:
    text = _json_text(value)
    try:
        with path.open(mode, encoding='utf-8', newline='\n') as handle:
            handle.write(text)
    except OSError as exc:
        raise CatalogFailure(f'cannot write {path}: {exc}') from exc


def _write_bytes(path: Path, data: bytes) -> None:
    try:
        with path.open('xb') as handle:
            written = handle.write(data)
            if written != len(data):
                raise CatalogFailure(
                    f'cannot write all bytes to {path}: '
                    f'{written} of {len(data)}')
    except OSError as exc:
        raise CatalogFailure(f'cannot write {path}: {exc}') from exc


def _regular(path: Path, label: str, max_bytes=None) -> os.stat_result:
    if path.is_symlink():
        raise CatalogFailure(f'{label} is a symlink, refusing: {path}')
    try:
        info = path.stat()
    except OSError as exc:
        raise CatalogFailure(f'{label} cannot be statted: {path}: {exc}') from exc
    if not stat_module.S_ISREG(info.st_mode):
        raise CatalogFailure(f'{label} is not a regular file: {path}')
    if max_bytes is not None and info.st_size > max_bytes:
        raise Unsupported(f'{label} is larger than this schema allows: {path}')
    return info


def _directory(path: Path, label: str) -> None:
    if path.is_symlink():
        raise CatalogFailure(f'{label} is a symlink, refusing: {path}')
    try:
        info = path.stat()
    except OSError as exc:
        raise CatalogFailure(f'{label} cannot be statted: {path}: {exc}') from exc
    if not stat_module.S_ISDIR(info.st_mode):
        raise CatalogFailure(f'{label} is not a directory: {path}')


def _read_json(path: Path, label: str):
    _regular(path, label, max_bytes=4 << 20)
    try:
        raw = path.read_bytes()
    except OSError as exc:
        raise CatalogFailure(f'cannot read {label} {path}: {exc}') from exc
    try:
        value = json.loads(raw.decode('utf-8'))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise Unsupported(f'{label} is not valid UTF-8 JSON: {path}: {exc}') from exc
    if not isinstance(value, dict):
        raise Unsupported(f'{label} is not a JSON object: {path}')
    return value, hashlib.sha256(raw).hexdigest(), len(raw)


def _sha256_file(path: Path, label: str) -> tuple[str, int]:
    digest = hashlib.sha256()
    size = 0
    if path.is_symlink():
        raise CatalogFailure(f'{label} is a symlink, refusing: {path}')
    try:
        with path.open('rb') as handle:
            while True:
                chunk = handle.read(1 << 20)
                if not chunk:
                    break
                digest.update(chunk)
                size += len(chunk)
    except OSError as exc:
        raise CatalogFailure(f'cannot read {label} {path}: {exc}') from exc
    return digest.hexdigest(), size


def _as_int(value, label: str, minimum=None, maximum=None) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise Unsupported(f'{label} is not an integer')
    if minimum is not None and value < minimum:
        raise Unsupported(f'{label} is below {minimum}')
    if maximum is not None and value > maximum:
        raise Unsupported(f'{label} is above {maximum}')
    return value


def _req_dict(value, key: str, context: str):
    item = value.get(key) if isinstance(value, dict) else None
    if not isinstance(item, dict):
        raise Unsupported(f'{context}.{key} is missing or not an object')
    return item


def _req_list(value, key: str, context: str):
    item = value.get(key) if isinstance(value, dict) else None
    if not isinstance(item, list):
        raise Unsupported(f'{context}.{key} is missing or not a list')
    return item


def _req_str(value, key: str, context: str) -> str:
    item = value.get(key) if isinstance(value, dict) else None
    if not isinstance(item, str) or not item:
        raise Unsupported(f'{context}.{key} is missing or not a non-empty string')
    return item


def _req_int(value, key: str, context: str, minimum=None, maximum=None) -> int:
    if not isinstance(value, dict) or key not in value:
        raise Unsupported(f'{context}.{key} is missing')
    return _as_int(value[key], f'{context}.{key}', minimum, maximum)


def _req_sha(value, key: str, context: str) -> str:
    item = _req_str(value, key, context)
    if _SHA256_RE.fullmatch(item) is None:
        raise Unsupported(f'{context}.{key} is not a lowercase SHA-256')
    return item


def _reject_false_claims(document, context: str) -> None:
    for key in ('cgPlaybackProven', 'hardwareDecodeProven',
                'frameStorageProven'):
        if key in document and document[key] is not False:
            raise Unsupported(f'{context}.{key} is not false')


def _reject_nonpending_runtime(document, context: str) -> None:
    if ('runtimeIntegration' in document and
            document['runtimeIntegration'] != 'pending'):
        raise Unsupported(f'{context}.runtimeIntegration is not pending')


def _relative_path(value, label: str) -> str:
    if not isinstance(value, str) or not value:
        raise Unsupported(f'{label} is missing or not a non-empty string')
    text = value
    path = Path(text)
    if path.is_absolute():
        raise Unsupported(f'{label} must be a relative path: {text}')
    if '\\' in text:
        raise Unsupported(f'{label} must use forward slashes: {text}')
    if any(part in ('..', '') for part in path.parts):
        raise Unsupported(f'{label} is not a canonical relative path: {text}')
    if text in ('.', '..'):
        raise Unsupported(f'{label} is not a canonical relative path: {text}')
    return text


def _canonical_key(key: str) -> bytes:
    if not isinstance(key, str) or not key:
        raise Unsupported('resourceKey is not a non-empty string')
    try:
        encoded = key.encode('utf-8')
    except UnicodeEncodeError as exc:
        raise Unsupported(f'resourceKey is not valid UTF-8: {exc}') from exc
    if len(encoded) >= CATALOG_KEY_BYTES:
        raise Unsupported(
            f'resourceKey is {len(encoded)} bytes; MVMC keys must be < '
            f'{CATALOG_KEY_BYTES} bytes')
    if not key.startswith(CATALOG_KEY_PREFIX):
        raise Unsupported(f'resourceKey is not {CATALOG_KEY_PREFIX}*.mp4: {key}')
    name = key[len(CATALOG_KEY_PREFIX):]
    if not name.endswith('.mp4') or len(name) <= 4:
        raise Unsupported(f'resourceKey does not name an .mp4 clip: {key}')
    stem = name[:-4]
    if not stem or stem.startswith('.') or stem in ('.', '..'):
        raise Unsupported(f'resourceKey has no canonical clip stem: {key}')
    if _KEY_NAME_RE.fullmatch(name) is None:
        raise Unsupported(f'resourceKey has non-canonical characters: {key}')
    return encoded


def _clip_dir(key: str) -> str:
    digest = hashlib.sha256(key.encode('utf-8')).hexdigest()
    directory = CATALOG_DIR_PREFIX + digest
    if len(directory) != CATALOG_DIR_VALUE_BYTES:
        raise CatalogFailure('internal clip directory length is not 70 bytes')
    return directory


def _load_set(stores_root: Path):
    status, status_sha, status_bytes = _read_json(
        stores_root / 'status.json', 'store set status')
    if status.get('schema') != SET_SCHEMA:
        raise Unsupported(f'store set schema is not {SET_SCHEMA}')
    if status.get('status') != 'complete':
        raise Unsupported('store set status is not complete')
    if status.get('scopeComplete') is not True:
        raise Unsupported('store set scopeComplete is not true')
    if status.get('gameComplete') is not False:
        raise Unsupported('store set gameComplete is not false')
    if status.get('hardwareDecodeProven', False) is not False:
        raise Unsupported('store set hardwareDecodeProven is not false')
    if ('runtimeIntegration' in status and
            status['runtimeIntegration'] != 'pending'):
        raise Unsupported('store set runtimeIntegration is not pending')
    if ('all_game_resource_zip_created' in status and
            status['all_game_resource_zip_created'] is not False):
        raise Unsupported('store set all_game_resource_zip_created is not false')
    _reject_false_claims(status, 'store set')

    clip_count = _req_int(status, 'clipCount', 'store set',
                          CATALOG_MIN_ENTRIES, CATALOG_MAX_ENTRIES)
    clips_raw = _req_list(status, 'clips', 'store set')
    if len(clips_raw) != clip_count:
        raise Unsupported('store set clipCount does not match clips length')

    source_plan = _relative_path(status.get('sourceBakePlan'),
                                 'store set.sourceBakePlan')
    source_plan_sha = _req_sha(status, 'sourceBakePlanSha256', 'store set')

    clips = []
    seen_keys = set()
    for index, raw_clip in enumerate(clips_raw):
        if not isinstance(raw_clip, dict):
            raise Unsupported(f'store set.clips[{index}] is not an object')
        clip = _load_clip(stores_root, raw_clip, f'store set.clips[{index}]')
        if clip['key'] in seen_keys:
            raise Unsupported(f'duplicate resourceKey: {clip["key"]}')
        seen_keys.add(clip['key'])
        clips.append(clip)

    clips.sort(key=lambda item: item['key_bytes'])
    return status, status_sha, status_bytes, source_plan, source_plan_sha, clips


def _load_clip(stores_root: Path, clip, label: str):
    key = _req_str(clip, 'resourceKey', label)
    key_bytes = _canonical_key(key)
    store_text = _relative_path(clip.get('store'), f'{label}.store')
    bake_text = _relative_path(clip.get('bake'), f'{label}.bake')
    if 'prepare' not in clip:
        raise Unsupported(f'{label}.prepare is missing')
    if clip['prepare'] is None:
        prepare = None
    else:
        prepare = _relative_path(clip['prepare'], f'{label}.prepare')

    video_au = _req_int(clip, 'videoAU', label, 1, UINT32_MAX)
    audio_packets = _req_int(clip, 'audioPackets', label, 1, UINT32_MAX)
    clip_duration = _req_int(clip, 'clipDurationUs', label, 1, INT64_MAX)
    index_sha = _req_sha(clip, 'indexSha256', label)

    store_name = Path(store_text).name
    if not store_name or store_name in ('.', '..'):
        raise Unsupported(f'{label}.store has no usable store directory')
    store_dir = stores_root / store_name
    _directory(store_dir, f'{label}.store')

    store_status, store_status_sha, _ = _read_json(
        store_dir / 'status.json', f'{label}.store status')
    if store_status.get('schema') != SCHEMA_STORE_STATUS:
        raise Unsupported(f'{label}.store status schema is not '
                          f'{SCHEMA_STORE_STATUS}')
    if store_status.get('status') != 'complete':
        raise Unsupported(f'{label}.store status is not complete')
    if store_status.get('scopeComplete') is not True:
        raise Unsupported(f'{label}.store scopeComplete is not true')
    if store_status.get('gameComplete') is not False:
        raise Unsupported(f'{label}.store gameComplete is not false')
    if store_status.get('nativeStorePrepared') is not True:
        raise Unsupported(f'{label}.store nativeStorePrepared is not true')
    if ('partial' in store_status and store_status['partial'] is not None):
        raise Unsupported(f'{label}.store partial is not null')
    _reject_false_claims(store_status, f'{label}.store')
    _reject_nonpending_runtime(store_status, f'{label}.store')
    if ('provenance' in store_status and
            store_status['provenance'] != 'provenance.json'):
        raise Unsupported(f'{label}.store provenance name is not '
                          'provenance.json')

    if _req_str(store_status, 'resourceKey', f'{label}.store') != key:
        raise Unsupported(f'{label}.store resourceKey disagrees with the set')
    if _req_str(store_status, 'clip', f'{label}.store') != 'clip.idx':
        raise Unsupported(f'{label}.store clip name is not clip.idx')
    if _req_str(store_status, 'video', f'{label}.store') != 'video.h264':
        raise Unsupported(f'{label}.store video name is not video.h264')
    if _req_str(store_status, 'audio', f'{label}.store') != 'audio.aac':
        raise Unsupported(f'{label}.store audio name is not audio.aac')

    if _req_int(store_status, 'videoCount', f'{label}.store', 1,
                UINT32_MAX) != video_au:
        raise Unsupported(f'{label}.store videoCount disagrees with the set')
    if _req_int(store_status, 'audioCount', f'{label}.store', 1,
                UINT32_MAX) != audio_packets:
        raise Unsupported(f'{label}.store audioCount disagrees with the set')
    if _req_int(store_status, 'clipDurationUs', f'{label}.store', 1,
                INT64_MAX) != clip_duration:
        raise Unsupported(f'{label}.store clipDurationUs disagrees with the set')
    if _req_sha(store_status, 'clipIndexSha256',
                f'{label}.store') != index_sha:
        raise Unsupported(f'{label}.store clipIndexSha256 disagrees with the set')

    clip_index_bytes = _req_int(store_status, 'clipIndexBytes',
                                f'{label}.store', 1, INT64_MAX)
    video_file_bytes = _req_int(store_status, 'videoFileBytes',
                                f'{label}.store', 1, INT64_MAX)
    audio_file_bytes = _req_int(store_status, 'audioFileBytes',
                                f'{label}.store', 1, INT64_MAX)
    video_sha = _req_sha(store_status, 'videoSha256', f'{label}.store')
    audio_sha = _req_sha(store_status, 'audioSha256', f'{label}.store')

    index_path = store_dir / 'clip.idx'
    video_path = store_dir / 'video.h264'
    audio_path = store_dir / 'audio.aac'
    index_info = _regular(index_path, f'{label}.clip.idx')
    video_info = _regular(video_path, f'{label}.video.h264')
    audio_info = _regular(audio_path, f'{label}.audio.aac')
    if index_info.st_size != clip_index_bytes:
        raise CatalogFailure(
            f'{label}.clip.idx length {index_info.st_size} does not match '
            f'status {clip_index_bytes}')
    if video_info.st_size != video_file_bytes:
        raise CatalogFailure(
            f'{label}.video.h264 length {video_info.st_size} does not match '
            f'status {video_file_bytes}')
    if audio_info.st_size != audio_file_bytes:
        raise CatalogFailure(
            f'{label}.audio.aac length {audio_info.st_size} does not match '
            f'status {audio_file_bytes}')

    header = _validate_store_index(
        index_path, index_info.st_size, clip_duration, video_au, audio_packets,
        video_file_bytes, audio_file_bytes, index_sha, label)
    provenance_sha, _ = _validate_provenance(
        store_dir / 'provenance.json', key, index_sha, clip_index_bytes,
        video_file_bytes, audio_file_bytes, video_sha, audio_sha, header,
        video_au, audio_packets, label)

    return {
        'key': key,
        'key_bytes': key_bytes,
        'dir': _clip_dir(key),
        'store': store_text,
        'bake': bake_text,
        'prepare': prepare,
        'store_status_sha256': store_status_sha,
        'provenance_sha256': provenance_sha,
        'index_sha256': index_sha,
        'video_sha256': video_sha,
        'audio_sha256': audio_sha,
        'video_au': video_au,
        'audio_packets': audio_packets,
        'clip_duration_us': clip_duration,
        'files': [
            {'name': 'clip.idx', 'path': index_path,
             'bytes': clip_index_bytes, 'sha256': index_sha},
            {'name': 'video.h264', 'path': video_path,
             'bytes': video_file_bytes, 'sha256': video_sha},
            {'name': 'audio.aac', 'path': audio_path,
             'bytes': audio_file_bytes, 'sha256': audio_sha},
        ],
    }


def _validate_store_index(index_path: Path, index_bytes: int,
                          clip_duration: int, video_au: int,
                          audio_packets: int, video_file_bytes: int,
                          audio_file_bytes: int, index_sha: str,
                          label: str):
    if index_bytes < STORE_HEADER_BYTES:
        raise Unsupported(f'{label}.clip.idx is shorter than its header')
    try:
        with index_path.open('rb') as handle:
            header = handle.read(STORE_HEADER_BYTES)
    except OSError as exc:
        raise CatalogFailure(f'cannot read {label}.clip.idx: {exc}') from exc
    if len(header) != STORE_HEADER_BYTES:
        raise CatalogFailure(f'{label}.clip.idx short header read')
    try:
        fields = STORE_HEADER_STRUCT.unpack(header)
    except struct.error as exc:
        raise Unsupported(f'{label}.clip.idx header is not 96 bytes: {exc}') from exc
    (magic, version, header_bytes, flags, width, height, audio_rate,
     audio_channels, video_count, audio_count, packet_bytes, duration,
     video_bytes, audio_bytes, video_index_offset, audio_index_offset,
     asc_value, asc_bytes) = fields

    if magic != STORE_MAGIC:
        raise Unsupported(f'{label}.clip.idx magic is not VMOV')
    if version != STORE_VERSION:
        raise Unsupported(f'{label}.clip.idx version is not {STORE_VERSION}')
    if header_bytes != STORE_HEADER_BYTES:
        raise Unsupported(f'{label}.clip.idx headerBytes is not '
                          f'{STORE_HEADER_BYTES}')
    if packet_bytes != STORE_RECORD_BYTES:
        raise Unsupported(f'{label}.clip.idx recordBytes is not '
                          f'{STORE_RECORD_BYTES}')
    if flags & ~0x3:
        raise Unsupported(f'{label}.clip.idx has unknown track flags')
    if bool(flags & 0x1) != (video_count > 0):
        raise Unsupported(f'{label}.clip.idx video flag/count disagree')
    if bool(flags & 0x2) != (audio_count > 0):
        raise Unsupported(f'{label}.clip.idx audio flag/count disagree')
    if video_count == 0 and audio_count == 0:
        raise Unsupported(f'{label}.clip.idx has no tracks')
    if video_count != video_au:
        raise Unsupported(f'{label}.clip.idx videoCount disagrees with the set')
    if audio_count != audio_packets:
        raise Unsupported(f'{label}.clip.idx audioCount disagrees with the set')
    if duration != clip_duration:
        raise Unsupported(f'{label}.clip.idx duration disagrees with the set')
    if video_bytes != video_file_bytes:
        raise Unsupported(f'{label}.clip.idx video bytes disagree with status')
    if audio_bytes != audio_file_bytes:
        raise Unsupported(f'{label}.clip.idx audio bytes disagree with status')
    if video_index_offset != STORE_HEADER_BYTES:
        raise Unsupported(f'{label}.clip.idx video index offset is not 96')
    if audio_index_offset != (STORE_HEADER_BYTES +
                              STORE_RECORD_BYTES * video_count):
        raise Unsupported(f'{label}.clip.idx audio index offset is inconsistent')
    total_records = video_count + audio_count
    expected_bytes = STORE_HEADER_BYTES + STORE_RECORD_BYTES * total_records
    if index_bytes != expected_bytes:
        raise Unsupported(
            f'{label}.clip.idx length {index_bytes} is not '
            f'96 + 64*{total_records} = {expected_bytes}')
    if video_count > 0 and (width == 0 or height == 0):
        raise Unsupported(f'{label}.clip.idx has empty video dimensions')
    if audio_count > 0:
        if audio_rate != 48000 or audio_channels != 2:
            raise Unsupported(f'{label}.clip.idx audio format is not 48k stereo')
        if asc_bytes != 2 or asc_value != 0x9011:
            raise Unsupported(f'{label}.clip.idx AAC ASC is not 0x9011')
    elif asc_bytes != 0 or asc_value != 0:
        raise Unsupported(f'{label}.clip.idx has an ASC without audio')
    actual_index_sha, actual_index_bytes = _sha256_file(
        index_path, f'{label}.clip.idx')
    if actual_index_bytes != index_bytes or actual_index_sha != index_sha:
        raise CatalogFailure(f'{label}.clip.idx SHA-256 disagrees with status')
    return {
        'magic': magic, 'version': version, 'header_bytes': header_bytes,
        'flags': flags, 'width': width, 'height': height,
        'audio_rate': audio_rate, 'audio_channels': audio_channels,
        'video_count': video_count, 'audio_count': audio_count,
        'packet_bytes': packet_bytes, 'duration': duration,
        'video_bytes': video_bytes, 'audio_bytes': audio_bytes,
        'video_index_offset': video_index_offset,
        'audio_index_offset': audio_index_offset,
        'asc_value': asc_value, 'asc_bytes': asc_bytes,
    }


def _validate_provenance(path: Path, key: str, index_sha: str,
                         index_bytes: int, video_file_bytes: int,
                         audio_file_bytes: int, video_sha: str,
                         audio_sha: str, header, video_count: int,
                         audio_count: int, label: str):
    prov, prov_sha, _ = _read_json(path, f'{label}.provenance')
    if prov.get('schema') != SCHEMA_STORE_PROVENANCE:
        raise Unsupported(f'{label}.provenance schema is not '
                          f'{SCHEMA_STORE_PROVENANCE}')
    if _req_str(prov, 'resourceKey', f'{label}.provenance') != key:
        raise Unsupported(f'{label}.provenance resourceKey disagrees')
    clip_index = _req_dict(prov, 'clipIndex', f'{label}.provenance')
    if _req_str(clip_index, 'file',
                f'{label}.provenance.clipIndex') != 'clip.idx':
        raise Unsupported(f'{label}.provenance clipIndex.file is not clip.idx')
    if _req_int(clip_index, 'bytes', f'{label}.provenance.clipIndex',
                1, INT64_MAX) != index_bytes:
        raise Unsupported(f'{label}.provenance clipIndex.bytes disagrees')
    if _req_sha(clip_index, 'sha256',
                f'{label}.provenance.clipIndex') != index_sha:
        raise Unsupported(f'{label}.provenance clipIndex.sha256 disagrees')
    if _req_int(clip_index, 'headerBytes', f'{label}.provenance.clipIndex',
                1, UINT32_MAX) != STORE_HEADER_BYTES:
        raise Unsupported(f'{label}.provenance clipIndex.headerBytes disagrees')
    if _req_int(clip_index, 'recordBytes', f'{label}.provenance.clipIndex',
                1, UINT32_MAX) != STORE_RECORD_BYTES:
        raise Unsupported(f'{label}.provenance clipIndex.recordBytes disagrees')
    if _req_int(clip_index, 'version', f'{label}.provenance.clipIndex',
                0, UINT32_MAX) != STORE_VERSION:
        raise Unsupported(f'{label}.provenance clipIndex.version disagrees')
    if _req_int(clip_index, 'flags', f'{label}.provenance.clipIndex',
                0, UINT32_MAX) != header['flags']:
        raise Unsupported(f'{label}.provenance clipIndex.flags disagrees')
    if _req_int(clip_index, 'videoIndexOffset',
                f'{label}.provenance.clipIndex', 0, INT64_MAX) != \
            header['video_index_offset']:
        raise Unsupported(f'{label}.provenance video offset disagrees')
    if _req_int(clip_index, 'audioIndexOffset',
                f'{label}.provenance.clipIndex', 0, INT64_MAX) != \
            header['audio_index_offset']:
        raise Unsupported(f'{label}.provenance audio offset disagrees')

    streams = _req_dict(prov, 'streams', f'{label}.provenance')
    video = _req_dict(streams, 'video', f'{label}.provenance.streams')
    audio = _req_dict(streams, 'audio', f'{label}.provenance.streams')
    if _req_str(video, 'file',
                f'{label}.provenance.streams.video') != 'video.h264':
        raise Unsupported(f'{label}.provenance video file is not video.h264')
    if _req_int(video, 'bytes', f'{label}.provenance.streams.video',
                1, INT64_MAX) != video_file_bytes:
        raise Unsupported(f'{label}.provenance video bytes disagree')
    if _req_sha(video, 'sha256',
                f'{label}.provenance.streams.video') != video_sha:
        raise Unsupported(f'{label}.provenance video sha disagrees')
    if _req_int(video, 'packetCount', f'{label}.provenance.streams.video',
                1, UINT32_MAX) != video_count:
        raise Unsupported(f'{label}.provenance video count disagrees')
    if _req_str(audio, 'file',
                f'{label}.provenance.streams.audio') != 'audio.aac':
        raise Unsupported(f'{label}.provenance audio file is not audio.aac')
    if _req_int(audio, 'bytes', f'{label}.provenance.streams.audio',
                1, INT64_MAX) != audio_file_bytes:
        raise Unsupported(f'{label}.provenance audio bytes disagree')
    if _req_sha(audio, 'sha256',
                f'{label}.provenance.streams.audio') != audio_sha:
        raise Unsupported(f'{label}.provenance audio sha disagrees')
    if _req_int(audio, 'packetCount', f'{label}.provenance.streams.audio',
                1, UINT32_MAX) != audio_count:
        raise Unsupported(f'{label}.provenance audio count disagrees')
    return prov_sha, prov


def _copy_file(src: Path, dst: Path, expected_bytes: int, expected_sha: str,
               aggregate, label: str):
    if src.is_symlink():
        raise CatalogFailure(f'{label} is a symlink, refusing: {src}')
    digest = hashlib.sha256()
    copied = 0
    try:
        with src.open('rb') as reader, dst.open('xb') as writer:
            while True:
                chunk = reader.read(1 << 20)
                if not chunk:
                    break
                copied += len(chunk)
                if copied > expected_bytes:
                    raise CatalogFailure(
                        f'{label} is longer than its status length')
                digest.update(chunk)
                written = writer.write(chunk)
                if written != len(chunk):
                    raise CatalogFailure(
                        f'{label} short copy write: {written} of {len(chunk)}')
        if copied != expected_bytes:
            raise CatalogFailure(
                f'{label} copied {copied} bytes, status says {expected_bytes}')
    except OSError as exc:
        raise CatalogFailure(f'cannot copy {label}: {exc}') from exc

    source_sha = digest.hexdigest()
    if source_sha != expected_sha:
        raise CatalogFailure(
            f'{label} source SHA-256 {source_sha} does not match status '
            f'{expected_sha}')
    dest_sha, dest_bytes = _hash_file_with_aggregate(dst, aggregate, label)
    if dest_bytes != expected_bytes or dest_sha != expected_sha:
        raise CatalogFailure(
            f'{label} read-back length/SHA-256 does not match status')
    return dest_bytes, dest_sha


def _hash_file_with_aggregate(path: Path, aggregate, label: str):
    digest = hashlib.sha256()
    size = 0
    if path.is_symlink():
        raise CatalogFailure(f'{label} read-back is a symlink: {path}')
    try:
        with path.open('rb') as handle:
            while True:
                chunk = handle.read(1 << 20)
                if not chunk:
                    break
                digest.update(chunk)
                aggregate.update(chunk)
                size += len(chunk)
    except OSError as exc:
        raise CatalogFailure(f'cannot read back {label}: {exc}') from exc
    return digest.hexdigest(), size


def _mkdir(path: Path, label: str) -> None:
    try:
        path.mkdir()
    except FileExistsError as exc:
        raise CatalogFailure(f'{label} already exists: {path}') from exc
    except OSError as exc:
        raise CatalogFailure(f'cannot create {label} {path}: {exc}') from exc


def _copy_clips(work: Path, clips):
    clips_root = work / 'clips'
    _mkdir(clips_root, 'clips directory')
    aggregate = hashlib.sha256()
    total_copied = 0
    for clip in clips:
        dest_dir = work / clip['dir']
        _mkdir(dest_dir, f'{clip["key"]} directory')
        copied_for_clip = 0
        for file_info in clip['files']:
            src = file_info['path']
            info = _regular(src, f'{clip["key"]} {file_info["name"]}')
            if info.st_size != file_info['bytes']:
                raise CatalogFailure(
                    f'{clip["key"]} {file_info["name"]} length changed: '
                    f'{info.st_size} != {file_info["bytes"]}')
            dest = dest_dir / file_info['name']
            dest_bytes, dest_sha = _copy_file(
                src, dest, file_info['bytes'], file_info['sha256'],
                aggregate, f'{clip["key"]} {file_info["name"]}')
            file_info['dest_bytes'] = dest_bytes
            file_info['dest_sha256'] = dest_sha
            copied_for_clip += dest_bytes
        clip['copied_bytes'] = copied_for_clip
        total_copied += copied_for_clip
    return total_copied, aggregate.hexdigest()


def _build_catalog(clips) -> bytes:
    count = len(clips)
    if count < CATALOG_MIN_ENTRIES or count > CATALOG_MAX_ENTRIES:
        raise Unsupported(
            f'MVMC v1 supports {CATALOG_MIN_ENTRIES}..'
            f'{CATALOG_MAX_ENTRIES} records, got {count}')
    header = CATALOG_HEADER_STRUCT.pack(
        CATALOG_MAGIC, CATALOG_VERSION, CATALOG_HEADER_BYTES, count,
        CATALOG_RECORD_BYTES)
    records = bytearray()
    previous = None
    for clip in clips:
        key_bytes = clip['key_bytes']
        directory = clip['dir']
        if len(key_bytes) >= CATALOG_KEY_BYTES:
            raise Unsupported(f'catalog key is too long: {clip["key"]}')
        if previous is not None and key_bytes <= previous:
            raise CatalogFailure('catalog keys are not strictly ascending')
        directory_bytes = directory.encode('ascii')
        if len(directory_bytes) != CATALOG_DIR_VALUE_BYTES:
            raise CatalogFailure('catalog directory is not 70 bytes')
        if directory != _clip_dir(clip['key']):
            raise CatalogFailure('catalog directory is not key SHA-256')
        records += key_bytes
        records += b'\0' * (CATALOG_KEY_BYTES - len(key_bytes))
        records += directory_bytes
        records += b'\0' * (CATALOG_DIR_BYTES - len(directory_bytes))
        previous = key_bytes
    return header + bytes(records)


def _field_value(field: bytes, label: str) -> bytes:
    nul = field.find(b'\0')
    if nul < 0:
        raise CatalogFailure(f'catalog {label} has no NUL terminator')
    if any(value != 0 for value in field[nul + 1:]):
        raise CatalogFailure(f'catalog {label} has non-zero NUL padding')
    return field[:nul]


def _parse_catalog(path: Path):
    _regular(path, 'catalog.bin')
    try:
        raw = path.read_bytes()
    except OSError as exc:
        raise CatalogFailure(f'cannot read back catalog.bin: {exc}') from exc
    if len(raw) < CATALOG_HEADER_BYTES:
        raise CatalogFailure('catalog.bin is shorter than 16 bytes')
    try:
        magic, version, header_bytes, count, record_bytes = \
            CATALOG_HEADER_STRUCT.unpack(raw[:CATALOG_HEADER_BYTES])
    except struct.error as exc:
        raise CatalogFailure(f'catalog.bin header cannot be parsed: {exc}') from exc
    if magic != CATALOG_MAGIC:
        raise CatalogFailure('catalog.bin magic is not MVMC')
    if version != CATALOG_VERSION:
        raise CatalogFailure('catalog.bin version is not 1')
    if header_bytes != CATALOG_HEADER_BYTES:
        raise CatalogFailure('catalog.bin headerBytes is not 16')
    if record_bytes != CATALOG_RECORD_BYTES:
        raise CatalogFailure('catalog.bin recordBytes is not 160')
    if count < CATALOG_MIN_ENTRIES or count > CATALOG_MAX_ENTRIES:
        raise CatalogFailure(
            f'catalog.bin count {count} is outside '
            f'{CATALOG_MIN_ENTRIES}..{CATALOG_MAX_ENTRIES}')
    expected = CATALOG_HEADER_BYTES + count * CATALOG_RECORD_BYTES
    if len(raw) != expected:
        raise CatalogFailure(
            f'catalog.bin length {len(raw)} is not '
            f'16 + 160*{count} = {expected}')
    entries = []
    previous = None
    for index in range(count):
        offset = CATALOG_HEADER_BYTES + index * CATALOG_RECORD_BYTES
        record = raw[offset:offset + CATALOG_RECORD_BYTES]
        key_bytes = _field_value(record[:CATALOG_KEY_BYTES], 'key')
        dir_bytes = _field_value(record[CATALOG_KEY_BYTES:], 'directory')
        try:
            key = key_bytes.decode('utf-8')
        except UnicodeDecodeError as exc:
            raise CatalogFailure(f'catalog.bin key {index} is not UTF-8') from exc
        try:
            _canonical_key(key)
        except Unsupported as exc:
            raise CatalogFailure(
                f'catalog.bin key {index} is not canonical: {exc}') from exc
        expected_dir = _clip_dir(key).encode('ascii')
        if dir_bytes != expected_dir:
            raise CatalogFailure(
                f'catalog.bin key {index} directory is not clips/<sha256>')
        if previous is not None and key_bytes <= previous:
            raise CatalogFailure('catalog.bin keys are not strictly ascending')
        entries.append((key, expected_dir.decode('ascii')))
        previous = key_bytes
    return {
        'count': count,
        'bytes': len(raw),
        'sha256': hashlib.sha256(raw).hexdigest(),
        'entries': entries,
    }


def _is_ancestor(parent: Path, child: Path) -> bool:
    return parent == child or parent in child.parents


def _check_paths(stores: Path, out: Path):
    if stores.is_symlink():
        raise ConfigError(f'stores input is a symlink, refusing: {stores}')
    try:
        stores_info = stores.stat()
    except OSError as exc:
        raise ConfigError(f'stores input cannot be statted: {stores}: {exc}') from exc
    if not stat_module.S_ISDIR(stores_info.st_mode):
        raise ConfigError(f'stores input is not a directory: {stores}')

    if out.is_symlink():
        raise ConfigError(f'output is a symlink, refusing: {out}')
    if os.path.lexists(out):
        raise ConfigError(f'output already exists, refusing to reuse: {out}')
    requested_work = Path(str(out) + '.partial')
    if requested_work.is_symlink():
        raise ConfigError(f'partial output is a symlink, refusing: '
                          f'{requested_work}')
    if os.path.lexists(requested_work):
        raise ConfigError(f'partial output already exists: {requested_work}')

    out_abs = out.resolve()
    if out_abs.name in ('', '.', '..'):
        raise ConfigError(f'output has no usable directory name: {out}')
    if os.path.lexists(out_abs):
        raise ConfigError(f'output already exists, refusing to reuse: {out_abs}')
    work = Path(str(out_abs) + '.partial')
    if os.path.lexists(work):
        raise ConfigError(f'partial output already exists: {work}')

    parent = out_abs.parent
    if parent.is_symlink():
        raise ConfigError(f'output parent is a symlink, refusing: {parent}')
    try:
        parent_info = parent.stat()
    except OSError as exc:
        raise ConfigError(f'output parent cannot be statted: {parent}: '
                          f'{exc}') from exc
    if not stat_module.S_ISDIR(parent_info.st_mode):
        raise ConfigError(f'output parent is not a directory: {parent}')

    stores_abs = stores.resolve()
    if _is_ancestor(stores_abs, out_abs) or _is_ancestor(out_abs, stores_abs):
        raise ConfigError('stores input and output are ancestors of each other')
    if _is_ancestor(stores_abs, work) or _is_ancestor(work, stores_abs):
        raise ConfigError('stores input and partial output are ancestors of '
                          'each other')
    return stores_abs, out_abs, work


def _build_manifest(set_sha: str, source_plan: str,
                    source_plan_sha: str, clips, catalog_info,
                    copied_bytes: int, data_sha: str,
                    producer_sha: str):
    clip_manifest = []
    for clip in clips:
        files = []
        for file_info in clip['files']:
            files.append({
                'name': file_info['name'],
                'bytes': file_info['dest_bytes'],
                'sha256': file_info['dest_sha256'],
            })
        clip_manifest.append({
            'resourceKey': clip['key'],
            'directory': clip['dir'],
            'sourceStore': clip['store'],
            'sourceBake': clip['bake'],
            'prepare': clip['prepare'],
            'sourceStoreStatusSha256': clip['store_status_sha256'],
            'sourceProvenanceSha256': clip['provenance_sha256'],
            'indexSha256': clip['index_sha256'],
            'videoSha256': clip['video_sha256'],
            'audioSha256': clip['audio_sha256'],
            'copiedBytes': clip['copied_bytes'],
            'files': files,
        })
    return {
        'schema': CATALOG_SCHEMA,
        'status': 'complete',
        'scope': ('complete offline nativeNX/movie media subtree only; the '
                  'catalog binds resource keys to copied native clip '
                  'directories'),
        'scopeComplete': True,
        'gameComplete': False,
        'catalog': {
            'file': 'catalog.bin',
            'bytes': catalog_info['bytes'],
            'sha256': catalog_info['sha256'],
            'magic': 'MVMC',
            'version': CATALOG_VERSION,
            'headerBytes': CATALOG_HEADER_BYTES,
            'recordBytes': CATALOG_RECORD_BYTES,
            'count': catalog_info['count'],
            'minEntries': CATALOG_MIN_ENTRIES,
            'maxEntries': CATALOG_MAX_ENTRIES,
        },
        'clipCount': len(clips),
        'copiedBytes': copied_bytes,
        'dataSha256': data_sha,
        'dataSha256Algorithm': ('SHA-256 over each copied clip.idx, '
                                'video.h264, audio.aac in ascending '
                                'resourceKey order'),
        'sourceProvenance': {
            'producer': 'tools/mhxx/vita_movie_store.py',
            'producerSha256': producer_sha,
            'storeSetStatus': 'status.json',
            'storeSetStatusSha256': set_sha,
            'sourceBakePlan': source_plan,
            'sourceBakePlanSha256': source_plan_sha,
        },
        'clips': clip_manifest,
        'extractor': 'pending',
        'decoder': 'pending',
        'audioOutput': 'pending',
        'gxm': 'pending',
        'runtimeIntegration': 'pending',
        'hardwareDecodeProven': False,
        'playable': False,
        'notProven': [
            'Extractor/AvPlayer wiring and movie submission',
            'H.264/Vita hardware decode and frame storage',
            'AAC audio output and A/V synchronization',
            'GXM presentation, CG playback and full-game completeness',
        ],
    }


def _write_failure(work: Path, stage: str, status: str, exc: Exception) -> None:
    try:
        if not work.is_dir():
            return
        payload = {
            'schema': CATALOG_STATUS_SCHEMA,
            'status': status,
            'stage': stage,
            'reason': str(exc),
            'scopeComplete': False,
            'gameComplete': False,
            'retry': False,
            'cleanup': False,
        }
        _write_json(work / 'status.json', payload, 'w')
    except Exception as status_exc:
        _error(f'vita_media_catalog: cannot write failure status: '
               f'{status_exc}')


def run(args) -> int:
    stores = Path(args.stores)
    out = Path(args.out)
    stores_abs, out_abs, work = _check_paths(stores, out)
    try:
        work.mkdir()
    except FileExistsError as exc:
        raise ConfigError(f'partial output already exists: {work}') from exc
    except OSError as exc:
        raise CatalogFailure(f'cannot create partial output {work}: {exc}') from exc

    stage = 'load_store_set'
    try:
        (set_status, set_sha, _set_bytes, source_plan, source_plan_sha,
         clips) = _load_set(stores_abs)

        stage = 'copy_clips'
        copied_bytes, data_sha = _copy_clips(work, clips)

        stage = 'write_catalog'
        catalog_data = _build_catalog(clips)
        _write_bytes(work / 'catalog.bin', catalog_data)

        stage = 'readback_catalog'
        catalog_info = _parse_catalog(work / 'catalog.bin')
        expected_entries = [(clip['key'], clip['dir']) for clip in clips]
        if catalog_info['entries'] != expected_entries:
            raise CatalogFailure(
                'catalog.bin read-back records differ from the copied clips')
        if catalog_info['sha256'] != hashlib.sha256(catalog_data).hexdigest():
            raise CatalogFailure(
                'catalog.bin read-back SHA-256 differs from the written bytes')

        stage = 'write_manifest'
        producer_sha, _ = _sha256_file(_PRODUCER_PATH, 'producer')
        manifest = _build_manifest(
            set_sha, source_plan, source_plan_sha, clips,
            catalog_info, copied_bytes, data_sha, producer_sha)
        _write_json(work / 'manifest.json', manifest, 'x')
        _write_json(work / 'status.json', manifest, 'x')

        summary = {
            'status': 'complete',
            'out': str(out_abs),
            'clipCount': len(clips),
            'catalogBytes': catalog_info['bytes'],
            'catalogSha256': catalog_info['sha256'],
            'copiedBytes': copied_bytes,
            'dataSha256': data_sha,
            'scopeComplete': True,
            'gameComplete': False,
        }

        stage = 'publish'
        if os.path.lexists(out_abs):
            raise CatalogFailure(
                f'output appeared during the run; refusing to overwrite: '
                f'{out_abs}')
        try:
            os.rename(work, out_abs)
        except OSError as exc:
            raise CatalogFailure(f'cannot publish {out_abs}: {exc}') from exc
    except ConfigError as exc:
        _write_failure(work, stage, 'config_error', exc)
        _error(f'vita_media_catalog: config error at {stage}: {exc}')
        return 2
    except Unsupported as exc:
        _write_failure(work, stage, 'unsupported', exc)
        _error(f'vita_media_catalog: unsupported at {stage}: {exc}')
        return 3
    except CatalogFailure as exc:
        _write_failure(work, stage, 'failed', exc)
        _error(f'vita_media_catalog: failed at {stage}: {exc}')
        return 4
    except Exception as exc:  # noqa: BLE001
        _write_failure(work, stage, 'failed', exc)
        _error(f'vita_media_catalog: fatal at {stage}: '
               f'{type(exc).__name__}: {exc}')
        return 4

    print(json.dumps(summary, ensure_ascii=False, sort_keys=True))
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description=('Build the offline MVMC movie resource-key catalog and '
                     'copy only the three native store files.'))
    parser.add_argument('--stores', required=True,
                        help='successful mhgu-vita-movie-store-set/1 directory')
    parser.add_argument('--out', required=True,
                        help='new output directory; must not exist')
    args = parser.parse_args(argv)
    try:
        return run(args)
    except ConfigError as exc:
        _error(f'vita_media_catalog: {exc}')
        return 2
    except Unsupported as exc:
        _error(f'vita_media_catalog: unsupported: {exc}')
        return 3
    except CatalogFailure as exc:
        _error(f'vita_media_catalog: failed: {exc}')
        return 4
    except Exception as exc:  # noqa: BLE001
        _error(f'vita_media_catalog: fatal: {type(exc).__name__}: {exc}')
        return 4


if __name__ == '__main__':
    raise SystemExit(main())
