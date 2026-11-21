#!/usr/bin/env python3
"""Decode the verified original title sounds to offline PCM16 WAV files.

Only these two original files are read (the input root is ``--romfs``):

  nativeNX/loc/arc/title.arc
      SHA-256 ab8acf08b9580fa21b8e96fe4d764c09313679eb8494b6b2e0489b8e01c115f5.
      Exactly 70 members have the rSoundSourceADPCM type hash 0x79c47b59; every
      other member (sound banks, requests, scripts, ...) is ignored and is not
      an output.  Members are inflated by ``arc.Arc.member_data`` with its strict
      zlib checks.

  nativeNX/sound/bgm/title/wav/bgm_title.opus
      SHA-256 ed79aa5d55b5316dfed5b948557d21af9dc4d070d675be20ce37039c4a7190a0.
      This is the Capcom/Nintendo Opus wrapper, not Ogg Opus.  Little-endian
      outer fields: +0x00 frames, +0x04 channels, +0x08/+0x0c half-open loop,
      +0x1c second-header pointer (0x30).  The 0x80000001 header is 0x18 bytes:
      byte +0x09 channels, +0x0c 48000, +0x10 data offset relative to 0x20,
      +0x1c preskip 120.  The 0x80000004 data chunk runs to EOF and contains
      3160 big-endian (length, final-range) pairs followed by the original Opus
      packet.  libopus decodes 960 frames per packet; OPUS_GET_FINAL_RANGE_REQUEST
      (4031) must match each stored range.  The output keeps the declared
      3,033,087 frames after trimming 120 preskip frames and 393 tail frames.

DSP member layout (v2, flags 0x01000001 or 0x01000002, 1 or 2 channels):

  +0x00 u32 version 2
  +0x04 u32 flags: low byte channel count, upper half fixed 0x0100
  +0x08 u32 n: valid encoded bytes per channel
  +0x0c f32 duration: checked finite and positive only; it is not used to infer
        a sample rate
  +0x18 0x60-byte channel headers, then 256-byte channel-interleaved data
        blocks, exactly len = 0x18 + 0x60*channels + align256(n)*channels
  per channel header:
    +0x00 16 signed LE i16 predictors (each frame selects one pair)
    +0x20..0x47 all zero, including the two initial histories
    +0x48 u32 frames, +0x4c u32 rate (8k/24k/32728/44.1k/48k are real)
    +0x50 u32 loop flag 0, +0x54 u32 loop start 0
    +0x58 u32 frames-1, +0x5c u32 0
  encoded amount = ceil(frames/14)*8, with 0 <= amount-n < 8.
  Each 8-byte frame: high nibble predictor < 8, low nibble shift <= 12,
  then 14 signed 4-bit nibbles, high nibble first.  Histories start at zero:
    q = clamp_s16((nibble*(1<<shift)*2048 + 1024 + c0*h1 + c1*h2) >> 11)
  and the final 14-sample block is truncated to the declared frame count.

Outputs are standard little-endian RIFF/WAVE PCM16 at each original rate and
channel count, with no resampling.  A DSP file is named
``sha256(the exact 80-byte raw ARC key).hexdigest() + '.wav'``; the BGM file is
``bgm_title.wav``.  ``manifest.json`` records the original paths and full key
hex, source/PCM/WAV SHA-256 values and sizes, rate, channels, frames and the BGM
half-open [loop_start, loop_end) coordinates.  The output directory is created
exclusively and a failure is left in place with a nonzero exit; output paths
are checked against the input root so they can never alias the originals.

This is an offline PCM extraction only.  Original sound events, banks,
requests and playback are neither changed nor connected; no compatibility or
readiness state is emitted.

Run:
  python3 tools/mhxx/stage_title_audio.py --romfs <updated/romfs> --out <new dir>
"""

from __future__ import annotations

