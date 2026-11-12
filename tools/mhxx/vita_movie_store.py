#!/usr/bin/env python3
"""Build the on-device direct-file movie packet store for one prepared clip.

The tool consumes the successful offline bake produced by tools/mhxx/vita_movie.py
(and, for a compatibility clip, the successful prepare directory produced by
tools/mhxx/vita_movie_prepare.py).  It copies the already-demuxed native
video.h264/audio.aac streams byte for byte and writes a little-endian clip.idx
whose 96-byte header and 64-byte records are the runtime contract.  It never
reads an MP4 packet, never invokes ffmpeg/ffprobe, never builds ROMFS/ZIP/VPK
and never claims decoder, extractor, audio-output, A/V-sync, CG playback or
hardware-decode support.

The output directory is staged as <out>.partial and published with one rename.
A failed run keeps the staged directory and a status.json with status=false and
the real stage/error; it does not retry, delete or overwrite an existing output.
Source files are opened read-only only.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import stat as stat_module
import struct
import sys
from pathlib import Path

HEADER_STRUCT = struct.Struct('<4sHH8Iq6Q')
RECORD_STRUCT = struct.Struct('<QQqqIIQIIII')
assert HEADER_STRUCT.size == 96, 'clip.idx header must be 96 bytes'
assert RECORD_STRUCT.size == 64, 'clip.idx packet record must be 64 bytes'

MAGIC = b'VMOV'
VERSION = 1
HEADER_BYTES = 96
RECORD_BYTES = 64
UINT32_MAX = (1 << 32) - 1
UINT64_MAX = (1 << 64) - 1
INT64_MAX = (1 << 63) - 1
INT64_MIN = -(1 << 63)
ASC_BYTES = bytes((0x11, 0x90))
ASC_LITTLE = int.from_bytes(ASC_BYTES, 'little')
assert ASC_LITTLE == 0x9011

SCHEMA_BAKE = 'mhxx-vita-movie-offline/1'
SCHEMA_BAKE_STATUS = 'mhxx-vita-movie-status/1'
SCHEMA_PREPARE = 'mhxx-vita-movie-prepare/1'
SCHEMA_PREPARE_STATUS = 'mhxx-vita-movie-prepare-status/1'
SCHEMA_STORE_STATUS = 'mhxx-vita-movie-store-status/1'
SCHEMA_STORE_PROVENANCE = 'mhxx-vita-movie-store-provenance/1'


class ConfigError(Exception):
    pass


class Unsupported(Exception):
    pass


class StoreFailure(Exception):
    pass


def _json_text(value) -> str:
    return json.dumps(value, ensure_ascii=False, indent=2, sort_keys=True) + '\n'


def _write_json(path: Path, value, mode: str = 'x') -> None:
    text = _json_text(value)
    try:
        with path.open(mode, encoding='utf-8', newline='\n') as handle:
            handle.write(text)
    except OSError as exc:
        raise StoreFailure(f'cannot write {path}: {exc}') from exc


def _write_bytes(path: Path, data: bytes) -> None:
    try:
        with path.open('xb') as handle:
            handle.write(data)
    except OSError as exc:
        raise StoreFailure(f'cannot write {path}: {exc}') from exc


def _regular(path: Path, label: str, max_bytes=None) -> os.stat_result:
    if path.is_symlink():
        raise StoreFailure(f'{label} is a symlink, refusing: {path}')
    try:
        info = path.stat()
    except OSError as exc:
        raise StoreFailure(f'{label} cannot be statted: {path}: {exc}') from exc
    if not stat_module.S_ISREG(info.st_mode):
        raise StoreFailure(f'{label} is not a regular file: {path}')
    if max_bytes is not None and info.st_size > max_bytes:
        raise Unsupported(f'{label} is too large for this schema: {path}')
    return info


def _read_json(path: Path, label: str):
    _regular(path, label, max_bytes=4 << 20)
    try:
        raw = path.read_bytes()
    except OSError as exc:
        raise StoreFailure(f'cannot read {label} {path}: {exc}') from exc
    try:
        value = json.loads(raw.decode('utf-8'))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise Unsupported(f'{label} is not valid UTF-8 JSON: {path}: {exc}') from exc
    if not isinstance(value, dict):
        raise Unsupported(f'{label} is not a JSON object: {path}')
    return value, hashlib.sha256(raw).hexdigest(), len(raw)


def _sha256_file(path: Path, label: str):
    digest = hashlib.sha256()
    size = 0
    try:
        with path.open('rb') as handle:
            for chunk in iter(lambda: handle.read(1 << 20), b''):
                digest.update(chunk)
                size += len(chunk)
    except OSError as exc:
        raise StoreFailure(f'cannot read {label} {path}: {exc}') from exc
    return digest.hexdigest(), size


def _as_int(value, context, minimum=None, maximum=None, error: type[Exception] = StoreFailure):
    if isinstance(value, bool) or not isinstance(value, int):
        raise error(f'{context} is not an integer')
    if minimum is not None and value < minimum:
        raise error(f'{context} is below {minimum}')
    if maximum is not None and value > maximum:
        raise error(f'{context} is above {maximum}')
    return value


def _req_dict(value, key, context):
    if not isinstance(value, dict):
        raise Unsupported(f'{context} is not a JSON object')
    item = value.get(key)
    if not isinstance(item, dict):
        raise Unsupported(f'{context}.{key} is missing or not an object')
    return item


def _req_str(value, key, context):
    if not isinstance(value, dict):
        raise Unsupported(f'{context} is not a JSON object')
    item = value.get(key)
    if not isinstance(item, str) or not item:
        raise Unsupported(f'{context}.{key} is missing or not a non-empty string')
    return item


def _req_int(value, key, context, minimum=None, maximum=None):
    if not isinstance(value, dict) or key not in value:
        raise Unsupported(f'{context}.{key} is missing')
    return _as_int(value[key], f'{context}.{key}', minimum, maximum, Unsupported)


def _opt_int(value, key, context, minimum=None, maximum=None):
    if not isinstance(value, dict) or key not in value:
        return None
    return _as_int(value[key], f'{context}.{key}', minimum, maximum, Unsupported)


def _req_sha(value, key, context):
    item = _req_str(value, key, context)
    if len(item) != 64 or any(char not in '0123456789abcdef' for char in item):
        raise Unsupported(f'{context}.{key} is not a lowercase SHA-256 hex string')
    return item


def _req_false(value, key, context):
    if not isinstance(value, dict) or value.get(key) is not False:
        raise Unsupported(f'{context}.{key} must be false')


def _check_success(manifest, status, label, manifest_schema, status_schema):
    if manifest.get('schema') != manifest_schema:
        raise Unsupported(f'{label} manifest schema is not {manifest_schema}')
    if status.get('schema') != status_schema:
        raise Unsupported(f'{label} status schema is not {status_schema}')
    for document, where in ((manifest, f'{label} manifest'),
                            (status, f'{label} status')):
        if document.get('status') != 'complete':
            raise Unsupported(f'{where} status is not complete')
        if document.get('scopeComplete') is not True:
            raise Unsupported(f'{where} scopeComplete is not true')
        if document.get('gameComplete') is not False:
            raise Unsupported(f'{where} gameComplete is not false')
        for capability in ('cgPlaybackProven', 'hardwareDecodeProven',
                           'frameStorageProven'):
            # The producer schema puts these claims in the manifest; the status
            # document may omit them, but any present claim must still be false.
            if document is manifest or capability in document:
                _req_false(document, capability, where)


def _source_record(document, context):
    source = _req_dict(document, 'source', context)
    return {
        'path': _req_str(source, 'path', f'{context}.source'),
        'sha256': _req_sha(source, 'sha256', f'{context}.source'),
        'bytes': _req_int(source, 'bytes', f'{context}.source', 1, INT64_MAX),
    }


def _load_bake(directory: Path):
    manifest, manifest_sha, _ = _read_json(directory / 'manifest.json',
                                            'bake manifest')
    status, status_sha, _ = _read_json(directory / 'status.json',
                                       'bake status')
    _check_success(manifest, status, 'bake', SCHEMA_BAKE, SCHEMA_BAKE_STATUS)
    return manifest, manifest_sha, status_sha


def _validate_bake(manifest):
    source = _source_record(manifest, 'bake')
    native = _req_dict(manifest, 'native', 'bake')
    native_video = _req_dict(native, 'video', 'bake.native')
    native_audio = _req_dict(native, 'audio', 'bake.native')
    if _req_str(native_video, 'file', 'bake.native.video') != 'video.h264':
        raise Unsupported('bake native video file is not video.h264')
    if _req_str(native_audio, 'file', 'bake.native.audio') != 'audio.aac':
        raise Unsupported('bake native audio file is not audio.aac')

    video_bytes = _req_int(native_video, 'bytes', 'bake.native.video',
                           1, INT64_MAX)
    audio_bytes = _req_int(native_audio, 'bytes', 'bake.native.audio',
                           1, INT64_MAX)
    video_sha = _req_sha(native_video, 'sha256', 'bake.native.video')
    audio_sha = _req_sha(native_audio, 'sha256', 'bake.native.audio')
    native_video_count = _req_int(native_video, 'packetCount',
                                  'bake.native.video', 1, UINT32_MAX)
    native_video_units = _req_int(native_video, 'accessUnits',
                                  'bake.native.video', 1, UINT32_MAX)
    native_audio_count = _req_int(native_audio, 'packetCount',
                                  'bake.native.audio', 1, UINT32_MAX)
    native_audio_frames = _req_int(native_audio, 'adtsFrames',
                                   'bake.native.audio', 1, UINT32_MAX)

    video = _req_dict(manifest, 'video', 'bake')
    audio = _req_dict(manifest, 'audio', 'bake')
    video_count = _req_int(video, 'packetCount', 'bake.video', 1, UINT32_MAX)
    video_units = _req_int(video, 'accessUnits', 'bake.video', 1, UINT32_MAX)
    audio_count = _req_int(audio, 'packetCount', 'bake.audio', 1, UINT32_MAX)
    audio_frames = _req_int(audio, 'adtsFrames', 'bake.audio', 1, UINT32_MAX)
    if len({video_count, video_units, native_video_count,
            native_video_units}) != 1:
        raise Unsupported('bake video packet/access-unit counts disagree')
    if len({audio_count, audio_frames, native_audio_count,
            native_audio_frames}) != 1:
        raise Unsupported('bake audio packet/ADTS counts disagree')

    width = _req_int(video, 'width', 'bake.video', 1, UINT32_MAX)
    height = _req_int(video, 'height', 'bake.video', 1, UINT32_MAX)
    sample_rate = _req_int(audio, 'sampleRate', 'bake.audio', 1, UINT32_MAX)
    channels = _req_int(audio, 'channels', 'bake.audio', 1, UINT32_MAX)
    if sample_rate != 48000 or channels != 2:
        raise Unsupported('bake audio is not 48000 Hz stereo')
    if _req_str(audio, 'profile', 'bake.audio') != 'LC':
        raise Unsupported('bake audio profile is not AAC-LC')

    container = _req_dict(manifest, 'container', 'bake')
    container_duration = _opt_int(container, 'durationUs', 'bake.container',
                                  0, INT64_MAX)
    video_duration = _opt_int(video, 'durationUs', 'bake.video', 0, INT64_MAX)
    audio_duration = _opt_int(audio, 'durationUs', 'bake.audio', 0, INT64_MAX)

    declared_headers = None
    raw_headers = native_audio.get('adtsHeaderBytes')
    if raw_headers is not None:
        if not isinstance(raw_headers, list) or not raw_headers:
            raise Unsupported('bake.native.audio.adtsHeaderBytes is not a list')
        declared_headers = sorted({
            _as_int(item, 'bake.native.audio.adtsHeaderBytes[]', 7, 9,
                    Unsupported)
            for item in raw_headers
        })

    return {
        'source': source,
        'native_video': {
            'file': 'video.h264',
            'bytes': video_bytes,
            'sha256': video_sha,
            'packet_count': video_count,
        },
        'native_audio': {
            'file': 'audio.aac',
            'bytes': audio_bytes,
            'sha256': audio_sha,
            'packet_count': audio_count,
        },
        'video_count': video_count,
        'audio_count': audio_count,
        'width': width,
        'height': height,
        'sample_rate': sample_rate,
        'channels': channels,
        'container_duration_us': container_duration,
        'video_duration_us': video_duration,
        'audio_duration_us': audio_duration,
        'adts_header_bytes': declared_headers,
    }


def _prepare_duration(document, key, context):
    item = document.get(key)
    if item is None:
        return None
    if not isinstance(item, dict):
        raise Unsupported(f'{context}.{key} is not an object')
    return _opt_int(item, 'microsecondsInteger',
                    f'{context}.{key}', 0, INT64_MAX)


def _load_prepare(directory: Path, bake_source, resource_key: str):
    manifest, manifest_sha, _ = _read_json(directory / 'manifest.json',
                                            'prepare manifest')
    status, status_sha, _ = _read_json(directory / 'status.json',
                                       'prepare status')
    _check_success(manifest, status, 'prepare', SCHEMA_PREPARE,
                   SCHEMA_PREPARE_STATUS)

    prepared = _req_dict(manifest, 'prepared', 'prepare')
    if _req_str(prepared, 'file', 'prepare.prepared') != 'prepared.mp4':
        raise Unsupported('prepare prepared file is not prepared.mp4')
    prepared_bytes = _req_int(prepared, 'bytes', 'prepare.prepared',
                              1, INT64_MAX)
    prepared_sha = _req_sha(prepared, 'sha256', 'prepare.prepared')
    if prepared_sha != bake_source['sha256'] or \
            prepared_bytes != bake_source['bytes']:
        raise StoreFailure(
            'prepare.prepared sha256/bytes do not equal bake.source')

    prepared_path = directory / 'prepared.mp4'
    info = _regular(prepared_path, 'prepare prepared.mp4')
    if info.st_size != prepared_bytes:
        raise StoreFailure('prepared.mp4 actual byte count differs from manifest')
    actual_sha, actual_bytes = _sha256_file(prepared_path,
                                            'prepare prepared.mp4')
    if actual_sha != prepared_sha or actual_bytes != prepared_bytes:
        raise StoreFailure('prepared.mp4 actual sha256/bytes differ from manifest')

    original = _source_record(manifest, 'prepare')
    original_path = original['path']
    if not (original_path == resource_key or
            original_path.endswith('/' + resource_key)):
        raise Unsupported(
            'prepare.source.path does not end with the supplied resource key')

    clip_duration = _req_dict(manifest, 'clipDuration', 'prepare')
    end = _req_dict(clip_duration, 'end', 'prepare.clipDuration')
    end_us = _req_int(end, 'microsecondsInteger',
                      'prepare.clipDuration.end', 1, INT64_MAX)
    format_us = _prepare_duration(clip_duration, 'sourceFormatDuration',
                                  'prepare.clipDuration')
    audio_us = _prepare_duration(clip_duration, 'sourceAudioDuration',
                                 'prepare.clipDuration')
    if format_us is not None and audio_us is not None and \
            end_us != max(format_us, audio_us):
        raise StoreFailure(
            'prepare.clipDuration.end is not max(sourceFormatDuration, '
            'sourceAudioDuration)')

    return {
        'directory': directory,
        'manifest_sha256': manifest_sha,
        'status_sha256': status_sha,
        'prepared': {
            'file': 'prepared.mp4',
            'bytes': prepared_bytes,
            'sha256': prepared_sha,
        },
        'original': original,
        'clip_duration_us': end_us,
        'source_format_duration_us': format_us,
        'source_audio_duration_us': audio_us,
    }


def _validate_resource_key(value: str) -> str:
    if not isinstance(value, str) or not value:
        raise ConfigError('--resource-key must be a non-empty string')
    if any(ord(char) < 0x20 for char in value):
        raise ConfigError('--resource-key contains control characters')
    if value.startswith('/') or value.startswith('\\'):
        raise ConfigError('--resource-key must be relative, not absolute')
    if ':' in value:
        raise ConfigError('--resource-key must not contain a colon')
    if '\\' in value:
        raise ConfigError('--resource-key must use "/" separators only')
    parts = value.split('/')
    if any(part in ('', '.', '..') for part in parts):
        raise ConfigError('--resource-key is not a canonical relative path')
    return value


def _directory(path_arg: str, label: str) -> Path:
    path = Path(path_arg)
    if path.is_symlink():
        raise ConfigError(f'{label} is a symlink, refusing: {path}')
    try:
        info = path.stat()
    except OSError as exc:
        raise ConfigError(f'{label} cannot be statted: {path}: {exc}') from exc
    if not stat_module.S_ISDIR(info.st_mode):
        raise ConfigError(f'{label} is not a directory: {path}')
    return path


def _preflight_output(out: Path) -> None:
    if os.path.lexists(str(out)):
        raise ConfigError(f'output already exists, refusing to overwrite: {out}')
    work = Path(str(out) + '.partial')
    if os.path.lexists(str(work)):
        raise ConfigError(
            f'partial output already exists, refusing to reuse: {work}')
    if out.name in ('', '.', '..'):
        raise ConfigError(f'output path has no usable directory name: {out}')
    if not out.parent.is_dir():
        raise ConfigError(f'output parent is missing or not a directory: {out.parent}')


def _iter_jsonl(path: Path, label: str):
    _regular(path, label)
    try:
        handle = path.open('r', encoding='utf-8')
    except OSError as exc:
        raise StoreFailure(f'cannot open {label} {path}: {exc}') from exc
    with handle:
        try:
            for lineno, line in enumerate(handle, 1):
                text = line.rstrip('\r\n')
                if not text:
                    raise StoreFailure(f'{label}:{lineno}: empty line')
                try:
                    row = json.loads(text)
                except json.JSONDecodeError as exc:
                    raise StoreFailure(
                        f'{label}:{lineno}: invalid JSON: {exc}') from exc
                if not isinstance(row, dict):
                    raise StoreFailure(f'{label}:{lineno}: row is not an object')
                yield lineno, row
        except UnicodeDecodeError as exc:
            raise StoreFailure(f'{label}: invalid UTF-8: {exc}') from exc


def _row_int(row, key, context, minimum=None, maximum=None):
    if key not in row:
        raise StoreFailure(f'{context}: missing {key}')
    return _as_int(row[key], f'{context}.{key}', minimum, maximum, StoreFailure)


def _row_optional_u32(row, key, context):
    value = row.get(key)
    if value is None:
        return 0
    return _as_int(value, f'{context}.{key}', 0, UINT32_MAX, StoreFailure)


def _parse_flags(value, context):
    if not isinstance(value, str) or len(value) != 3:
        raise StoreFailure(f'{context}: flags must be a three-character string')
    if any(char not in 'K_D' for char in value):
        raise StoreFailure(f'{context}: flags contain an unknown character')
    if value.count('K') > 1 or value.count('D') > 1:
        raise StoreFailure(f'{context}: duplicate key/discard flag')
    bits = 0
    if 'K' in value:
        bits |= 0x1
    if 'D' in value:
        bits |= 0x2
    return bits


def _common_record(row, context):
    return {
        'offset': _row_int(row, 'offset', context, 0, UINT64_MAX),
        'size': _row_int(row, 'size', context, 1, UINT64_MAX),
        'pts_us': _row_int(row, 'ptsUs', context, INT64_MIN, INT64_MAX),
        'dts_us': _row_int(row, 'dtsUs', context, INT64_MIN, INT64_MAX),
        'duration_us': _row_int(row, 'durationUs', context, 0, UINT32_MAX),
        'flags': _parse_flags(row.get('flags'), context + '.flags'),
        'source_pos': (UINT64_MAX if row.get('sourcePos') is None else
                       _row_int(row, 'sourcePos', context, 0, UINT64_MAX)),
    }


def _read_video_rows(path: Path, video_bytes: int):
    rows = []
    cursor = 0
    for lineno, row in _iter_jsonl(path, 'video-index.jsonl'):
        context = f'video-index.jsonl:{lineno}'
        record = _common_record(row, context)
        ordinal = len(rows)
        access_unit = _row_int(row, 'accessUnit', context, 0, UINT32_MAX)
        if access_unit != ordinal:
            raise StoreFailure(f'{context}: accessUnit is not sequential')
        aud_offset = _row_int(row, 'audOffset', context, 0, UINT64_MAX)
        if not (record['offset'] <= aud_offset <
                record['offset'] + record['size']):
            raise StoreFailure(f'{context}: audOffset is outside the AU')
        if record['offset'] != cursor:
            raise StoreFailure(f'{context}: video AU ranges are not closed')
        end = record['offset'] + record['size']
        if end > video_bytes:
            raise StoreFailure(f'{context}: video AU overruns video.h264')
        rows.append(record)
        cursor = end
    if not rows:
        raise StoreFailure('video index has no rows')
    if cursor != video_bytes:
        raise StoreFailure('video index does not close the whole video.h264')
    return rows


def _parse_adts_header(header: bytes, header_bytes: int, frame_bytes: int,
                       context: str):
    if len(header) != header_bytes or len(header) < 7:
        raise StoreFailure(f'{context}: short ADTS header read')
    b0, b1, b2, b3, b4, b5, b6 = header[:7]
    if b0 != 0xFF or (b1 & 0xF6) != 0xF0:
        raise StoreFailure(f'{context}: bad ADTS sync/layer')
    expected_absent = 1 if header_bytes == 7 else 0
    if (b1 & 0x01) != expected_absent:
        raise StoreFailure(f'{context}: ADTS protection flag/header size mismatch')
    frame_length = ((b3 & 0x03) << 11) | (b4 << 3) | (b5 >> 5)
    if frame_length != frame_bytes:
        raise StoreFailure(f'{context}: ADTS frame length mismatch')
    profile = (b2 >> 6) & 0x03
    frequency_index = (b2 >> 2) & 0x0F
    channels = ((b2 & 0x01) << 2) | (b3 >> 6)
    if (profile, frequency_index, channels) != (1, 3, 2):
        raise StoreFailure(f'{context}: ADTS is not LC/48000/stereo')
    if b6 & 0x03:
        raise StoreFailure(f'{context}: ADTS raw data block count is not 1')
    return {
        'audio_object_type': profile + 1,
        'frequency_index': frequency_index,
        'channels': channels,
    }


def _read_audio_rows(index_path: Path, audio_path: Path, audio_bytes: int):
    _regular(audio_path, 'bake audio.aac')
    try:
        handle = audio_path.open('rb')
    except OSError as exc:
        raise StoreFailure(f'cannot open bake audio.aac: {exc}') from exc
    rows = []
    cursor = 0
    header_sizes = set()
    first_parsed = None
    with handle:
        for lineno, row in _iter_jsonl(index_path, 'audio-index.jsonl'):
            context = f'audio-index.jsonl:{lineno}'
            record = _common_record(row, context)
            header_bytes = _row_int(row, 'adtsHeaderBytes', context, 0,
                                    UINT32_MAX)
            if header_bytes not in (7, 9):
                raise StoreFailure(f'{context}: ADTS header size is not 7 or 9')
            raw_offset = _row_int(row, 'rawAacOffset', context, 0, UINT64_MAX)
            raw_size = _row_int(row, 'rawAacSize', context, 1, UINT64_MAX)
            if raw_offset != record['offset'] + header_bytes:
                raise StoreFailure(f'{context}: rawAacOffset is not after its header')
            if raw_size != record['size'] - header_bytes:
                raise StoreFailure(f'{context}: rawAacSize does not fit the ADTS frame')
            if raw_offset + raw_size != record['offset'] + record['size']:
                raise StoreFailure(f'{context}: raw AAC range is not closed')
            if record['offset'] != cursor:
                raise StoreFailure(f'{context}: ADTS frames are not contiguous')
            end = record['offset'] + record['size']
            if end > audio_bytes:
                raise StoreFailure(f'{context}: ADTS frame overruns audio.aac')
            try:
                handle.seek(record['offset'])
                header = handle.read(header_bytes)
            except OSError as exc:
                raise StoreFailure(f'{context}: cannot read ADTS header: {exc}') from exc
            parsed = _parse_adts_header(header, header_bytes, record['size'],
                                        context)
            if first_parsed is None:
                first_parsed = parsed
            record['skip_samples'] = _row_optional_u32(row, 'skipSamples',
                                                       context)
            record['discard_padding'] = _row_optional_u32(row, 'discardPadding',
                                                          context)
            record['offset'] = raw_offset
            record['size'] = raw_size
            rows.append(record)
            header_sizes.add(header_bytes)
            cursor = end
    if not rows:
        raise StoreFailure('audio index has no rows')
    if cursor != audio_bytes:
        raise StoreFailure('ADTS frames do not close the whole audio.aac')
    return rows, sorted(header_sizes), first_parsed


def _packet_from_video(row):
    return (row['offset'], row['size'], row['pts_us'], row['dts_us'],
            row['duration_us'], row['flags'], row['source_pos'],
            0, 0, 0, 0)


def _packet_from_audio(row):
    return (row['offset'], row['size'], row['pts_us'], row['dts_us'],
            row['duration_us'], row['flags'], row['source_pos'],
            row['skip_samples'], row['discard_padding'], 0, 1)


def _build_clip_index(video_rows, audio_rows, width, height,
                      clip_duration_us, video_bytes, audio_bytes):
    video_count = len(video_rows)
    audio_count = len(audio_rows)
    if video_count == 0 or audio_count == 0:
        raise Unsupported('this store version requires both video and audio tracks')
    if video_count > UINT32_MAX or audio_count > UINT32_MAX:
        raise StoreFailure('index row count does not fit uint32')
    flags = 0x1 | 0x2
    audio_index_offset = HEADER_BYTES + RECORD_BYTES * video_count
    try:
        header = HEADER_STRUCT.pack(
            MAGIC, VERSION, HEADER_BYTES,
            flags, width, height, 48000, 2,
            video_count, audio_count, RECORD_BYTES,
            clip_duration_us, video_bytes, audio_bytes,
            HEADER_BYTES, audio_index_offset, ASC_LITTLE, len(ASC_BYTES))
        video_records = b''.join(
            RECORD_STRUCT.pack(*_packet_from_video(row)) for row in video_rows)
        audio_records = b''.join(
            RECORD_STRUCT.pack(*_packet_from_audio(row)) for row in audio_rows)
    except struct.error as exc:
        raise StoreFailure(f'clip.idx field does not fit its format: {exc}') from exc
    payload = header + video_records + audio_records
    expected = HEADER_BYTES + RECORD_BYTES * (video_count + audio_count)
    if len(payload) != expected:
        raise StoreFailure('internal clip.idx length mismatch')
    return payload


def _verify_clip_index(path: Path, payload: bytes, width, height,
                       video_count, audio_count, video_bytes, audio_bytes,
                       clip_duration_us):
    info = _regular(path, 'clip.idx')
    if info.st_size != len(payload):
        raise StoreFailure('clip.idx length after write differs from the payload')
    try:
        raw = path.read_bytes()
    except OSError as exc:
        raise StoreFailure(f'cannot read back clip.idx: {exc}') from exc
    digest = hashlib.sha256(raw).hexdigest()
    if raw != payload:
        raise StoreFailure('clip.idx read-back bytes differ from the written bytes')
    if len(raw) < HEADER_BYTES:
        raise StoreFailure('clip.idx read-back is shorter than its header')
    (magic, version, header_bytes, flags, stored_width, stored_height,
     stored_rate, stored_channels, stored_video_count, stored_audio_count,
     packet_bytes, stored_duration, stored_video_bytes, stored_audio_bytes,
     video_index_offset, audio_index_offset, stored_asc,
     stored_asc_bytes) = HEADER_STRUCT.unpack(raw[:HEADER_BYTES])
    if magic != MAGIC or version != VERSION or header_bytes != HEADER_BYTES:
        raise StoreFailure('clip.idx read-back magic/version/header mismatch')
    if flags != 0x1 | 0x2:
        raise StoreFailure('clip.idx read-back flags mismatch')
    if (stored_width, stored_height) != (width, height):
        raise StoreFailure('clip.idx read-back dimensions mismatch')
    if (stored_rate, stored_channels) != (48000, 2):
        raise StoreFailure('clip.idx read-back audio parameters mismatch')
    if (stored_video_count, stored_audio_count) != (video_count, audio_count):
        raise StoreFailure('clip.idx read-back track counts mismatch')
    if packet_bytes != RECORD_BYTES:
        raise StoreFailure('clip.idx read-back packet size mismatch')
    if stored_duration != clip_duration_us:
        raise StoreFailure('clip.idx read-back clip duration mismatch')
    if (stored_video_bytes, stored_audio_bytes) != (video_bytes, audio_bytes):
        raise StoreFailure('clip.idx read-back native file bytes mismatch')
    if video_index_offset != HEADER_BYTES:
        raise StoreFailure('clip.idx read-back video index offset mismatch')
    if audio_index_offset != HEADER_BYTES + RECORD_BYTES * video_count:
        raise StoreFailure('clip.idx read-back audio index offset mismatch')
    if stored_asc != ASC_LITTLE or stored_asc_bytes != len(ASC_BYTES):
        raise StoreFailure('clip.idx read-back AAC ASC mismatch')
    total = video_count + audio_count
    if len(raw) != HEADER_BYTES + RECORD_BYTES * total:
        raise StoreFailure('clip.idx read-back total length mismatch')
    for ordinal in range(total):
        values = RECORD_STRUCT.unpack_from(
            raw, HEADER_BYTES + RECORD_BYTES * ordinal)
        offset = values[0]
        size = values[1]
        record_flags = values[5]
        reserved = values[9]
        track = values[10]
        if size == 0 or record_flags & ~0x3 or reserved != 0:
            raise StoreFailure('clip.idx read-back record has invalid flags/size')
        expected_track = 0 if ordinal < video_count else 1
        if track != expected_track:
            raise StoreFailure('clip.idx read-back record track id mismatch')
        file_bytes = video_bytes if track == 0 else audio_bytes
        if offset > file_bytes or size > file_bytes - offset:
            raise StoreFailure('clip.idx read-back record is out of bounds')
    return {'bytes': len(raw), 'sha256': digest}


def _copy_stream(source: Path, destination: Path, label: str,
                 expected_bytes: int, expected_sha256: str):
    info = _regular(source, label)
    if info.st_size != expected_bytes:
        raise StoreFailure(f'{label} actual byte count differs from the bake manifest')
    source_sha, source_bytes = _sha256_file(source, label)
    if source_sha != expected_sha256 or source_bytes != expected_bytes:
        raise StoreFailure(f'{label} actual sha256/bytes differ from the bake manifest')
    digest = hashlib.sha256()
    written = 0
    try:
        with source.open('rb') as reader, destination.open('xb') as writer:
            for chunk in iter(lambda: reader.read(1 << 20), b''):
                writer.write(chunk)
                digest.update(chunk)
                written += len(chunk)
    except OSError as exc:
        raise StoreFailure(f'cannot copy {label}: {exc}') from exc
    if written != expected_bytes or digest.hexdigest() != expected_sha256:
        raise StoreFailure(f'{label} copy did not preserve bytes/sha256')
    return written


def _verify_copied_stream(path: Path, label: str, expected_bytes: int,
                          expected_sha256: str):
    info = _regular(path, label)
    if info.st_size != expected_bytes:
        raise StoreFailure(f'{label} read-back byte count mismatch')
    digest, size = _sha256_file(path, label)
    if digest != expected_sha256 or size != expected_bytes:
        raise StoreFailure(f'{label} read-back sha256/bytes mismatch')
    return digest, size


def _write_failure(work: Path, out: Path, stage: str, kind: str,
                   error: BaseException):
    status_path = work / 'status.json'
    payload = {
        'schema': SCHEMA_STORE_STATUS,
        'status': kind,
        'scopeComplete': False,
        'gameComplete': False,
        'nativeStorePrepared': False,
        'cgPlaybackProven': False,
        'hardwareDecodeProven': False,
        'frameStorageProven': False,
        'runtimeIntegration': 'pending',
        'out': str(out),
        'partial': str(work),
        'error': {
            'stage': stage,
            'type': type(error).__name__,
            'message': str(error),
        },
        'notProven': [
            'Vita hardware H.264 decode and SceAvcdec AU submission',
            'SceAvcdec frame buffer allocation and frame storage',
            'runtime Extractor/AvPlayer wiring and A/V synchronization',
            'CG playback and full-game asset/VPK completeness',
        ],
    }
    try:
        mode = 'w' if status_path.exists() else 'x'
        _write_json(status_path, payload, mode)
    except Exception as write_error:  # the original failure is still returned
        print(f'vita_movie_store: cannot write failure status: {write_error}',
              file=sys.stderr)


def run(args) -> int:
    resource_key = _validate_resource_key(args.resource_key)
    clip_dir = _directory(args.clip, 'clip directory')
    prepare_dir = _directory(args.prepare, 'prepare directory') if args.prepare else None
    out = Path(args.out)
    _preflight_output(out)
    work = Path(str(out) + '.partial')
    try:
        os.mkdir(work, 0o755)
    except OSError as exc:
        raise ConfigError(f'cannot create staged output {work}: {exc}') from exc

    stage = 'load-bake'
    try:
        bake_manifest, bake_manifest_sha, bake_status_sha = _load_bake(clip_dir)
        stage = 'validate-bake'
        bake = _validate_bake(bake_manifest)

        prepare = None
        if prepare_dir is not None:
            stage = 'validate-prepare'
            prepare = _load_prepare(prepare_dir, bake['source'], resource_key)

        stage = 'select-duration'
        if prepare is not None:
            clip_duration_us = prepare['clip_duration_us']
            duration_selection = 'prepare.clipDuration.end.microsecondsInteger'
        else:
            container_duration_us = bake['container_duration_us']
            if container_duration_us is None or container_duration_us <= 0:
                raise Unsupported(
                    'bake.container.durationUs is missing or not a positive '
                    'integer; refusing to guess clip duration')
            clip_duration_us = container_duration_us
            duration_selection = 'bake.container.durationUs'
        if clip_duration_us <= 0 or clip_duration_us > INT64_MAX:
            raise Unsupported('clip duration is not a positive int64')
        width = bake['width']
        height = bake['height']

        stage = 'read-video-index'
        video_rows = _read_video_rows(clip_dir / 'video-index.jsonl',
                                      bake['native_video']['bytes'])
        stage = 'read-audio-index'
        audio_rows, audio_header_sizes, first_adts = _read_audio_rows(
            clip_dir / 'audio-index.jsonl', clip_dir / 'audio.aac',
            bake['native_audio']['bytes'])
        stage = 'check-index-counts'
        if len(video_rows) != bake['video_count']:
            raise StoreFailure('video index row count differs from the bake manifest')
        if len(audio_rows) != bake['audio_count']:
            raise StoreFailure('audio index row count differs from the bake manifest')
        if bake['adts_header_bytes'] is not None and \
                audio_header_sizes != bake['adts_header_bytes']:
            raise StoreFailure('ADTS header sizes differ from the bake manifest')
        if first_adts is None:
            raise StoreFailure('audio index has no first ADTS header')
        asc_bits = (first_adts['audio_object_type'] << 11) | \
            (first_adts['frequency_index'] << 7) | \
            (first_adts['channels'] << 3)
        if asc_bits != 0x1190 or ASC_LITTLE != 0x9011:
            raise StoreFailure('first ADTS header does not yield the expected AAC ASC')

        stage = 'copy-video'
        _copy_stream(clip_dir / 'video.h264', work / 'video.h264',
                     'bake video.h264', bake['native_video']['bytes'],
                     bake['native_video']['sha256'])
        stage = 'copy-audio'
        _copy_stream(clip_dir / 'audio.aac', work / 'audio.aac',
                     'bake audio.aac', bake['native_audio']['bytes'],
                     bake['native_audio']['sha256'])

        stage = 'verify-copied-native'
        _verify_copied_stream(work / 'video.h264', 'stored video.h264',
                              bake['native_video']['bytes'],
                              bake['native_video']['sha256'])
        _verify_copied_stream(work / 'audio.aac', 'stored audio.aac',
                              bake['native_audio']['bytes'],
                              bake['native_audio']['sha256'])

        stage = 'build-index'
        payload = _build_clip_index(
            video_rows, audio_rows, width, height, clip_duration_us,
            bake['native_video']['bytes'], bake['native_audio']['bytes'])
        stage = 'write-index'
        _write_bytes(work / 'clip.idx', payload)
        stage = 'verify-index'
        index_info = _verify_clip_index(
            work / 'clip.idx', payload, width, height, len(video_rows),
            len(audio_rows), bake['native_video']['bytes'],
            bake['native_audio']['bytes'], clip_duration_us)

        stage = 'write-provenance'
        stream_info = {
            'video': {
                'file': 'video.h264',
                'bytes': bake['native_video']['bytes'],
                'sha256': bake['native_video']['sha256'],
                'packetCount': len(video_rows),
            },
            'audio': {
                'file': 'audio.aac',
                'bytes': bake['native_audio']['bytes'],
                'sha256': bake['native_audio']['sha256'],
                'packetCount': len(audio_rows),
                'adtsHeaderBytes': audio_header_sizes,
            },
        }
        prepare_provenance = None
        if prepare is not None:
            prepare_provenance = {
                'directory': str(prepare['directory'].resolve()),
                'manifestSha256': prepare['manifest_sha256'],
                'statusSha256': prepare['status_sha256'],
                'prepared': prepare['prepared'],
                'preparedFileSha256Verified': True,
                'originalSource': prepare['original'],
                'clipDurationUs': prepare['clip_duration_us'],
                'sourceFormatDurationUs': prepare['source_format_duration_us'],
                'sourceAudioDurationUs': prepare['source_audio_duration_us'],
            }
        clip_duration_provenance = {
            'selection': duration_selection,
            'valueUs': clip_duration_us,
            'bakeContainerDurationUs': bake['container_duration_us'],
            'bakeVideoDurationUs': bake['video_duration_us'],
            'bakeAudioDurationUs': bake['audio_duration_us'],
            'runtimeEosSelection': (
                'pending: clip.idx keeps each track\'s original timestamps and '
                'durations; EOS and final-frame hold policy belong to the future '
                'runtime and are not selected or claimed here'),
        }
        if prepare is not None:
            clip_duration_provenance['prepareOriginalClipEndUs'] = \
                prepare['clip_duration_us']
            clip_duration_provenance['prepareSourceFormatDurationUs'] = \
                prepare['source_format_duration_us']
            clip_duration_provenance['prepareSourceAudioDurationUs'] = \
                prepare['source_audio_duration_us']
        provenance = {
            'schema': SCHEMA_STORE_PROVENANCE,
            'resourceKey': resource_key,
            'runtimePathPolicy': (
                'resourceKey is catalog metadata; developer source paths in this '
                'file are provenance only and are never PSV device paths or '
                'embedded in clip.idx'),
            'bake': {
                'directory': str(clip_dir.resolve()),
                'manifestSha256': bake_manifest_sha,
                'statusSha256': bake_status_sha,
            },
            'prepare': prepare_provenance,
            'bakeSource': bake['source'],
            'originalSource': (prepare['original'] if prepare is not None
                               else bake['source']),
            'clipDuration': clip_duration_provenance,
            'streams': stream_info,
            'aacAsc': {
                'bytesHex': ' '.join(f'{value:02x}' for value in ASC_BYTES),
                'littleEndianValue': ASC_LITTLE,
                'littleEndianHex': '0x9011',
                'audioObjectType': first_adts['audio_object_type'],
                'profile': 'LC',
                'frequencyIndex': first_adts['frequency_index'],
                'sampleRate': 48000,
                'channels': first_adts['channels'],
                'source': 'parsed from the first ADTS header at audio.aac offset 0',
            },
            'clipIndex': {
                'file': 'clip.idx',
                'bytes': index_info['bytes'],
                'sha256': index_info['sha256'],
                'version': VERSION,
                'headerBytes': HEADER_BYTES,
                'recordBytes': RECORD_BYTES,
                'flags': 0x1 | 0x2,
                'videoIndexOffset': HEADER_BYTES,
                'audioIndexOffset': HEADER_BYTES + RECORD_BYTES * len(video_rows),
            },
            'sourceAccess': 'read-only',
            'notes': [
                'clip.idx contains only native H.264/AAC file offsets and '
                'compressed packet metadata; no MP4, ROMFS, ZIP or VPK is produced.',
                'video.h264 and audio.aac are byte-for-byte copies of the bake '
                'native streams; this tool runs no demuxer, ffmpeg or decoder.',
                'nativeStorePrepared only means this component store was '
                'prepared; it does not imply Extractor, decoder, audio output, '
                'A/V sync, CG playback or hardware decode is implemented.',
            ],
        }
        _write_json(work / 'provenance.json', provenance, 'x')

        stage = 'write-status'
        status = {
            'schema': SCHEMA_STORE_STATUS,
            'status': 'complete',
            'scopeComplete': True,
            'gameComplete': False,
            'nativeStorePrepared': True,
            'cgPlaybackProven': False,
            'hardwareDecodeProven': False,
            'frameStorageProven': False,
            'runtimeIntegration': 'pending',
            'out': str(out),
            'partial': None,
            'clip': 'clip.idx',
            'video': 'video.h264',
            'audio': 'audio.aac',
            'provenance': 'provenance.json',
            'resourceKey': resource_key,
            'clipDurationUs': clip_duration_us,
            'durationSelection': duration_selection,
            'videoCount': len(video_rows),
            'audioCount': len(audio_rows),
            'videoFileBytes': bake['native_video']['bytes'],
            'audioFileBytes': bake['native_audio']['bytes'],
            'clipIndexBytes': index_info['bytes'],
            'clipIndexSha256': index_info['sha256'],
            'videoSha256': bake['native_video']['sha256'],
            'audioSha256': bake['native_audio']['sha256'],
            'nativeStoreNote': (
                'nativeStorePrepared only covers this component store '
                '(clip.idx plus two native elementary streams); it is not a '
                'decoder, Extractor, audio output, A/V synchronization, CG '
                'playback or hardware decode claim'),
            'notProven': [
                'Vita hardware H.264 decode and SceAvcdec AU submission',
                'SceAvcdec frame buffer allocation and frame storage',
                'runtime Extractor/AvPlayer wiring and A/V synchronization',
                'CG playback and full-game asset/VPK completeness',
            ],
        }
        _write_json(work / 'status.json', status, 'x')

        stage = 'publish'
        if os.path.lexists(str(out)):
            raise StoreFailure(f'output appeared during the run: {out}')
        os.rename(str(work), str(out))
    except Unsupported as exc:
        _write_failure(work, out, stage, 'unsupported', exc)
        print(f'vita_movie_store: unsupported at {stage}: {exc}',
              file=sys.stderr)
        return 3
    except StoreFailure as exc:
        _write_failure(work, out, stage, 'failed', exc)
        print(f'vita_movie_store: failed at {stage}: {exc}', file=sys.stderr)
        return 4
    except ConfigError as exc:
        _write_failure(work, out, stage, 'failed', exc)
        print(f'vita_movie_store: config error at {stage}: {exc}',
              file=sys.stderr)
        return 2
    except Exception as exc:
        _write_failure(work, out, stage, 'failed', exc)
        print(f'vita_movie_store: fatal at {stage}: '
              f'{type(exc).__name__}: {exc}', file=sys.stderr)
        return 4

    summary = {
        'status': 'complete',
        'out': str(out),
        'scopeComplete': True,
        'gameComplete': False,
        'nativeStorePrepared': True,
        'clipDurationUs': clip_duration_us,
        'videoCount': len(video_rows),
        'audioCount': len(audio_rows),
        'videoBytes': bake['native_video']['bytes'],
        'audioBytes': bake['native_audio']['bytes'],
        'clipIndexBytes': index_info['bytes'],
    }
    print(json.dumps(summary, ensure_ascii=False, sort_keys=True))
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description='Build the direct-file movie packet store from a '
                    'successful offline bake without demuxing MP4.')
    parser.add_argument('--clip', required=True,
                        help='successful mhxx-vita-movie-offline/1 bake directory')
    parser.add_argument('--resource-key', required=True,
                        help='canonical relative catalog key, e.g. '
                             'nativeNX/movie/movie00.mp4')
    parser.add_argument('--prepare',
                        help='optional successful mhxx-vita-movie-prepare/1 directory')
    parser.add_argument('--out', required=True,
                        help='new output directory; must not exist')
    args = parser.parse_args(argv)
    try:
        return run(args)
    except ConfigError as exc:
        print(f'vita_movie_store: {exc}', file=sys.stderr)
        return 2
    except Unsupported as exc:
        print(f'vita_movie_store: unsupported: {exc}', file=sys.stderr)
        return 3
    except StoreFailure as exc:
        print(f'vita_movie_store: failed: {exc}', file=sys.stderr)
        return 4
    except Exception as exc:
        print(f'vita_movie_store: fatal: {type(exc).__name__}: {exc}',
              file=sys.stderr)
        return 4


if __name__ == '__main__':
    raise SystemExit(main())
