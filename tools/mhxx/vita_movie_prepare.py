#!/usr/bin/env python3
"""Offline H.264 compatibility preparation for one out-of-profile MP4 movie.

This development-machine tool transcodes only clips that are outside the Vita
movie target (High profile, level <= 3.2, <= 960x544 even, yuv420p) using
libx264.  Audio is copied, never re-encoded, and its AAC packet payloads are
compared byte-for-byte.  Video is lossy and is never described as bitexact or
lossless; frame count and presentation timestamps must remain exact.  It does
not mount/construct ROMFS, emit ZIP/VPK files, run vita_movie.py, or claim
hardware decode, runtime integration, CG playback or game completeness.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import stat as stat_mod
import subprocess
import sys
from fractions import Fraction
from pathlib import Path

SCHEMA = 'mhxx-vita-movie-prepare/1'
STATUS_SCHEMA = 'mhxx-vita-movie-prepare-status/1'
VERIFY_SCHEMA = 'mhxx-vita-movie-prepare-verification/1'
FFPROBE = '/usr/bin/ffprobe'
FFMPEG = '/usr/bin/ffmpeg'
PACKET_FIELDS = ('packet=stream_index,pts,dts,duration,pos,size,flags',)
COLOUR_FIELDS = ('color_range', 'color_space', 'color_transfer',
                 'color_primaries')
COLOUR_OUTPUT_OPTIONS = (
    ('color_range', '-color_range:v:0'),
    ('color_space', '-colorspace:v:0'),
    ('color_transfer', '-color_trc:v:0'),
    ('color_primaries', '-color_primaries:v:0'),
)
COLOUR_ABSENT = ('', 'unknown', 'unspecified', 'N/A')
PROFILES = ('Constrained Baseline', 'Baseline', 'Main', 'High')


class ConfigError(Exception):
    pass


class Unsupported(Exception):
    pass


class PrepareFailure(Exception):
    pass


def _text(value: bytes) -> str:
    return value.decode('utf-8', 'replace')


def _tail(value: bytes, limit: int = 1600) -> str:
    return _text(value).strip()[-limit:]


def _json(value) -> str:
    return json.dumps(value, ensure_ascii=False, sort_keys=True,
                      separators=(',', ':'))


def _write_json(path: Path, value, mode: str = 'x') -> None:
    text = json.dumps(value, ensure_ascii=False, indent=2, sort_keys=True) + '\n'
    with path.open(mode, encoding='utf-8') as handle:
        handle.write(text)


def _write_jsonl(path: Path, rows) -> None:
    try:
        with path.open('x', encoding='utf-8') as handle:
            for row in rows:
                handle.write(_json(row) + '\n')
    except OSError as exc:
        raise PrepareFailure(f'cannot write {path}: {exc}') from exc


def _append(path: Path, entry) -> None:
    try:
        with path.open('a', encoding='utf-8') as handle:
            handle.write(_json(entry) + '\n')
    except OSError as exc:
        raise PrepareFailure(f'cannot append command log {path}: {exc}') from exc


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha_source(path: Path):
    digest = hashlib.sha256()
    size = 0
    try:
        with path.open('rb') as handle:
            for chunk in iter(lambda: handle.read(1 << 20), b''):
                digest.update(chunk)
                size += len(chunk)
    except OSError as exc:
        raise PrepareFailure(f'cannot read {path}: {exc}') from exc
    return digest.hexdigest(), size


def _canonical_int(value, label: str) -> int:
    if isinstance(value, int) and not isinstance(value, bool):
        return value
    if isinstance(value, str):
        try:
            return int(value, 10)
        except ValueError as exc:
            raise PrepareFailure(
                f'{label} is not a decimal integer: {value!r}') from exc
    raise PrepareFailure(f'{label} is not a decimal integer: {value!r}')


def _preflight(input_arg: str, out_arg: str):
    src = Path(input_arg)
    if src.is_symlink():
        raise ConfigError(f'input is a symlink, refusing: {src}')
    try:
        info = src.stat()
    except OSError as exc:
        raise ConfigError(f'input cannot be statted: {src}: {exc}') from exc
    if not stat_mod.S_ISREG(info.st_mode):
        raise ConfigError(f'input is not a regular file: {src}')
    try:
        src = src.resolve(strict=True)
    except OSError as exc:
        raise ConfigError(f'cannot resolve input {src}: {exc}') from exc
    out = Path(out_arg)
    if os.path.lexists(out):
        raise ConfigError(f'output already exists (even empty is refused): {out}')
    try:
        out = out.resolve(strict=False)
    except (OSError, RuntimeError) as exc:
        raise ConfigError(f'cannot resolve output {out}: {exc}') from exc
    work = Path(str(out) + '.partial')
    if os.path.lexists(work):
        raise ConfigError(f'partial output already exists: {work}')
    for candidate in (out, work):
        if candidate == src or candidate.is_relative_to(src):
            raise ConfigError(f'output must not be inside input: {candidate}')
        if candidate.is_relative_to(src.parent):
            raise ConfigError(
                f'output must not be inside the input directory tree: {candidate}')
        if src.is_relative_to(candidate):
            raise ConfigError(f'output must not be an ancestor of input: {candidate}')
    return src, out, work


def _run(argv, cwd: Path, cmdlog: Path, commands, stdout_file=None):
    entry = {'seq': len(commands) + 1, 'argv': argv, 'cwd': str(cwd),
             'started': False, 'returncode': None}
    try:
        completed = subprocess.run(
            argv, cwd=str(cwd), stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
    except OSError as exc:
        entry['error'] = f'{type(exc).__name__}: {exc}'
        _append(cmdlog, entry)
        raise PrepareFailure(f'cannot start {argv[0]}: {exc}') from exc
    entry['started'] = True
    entry['returncode'] = completed.returncode
    if stdout_file is None:
        entry['stdout'] = {'text': _text(completed.stdout)}
    else:
        try:
            with (cwd / stdout_file).open('xb') as handle:
                handle.write(completed.stdout)
        except OSError as exc:
            entry['stdout'] = {'error': f'{type(exc).__name__}: {exc}'}
            _append(cmdlog, entry)
            raise PrepareFailure(f'cannot save {stdout_file}: {exc}') from exc
        entry['stdout'] = {'file': stdout_file, 'bytes': len(completed.stdout),
                           'sha256': _sha256(completed.stdout)}
    entry['stderr'] = {'text': _text(completed.stderr)}
    _append(cmdlog, entry)
    commands.append(entry)
    return completed


def _probe(src: Path, work: Path, cmdlog: Path, commands, filename: str,
           extra, label: str):
    argv = [FFPROBE, '-v', 'error', '-of', 'json', *extra, str(src)]
    completed = _run(argv, work, cmdlog, commands, filename)
    if completed.returncode != 0:
        raise PrepareFailure(
            f'ffprobe {label} exited {completed.returncode}: {_tail(completed.stderr)}')
    try:
        return json.loads(completed.stdout)
    except (json.JSONDecodeError, UnicodeDecodeError) as exc:
        raise PrepareFailure(f'ffprobe {label} output is not JSON: {exc}') from exc


def _packets(doc, index: int, label: str):
    packets = doc.get('packets')
    if not isinstance(packets, list):
        raise PrepareFailure(f'{label}: ffprobe packets section is missing')
    rows = [p for p in packets
            if isinstance(p, dict) and p.get('stream_index') == index]
    if not rows:
        raise PrepareFailure(f'{label}: ffprobe reported no packets for stream {index}')
    return rows


def _timebase(stream, label: str, failure):
    text = stream.get('time_base')
    if not isinstance(text, str):
        raise failure(f'{label} has no time_base')
    try:
        value = Fraction(text)
    except (ValueError, ZeroDivisionError) as exc:
        raise failure(f'{label} has invalid time_base {text!r}') from exc
    if value <= 0:
        raise failure(f'{label} has invalid time_base {text!r}')
    return value


def _packet_fraction(packet, key: str, tb: Fraction, label: str, failure,
                     ordinal: int) -> Fraction:
    value = packet.get(key)
    if value is None or value == 'N/A':
        raise failure(f'{label} packet {ordinal} has no {key}')
    try:
        ticks = _canonical_int(value, f'{label} packet {ordinal} {key}')
    except PrepareFailure as exc:
        raise failure(str(exc)) from exc
    return Fraction(ticks) * tb


FLAG_CHARS = frozenset('KDC_')
RAW_PACKET_FIELDS = ('pts', 'dts', 'duration', 'pos', 'size')


def _raw_packet_value(packet, key):
    value = packet.get(key)
    if isinstance(value, str) and value not in ('N/A', ''):
        try:
            return int(value, 10)
        except ValueError:
            return value
    return value


def _raw_video_row(packet, ordinal: int):
    row: dict[str, object] = {'ordinal': ordinal}
    for key in RAW_PACKET_FIELDS:
        row[key] = _raw_packet_value(packet, key)
    row['flags'] = packet.get('flags')
    return row


def _video_packet_partition(packets, tb: Fraction, label: str, failure,
                            allow_discard: bool):
    presented = []
    discard_rows = []
    for ordinal, packet in enumerate(packets, 1):
        flags = packet.get('flags')
        if not isinstance(flags, str) or len(flags) != 3 or \
                set(flags) - FLAG_CHARS:
            raise failure(
                f'{label} video packet {ordinal} has missing/invalid flags '
                f'{flags!r}; a 3-character K/D/C/_ flags value is required')
        if 'C' in flags:
            raise failure(
                f'{label} video packet {ordinal} is corrupt-flagged '
                f'({flags!r})')
        if 'D' in flags:
            if not allow_discard:
                raise failure(
                    f'{label} video packet {ordinal} is discard-flagged '
                    f'({flags!r}); prepared packets must all be presented')
            discard_rows.append(_raw_video_row(packet, ordinal))
            continue
        presented.append((
            _packet_fraction(packet, 'pts', tb, label, failure, ordinal),
            _packet_fraction(packet, 'duration', tb, label, failure,
                             ordinal)))
    if not presented:
        raise failure(f'{label} has no presented non-discard video packets')
    return {'encodedCount': len(packets),
            'presented': presented,
            'discardRows': discard_rows}


def _format_duration(doc, label: str, failure) -> Fraction:
    fmt = doc.get('format')
    text = fmt.get('duration') if isinstance(fmt, dict) else None
    if not isinstance(text, str):
        raise failure(f'{label} format duration is missing')
    try:
        value = Fraction(text)
    except (ValueError, ZeroDivisionError) as exc:
        raise failure(
            f'{label} format duration is invalid: {text!r}') from exc
    if value <= 0:
        raise failure(
            f'{label} format duration is not positive: {text!r}')
    return value


def _duration_record(seconds: Fraction):
    micro = seconds * 1000000
    return {'secondsRational': str(seconds),
            'microsecondsRational': str(micro),
            'microsecondsInteger': micro.numerator // micro.denominator}


def _payload_ref(packet, ordinal: int, label: str, failure):
    pos, size = packet.get('pos'), packet.get('size')
    if pos is None or size is None or pos == 'N/A' or size == 'N/A':
        raise failure(f'{label} audio packet {ordinal} has no pos/size')
    try:
        pos = _canonical_int(pos, f'{label} audio packet {ordinal} pos')
        size = _canonical_int(size, f'{label} audio packet {ordinal} size')
    except PrepareFailure as exc:
        raise failure(str(exc)) from exc
    if pos < 0 or size <= 0:
        raise failure(f'{label} audio packet {ordinal} has invalid pos/size')
    return pos, size


def _payload_digest(path: Path, pos: int, size: int, label: str, failure):
    try:
        with path.open('rb') as handle:
            handle.seek(pos)
            data = handle.read(size)
    except OSError as exc:
        raise PrepareFailure(f'cannot read {label}: {exc}') from exc
    if len(data) != size:
        raise failure(f'{label} payload is {len(data)} bytes, expected {size}')
    return _sha256(data), len(data)


def _audio_rows(packets, tb: Fraction, label: str, failure, path=None,
                file_bytes=None):
    rows = []
    for ordinal, packet in enumerate(packets, 1):
        row = {'ordinal': ordinal,
               'pts': _packet_fraction(packet, 'pts', tb, label, failure, ordinal),
               'duration': _packet_fraction(packet, 'duration', tb, label,
                                            failure, ordinal)}
        if path is not None:
            pos, size = _payload_ref(packet, ordinal, label, failure)
            if file_bytes is None or pos + size > file_bytes:
                raise failure(
                    f'{label} audio packet {ordinal} pos/size exceeds file size')
            digest, length = _payload_digest(
                path, pos, size, f'{label} audio packet {ordinal}', PrepareFailure)
            row.update({'pos': pos, 'size': size, 'bytes': length,
                        'sha256': digest})
        rows.append(row)
    return rows


def _rate(text, label: str, failure) -> Fraction:
    if not isinstance(text, str) or text in ('0/0', 'N/A'):
        raise failure(f'{label} frame rate is unavailable')
    try:
        value = Fraction(text)
    except (ValueError, ZeroDivisionError) as exc:
        raise failure(f'{label} frame rate is invalid: {text!r}') from exc
    if value <= 0:
        raise failure(f'{label} frame rate is not positive: {text!r}')
    return value


def _video_fps(video, failure) -> Fraction:
    for key in ('avg_frame_rate', 'r_frame_rate'):
        text = video.get(key)
        if isinstance(text, str) and text not in ('0/0', 'N/A'):
            try:
                value = Fraction(text)
            except (ValueError, ZeroDivisionError):
                continue
            if value > 0:
                return value
    raise failure('video frame rate is unavailable or not positive')


def _sar(stream, label: str, failure) -> Fraction:
    text = stream.get('sample_aspect_ratio')
    if not isinstance(text, str) or text in ('N/A', ''):
        raise failure(f'{label} sample_aspect_ratio is unavailable')
    try:
        value = Fraction(text.replace(':', '/'))
    except (ValueError, ZeroDivisionError) as exc:
        raise failure(f'{label} sample_aspect_ratio is invalid: {text!r}') from exc
    if value <= 0:
        raise failure(f'{label} sample_aspect_ratio is invalid: {text!r}')
    return value


def _sample_rate(stream, label: str, failure) -> int:
    try:
        return _canonical_int(stream.get('sample_rate'), f'{label} sample_rate')
    except PrepareFailure as exc:
        raise failure(str(exc)) from exc


def _color_mismatch(source, prepared):
    for key in COLOUR_FIELDS:
        want, got = source.get(key), prepared.get(key)
        if not isinstance(want, str) or want in ('', 'unknown',
                                                  'unspecified', 'N/A'):
            continue
        if got != want:
            return key, want, got
    return None


# Forward only colour values the source actually states, verbatim: a missing,
# unknown or unspecified value stays absent instead of becoming a guess.
def _color_output_options(video):
    options = []
    for key, option in COLOUR_OUTPUT_OPTIONS:
        value = video.get(key)
        if not isinstance(value, str) or value in COLOUR_ABSENT:
            continue
        options.extend((option, value))
    return options


def _validate_source(doc):
    streams = doc.get('streams')
    if not isinstance(streams, list):
        raise PrepareFailure('ffprobe streams section is missing')
    videos = [s for s in streams
              if isinstance(s, dict) and s.get('codec_type') == 'video']
    audios = [s for s in streams
              if isinstance(s, dict) and s.get('codec_type') == 'audio']
    if len(streams) != 2 or len(videos) != 1 or len(audios) != 1:
        raise Unsupported(
            'exactly one H.264 video and one AAC-LC 48k/2ch audio stream are '
            f'required, no other streams (got {len(videos)} video, '
            f'{len(audios)} audio, {len(streams)} total)')
    video, audio = videos[0], audios[0]
    if video.get('codec_name') != 'h264':
        raise Unsupported(f"video codec is {video.get('codec_name')!r}, not h264")
    if video.get('pix_fmt') != 'yuv420p':
        raise Unsupported(
            f"video pixel format is {video.get('pix_fmt')!r}, not yuv420p")
    width, height = video.get('width'), video.get('height')
    if not isinstance(width, int) or not isinstance(height, int) or \
            width <= 0 or height <= 0:
        raise Unsupported('video dimensions are unavailable')
    if width > 960 or height > 544 or width % 2 or height % 2:
        raise Unsupported(
            f'video dimensions {width}x{height} exceed 960x544 or are not even; '
            'this version does not scale')
    video_tb = _timebase(video, 'source video', Unsupported)
    if video_tb.numerator != 1:
        raise Unsupported(
            f'source video time_base {video_tb} has a numerator other than 1')
    audio_tb = _timebase(audio, 'source audio', Unsupported)
    if audio.get('codec_name') != 'aac':
        raise Unsupported(f"audio codec is {audio.get('codec_name')!r}, not aac")
    if audio.get('profile') != 'LC':
        raise Unsupported(f"audio profile is {audio.get('profile')!r}, not AAC-LC")
    if _sample_rate(audio, 'source audio', Unsupported) != 48000 or \
            audio.get('channels') != 2:
        raise Unsupported(
            f"audio is {audio.get('sample_rate')!r} Hz / "
            f"{audio.get('channels')!r} channels, not 48000/2")
    fps = _video_fps(video, Unsupported)
    macroblocks = ((width + 15) // 16) * ((height + 15) // 16)
    if macroblocks > 5120:
        raise Unsupported(
            f'{width}x{height} needs {macroblocks} macroblocks/frame; '
            'level 3.2 MaxFS is 5120')
    if Fraction(macroblocks) * fps > 216000:
        raise Unsupported(
            f'{width}x{height} at {fps} needs '
            f'{Fraction(macroblocks) * fps} macroblocks/s; '
            'level 3.2 MaxMBPS is 216000')
    _sar(video, 'source video', Unsupported)
    return video, audio, video_tb, audio_tb, fps


def _already_compatible(video, audio) -> bool:
    level = video.get('level')
    return (video.get('profile') in PROFILES and
            isinstance(level, int) and 0 < level <= 32 and
            video.get('pix_fmt') == 'yuv420p' and
            video.get('width') is not None and
            video.get('height') is not None and
            audio.get('codec_name') == 'aac' and
            audio.get('profile') == 'LC' and
            audio.get('channels') == 2)


def _validate_prepared(doc, source_video, source_tb):
    streams = doc.get('streams')
    if not isinstance(streams, list):
        raise PrepareFailure('prepared ffprobe streams section is missing')
    videos = [s for s in streams
              if isinstance(s, dict) and s.get('codec_type') == 'video']
    audios = [s for s in streams
              if isinstance(s, dict) and s.get('codec_type') == 'audio']
    if len(streams) != 2 or len(videos) != 1 or len(audios) != 1:
        raise PrepareFailure(
            f'prepared MP4 has {len(videos)} video, {len(audios)} audio, '
            f'{len(streams)} total streams; expected exactly 1+1')
    video, audio = videos[0], audios[0]
    if video.get('codec_name') != 'h264':
        raise PrepareFailure(f"prepared video codec is {video.get('codec_name')!r}")
    if video.get('profile') != 'High':
        raise PrepareFailure(
            f"prepared video profile is {video.get('profile')!r}, not High")
    level = video.get('level')
    if not isinstance(level, int) or level <= 0 or level > 32:
        raise PrepareFailure(
            f'prepared video level {level!r} is not provably <= 32')
    if video.get('pix_fmt') != 'yuv420p':
        raise PrepareFailure(
            f"prepared pix_fmt is {video.get('pix_fmt')!r}, not yuv420p")
    for key in ('width', 'height'):
        if video.get(key) != source_video.get(key):
            raise PrepareFailure(
                f'prepared video {key} {video.get(key)!r} differs from source '
                f'{source_video.get(key)!r}')
    if _sar(video, 'prepared video', PrepareFailure) != \
            _sar(source_video, 'source video', PrepareFailure):
        raise PrepareFailure('prepared video SAR differs from source')
    mismatch = _color_mismatch(source_video, video)
    if mismatch is not None:
        key, want, got = mismatch
        raise PrepareFailure(
            f'prepared video colour metadata {key}={got!r} differs from '
            f'source {want!r}')
    if audio.get('codec_name') != 'aac' or audio.get('profile') != 'LC':
        raise PrepareFailure('prepared audio is not AAC-LC')
    if _sample_rate(audio, 'prepared audio', PrepareFailure) != 48000 or \
            audio.get('channels') != 2:
        raise PrepareFailure(
            f"prepared audio is {audio.get('sample_rate')!r} Hz / "
            f"{audio.get('channels')!r} channels, not 48000/2")
    prepared_tb = _timebase(video, 'prepared video', PrepareFailure)
    if prepared_tb != source_tb:
        raise PrepareFailure(
            f'prepared video time_base {prepared_tb} differs from source '
            f'{source_tb}; the timescale strategy is not proven')
    return video, audio, prepared_tb


def _cmd_summary(entry):
    return {'seq': entry.get('seq'), 'argv': entry.get('argv'),
            'started': entry.get('started'),
            'returncode': entry.get('returncode'),
            'error': entry.get('error')}


def _failure_target(published: bool, out: Path, work: Path) -> Path:
    return out if published else work


def _write_failure(target: Path, status: str, reason: str, stage: str,
                   src: Path, out: Path, commands, attempted: bool) -> None:
    doc = {
        'schema': STATUS_SCHEMA, 'status': status,
        'scopeComplete': False, 'gameComplete': False,
        'input': str(src), 'out': str(out),
        'partial': str(target) if target != out else None,
        'stage': stage, 'reason': reason,
        'videoTranscoded': False, 'videoTranscodeAttempted': attempted,
        'audioTranscoded': False,
        'hardwareDecodeProven': False, 'frameStorageProven': False,
        'cgPlaybackProven': False,
        'commands': [_cmd_summary(entry) for entry in commands],
    }
    try:
        _write_json(target / 'status.json', doc, mode='w')
    except OSError as exc:
        raise PrepareFailure(f'cannot write failure status: {exc}') from exc


def run(args) -> int:
    src, out, work = _preflight(args.input, args.out)
    try:
        work.mkdir(mode=0o755, parents=True, exist_ok=False)
    except OSError as exc:
        raise ConfigError(f'cannot create partial output {work}: {exc}') from exc
    cmdlog = work / 'commands.jsonl'
    try:
        cmdlog.open('x', encoding='utf-8').close()
    except OSError as exc:
        raise ConfigError(f'cannot create command log {cmdlog}: {exc}') from exc
    commands = []
    stage = 'probe-source-streams'
    published = False
    attempted = False
    try:
        streams_doc = _probe(
            src, work, cmdlog, commands, 'source-probe.json',
            ['-show_streams', '-show_format'], 'source streams')
        stage = 'validate-source'
        video, audio, source_tb, audio_tb, fps = _validate_source(streams_doc)
        if _already_compatible(video, audio):
            raise Unsupported(
                'source already satisfies the strict Vita target; no transcode '
                'or prepared MP4 was made. Use tools/mhxx/vita_movie.py directly')
        stage = 'probe-source-packets'
        packets_doc = _probe(
            src, work, cmdlog, commands, 'source-packets.json',
            ['-show_packets', '-show_entries', *PACKET_FIELDS],
            'source packets')
        source_video_packets = _packets(packets_doc, video['index'], 'source video')
        source_audio_packets = _packets(packets_doc, audio['index'], 'source audio')
        stage = 'hash-source'
        source_sha, source_bytes = _sha_source(src)
        stage = 'source-timeline'
        source_timeline = _video_packet_partition(
            source_video_packets, source_tb, 'source', Unsupported, True)
        source_pts = [pts for pts, _duration in source_timeline['presented']]
        source_presented_end = max(
            pts + duration for pts, duration in source_timeline['presented'])
        source_audio = _audio_rows(source_audio_packets, audio_tb, 'source',
                                   Unsupported, src, source_bytes)
        try:
            source_start_pts = _canonical_int(
                video.get('start_pts'), 'source video start_pts')
        except PrepareFailure as exc:
            raise Unsupported(str(exc)) from exc
        source_start = Fraction(source_start_pts) * source_tb
        if source_start != min(source_pts):
            raise Unsupported(
                f'source video start_pts {source_start_pts} ({source_start}s) '
                f'does not equal the minimum presented PTS {min(source_pts)}; '
                'refusing to guess a timeline shift')
        presented_duration = source_presented_end - source_start
        presented_duration_ts = presented_duration / source_tb
        if presented_duration <= 0 or presented_duration_ts.denominator != 1:
            raise Unsupported(
                f'invalid presented source duration {presented_duration}s '
                f'({presented_duration_ts} ticks)')
        presented_duration_ts = int(presented_duration_ts)
        try:
            source_duration_ts = _canonical_int(
                video.get('duration_ts'), 'source video track duration_ts')
            source_audio_duration_ts = _canonical_int(
                audio.get('duration_ts'), 'source audio duration_ts')
        except PrepareFailure as exc:
            raise Unsupported(str(exc)) from exc
        if source_duration_ts <= 0 or source_audio_duration_ts <= 0:
            raise Unsupported(
                'source video track/audio duration_ts is not positive: '
                f'{source_duration_ts}/{source_audio_duration_ts}')
        source_format_duration = _format_duration(
            streams_doc, 'source', Unsupported)
        source_format_duration_text = streams_doc['format']['duration']
        source_audio_duration = (
            Fraction(source_audio_duration_ts) * audio_tb)
        stage = 'encode'
        prepared = work / 'prepared.mp4'
        color_options = _color_output_options(video)
        ffmpeg_argv = [
            FFMPEG, '-nostdin', '-n', '-copyts', '-i', str(src),
            '-map', '0:v:0', '-map', '0:a:0',
            '-c:v', 'libx264', '-profile:v', 'high', '-level:v', '3.2',
            '-preset', 'slow', '-crf', '16', '-pix_fmt', 'yuv420p',
            '-x264-params', 'ref=4:vbv-maxrate=16000:vbv-bufsize=16000',
            '-c:a', 'copy', '-fps_mode:v', 'passthrough',
            '-enc_time_base:v:0', f'{source_tb.numerator}/{source_tb.denominator}',
            '-avoid_negative_ts', 'disabled', '-movflags',
            '+faststart+write_colr',
            '-video_track_timescale', str(source_tb.denominator),
            *color_options,
            str(prepared),
        ]
        attempted = True
        encoded = _run(ffmpeg_argv, work, cmdlog, commands)
        if encoded.returncode != 0:
            raise PrepareFailure(
                f'ffmpeg transcode exited {encoded.returncode}: '
                f'{_tail(encoded.stderr)}')
        if not prepared.is_file():
            raise PrepareFailure(f'ffmpeg did not create {prepared}')
        prepared_sha, prepared_bytes = _sha_source(prepared)
        stage = 'probe-prepared-streams'
        prepared_doc = _probe(
            prepared, work, cmdlog, commands, 'prepared-probe.json',
            ['-show_streams', '-show_format'], 'prepared streams')
        stage = 'validate-prepared'
        prepared_video, prepared_audio, prepared_tb = _validate_prepared(
            prepared_doc, video, source_tb)
        stage = 'probe-prepared-packets'
        prepared_packets_doc = _probe(
            prepared, work, cmdlog, commands, 'prepared-packets.json',
            ['-show_packets', '-show_entries', *PACKET_FIELDS],
            'prepared packets')
        prepared_video_packets = _packets(
            prepared_packets_doc, prepared_video['index'], 'prepared video')
        prepared_audio_packets = _packets(
            prepared_packets_doc, prepared_audio['index'], 'prepared audio')
        stage = 'verify-video-timeline'
        prepared_timeline = _video_packet_partition(
            prepared_video_packets, prepared_tb, 'prepared', PrepareFailure,
            False)
        prepared_pts = [pts for pts, _duration
                        in prepared_timeline['presented']]
        if len(source_pts) != len(prepared_pts):
            raise PrepareFailure(
                'presented video packet count changed (discard-flagged '
                f'source packets excluded): {len(source_pts)} -> '
                f'{len(prepared_pts)}')
        if sorted(source_pts) != sorted(prepared_pts):
            raise PrepareFailure(
                'presented video PTS multiset (pts * timebase, exact '
                'Fractions, discard-flagged source packets excluded) '
                'changed; no count or PTS tolerance is applied')
        try:
            prepared_start_pts = _canonical_int(
                prepared_video.get('start_pts'), 'prepared video start_pts')
            prepared_duration_ts = _canonical_int(
                prepared_video.get('duration_ts'), 'prepared video duration_ts')
        except PrepareFailure as exc:
            raise PrepareFailure(str(exc)) from exc
        prepared_start = Fraction(prepared_start_pts) * prepared_tb
        if prepared_start != source_start:
            raise PrepareFailure(
                f'prepared video start_pts {prepared_start_pts} '
                f'({prepared_start}s) differs from source start_pts '
                f'{source_start_pts} ({source_start}s); a timeline shift is '
                'not proven')
        if prepared_start != min(prepared_pts):
            raise PrepareFailure(
                f'prepared video start_pts {prepared_start_pts} '
                f'({prepared_start}s) does not equal its minimum presented '
                f'PTS {min(prepared_pts)}')
        prepared_duration_in_source = (
            Fraction(prepared_duration_ts) * prepared_tb / source_tb)
        if prepared_duration_in_source != Fraction(presented_duration_ts):
            raise PrepareFailure(
                'prepared video duration does not equal the presented '
                '(discard-excluded) source duration: '
                f'{prepared_duration_in_source} != {presented_duration_ts} '
                f'source ticks ({presented_duration}s); '
                f'source track duration {source_duration_ts} is encoded-only '
                'and is not the presentation gate')
        stage = 'verify-audio'
        prepared_audio_tb = _timebase(
            prepared_audio, 'prepared audio', PrepareFailure)
        if prepared_audio_tb != audio_tb:
            raise PrepareFailure(
                f'prepared audio time_base {prepared_audio_tb} differs from '
                f'source {audio_tb}; audio timebase must remain exact')
        try:
            prepared_audio_duration_ts = _canonical_int(
                prepared_audio.get('duration_ts'), 'prepared audio duration_ts')
        except PrepareFailure as exc:
            raise PrepareFailure(str(exc)) from exc
        prepared_audio_duration = (
            Fraction(prepared_audio_duration_ts) * prepared_audio_tb)
        if prepared_audio_duration != source_audio_duration:
            raise PrepareFailure(
                'prepared audio duration_ts * time_base differs from source: '
                f'{prepared_audio_duration} != {source_audio_duration}')
        prepared_format_duration = _format_duration(
            prepared_doc, 'prepared', PrepareFailure)
        prepared_format_duration_text = prepared_doc['format']['duration']
        # The prepared MP4 is an intermediate container only. Its format
        # duration is a muxer-rounded summary, not the authoritative clip end
        # (movie02: source 60.160160 vs prepared 60.160146). The timeline gates
        # above compare exact presented PTS and exact audio timestamps/payloads;
        # this container value is recorded with its exact rational delta for
        # audit, and is never used as an equality gate or epsilon check.
        format_duration_delta = (
            prepared_format_duration - source_format_duration)
        prepared_audio_rows = _audio_rows(
            prepared_audio_packets, prepared_audio_tb, 'prepared',
            PrepareFailure, prepared, prepared_bytes)
        if len(source_audio) != len(prepared_audio_rows):
            raise PrepareFailure(
                f'audio packet count changed: {len(source_audio)} -> '
                f'{len(prepared_audio_rows)}')
        payload_rows = []
        for src_row, prep_row in zip(source_audio, prepared_audio_rows):
            ordinal = src_row['ordinal']
            if src_row['pts'] != prep_row['pts'] or \
                    src_row['duration'] != prep_row['duration']:
                raise PrepareFailure(
                    f'audio packet {ordinal} pts/duration changed')
            if src_row['bytes'] != prep_row['bytes'] or \
                    src_row['sha256'] != prep_row['sha256']:
                raise PrepareFailure(
                    f'audio packet {ordinal} payload bytes/SHA-256 changed')
            payload_rows.append({
                'packet': ordinal,
                'source': {'pos': src_row['pos'], 'size': src_row['size'],
                           'bytes': src_row['bytes'],
                           'sha256': src_row['sha256']},
                'prepared': {'pos': prep_row['pos'], 'size': prep_row['size'],
                             'bytes': prep_row['bytes'],
                             'sha256': prep_row['sha256']},
            })
        stage = 'write-verification'
        source_video_track_duration = (
            Fraction(source_duration_ts) * source_tb)
        clip_end = max(source_format_duration, source_audio_duration)
        clip_duration = {
            'authority': 'sourceFormatDuration and sourceAudioDuration from '
                         'the original source; the prepared intermediate MP4 '
                         'format duration is not authoritative for clip end',
            'sourceClipEndAuthoritative': True,
            'preparedContainerIntermediateOnly': True,
            'sourceFormatDuration': {
                'text': source_format_duration_text,
                **_duration_record(source_format_duration)},
            'sourceAudioDuration': {
                'durationTs': source_audio_duration_ts,
                'timebase': str(audio_tb),
                **_duration_record(source_audio_duration)},
            'sourceVideoTrackDuration': {
                'durationTs': source_duration_ts,
                'timebase': str(source_tb),
                **_duration_record(source_video_track_duration)},
            'sourceVideoPresentedDuration': {
                'durationTs': presented_duration_ts,
                'timebase': str(source_tb),
                'secondsRational': str(presented_duration)},
            'end': {
                'selection': 'max(sourceFormatDuration, '
                             'sourceAudioDuration)',
                **_duration_record(clip_end)},
        }
        verification = {
            'schema': VERIFY_SCHEMA,
            'video': {
                'semantics': 'presented source packets: AV_PKT_FLAG_DISCARD '
                             'packets are counted as encoded but excluded '
                             'from PTS/duration; no tolerance is applied',
                'sourcePackets': source_timeline['encodedCount'],
                'sourceEncodedPackets': source_timeline['encodedCount'],
                'sourcePresentedPackets': len(source_pts),
                'sourceDiscardedPackets':
                    len(source_timeline['discardRows']),
                'discardRows': source_timeline['discardRows'],
                'preparedPackets': len(prepared_pts),
                'preparedDiscardedPackets': 0,
                'presentedCountExact': True,
                'sourceTimebase': str(source_tb),
                'preparedTimebase': str(prepared_tb),
                'timebaseExact': True,
                'presentedPtsMultisetExact': True,
                'sourceStartPts': source_start_pts,
                'preparedStartPts': prepared_start_pts,
                'presentedStartExact': True,
                'sourceDurationTs': source_duration_ts,
                'sourceTrackDurationTs': source_duration_ts,
                'sourcePresentedDurationTs': presented_duration_ts,
                'preparedDurationTs': prepared_duration_ts,
                'preparedDurationInSourceTicks':
                    str(prepared_duration_in_source),
                'presentedDurationExact': True,
                'dtsPolicy': 'source/prepared DTS retained independently; '
                             'DTS equality is not required after re-encode',
            },
            'audio': {
                'sourcePackets': len(source_audio),
                'preparedPackets': len(prepared_audio_rows),
                'packetCountExact': True,
                'ptsDurationExact': True,
                'payloadBytesAndSha256Exact': True,
                'sourceTimebase': str(audio_tb),
                'preparedTimebase': str(prepared_audio_tb),
                'timebaseExact': True,
                'sourceDurationTs': source_audio_duration_ts,
                'preparedDurationTs': prepared_audio_duration_ts,
                'durationExact': True,
                'durationExactScope': 'prepared audio duration_ts * '
                                      'time_base equals source audio '
                                      'duration_ts * time_base; not container '
                                      'format duration',
                'sourceFormatDuration': source_format_duration_text,
                'preparedFormatDuration': prepared_format_duration_text,
                'formatDurationExact': prepared_format_duration ==
                                       source_format_duration,
                'formatDurationDeltaSecondsRational': str(
                    format_duration_delta),
                'formatDurationRole': 'prepared intermediate container only; '
                                      'not a clip end gate',
                'preparedContainerIntermediateOnly': True,
                'sourceClipEndAuthoritative': True,
                'nbFramesCompared': False,
                'nbFramesMetadata': {
                    'source': audio.get('nb_frames'),
                    'prepared': prepared_audio.get('nb_frames'),
                    'reason': 'stream nb_frames is stts/edit-list metadata '
                              'and is not the packet-count gate; demuxed '
                              'AAC packets are compared individually'},
            },
            'videoLossless': False,
            'videoBitexact': False,
            'audioTranscoded': False,
        }
        _write_json(work / 'verification.json', verification)
        _write_jsonl(work / 'audio-payload-verification.jsonl', payload_rows)
        stage = 'manifest'
        source_format = streams_doc.get('format')
        if not isinstance(source_format, dict):
            source_format = {}
        prepared_format = prepared_doc.get('format')
        if not isinstance(prepared_format, dict):
            prepared_format = {}
        manifest = {
            'schema': SCHEMA, 'status': 'complete',
            'scopeComplete': True, 'gameComplete': False,
            'runtimeIntegration': 'pending',
            'scope': 'one out-of-profile MP4 clip re-encoded to High 3.2 '
                     'yuv420p with AAC copied; no ROMFS/ZIP/VPK',
            'source': {'path': str(src), 'bytes': source_bytes,
                       'sha256': source_sha, 'readOnly': True,
                       'probe': 'source-probe.json',
                       'packets': 'source-packets.json'},
            'prepared': {'file': 'prepared.mp4', 'path': str(out / 'prepared.mp4'),
                         'bytes': prepared_bytes, 'sha256': prepared_sha,
                         'probe': 'prepared-probe.json',
                         'packets': 'prepared-packets.json'},
            'videoTranscoded': True,
            'video': {
                'codec': prepared_video.get('codec_name'),
                'profile': prepared_video.get('profile'),
                'level': prepared_video.get('level'),
                'width': prepared_video.get('width'),
                'height': prepared_video.get('height'),
                'pixFmt': prepared_video.get('pix_fmt'),
                'sampleAspectRatio': prepared_video.get('sample_aspect_ratio'),
                'timebase': str(prepared_tb),
                'sourceTimebase': str(source_tb),
                'fps': str(fps),
                'packetCount': len(prepared_pts),
                'presentedPacketCount': len(prepared_pts),
                'sourcePacketCount': source_timeline['encodedCount'],
                'sourceEncodedPackets': source_timeline['encodedCount'],
                'sourcePresentedPackets': len(source_pts),
                'sourceDiscardedPackets':
                    len(source_timeline['discardRows']),
                'discardRows': source_timeline['discardRows'],
                'durationTs': prepared_duration_ts,
                'sourceDurationTs': source_duration_ts,
                'sourceTrackDurationTs': source_duration_ts,
                'sourcePresentedDurationTs': presented_duration_ts,
                'lossless': False, 'bitexact': False,
                'presentedFrameCountPreserved': True,
                'presentedTimelinePreserved': True,
            },
            'audio': {
                'codec': prepared_audio.get('codec_name'),
                'profile': prepared_audio.get('profile'),
                'sampleRate': 48000,
                'channels': prepared_audio.get('channels'),
                'transcoded': False, 'codecCopy': True,
                'packetCount': len(prepared_audio_rows),
                'sourcePacketCount': len(source_audio),
                'payloadBytesAndSha256Exact': True,
                'sourceDurationTs': source_audio_duration_ts,
                'preparedDurationTs': prepared_audio_duration_ts,
                'sourceFormatDuration': source_format_duration_text,
                'preparedFormatDuration': prepared_format_duration_text,
                'durationExact': True,
                'durationExactScope': 'prepared audio duration_ts * '
                                      'time_base equals source audio '
                                      'duration_ts * time_base; not container '
                                      'format duration',
                'formatDurationExact': prepared_format_duration ==
                                       source_format_duration,
                'formatDurationDeltaSecondsRational': str(
                    format_duration_delta),
                'formatDurationRole': 'prepared intermediate container only; '
                                      'not a clip end gate',
                'preparedContainerIntermediateOnly': True,
                'sourceClipEndAuthoritative': True,
            },
            'container': {
                'sourceFormat': source_format.get('format_name'),
                'preparedFormat': prepared_format.get('format_name'),
                'sourceDuration': source_format_duration_text,
                'preparedDuration': prepared_format_duration_text,
                'durationSecondsRational': str(source_format_duration),
                'preparedDurationSecondsRational': str(
                    prepared_format_duration),
                'formatDurationDeltaSecondsRational': str(
                    format_duration_delta),
                'durationExact': prepared_format_duration ==
                                 source_format_duration,
                'formatDurationRole': 'prepared intermediate container only; '
                                      'not a clip end gate',
                'preparedContainerIntermediateOnly': True,
                'sourceClipEndAuthoritative': True,
            },
            'clipDuration': clip_duration,
            'runtimePresentationContract': {
                'requiredHoldLastFrameUntilClipEnd': True,
                'implemented': False,
                'clipEndSource': 'clipDuration.end (sourceAuthoritative)',
                'sourceClipEndAuthoritative': True,
                'preparedContainerIntermediateOnly': True,
                'clipEndSecondsRational': str(clip_end),
                'note': 'The runtime must hold the final decoded frame until '
                        'clipDuration ends; clip end comes from the source '
                        'format/audio max, never the prepared intermediate '
                        'MP4 format duration. No AvPlayer/SceAvcodec hold '
                        'behavior is implemented or claimed.',
            },
            'verification': {'file': 'verification.json',
                             'audioPayloads': 'audio-payload-verification.jsonl'},
            'commands': {'log': 'commands.jsonl', 'count': len(commands)},
            'nextStage': {
                'tool': 'tools/mhxx/vita_movie.py',
                'input': str(out / 'prepared.mp4'),
                'note': 'run the existing lossless demux/index stage on '
                        'prepared.mp4 with a new output directory',
            },
            'notProven': [
                'Vita hardware H.264 decode and SceAvcdec AU submission',
                'frame buffer allocation/storage and runtime Extractor wiring',
                'CG playback and A/V synchronization',
                'full-game asset/VPK completeness',
            ],
            'hardwareDecodeProven': False, 'frameStorageProven': False,
            'cgPlaybackProven': False,
            'limitations': [
                'Video was re-encoded with libx264 CRF 16 preset slow; it is '
                'lossy and neither bitexact nor lossless video.',
                'Presented frame count and presented PTS/display timeline '
                'are preserved exactly: AV_PKT_FLAG_DISCARD source packets '
                'remain counted as encoded but are excluded from the '
                'presented PTS/duration set, and no count/PTS tolerance is '
                'applied. DTS may be reordered by the encoder and is not '
                'compared.',
                'The runtime is not implemented; holding the final decoded '
                'frame until clipDuration ends is required by '
                'runtimePresentationContract and is not proven or claimed.',
                'No scaling, frame-rate conversion, audio re-encode, audio '
                'drop or frame trim is performed.',
                'The prepared MP4 format duration is an intermediate '
                'container summary and may differ from the source by muxer '
                'rounding; both exact values and their rational delta are '
                'recorded, and neither equality nor an epsilon is a gate or '
                'the clip end. clipDuration is source-authoritative.',
                'This directory proves only offline compatibility encoding of '
                'one clip; it contains no ROMFS, ZIP, VPK or playback demo.',
            ],
        }
        stage = 'publish'
        if os.path.lexists(out):
            raise PrepareFailure(f'output appeared during the run: {out}')
        try:
            os.rename(work, out)
        except OSError as exc:
            raise PrepareFailure(f'cannot publish output {out}: {exc}') from exc
        published = True
        stage = 'write-status-manifest'
        status = {
            'schema': STATUS_SCHEMA, 'status': 'complete',
            'scopeComplete': True, 'gameComplete': False,
            'runtimeIntegration': 'pending', 'input': str(src),
            'out': str(out), 'partial': None, 'prepared': 'prepared.mp4',
            'videoTranscoded': True, 'videoLossless': False,
            'videoBitexact': False, 'audioTranscoded': False,
            'audioPayloadBytesAndSha256Exact': True,
            'hardwareDecodeProven': False, 'frameStorageProven': False,
            'cgPlaybackProven': False,
            'manifest': 'manifest.json', 'verification': 'verification.json',
            'commands': [_cmd_summary(entry) for entry in commands],
        }
        _write_json(out / 'status.json', status)
        _write_json(out / 'manifest.json', manifest)
    except Unsupported as exc:
        target = _failure_target(published, out, work)
        _write_failure(target, 'unsupported', str(exc), stage, src, out,
                       commands, attempted)
        print(f'vita_movie_prepare: unsupported: {exc}', file=sys.stderr)
        return 3
    except PrepareFailure as exc:
        target = _failure_target(published, out, work)
        _write_failure(target, 'failed', str(exc), stage, src, out, commands,
                       attempted)
        print(f'vita_movie_prepare: failed: {exc}', file=sys.stderr)
        return 4
    except Exception as exc:
        target = _failure_target(published, out, work)
        raw = f'{type(exc).__name__}: {exc}'
        _write_failure(target, 'failed', raw, stage, src, out, commands,
                       attempted)
        print(f'vita_movie_prepare: fatal: {raw}', file=sys.stderr)
        return 4
    print(_json({'status': 'complete', 'out': str(out),
                 'prepared': 'prepared.mp4', 'scopeComplete': True,
                 'gameComplete': False, 'videoTranscoded': True,
                 'videoLossless': False, 'audioTranscoded': False,
                 'videoPackets': len(prepared_pts),
                 'audioPackets': len(prepared_audio_rows),
                 'nextStage': 'tools/mhxx/vita_movie.py'}))
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description='Re-encode one out-of-profile H.264 MP4 for Vita movie '
                    'compatibility; audio is copied, never re-encoded.')
    parser.add_argument('--input', required=True,
                        help='existing regular MP4 file (not a symlink)')
    parser.add_argument('--out', required=True,
                        help='new output directory; must not exist')
    args = parser.parse_args(argv)
    try:
        return run(args)
    except ConfigError as exc:
        print(f'vita_movie_prepare: {exc}', file=sys.stderr)
        return 2
    except Exception as exc:
        print(f'vita_movie_prepare: fatal: {type(exc).__name__}: {exc}',
              file=sys.stderr)
        return 4


if __name__ == '__main__':
    raise SystemExit(main())