import argparse
import array
import hashlib
import io
import json
import math
import os
import struct
import wave
from ctypes import (
    CDLL,
    POINTER,
    byref,
    c_char_p,
    c_int,
    c_int32,
    c_short,
    c_uint32,
    c_void_p,
)
from pathlib import Path
from typing import Any

try:  # package form: python3 -m tools.mhxx.stage_title_audio
    from . import arc as arc_module
except ImportError:  # direct script form
    import arc as arc_module  # type: ignore[no-redef]

TITLE_ARC_REL = "nativeNX/loc/arc/title.arc"
BGM_OPUS_REL = "nativeNX/sound/bgm/title/wav/bgm_title.opus"
TITLE_ARC_SHA256 = "ab8acf08b9580fa21b8e96fe4d764c09313679eb8494b6b2e0489b8e01c115f5"
BGM_OPUS_SHA256 = "ed79aa5d55b5316dfed5b948557d21af9dc4d070d675be20ce37039c4a7190a0"
BGM_PCM_SHA256 = "c64703b330d015a4a6744fcb3449fa95b6c1c9ee8e1b9d89f30162aebdf29ea0"

DSP_TYPE_HASH = 0x79C47B59
DSP_FILE_HEADER = 0x18
DSP_CHANNEL_HEADER = 0x60
DSP_BLOCK_BYTES = 256
DSP_FLAGS_UPPER = 0x01000000
EXPECTED_DSP = 70
EXPECTED_OUTPUTS = 71
KEY_BYTES = 80

BGM_SECOND_HEADER = 0x30
BGM_SECOND_HEADER_BYTES = 0x18
BGM_FRAMES = 3033087
BGM_CHANNELS = 2
BGM_LOOP_START = 639742
BGM_LOOP_END = 2942501
BGM_RATE = 48000
BGM_PRESKIP = 120
BGM_TAIL = 393
BGM_PACKETS = 3160
OPUS_FRAME_SAMPLES = 960
OPUS_GET_FINAL_RANGE_REQUEST = 4031
OPUS_MAX_PACKET_BYTES = 1275
LITTLE_ENDIAN_HOST = struct.pack("=H", 1) == b"\x01\x00"


class AudioError(Exception):
    """The supplied inputs or output path do not match the verified sources."""


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def prepare_paths(raw_romfs: str, raw_out: str) -> tuple[Path, Path]:
    """Resolve the input root and create the output directory exclusively.

    The output checks run before anything is created or decoded: an existing
    path (including a dangling symlink) is refused, and the resolved output may
    not be the input root, inside it, or an ancestor of it.
    """
    romfs = Path(raw_romfs)
    try:
        romfs = romfs.resolve(strict=True)
    except OSError as exc:
        raise AudioError(f"--romfs does not resolve: {exc}") from exc
    if not romfs.is_dir():
        raise AudioError(f"--romfs is not a directory: {romfs}")

    out = Path(raw_out)
    if os.path.lexists(out):
        raise AudioError(f"--out already exists (even empty): {out}")
    try:
        out = out.resolve(strict=False)
    except OSError as exc:
        raise AudioError(f"cannot resolve --out: {exc}") from exc
    if out == romfs or out.is_relative_to(romfs):
        raise AudioError(f"--out must not be inside --romfs: {out}")
    if romfs.is_relative_to(out):
        raise AudioError(f"--out must not be an ancestor of --romfs: {out}")

    try:
        os.mkdir(out)
    except FileExistsError as exc:
        raise AudioError(f"--out appeared during the check: {out}") from exc
    except OSError as exc:
        raise AudioError(f"cannot create --out {out}: {exc}") from exc
    return romfs, out


