#!/usr/bin/env python3
"""Offline preparation of one compatible MP4 movie clip for MHGU-Vita.

This development-machine tool preserves the original H.264 video and AAC audio
by stream copy: Annex B H.264 with AUDs, ADTS AAC, and one index line per source
packet in decode order.  It does not transcode, change speed, drop audio, remux
the clip, create ROMFS/ZIP/VPK files, or claim hardware decode/frame storage,
runtime Extractor wiring or CG playback.  A successful run means only that this
one clip's offline preparation is complete; gameComplete is always false.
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

SCHEMA = 'mhxx-vita-movie-offline/1'
STATUS_SCHEMA = 'mhxx-vita-movie-status/1'
FFPROBE = '/usr/bin/ffprobe'
FFMPEG = '/usr/bin/ffmpeg'
RATES = (96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050,
         16000, 12000, 11025, 8000, 7350)
INDEX_FIELDS = ['offset', 'size', 'ptsUs', 'dtsUs', 'durationUs',
                'originalTicks', 'timebase', 'flags', 'sourcePos',
                'sourceSize', 'sideData']


class ConfigError(Exception):
    pass


class Unsupported(Exception):
    pass


class MovieFailure(Exception):
    pass


def _text(value: bytes) -> str:
    return value.decode('utf-8', 'replace')


def _tail(value: bytes, limit: int = 800) -> str:
    return _text(value).strip()[-limit:]


def _json(value) -> str:
    return json.dumps(value, ensure_ascii=False, sort_keys=True,
                      separators=(',', ':'))


def _write_json(path: Path, value, mode: str = 'x') -> None:
    text = json.dumps(value, ensure_ascii=False, indent=2, sort_keys=True) + '\n'
    with path.open(mode, encoding='utf-8') as handle:
        handle.write(text)


def _append(path: Path, entry) -> None:
    try:
        with path.open('a', encoding='utf-8') as handle:
            handle.write(_json(entry) + '\n')
    except OSError as exc:
        raise MovieFailure(f'cannot append command log {path}: {exc}') from exc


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
        raise MovieFailure(f'cannot read input {path}: {exc}') from exc
    return digest.hexdigest(), size


def _round_half_away(value: Fraction) -> int:
    if value < 0:
        return -_round_half_away(-value)
    return (2 * value.numerator + value.denominator) // (2 * value.denominator)


def _duration_us(value):
    if not isinstance(value, str):
        return None
    try:
        seconds = Fraction(value)
    except (ValueError, ZeroDivisionError):
        return None
    if seconds < 0:
        return None
    return _round_half_away(seconds * 1000000)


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
    romfs = next((p for p in src.parents if p.name.casefold() == 'romfs'), None)
    for candidate in (out, work):
        if candidate == src or candidate.is_relative_to(src):
            raise ConfigError(f'output must not be inside input: {candidate}')
        if candidate.is_relative_to(src.parent):
            raise ConfigError(
                f'output must not be inside the input directory tree: {candidate}')
        if romfs is not None and candidate.is_relative_to(romfs):
            raise ConfigError(
                f'output must not be inside the source romfs tree: {candidate}')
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
        raise MovieFailure(f'cannot start {argv[0]}: {exc}') from exc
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
            raise MovieFailure(f'cannot save {stdout_file}: {exc}') from exc
        entry['stdout'] = {'file': stdout_file, 'bytes': len(completed.stdout),
                           'sha256': _sha256(completed.stdout)}
    entry['stderr'] = {'text': _text(completed.stderr)}
    _append(cmdlog, entry)
    commands.append(entry)
    return completed


def _probe_json(src, work, cmdlog, commands, filename, extra, label):
    argv = [FFPROBE, '-v', 'error', '-of', 'json', *extra, str(src)]
    completed = _run(argv, work, cmdlog, commands, filename)
    if completed.returncode != 0:
        raise MovieFailure(
            f'ffprobe {label} exited {completed.returncode}: {_tail(completed.stderr)}')
    try:
        return json.loads(completed.stdout)
    except (json.JSONDecodeError, UnicodeDecodeError) as exc:
        raise MovieFailure(f'ffprobe {label} output is not JSON: {exc}') from exc


def _validate_streams(doc):
    streams = doc.get('streams')
    if not isinstance(streams, list):
        raise MovieFailure('ffprobe streams section is missing')
    videos = [s for s in streams
              if isinstance(s, dict) and s.get('codec_type') == 'video']
    audios = [s for s in streams
              if isinstance(s, dict) and s.get('codec_type') == 'audio']
    if len(videos) != 1 or len(audios) != 1:
        raise Unsupported(
            f'exactly one video and one audio stream are required '
            f'(got {len(videos)} video, {len(audios)} audio)')
    video, audio = videos[0], audios[0]
    if video.get('codec_name') != 'h264':
        raise Unsupported(f"video codec is {video.get('codec_name')!r}, not h264")
    if video.get('profile') not in ('Constrained Baseline', 'Baseline', 'Main', 'High'):
        raise Unsupported(f"video profile is {video.get('profile')!r}")
    if video.get('pix_fmt') != 'yuv420p':
        raise Unsupported(
            f"video pixel format is {video.get('pix_fmt')!r}, not yuv420p")
    width, height = video.get('width'), video.get('height')
    if not isinstance(width, int) or not isinstance(height, int) or width <= 0 or height <= 0:
        raise Unsupported('video dimensions are unavailable')
    if width > 960 or height > 544 or width % 2 or height % 2:
        raise Unsupported(
            f'video dimensions {width}x{height} exceed 960x544 or are not even')
    level = video.get('level')
    if not isinstance(level, int) or level <= 0 or level > 32:
        raise Unsupported(f'video level {level!r} is not provably <= 32')
    if audio.get('codec_name') != 'aac':
        raise Unsupported(f"audio codec is {audio.get('codec_name')!r}, not aac")
    if audio.get('profile') != 'LC':
        raise Unsupported(f"audio profile is {audio.get('profile')!r}, not AAC-LC")
    sample_rate = audio.get('sample_rate')
    if not ((isinstance(sample_rate, int) and sample_rate == 48000) or
            sample_rate == '48000') or audio.get('channels') != 2:
        raise Unsupported(
            f"audio is {audio.get('sample_rate')!r} Hz / "
            f"{audio.get('channels')!r} channels, not 48000/2")
    for stream in (video, audio):
        timebase = stream.get('time_base')
        if not isinstance(timebase, str):
            raise Unsupported(f"stream {stream.get('index')} has no time_base")
        try:
            value = Fraction(timebase)
        except (ValueError, ZeroDivisionError) as exc:
            raise Unsupported(f'invalid time_base {timebase!r}') from exc
        if value <= 0:
            raise Unsupported(f'invalid time_base {timebase!r}')
    return video, audio


def _packet_list(doc, index):
    packets = doc.get('packets')
    if not isinstance(packets, list):
        raise MovieFailure('ffprobe packets section is missing')
    result = [p for p in packets
              if isinstance(p, dict) and p.get('stream_index') == index]
    if not result:
        raise MovieFailure(f'ffprobe reported no packets for stream {index}')
    return result


def _req_int(packet, key, ordinal, allow_negative=True):
    value = packet.get(key)
    if not isinstance(value, int) or isinstance(value, bool):
        raise MovieFailure(
            f'packet {ordinal}: {key}={value!r} is unavailable; refusing to guess')
    if not allow_negative and value < 0:
        raise MovieFailure(f'packet {ordinal}: negative {key}={value}')
    return value


def _opt_nonneg(packet, key, ordinal):
    value = packet.get(key)
    if value is None:
        return None
    if isinstance(value, str) and value.isascii() and value.isdecimal():
        value = int(value)
    if not isinstance(value, int) or isinstance(value, bool) or value < 0:
        raise MovieFailure(f'packet {ordinal}: invalid {key}={value!r}')
    return value


def _side_data(packet, ordinal):
    value = packet.get('side_data_list')
    if value is None:
        return []
    if not isinstance(value, list):
        raise MovieFailure(f'packet {ordinal}: side_data_list is not a list')
    return value


def _time_fields(packet, tb_text, tb, ordinal):
    pts = _req_int(packet, 'pts', ordinal)
    dts = _req_int(packet, 'dts', ordinal)
    duration = _req_int(packet, 'duration', ordinal, False)
    return {
        'ptsUs': _round_half_away(Fraction(pts) * tb * 1000000),
        'dtsUs': _round_half_away(Fraction(dts) * tb * 1000000),
        'durationUs': _round_half_away(Fraction(duration) * tb * 1000000),
        'originalTicks': {'pts': pts, 'dts': dts, 'duration': duration},
        'timebase': tb_text,
        'flags': packet.get('flags'),
        'sourcePos': _opt_nonneg(packet, 'pos', ordinal),
        'sourceSize': _opt_nonneg(packet, 'size', ordinal),
        'sideData': _side_data(packet, ordinal),
    }


def _skip_fields(items):
    skip = discard = None
    for item in items:
        if isinstance(item, dict):
            if 'skip_samples' in item:
                skip = item['skip_samples']
            if 'discard_padding' in item:
                discard = item['discard_padding']
    return skip, discard


def _video_index(data, packets, tb_text, tb):
    starts = []
    cursor = 0
    while cursor + 3 <= len(data):
        if data.startswith(b'\x00\x00\x00\x01', cursor):
            starts.append((cursor, 4))
            cursor += 4
        elif data.startswith(b'\x00\x00\x01', cursor):
            starts.append((cursor, 3))
            cursor += 3
        else:
            cursor += 1
    if not starts:
        raise MovieFailure('video stream has no Annex B start code')
    if data[:starts[0][0]].strip(b'\x00'):
        raise MovieFailure('non-zero bytes before the first video start code')
    # Rebuild NAL ranges without relying on tuple equality.
    nals = []
    for ordinal, (position, start_length) in enumerate(starts):
        nal_start = position + start_length
        nal_end = starts[ordinal + 1][0] if ordinal + 1 < len(starts) else len(data)
        if nal_start >= nal_end:
            raise MovieFailure(f'empty or truncated NAL at byte {position}')
        header = data[nal_start]
        if header & 0x80:
            raise MovieFailure(f'forbidden_zero_bit set at byte {nal_start}')
        nal_type = header & 0x1f
        if nal_type == 0:
            raise MovieFailure(f'unspecified NAL type at byte {nal_start}')
        nals.append((position, nal_start, nal_end, nal_type))
    kinds = [nal[3] for nal in nals]
    if 7 not in kinds or 8 not in kinds:
        raise MovieFailure('Annex B output has no SPS/PPS parameter sets')
    auds = [nal[0] for nal in nals if nal[3] == 9]
    if len(auds) != len(packets):
        raise MovieFailure(
            f'AUD count {len(auds)} != source video packet count {len(packets)}')
    bounds = [0] + auds[1:] + [len(data)]
    if len(bounds) != len(packets) + 1:
        raise MovieFailure('internal access-unit boundary count mismatch')
    for left, right in zip(bounds, bounds[1:]):
        if not 0 <= left < right <= len(data):
            raise MovieFailure('access-unit byte range is not closed')
    vcl = [False] * len(packets)
    au = 0
    for position, _, _, nal_type in nals:
        while au + 1 < len(packets) and position >= bounds[au + 1]:
            au += 1
        if 1 <= nal_type <= 5:
            vcl[au] = True
    if not all(vcl):
        raise MovieFailure('one or more access units contain no VCL slice NAL')
    rows = []
    for ordinal, packet in enumerate(packets):
        start, end = bounds[ordinal], bounds[ordinal + 1]
        row = {'accessUnit': ordinal, 'offset': start, 'size': end - start,
               'audOffset': auds[ordinal]}
        row.update(_time_fields(packet, tb_text, tb, ordinal))
        rows.append(row)
    return rows, auds[0]


def _audio_index(data, packets, tb_text, tb):
    rows = []
    offset = 0
    while offset < len(data):
        if len(data) - offset < 7:
            raise MovieFailure(f'truncated ADTS header at byte {offset}')
        b0, b1, b2, b3, b4, b5, b6 = data[offset:offset + 7]
        if b0 != 0xff or (b1 & 0xf0) != 0xf0:
            raise MovieFailure(f'bad ADTS sync at byte {offset}')
        if b1 & 0x06:
            raise MovieFailure(f'bad ADTS layer at byte {offset}')
        header_bytes = 7 if (b1 & 0x01) else 9
        if len(data) - offset < header_bytes:
            raise MovieFailure(f'truncated ADTS CRC header at byte {offset}')
        frame_bytes = ((b3 & 0x03) << 11) | (b4 << 3) | (b5 >> 5)
        if frame_bytes <= header_bytes:
            raise MovieFailure(f'invalid ADTS frame length {frame_bytes} at byte {offset}')
        if offset + frame_bytes > len(data):
            raise MovieFailure(f'ADTS frame overruns stream at byte {offset}')
        rate_index = (b2 >> 2) & 0x0f
        if rate_index >= len(RATES) or RATES[rate_index] != 48000:
            raise MovieFailure(f'ADTS sample rate is not 48000 at byte {offset}')
        channels = ((b2 & 0x01) << 2) | (b3 >> 6)
        if channels != 2:
            raise MovieFailure(
                f'ADTS channel configuration {channels} is not 2 at byte {offset}')
        if b6 & 0x03:
            raise MovieFailure(
                f'ADTS raw data blocks {b6 & 0x03} unsupported at byte {offset}')
        ordinal = len(rows)
        if ordinal >= len(packets):
            raise MovieFailure('ADTS has more frames than source audio packets')
        skip, discard = _skip_fields(_side_data(packets[ordinal], ordinal))
        row = {'offset': offset, 'size': frame_bytes,
               'adtsHeaderBytes': header_bytes,
               'rawAacOffset': offset + header_bytes,
               'rawAacSize': frame_bytes - header_bytes,
               'skipSamples': skip, 'discardPadding': discard}
        row.update(_time_fields(packets[ordinal], tb_text, tb, ordinal))
        rows.append(row)
        offset += frame_bytes
    if offset != len(data):
        raise MovieFailure('ADTS parser did not close the stream')
    if len(rows) != len(packets):
        raise MovieFailure(
            f'ADTS frame count {len(rows)} != source audio packet count {len(packets)}')
    return rows


def _write_index(path: Path, rows) -> None:
    with path.open('x', encoding='utf-8') as handle:
        for row in rows:
            handle.write(_json(row) + '\n')


def _read_native(path: Path) -> bytes:
    if path.is_symlink() or not path.is_file():
        raise MovieFailure(f'native output is missing or not a regular file: {path.name}')
    try:
        data = path.read_bytes()
    except OSError as exc:
        raise MovieFailure(f'cannot read native output {path.name}: {exc}') from exc
    if not data:
        raise MovieFailure(f'native output is empty: {path.name}')
    return data


def _cmd_summary(entry):
    return {'seq': entry['seq'], 'argv': entry['argv'],
            'started': entry['started'], 'returncode': entry['returncode']}


def _failure_target(published: bool, out: Path, work: Path) -> Path:
    if not published:
        return work
    try:
        os.rename(out, work)
        return work
    except OSError:
        return out


def _write_failure(target: Path, status: str, reason: str, stage: str,
                   src: Path, out: Path, commands, raw) -> None:
    summaries = [_cmd_summary(entry) for entry in commands]
    payload = {
        'schema': STATUS_SCHEMA, 'status': status, 'scopeComplete': False,
        'gameComplete': False, 'runtimeIntegration': 'pending',
        'input': str(src), 'requestedOut': str(out), 'partial': str(target),
        'stage': stage, 'reason': reason, 'rawException': raw,
        'childReturnCodes': [{'seq': item['seq'], 'started': item['started'],
                              'returncode': item['returncode']}
                             for item in summaries],
        'commands': summaries, 'commandLog': 'commands.jsonl',
        'manifest': None, 'doNotRetry': True,
    }
    path = target / 'status.json'
    try:
        _write_json(path, payload, 'w' if path.exists() else 'x')
    except OSError as exc:
        print(f'vita_movie: cannot write failure status {path}: {exc}',
              file=sys.stderr)


def _print_failure(status: str, out: Path, target: Path, stage: str,
                   reason: str) -> None:
    print(_json({'status': status, 'out': str(out), 'partial': str(target),
                 'stage': stage, 'reason': reason, 'scopeComplete': False,
                 'gameComplete': False, 'runtimeIntegration': 'pending'}))
    print(f'vita_movie: {status} at {stage}: {reason}', file=sys.stderr)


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
    stage = 'probe-streams'
    published = False
    try:
        streams_doc = _probe_json(
            src, work, cmdlog, commands, 'probe-streams.json',
            ['-show_streams', '-show_format'], 'streams')
        stage = 'validate-streams'
        video, audio = _validate_streams(streams_doc)
        video_tb_text, audio_tb_text = video['time_base'], audio['time_base']
        video_tb, audio_tb = Fraction(video_tb_text), Fraction(audio_tb_text)
        stage = 'probe-packets'
        packets_doc = _probe_json(
            src, work, cmdlog, commands, 'probe-packets.json',
            ['-show_packets', '-show_entries',
             'packet=stream_index,pts,dts,duration,pos,size,flags,side_data_list'],
            'packets')
        video_packets = _packet_list(packets_doc, video['index'])
        audio_packets = _packet_list(packets_doc, audio['index'])
        stage = 'hash-source'
        source_sha, source_bytes = _sha_source(src)
        stage = 'ffmpeg-copy'
        ffmpeg_argv = [
            FFMPEG, '-nostdin', '-n', '-hide_banner', '-loglevel', 'warning',
            '-copyts', '-i', str(src),
            '-map', '0:v:0', '-c:v', 'copy',
            '-bsf:v', 'h264_mp4toannexb,h264_metadata=aud=insert',
            '-f', 'h264', str(work / 'video.h264'),
            '-map', '0:a:0', '-c:a', 'copy',
            '-f', 'adts', str(work / 'audio.aac'),
        ]
        copied = _run(ffmpeg_argv, work, cmdlog, commands)
        if copied.returncode != 0:
            raise MovieFailure(
                f'ffmpeg stream copy exited {copied.returncode}: {_tail(copied.stderr)}')
        stage = 'read-native'
        video_bytes = _read_native(work / 'video.h264')
        audio_bytes = _read_native(work / 'audio.aac')
        stage = 'split-video'
        video_rows, first_aud = _video_index(
            video_bytes, video_packets, video_tb_text, video_tb)
        stage = 'split-audio'
        audio_rows = _audio_index(
            audio_bytes, audio_packets, audio_tb_text, audio_tb)
        if len(video_rows) != len(video_packets) or len(audio_rows) != len(audio_packets):
            raise MovieFailure('index count mismatch after splitting')
        stage = 'write-indices'
        _write_index(work / 'video-index.jsonl', video_rows)
        _write_index(work / 'audio-index.jsonl', audio_rows)
        stage = 'manifest'
        fmt = streams_doc.get('format')
        if not isinstance(fmt, dict):
            fmt = {}
        fps = video.get('avg_frame_rate')
        if not isinstance(fps, str) or fps in ('0/0', 'N/A'):
            fps = video.get('r_frame_rate')
            if not isinstance(fps, str) or fps in ('0/0', 'N/A'):
                fps = None
        other_streams = [
            {'index': s.get('index'), 'codecType': s.get('codec_type'),
             'codecName': s.get('codec_name')}
            for s in streams_doc.get('streams', [])
            if s.get('index') not in (video['index'], audio['index'])
        ]
        warnings = []
        if other_streams:
            warnings.append('extra non-audio/video streams ignored')
        if first_aud:
            warnings.append(
                f'first access unit has {first_aud} leading bytes before its first AUD')
        manifest = {
            'schema': SCHEMA, 'status': 'complete',
            'scopeComplete': True, 'gameComplete': False,
            'runtimeIntegration': 'pending',
            'scope': 'one MP4 clip: stream-copy to Annex B H.264 + ADTS AAC with a per-source-packet access-unit index',
            'source': {'path': str(src), 'bytes': source_bytes,
                       'sha256': source_sha, 'readOnly': True},
            'native': {
                'video': {'file': 'video.h264', 'bytes': len(video_bytes),
                          'sha256': _sha256(video_bytes),
                          'format': 'Annex B H.264',
                          'packetCount': len(video_packets),
                          'accessUnits': len(video_rows), 'transcoded': False,
                          'audInserted': True, 'firstAudOffset': first_aud},
                'audio': {'file': 'audio.aac', 'bytes': len(audio_bytes),
                          'sha256': _sha256(audio_bytes),
                          'format': 'ADTS AAC-LC',
                          'packetCount': len(audio_packets),
                          'adtsFrames': len(audio_rows), 'transcoded': False,
                          'adtsHeaderBytes': sorted(
                              {row['adtsHeaderBytes'] for row in audio_rows})},
            },
            'video': {
                'codec': video.get('codec_name'), 'profile': video.get('profile'),
                'level': video.get('level'), 'width': video.get('width'),
                'height': video.get('height'), 'pixFmt': video.get('pix_fmt'),
                'timebase': video_tb_text, 'fps': fps,
                'avgFrameRate': video.get('avg_frame_rate'),
                'rFrameRate': video.get('r_frame_rate'),
                'packetCount': len(video_packets),
                'accessUnits': len(video_rows),
                'duration': video.get('duration'),
                'durationUs': _duration_us(video.get('duration')),
                'durationTs': video.get('duration_ts'),
                'nbFrames': video.get('nb_frames'),
            },
            'audio': {
                'codec': audio.get('codec_name'), 'profile': audio.get('profile'),
                'sampleRate': 48000,
                'channels': audio.get('channels'),
                'timebase': audio_tb_text,
                'packetCount': len(audio_packets),
                'adtsFrames': len(audio_rows),
                'duration': audio.get('duration'),
                'durationUs': _duration_us(audio.get('duration')),
                'initialPadding': audio.get('initial_padding'),
            },
            'container': {'formatName': fmt.get('format_name'),
                          'duration': fmt.get('duration'),
                          'durationUs': _duration_us(fmt.get('duration')),
                          'size': fmt.get('size'),
                          'bitRate': fmt.get('bit_rate')},
            'sourceProbe': {'videoStream': video, 'audioStream': audio,
                            'format': fmt, 'otherStreams': other_streams,
                            'files': {'streams': 'probe-streams.json',
                                      'packets': 'probe-packets.json'}},
            'indices': {'video': 'video-index.jsonl',
                        'audio': 'audio-index.jsonl',
                        'unit': 'one line per source packet in decode order',
                        'fields': INDEX_FIELDS,
                        'videoExtraFields': ['accessUnit', 'audOffset'],
                        'audioExtraFields': ['adtsHeaderBytes', 'rawAacOffset',
                                             'rawAacSize', 'skipSamples',
                                             'discardPadding']},
            'timeMapping': 'us = round-half-away-from-zero(ticks * timebase * 1000000); originalTicks and timebase are retained, N/A timestamps are rejected, speed is unchanged',
            'audioRanges': 'offset/size is the whole ADTS frame; rawAacOffset/rawAacSize is the raw AAC payload',
            'commands': {'log': 'commands.jsonl', 'count': len(commands)},
            'warnings': warnings,
            'notProven': [
                'Vita SceAvcdec AU submission and hardware H.264 decode',
                'SceAvcdec frame buffer allocation and frame storage',
                'runtime Extractor/AvPlayer wiring and A/V synchronization',
                'CG playback and full-game asset/VPK completeness',
            ],
            'hardwareDecodeProven': False,
            'frameStorageProven': False,
            'cgPlaybackProven': False,
            'limitations': [
                'This directory proves only offline elementary-stream and index preparation for one clip.',
                'It contains no ROMFS, ZIP, VPK, decoder runtime, or playback demo.',
                'A successful clip does not imply the full user game resource set is ready.',
            ],
        }
        stage = 'publish'
        if os.path.lexists(out):
            raise MovieFailure(f'output appeared during the run: {out}')
        try:
            os.rename(work, out)
        except OSError as exc:
            raise MovieFailure(f'cannot publish output {out}: {exc}') from exc
        published = True
        stage = 'write-status-manifest'
        status = {
            'schema': STATUS_SCHEMA, 'status': 'complete',
            'scopeComplete': True, 'gameComplete': False,
            'runtimeIntegration': 'pending', 'input': str(src),
            'out': str(out), 'partial': None, 'manifest': 'manifest.json',
            'commands': [_cmd_summary(entry) for entry in commands],
            'nativeBytes': {'video': len(video_bytes),
                            'audio': len(audio_bytes)},
        }
        _write_json(out / 'status.json', status)
        _write_json(out / 'manifest.json', manifest)
    except Unsupported as exc:
        target = _failure_target(published, out, work)
        _write_failure(target, 'unsupported', str(exc), stage, src, out,
                       commands, None)
        _print_failure('unsupported', out, target, stage, str(exc))
        return 3
    except MovieFailure as exc:
        target = _failure_target(published, out, work)
        raw = f'{type(exc).__name__}: {exc}'
        _write_failure(target, 'failed', str(exc), stage, src, out,
                       commands, raw)
        _print_failure('failed', out, target, stage, str(exc))
        return 4
    except Exception as exc:
        target = _failure_target(published, out, work)
        raw = f'{type(exc).__name__}: {exc}'
        _write_failure(target, 'failed', raw, stage, src, out, commands, raw)
        _print_failure('failed', out, target, stage, raw)
        return 4
    print(_json({'status': 'complete', 'out': str(out),
                 'scopeComplete': True, 'gameComplete': False,
                 'runtimeIntegration': 'pending',
                 'videoAccessUnits': len(video_rows),
                 'audioFrames': len(audio_rows),
                 'videoBytes': len(video_bytes),
                 'audioBytes': len(audio_bytes)}))
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description='Prepare one compatible MP4 clip for Vita movie work without transcoding.')
    parser.add_argument('--input', required=True,
                        help='existing regular MP4 file (not a symlink)')
    parser.add_argument('--out', required=True,
                        help='new output directory; must not exist')
    args = parser.parse_args(argv)
    try:
        return run(args)
    except ConfigError as exc:
        print(f'vita_movie: {exc}', file=sys.stderr)
        return 2
    except Exception as exc:
        print(f'vita_movie: fatal: {type(exc).__name__}: {exc}',
              file=sys.stderr)
        return 4


if __name__ == '__main__':
    raise SystemExit(main())
