#!/usr/bin/env python3
"""Assemble one completed direct movie bake into a one-clip store set.

<clip> is a successful tools/mhxx/vita_movie.py output (mhxx-vita-movie-offline/1).
This tool validates only that bake receipt and the original resource-key suffix.
It creates a fresh <out> directory, invokes the real sibling
tools/mhxx/vita_movie_store.py exactly once with --out <out>/<key stem>, verifies
the resulting store status/provenance against the bake bytes, and exclusively
creates <out>/status.json as mhgu-vita-movie-store-set/1.  It never handles
prepare, batches, ZIP/VPK, MP4 packets, ffmpeg, decoding, playback or hardware
decode, and it does not rerun the store/catalog payload validation.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import stat
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
STORE_TOOL = Path(__file__).resolve().parent / 'vita_movie_store.py'
SET_SCHEMA = 'mhgu-vita-movie-store-set/1'
BAKE_SCHEMA = 'mhxx-vita-movie-offline/1'
BAKE_STATUS_SCHEMA = 'mhxx-vita-movie-status/1'
STORE_STATUS_SCHEMA = 'mhxx-vita-movie-store-status/1'
STORE_PROVENANCE_SCHEMA = 'mhxx-vita-movie-store-provenance/1'
KEY_PREFIX = 'nativeNX/movie/'
KEY_NAME_RE = re.compile(r'[A-Za-z0-9._-]+\Z')
SHA256_RE = re.compile(r'[0-9a-f]{64}\Z')
UINT32_MAX = (1 << 32) - 1
INT64_MAX = (1 << 63) - 1


class ConfigError(Exception):
    pass


class Failure(Exception):
    pass


def _read_json(path: Path, label: str):
    if path.is_symlink():
        raise Failure(f'{label} is a symlink, refusing: {path}')
    try:
        info = path.stat()
    except OSError as exc:
        raise Failure(f'{label} cannot be statted: {path}: {exc}') from exc
    if not stat.S_ISREG(info.st_mode):
        raise Failure(f'{label} is not a regular file: {path}')
    if info.st_size > (4 << 20):
        raise Failure(f'{label} is too large for this schema: {path}')
    try:
        raw = path.read_bytes()
    except OSError as exc:
        raise Failure(f'cannot read {label} {path}: {exc}') from exc
    try:
        value = json.loads(raw.decode('utf-8'))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise Failure(f'{label} is not valid UTF-8 JSON: {path}: {exc}') from exc
    if not isinstance(value, dict):
        raise Failure(f'{label} is not a JSON object: {path}')
    return value, hashlib.sha256(raw).hexdigest()


def _string(value, key: str, context: str) -> str:
    item = value.get(key) if isinstance(value, dict) else None
    if not isinstance(item, str) or not item:
        raise Failure(f'{context}.{key} is missing or not a non-empty string')
    return item


def _integer(value, key: str, context: str, minimum: int, maximum: int) -> int:
    item = value.get(key) if isinstance(value, dict) else None
    if isinstance(item, bool) or not isinstance(item, int):
        raise Failure(f'{context}.{key} is not an integer')
    if item < minimum or item > maximum:
        raise Failure(f'{context}.{key} is out of range')
    return item


def _sha256(value, key: str, context: str) -> str:
    item = _string(value, key, context)
    if SHA256_RE.fullmatch(item) is None:
        raise Failure(f'{context}.{key} is not a lowercase SHA-256')
    return item


def _canonical_key(value: str) -> str:
    if any(ord(char) < 0x20 for char in value):
        raise ConfigError('--resource-key contains control characters')
    if '\\' in value:
        raise ConfigError('--resource-key must use "/" separators only')
    try:
        encoded = value.encode('utf-8')
    except UnicodeEncodeError as exc:
        raise ConfigError(f'--resource-key is not valid UTF-8: {exc}') from exc
    if len(encoded) >= 64:
        raise ConfigError('--resource-key must be shorter than 64 UTF-8 bytes')
    if not value.startswith(KEY_PREFIX):
        raise ConfigError(f'--resource-key must start with {KEY_PREFIX}')
    name = value[len(KEY_PREFIX):]
    if not name.endswith('.mp4') or len(name) <= 4:
        raise ConfigError('--resource-key must name a non-empty .mp4 clip')
    if KEY_NAME_RE.fullmatch(name) is None:
        raise ConfigError('--resource-key has non-canonical characters')
    stem = name[:-4]
    if not stem or stem.startswith('.'):
        raise ConfigError('--resource-key has no canonical clip stem')
    return stem


def _is_ancestor(parent: Path, child: Path) -> bool:
    return parent == child or parent in child.parents


def _repo_relative(path: Path, label: str) -> str:
    try:
        relative = path.resolve().relative_to(REPO_ROOT)
    except ValueError as exc:
        raise ConfigError(
            f'{label} must stay inside the repository: {path}') from exc
    text = relative.as_posix()
    if not text or text == '.' or '..' in relative.parts:
        raise ConfigError(
            f'{label} has no usable repository-relative path: {path}')
    return text


def _clip_directory(value: str) -> Path:
    path = Path(value)
    if path.is_symlink():
        raise ConfigError(f'--clip is a symlink, refusing: {path}')
    try:
        info = path.stat()
    except OSError as exc:
        raise ConfigError(f'--clip cannot be statted: {path}: {exc}') from exc
    if not stat.S_ISDIR(info.st_mode):
        raise ConfigError(
            f'--clip must be the completed bake directory, not a file: {path}')
    return path.resolve()


def _output_directory(value: str, clip: Path) -> Path:
    requested = Path(value)
    if requested.is_symlink():
        raise ConfigError(f'--out is a symlink, refusing: {requested}')
    if os.path.lexists(requested):
        raise ConfigError(f'--out already exists, refusing to overwrite: {requested}')
    out = requested.resolve()
    if os.path.lexists(out):
        raise ConfigError(f'--out already exists, refusing to overwrite: {out}')
    if out.parent.is_symlink():
        raise ConfigError(f'--out parent is a symlink, refusing: {out.parent}')
    try:
        parent_info = out.parent.stat()
    except OSError as exc:
        raise ConfigError(
            f'--out parent cannot be statted: {out.parent}: {exc}') from exc
    if not stat.S_ISDIR(parent_info.st_mode):
        raise ConfigError(f'--out parent is not a directory: {out.parent}')
    if _is_ancestor(clip, out) or _is_ancestor(out, clip):
        raise ConfigError('--out and --clip must not be ancestors of each other')
    _repo_relative(out, '--out')
    return out


def _load_bake(clip: Path, key: str):
    manifest, manifest_sha = _read_json(clip / 'manifest.json', 'bake manifest')
    status, status_sha = _read_json(clip / 'status.json', 'bake status')
    if manifest.get('schema') != BAKE_SCHEMA:
        raise Failure(f'bake manifest schema is not {BAKE_SCHEMA}')
    if status.get('schema') != BAKE_STATUS_SCHEMA:
        raise Failure(f'bake status schema is not {BAKE_STATUS_SCHEMA}')
    for document, label in ((manifest, 'bake manifest'),
                            (status, 'bake status')):
        if document.get('status') != 'complete':
            raise Failure(f'{label} status is not complete')
        if document.get('scopeComplete') is not True:
            raise Failure(f'{label} scopeComplete is not true')
        if document.get('gameComplete') is not False:
            raise Failure(f'{label} gameComplete is not false')
    for claim in ('cgPlaybackProven', 'hardwareDecodeProven',
                  'frameStorageProven'):
        if manifest.get(claim) is not False:
            raise Failure(f'bake manifest {claim} is not false')
    if status.get('partial') is not None:
        raise Failure('bake status partial is not null')
    source = manifest.get('source')
    if not isinstance(source, dict):
        raise Failure('bake manifest source is not an object')
    source_path = source.get('path')
    if not isinstance(source_path, str) or not source_path:
        raise Failure('bake manifest source.path is missing')
    if not (source_path == key or source_path.endswith('/' + key)):
        raise Failure(
            'bake manifest source.path does not end with the resource key')
    return manifest_sha, status_sha


def _verify_store(store: Path, key: str, bake_manifest_sha: str,
                  bake_status_sha: str):
    status, _ = _read_json(store / 'status.json', 'store status')
    provenance, _ = _read_json(store / 'provenance.json', 'store provenance')

    if status.get('schema') != STORE_STATUS_SCHEMA:
        raise Failure(f'store status schema is not {STORE_STATUS_SCHEMA}')
    if status.get('status') != 'complete':
        raise Failure('store status is not complete')
    if status.get('scopeComplete') is not True:
        raise Failure('store scopeComplete is not true')
    if status.get('gameComplete') is not False:
        raise Failure('store gameComplete is not false')
    if status.get('nativeStorePrepared') is not True:
        raise Failure('store nativeStorePrepared is not true')
    if status.get('runtimeIntegration') != 'pending':
        raise Failure('store runtimeIntegration is not pending')
    if status.get('partial') is not None:
        raise Failure('store partial is not null')
    for claim in ('cgPlaybackProven', 'hardwareDecodeProven',
                  'frameStorageProven'):
        if claim in status and status[claim] is not False:
            raise Failure(f'store status {claim} is not false')
    if _string(status, 'resourceKey', 'store status') != key:
        raise Failure('store status resourceKey differs from --resource-key')
    video_au = _integer(status, 'videoCount', 'store status',
                        1, UINT32_MAX)
    audio_packets = _integer(status, 'audioCount', 'store status',
                             1, UINT32_MAX)
    clip_duration_us = _integer(status, 'clipDurationUs', 'store status',
                                1, INT64_MAX)
    index_sha = _sha256(status, 'clipIndexSha256', 'store status')

    if provenance.get('schema') != STORE_PROVENANCE_SCHEMA:
        raise Failure(
            f'store provenance schema is not {STORE_PROVENANCE_SCHEMA}')
    if _string(provenance, 'resourceKey', 'store provenance') != key:
        raise Failure('store provenance resourceKey differs from --resource-key')
    bake = provenance.get('bake')
    if not isinstance(bake, dict):
        raise Failure('store provenance.bake is not an object')
    if _sha256(bake, 'manifestSha256', 'store provenance.bake') != \
            bake_manifest_sha:
        raise Failure('store provenance bake manifest SHA differs from the bake')
    if _sha256(bake, 'statusSha256', 'store provenance.bake') != \
            bake_status_sha:
        raise Failure('store provenance bake status SHA differs from the bake')
    if 'prepare' not in provenance or provenance['prepare'] is not None:
        raise Failure('store provenance is not a direct bake (prepare is not null)')
    clip_duration = provenance.get('clipDuration')
    if not isinstance(clip_duration, dict) or \
            _string(clip_duration, 'selection',
                    'store provenance.clipDuration') != \
            'bake.container.durationUs':
        raise Failure('store provenance clip duration is not from the direct bake')
    clip_index = provenance.get('clipIndex')
    if not isinstance(clip_index, dict):
        raise Failure('store provenance.clipIndex is not an object')
    if _string(clip_index, 'file', 'store provenance.clipIndex') != 'clip.idx':
        raise Failure('store provenance.clipIndex.file is not clip.idx')
    if _sha256(clip_index, 'sha256', 'store provenance.clipIndex') != index_sha:
        raise Failure('store provenance clip.idx SHA differs from its status')
    streams = provenance.get('streams')
    if not isinstance(streams, dict):
        raise Failure('store provenance.streams is not an object')
    video = streams.get('video')
    audio = streams.get('audio')
    if not isinstance(video, dict) or not isinstance(audio, dict):
        raise Failure('store provenance streams are incomplete')
    if _integer(video, 'packetCount', 'store provenance.streams.video',
                1, UINT32_MAX) != video_au:
        raise Failure('store provenance video packet count differs from status')
    if _integer(audio, 'packetCount', 'store provenance.streams.audio',
                1, UINT32_MAX) != audio_packets:
        raise Failure('store provenance audio packet count differs from status')

    return {
        'video_au': video_au,
        'audio_packets': audio_packets,
        'clip_duration_us': clip_duration_us,
        'index_sha': index_sha,
    }


def _publish_status(out: Path, key: str, store_relative: str,
                    bake_relative: str, plan_relative: str,
                    plan_sha: str, facts) -> dict:
    document = {
        'schema': SET_SCHEMA,
        'scope': (f'one directly baked {key} native packet store only; '
                  'not the full movie set or the game'),
        'status': 'complete',
        'scopeComplete': True,
        'gameComplete': False,
        'hardwareDecodeProven': False,
        'runtimeIntegration': 'pending',
        'clipCount': 1,
        'sourceBakePlan': plan_relative,
        'sourceBakePlanSha256': plan_sha,
        'clips': [{
            'resourceKey': key,
            'store': store_relative,
            'bake': bake_relative,
            'prepare': None,
            'videoAU': facts['video_au'],
            'audioPackets': facts['audio_packets'],
            'clipDurationUs': facts['clip_duration_us'],
            'indexSha256': facts['index_sha'],
        }],
        'all_game_resource_zip_created': False,
    }
    path = out / 'status.json'
    text = json.dumps(document, ensure_ascii=False, indent=2,
                      sort_keys=True) + '\n'
    try:
        with path.open('x', encoding='utf-8', newline='\n') as handle:
            handle.write(text)
    except OSError as exc:
        raise Failure(f'cannot exclusively publish {path}: {exc}') from exc
    return document


def run(args) -> int:
    stem = _canonical_key(args.resource_key)
    clip = _clip_directory(args.clip)
    bake_manifest_sha, bake_status_sha = _load_bake(clip, args.resource_key)
    bake_relative = _repo_relative(clip, '--clip')
    plan_relative = _repo_relative(clip / 'status.json', 'bake status')
    out = _output_directory(args.out, clip)
    store = out / stem
    store_relative = _repo_relative(store, 'store')

    if STORE_TOOL.is_symlink() or not STORE_TOOL.is_file():
        raise ConfigError(f'sibling store tool is missing: {STORE_TOOL}')

    try:
        os.mkdir(out, 0o755)
    except OSError as exc:
        raise ConfigError(f'cannot create fresh set root {out}: {exc}') from exc

    argv = [sys.executable, '-B', str(STORE_TOOL),
            '--clip', str(clip),
            '--resource-key', args.resource_key,
            '--out', str(store)]
    try:
        completed = subprocess.run(argv, check=False, shell=False)
    except OSError as exc:
        raise Failure(f'cannot run {STORE_TOOL}: {exc}') from exc
    if completed.returncode != 0:
        print(f'vita_movie_store_set: store exited '
              f'{completed.returncode}; no set receipt published',
              file=sys.stderr)
        return completed.returncode

    facts = _verify_store(store, args.resource_key, bake_manifest_sha,
                          bake_status_sha)
    document = _publish_status(out, args.resource_key, store_relative,
                               bake_relative, plan_relative, bake_status_sha,
                               facts)
    print(json.dumps({
        'status': 'complete',
        'out': str(out),
        'clipCount': document['clipCount'],
        'resourceKey': args.resource_key,
        'store': store_relative,
        'sourceBakePlan': plan_relative,
        'sourceBakePlanSha256': bake_status_sha,
    }, ensure_ascii=False, sort_keys=True))
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description='Assemble one direct offline movie bake into a '
                    'mhgu-vita-movie-store-set/1 directory.')
    parser.add_argument('--clip', required=True,
                        help='successful mhxx-vita-movie-offline/1 bake directory')
    parser.add_argument('--resource-key', required=True,
                        help='canonical key, e.g. nativeNX/movie/movie00.mp4')
    parser.add_argument('--out', required=True,
                        help='new parent set directory; must not exist')
    args = parser.parse_args(argv)
    try:
        return run(args)
    except ConfigError as exc:
        print(f'vita_movie_store_set: {exc}', file=sys.stderr)
        return 2
    except Failure as exc:
        print(f'vita_movie_store_set: failed: {exc}', file=sys.stderr)
        return 4
    except Exception as exc:  # noqa: BLE001
        print(f'vita_movie_store_set: fatal: {type(exc).__name__}: {exc}',
              file=sys.stderr)
        return 4


if __name__ == '__main__':
    raise SystemExit(main())