def read_arc_key(arc: arc_module.Arc, entry: arc_module.ArcEntry) -> bytes:
    """Slice the exact raw 80-byte ARC key and check it against the parsed entry."""
    start = arc_module.HEADER.size + entry.index * arc_module.ENTRY.size
    key = arc.data[start : start + KEY_BYTES]
    if len(key) != KEY_BYTES:
        raise AudioError(f"{arc.path}:{entry.index}: raw ARC key is short")
    name, type_hash, compressed, size_flags, offset = arc_module.ENTRY.unpack(key)
    if (
        name.split(b"\0", 1)[0] != entry.name.encode("ascii", "replace")
        or type_hash != entry.type_hash
        or compressed != entry.compressed_size
        or size_flags != ((entry.flags << 29) | entry.declared_size)
        or offset != entry.offset
    ):
        raise AudioError(
            f"{arc.path}:{entry.index}: raw ARC key does not match the parsed entry"
        )
    return key


def le16_bytes(samples: array.array) -> bytes:
    """Return two-byte signed samples in little-endian order."""
    if samples.itemsize != 2:
        raise AudioError(f"host array short is {samples.itemsize} bytes, not 2")
    if not LITTLE_ENDIAN_HOST:
        samples.byteswap()
    return samples.tobytes()


def decode_channel(
    payload: bytes, frames: int, predictors: tuple[int, ...], label: str, channel: int
) -> list[int]:
    """Decode one DSP channel to exactly ``frames`` signed 16-bit samples."""
    amount = ((frames + 13) // 14) * 8
    if len(payload) < amount:
        raise AudioError(
            f"{label} channel {channel}: payload is {len(payload)} B, "
            f"the {frames} frames need {amount} B"
        )
    samples: list[int] = []
    hist1 = hist2 = 0
    for offset in range(0, amount, 8):
        head = payload[offset]
        predictor = head >> 4
        shift = head & 0x0F
        if predictor >= 8 or shift > 12:
            raise AudioError(
                f"{label} channel {channel}: frame "
                f"{offset // 8} has predictor {predictor}, "
                f"shift {shift}"
            )
        coef0 = predictors[predictor * 2]
        coef1 = predictors[predictor * 2 + 1]
        for byte in payload[offset + 1 : offset + 8]:
            for nibble in (byte >> 4, byte & 0x0F):
                signed = nibble - 16 if nibble & 8 else nibble
                value = (
                    signed * (1 << shift) * 2048 + 1024 + coef0 * hist1 + coef1 * hist2
                ) >> 11
                if value > 32767:
                    value = 32767
                elif value < -32768:
                    value = -32768
                samples.append(value)
                hist2 = hist1
                hist1 = value
    if len(samples) < frames:
        raise AudioError(
            f"{label} channel {channel}: decoded {len(samples)} samples, need {frames}"
        )
    return samples[:frames]


def decode_dsp(data: bytes, label: str) -> dict:
    """Validate one rSoundSourceADPCM member and return its PCM and metadata."""
    if len(data) < DSP_FILE_HEADER:
        raise AudioError(f"{label}: short DSP file header")
    version, flags, encoded_bytes, duration = struct.unpack_from("<IIIf", data, 0)
    if version != 2:
        raise AudioError(f"{label}: DSP version {version}, not 2")
    channels = flags & 0xFF
    if flags != (DSP_FLAGS_UPPER | channels) or channels not in (1, 2):
        raise AudioError(f"{label}: unsupported DSP flags {flags:#010x}")
    if encoded_bytes == 0:
        raise AudioError(f"{label}: zero valid encoded bytes")
    if not math.isfinite(duration) or duration <= 0.0:
        raise AudioError(
            f"{label}: DSP duration {duration!r} is not finite and positive"
        )

    start = DSP_FILE_HEADER + DSP_CHANNEL_HEADER * channels
    stride = (encoded_bytes + DSP_BLOCK_BYTES - 1) & ~(DSP_BLOCK_BYTES - 1)
    if len(data) != start + stride * channels:
        raise AudioError(
            f"{label}: size {len(data)} != 0x18 + 0x60*{channels} "
            f"+ align256({encoded_bytes})*{channels} "
            f"({start + stride * channels})"
        )

    frames, rate = struct.unpack_from("<II", data, DSP_FILE_HEADER + 0x48)
    if frames == 0 or rate == 0:
        raise AudioError(f"{label}: zero frames or rate")
    amount = ((frames + 13) // 14) * 8
    padding = amount - encoded_bytes
    if not 0 <= padding < 8:
        raise AudioError(
            f"{label}: encoded amount {amount} - valid bytes "
            f"{encoded_bytes} is not in [0, 8)"
        )
    if amount > stride:
        raise AudioError(
            f"{label}: encoded amount {amount} exceeds the {stride}-byte channel stride"
        )

    channel_samples = []
    for channel in range(channels):
        header = DSP_FILE_HEADER + DSP_CHANNEL_HEADER * channel
        predictors = struct.unpack_from("<16h", data, header)
        if any(data[header + 0x20 : header + 0x48]):
            raise AudioError(
                f"{label} channel {channel}: nonzero predictors-padding/history area"
            )
        channel_frames, channel_rate = struct.unpack_from("<II", data, header + 0x48)
        if (channel_frames, channel_rate) != (frames, rate):
            raise AudioError(
                f"{label} channel {channel}: frames/rate "
                f"{channel_frames}/{channel_rate} != {frames}/{rate}"
            )
        loop_flag, loop_start = struct.unpack_from("<II", data, header + 0x50)
        if loop_flag != 0 or loop_start != 0:
            raise AudioError(
                f"{label} channel {channel}: loop flag/start "
                f"{loop_flag}/{loop_start} is not 0/0"
            )
        last_frame, reserved = struct.unpack_from("<II", data, header + 0x58)
        if last_frame != frames - 1 or reserved != 0:
            raise AudioError(
                f"{label} channel {channel}: frame count/reserved "
                f"fields are {last_frame}/{reserved}"
            )

        blocks = []
        for block in range(stride // DSP_BLOCK_BYTES):
            offset = start + (block * channels + channel) * DSP_BLOCK_BYTES
            piece = data[offset : offset + DSP_BLOCK_BYTES]
            if len(piece) != DSP_BLOCK_BYTES:
                raise AudioError(f"{label} channel {channel}: short data block {block}")
            blocks.append(piece)
        payload = b"".join(blocks)
        channel_samples.append(
            decode_channel(payload, frames, predictors, label, channel)
        )

    pcm = array.array("h", [0]) * (frames * channels)
    for channel, samples in enumerate(channel_samples):
        pcm[channel::channels] = array.array("h", samples)
    if len(pcm) != frames * channels:
        raise AudioError(
            f"{label}: interleaved {len(pcm)} samples, expected {frames * channels}"
        )
    return {
        "pcm": le16_bytes(pcm),
        "rate": rate,
        "channels": channels,
        "frames": frames,
        "source_bytes": len(data),
        "encoded_bytes": encoded_bytes,
        "duration": duration,
    }


def wav_bytes(pcm: bytes, rate: int, channels: int, frames: int, label: str) -> bytes:
    """Build a standard PCM16 WAV and read it back with the standard parser."""
    if len(pcm) != frames * channels * 2:
        raise AudioError(
            f"{label}: PCM has {len(pcm)} B, expected {frames * channels * 2}"
        )
    stream = io.BytesIO()
    with wave.open(stream, "wb") as writer:
        writer.setnchannels(channels)
        writer.setsampwidth(2)
        writer.setframerate(rate)
        writer.writeframes(pcm)
    data = stream.getvalue()
    with wave.open(io.BytesIO(data), "rb") as reader:
        params = (
            reader.getnchannels(),
            reader.getsampwidth(),
            reader.getframerate(),
            reader.getnframes(),
        )
        if params != (channels, 2, rate, frames):
            raise AudioError(
                f"{label}: WAV parameters {params} != {(channels, 2, rate, frames)}"
            )
        if reader.readframes(frames) != pcm:
            raise AudioError(f"{label}: WAV payload does not round-trip")
    return data


def load_opus() -> Any:
    try:
        lib = CDLL("libopus.so.0")
    except OSError as exc:
        raise AudioError(f"libopus.so.0 is not available: {exc}") from exc
    lib.opus_get_version_string.restype = c_char_p
    lib.opus_decoder_create.argtypes = [c_int32, c_int, POINTER(c_int)]
    lib.opus_decoder_create.restype = c_void_p
    lib.opus_decoder_destroy.argtypes = [c_void_p]
    lib.opus_decode.argtypes = [
        c_void_p,
        c_char_p,
        c_int32,
        POINTER(c_short),
        c_int,
        c_int,
    ]
    lib.opus_decode.restype = c_int
    lib.opus_decoder_ctl.argtypes = [c_void_p, c_int]
    lib.opus_decoder_ctl.restype = c_int
    return lib


def decode_bgm(data: bytes) -> dict:
    """Decode the verified title BGM wrapper with libopus and trim its edges."""
    source_sha = sha256_hex(data)
    if source_sha != BGM_OPUS_SHA256:
        raise AudioError(f"{BGM_OPUS_REL}: SHA-256 {source_sha} != {BGM_OPUS_SHA256}")
    if len(data) < 0x60:
        raise AudioError(f"{BGM_OPUS_REL}: short Opus wrapper")

    frames, channels, loop_start, loop_end = struct.unpack_from("<4I", data, 0)
    if (frames, channels, loop_start, loop_end) != (
        BGM_FRAMES,
        BGM_CHANNELS,
        BGM_LOOP_START,
        BGM_LOOP_END,
    ):
        raise AudioError(
            f"{BGM_OPUS_REL}: outer fields "
            f"{frames}/{channels}/{loop_start}/{loop_end} != "
            f"{BGM_FRAMES}/{BGM_CHANNELS}/"
            f"{BGM_LOOP_START}/{BGM_LOOP_END}"
        )

    second = struct.unpack_from("<I", data, 0x1C)[0]
    if second != BGM_SECOND_HEADER:
        raise AudioError(
            f"{BGM_OPUS_REL}: second header at {second:#x}, not {BGM_SECOND_HEADER:#x}"
        )
    if second + 0x20 > len(data):
        raise AudioError(f"{BGM_OPUS_REL}: second header is truncated")
    if struct.unpack_from("<I", data, second)[0] != 0x80000001:
        raise AudioError(f"{BGM_OPUS_REL}: second header magic is not 0x80000001")
    if struct.unpack_from("<I", data, second + 0x04)[0] != BGM_SECOND_HEADER_BYTES:
        raise AudioError(f"{BGM_OPUS_REL}: second header length is not 0x18")
    if data[second + 0x09] != channels:
        raise AudioError(
            f"{BGM_OPUS_REL}: second header channels byte "
            f"{data[second + 0x09]} != {channels}"
        )
    rate = struct.unpack_from("<I", data, second + 0x0C)[0]
    if rate != BGM_RATE:
        raise AudioError(f"{BGM_OPUS_REL}: rate {rate} != {BGM_RATE}")
    data_offset = struct.unpack_from("<I", data, second + 0x10)[0]
    if data_offset != 0x20:
        raise AudioError(
            f"{BGM_OPUS_REL}: data offset {data_offset:#x}, not "
            f"0x20 relative to the second header"
        )
    preskip = struct.unpack_from("<H", data, second + 0x1C)[0]
    if preskip != BGM_PRESKIP:
        raise AudioError(f"{BGM_OPUS_REL}: preskip {preskip} != {BGM_PRESKIP}")

    pos = second + data_offset
    marker, data_size = struct.unpack_from("<II", data, pos)
    if marker != 0x80000004:
        raise AudioError(f"{BGM_OPUS_REL}: data magic {marker:#010x} is not 0x80000004")
    pos += 8
    if pos + data_size != len(data):
        raise AudioError(f"{BGM_OPUS_REL}: data size {data_size} does not end at EOF")

    lib = load_opus()
    version = lib.opus_get_version_string().decode("ascii", "replace")
    rc = c_int()
    decoder = lib.opus_decoder_create(BGM_RATE, channels, byref(rc))
    if rc.value != 0 or not decoder:
        if decoder:
            lib.opus_decoder_destroy(decoder)
        raise AudioError(f"{BGM_OPUS_REL}: opus_decoder_create failed {rc.value}")

    pcm_buffer = (c_short * (OPUS_FRAME_SAMPLES * channels))()
    chunks = []
    done = raw_frames = matched = count = 0
    try:
        while pos < len(data):
            if pos + 8 > len(data):
                raise AudioError(
                    f"{BGM_OPUS_REL}: packet {count} has a short length/range header"
                )
            packet_bytes, final_range = struct.unpack_from(">II", data, pos)
            pos += 8
            if not 0 < packet_bytes <= OPUS_MAX_PACKET_BYTES:
                raise AudioError(
                    f"{BGM_OPUS_REL}: packet {count} length "
                    f"{packet_bytes} is outside [1, "
                    f"{OPUS_MAX_PACKET_BYTES}]"
                )
            if pos + packet_bytes > len(data):
                raise AudioError(f"{BGM_OPUS_REL}: packet {count} runs past EOF")
            decoded = lib.opus_decode(
                decoder,
                data[pos : pos + packet_bytes],
                packet_bytes,
                pcm_buffer,
                OPUS_FRAME_SAMPLES,
                0,
            )
            if decoded != OPUS_FRAME_SAMPLES:
                raise AudioError(
                    f"{BGM_OPUS_REL}: packet {count} decoded "
                    f"{decoded} frames, not {OPUS_FRAME_SAMPLES}"
                )
            actual_range = c_uint32()
            if (
                lib.opus_decoder_ctl(
                    decoder, OPUS_GET_FINAL_RANGE_REQUEST, byref(actual_range)
                )
                != 0
            ):
                raise AudioError(
                    f"{BGM_OPUS_REL}: packet {count} final-range query failed"
                )
            if actual_range.value != final_range:
                raise AudioError(
                    f"{BGM_OPUS_REL}: packet {count} final range "
                    f"{actual_range.value:#010x} != "
                    f"{final_range:#010x}"
                )
            matched += 1
            pos += packet_bytes

            low = max(0, preskip - raw_frames)
            high = min(decoded, preskip + frames - raw_frames)
            kept = max(0, high - low)
            if kept:
                packet_pcm = array.array("h")
                packet_pcm.frombytes(bytes(pcm_buffer))
                packet_le = le16_bytes(packet_pcm)
                frame_bytes = channels * 2
                chunks.append(packet_le[frame_bytes * low : frame_bytes * (low + kept)])
                done += kept
            raw_frames += decoded
            count += 1
    finally:
        lib.opus_decoder_destroy(decoder)

    if pos != len(data):
        raise AudioError(
            f"{BGM_OPUS_REL}: packet scan ended at {pos}, EOF is {len(data)}"
        )
    if count != BGM_PACKETS:
        raise AudioError(f"{BGM_OPUS_REL}: {count} packets, expected {BGM_PACKETS}")
    if matched != count:
        raise AudioError(f"{BGM_OPUS_REL}: {matched}/{count} final ranges match")
    if done != frames:
        raise AudioError(f"{BGM_OPUS_REL}: kept {done} frames, expected {frames}")
    tail = raw_frames - preskip - frames
    if tail != BGM_TAIL:
        raise AudioError(f"{BGM_OPUS_REL}: tail padding {tail}, expected {BGM_TAIL}")

    pcm = b"".join(chunks)
    if len(pcm) != frames * channels * 2:
        raise AudioError(
            f"{BGM_OPUS_REL}: PCM has {len(pcm)} B, expected {frames * channels * 2}"
        )
    pcm_sha = sha256_hex(pcm)
    if pcm_sha != BGM_PCM_SHA256:
        raise AudioError(f"{BGM_OPUS_REL}: PCM SHA-256 {pcm_sha} != {BGM_PCM_SHA256}")
    return {
        "pcm": pcm,
        "rate": rate,
        "channels": channels,
        "frames": frames,
        "loop_start": loop_start,
        "loop_end": loop_end,
        "preskip": preskip,
        "tail": tail,
        "packets": count,
        "range_matches": matched,
        "opus_version": version,
        "source_sha256": source_sha,
        "source_bytes": len(data),
    }


def stage(raw_romfs: str, raw_out: str) -> dict:
    romfs, out = prepare_paths(raw_romfs, raw_out)

    arc_path = romfs / TITLE_ARC_REL
    bgm_path = romfs / BGM_OPUS_REL
    if not arc_path.is_file():
        raise AudioError(f"missing original title ARC: {arc_path}")
    if not bgm_path.is_file():
        raise AudioError(f"missing original title BGM: {bgm_path}")

    arc = arc_module.Arc(arc_path)
    arc_source = arc.data
    arc_sha = sha256_hex(arc_source)
    if arc_sha != TITLE_ARC_SHA256:
        raise AudioError(f"{TITLE_ARC_REL}: SHA-256 {arc_sha} != {TITLE_ARC_SHA256}")
    bgm_source = bgm_path.read_bytes()

    records = []
    seen: set[str] = set()
    for entry in arc.entries:
        if entry.type_hash != DSP_TYPE_HASH:
            continue
        member = arc.member_data(entry)
        label = f"{TITLE_ARC_REL}:{entry.index}({entry.name})"
        key = read_arc_key(arc, entry)
        name_stem = sha256_hex(key)
        if name_stem in seen:
            raise AudioError(f"{label}: duplicate 80-byte ARC key digest")
        seen.add(name_stem)
        info = decode_dsp(member, label)
        records.append(
            {
                "kind": "dsp",
                "output": f"{name_stem}.wav",
                "source_path": entry.name,
                "source_arc": TITLE_ARC_REL,
                "arc_key_hex": key.hex(),
                "arc_key_sha256": name_stem,
                "arc_index": entry.index,
                "arc_compressed_bytes": entry.compressed_size,
                "arc_offset": entry.offset,
                "source_sha256": sha256_hex(member),
                "source_bytes": len(member),
                "pcm": info["pcm"],
                "rate": info["rate"],
                "channels": info["channels"],
                "frames": info["frames"],
            }
        )

    if len(records) != EXPECTED_DSP:
        raise AudioError(
            f"{TITLE_ARC_REL}: found {len(records)} "
            f"rSoundSourceADPCM members, expected {EXPECTED_DSP}"
        )
    if not seen:  # defensive: the count check above already covers this
        raise AudioError(f"{TITLE_ARC_REL}: no DSP members")

    bgm = decode_bgm(bgm_source)
    records.append(
        {
            "kind": "bgm",
            "output": "bgm_title.wav",
            "source_path": BGM_OPUS_REL,
            "source_arc": None,
            "arc_key_hex": None,
            "arc_key_sha256": None,
            "arc_index": None,
            "arc_compressed_bytes": None,
            "arc_offset": None,
            "source_sha256": bgm["source_sha256"],
            "source_bytes": bgm["source_bytes"],
            "pcm": bgm["pcm"],
            "rate": bgm["rate"],
            "channels": bgm["channels"],
            "frames": bgm["frames"],
            "loop_start": bgm["loop_start"],
            "loop_end": bgm["loop_end"],
            "preskip": bgm["preskip"],
            "tail": bgm["tail"],
            "packets": bgm["packets"],
            "range_matches": bgm["range_matches"],
            "opus_version": bgm["opus_version"],
        }
    )

    if len(records) != EXPECTED_OUTPUTS:
        raise AudioError(
            f"{len(records)} outputs prepared, expected {EXPECTED_OUTPUTS}"
        )
    if len({record["output"] for record in records}) != EXPECTED_OUTPUTS:
        raise AudioError("output WAV names are not unique")

    manifest_outputs = []
    for record in records:
        pcm_sha = sha256_hex(record["pcm"])
        wav = wav_bytes(
            record["pcm"],
            record["rate"],
            record["channels"],
            record["frames"],
            record["output"],
        )
        wav_sha = sha256_hex(wav)
        target = out / record["output"]
        if target.parent != out or target.name != record["output"]:
            raise AudioError(f"unsafe output name: {record['output']!r}")
        with target.open("xb") as stream:
            stream.write(wav)

        item = {
            "kind": record["kind"],
            "output": record["output"],
            "source_path": record["source_path"],
            "source_arc": record["source_arc"],
            "arc_key_hex": record["arc_key_hex"],
            "arc_key_sha256": record["arc_key_sha256"],
            "arc_index": record["arc_index"],
            "arc_compressed_bytes": record["arc_compressed_bytes"],
            "arc_offset": record["arc_offset"],
            "source_sha256": record["source_sha256"],
            "source_bytes": record["source_bytes"],
            "pcm_sha256": pcm_sha,
            "pcm_bytes": len(record["pcm"]),
            "wav_sha256": wav_sha,
            "wav_bytes": len(wav),
            "rate": record["rate"],
            "channels": record["channels"],
            "frames": record["frames"],
        }
        if record["kind"] == "bgm":
            item.update(
                {
                    "loop_start": record["loop_start"],
                    "loop_end": record["loop_end"],
                    "loop_interval": "[loop_start,loop_end)",
                    "loop_axis": "decoded frames after the preskip trim; no resampling",
                    "preskip_frames_trimmed": record["preskip"],
                    "tail_frames_trimmed": record["tail"],
                    "opus_packets": record["packets"],
                    "opus_final_range_matches": record["range_matches"],
                    "libopus_version": record["opus_version"],
                }
            )
        manifest_outputs.append(item)

    manifest = {
        "schema": "mhgu-title-audio-offline-pcm/1",
        "offline_pcm_only": True,
        "original_playback_connected": False,
        "declaration": "Offline PCM conversion only. The original sound events, "
        "banks, requests and playback are unchanged and not "
        "connected.",
        "pcm_format": "s16le",
        "wav_format": "RIFF/WAVE PCM, 16-bit little-endian",
        "inputs": {
            "title_arc": {
                "path": TITLE_ARC_REL,
                "sha256": arc_sha,
                "bytes": len(arc_source),
            },
            "bgm_opus": {
                "path": BGM_OPUS_REL,
                "sha256": bgm["source_sha256"],
                "bytes": bgm["source_bytes"],
            },
        },
        "outputs": manifest_outputs,
    }
    manifest_path = out / "manifest.json"
    with manifest_path.open("x", encoding="utf-8") as stream:
        json.dump(manifest, stream, ensure_ascii=False, indent=2)
        stream.write("\n")

    return {
        "out": out,
        "written": len(manifest_outputs),
        "manifest": manifest_path,
        "dsp": len(manifest_outputs) - 1,
        "bgm": 1,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Decode the verified original title sounds to offline "
        "PCM16 WAV; original sound events and playback are not "
        "changed."
    )
    parser.add_argument(
        "--romfs", required=True, help="updated ROMFS root containing nativeNX/"
    )
    parser.add_argument(
        "--out", required=True, help="new output directory; an existing path is refused"
    )
    args = parser.parse_args(argv)
    try:
        summary = stage(args.romfs, args.out)
    except (AudioError, arc_module.ArcError, OSError, struct.error, wave.Error) as exc:
        os.write(2, f"stage_title_audio: {exc}\n".encode("utf-8", "replace"))
        return 1
    print(
        f"wrote {summary['written']} offline PCM16 WAV files "
        f"({summary['dsp']} DSP, {summary['bgm']} BGM) and manifest.json to "
        f"{summary['out']}; original sound events and playback are unchanged"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
