"""Minimal dependency-free PNG writer (RGBA8, filter 0).

The project environment has no Pillow/numpy, so viewers emit PNG directly from
stdlib zlib. This keeps resource evidence reproducible on the research host.
"""
from __future__ import annotations

import struct
import zlib
from pathlib import Path


def _chunk(tag: bytes, payload: bytes) -> bytes:
    return (struct.pack('>I', len(payload)) + tag + payload
            + struct.pack('>I', zlib.crc32(tag + payload) & 0xffffffff))


def write_rgba(path: str | Path, width: int, height: int, rgba: bytes) -> None:
    """Write an 8-bit RGBA PNG. `rgba` must be width*height*4 bytes."""
    if width <= 0 or height <= 0:
        raise ValueError('invalid image size')
    if len(rgba) != width * height * 4:
        raise ValueError(f'rgba length {len(rgba)} != {width}x{height}x4')
    raw = bytearray()
    stride = width * 4
    for y in range(height):
        raw.append(0)  # filter: none
        raw += rgba[y * stride:(y + 1) * stride]
    ihdr = struct.pack('>IIBBBBB', width, height, 8, 6, 0, 0, 0)
    blob = (b'\x89PNG\r\n\x1a\n' + _chunk(b'IHDR', ihdr)
            + _chunk(b'IDAT', zlib.compress(bytes(raw), 6))
            + _chunk(b'IEND', b''))
    Path(path).write_bytes(blob)


def check_png(path: str | Path) -> dict:
    """Read the IHDR back for self-check; returns width/height/bitdepth/type."""
    data = Path(path).read_bytes()
    if data[:8] != b'\x89PNG\r\n\x1a\n' or data[12:16] != b'IHDR':
        raise ValueError('not a PNG')
    w, h, depth, ctype = struct.unpack('>IIBB', data[16:26])
    return {'width': w, 'height': h, 'bit_depth': depth, 'color_type': ctype,
            'bytes': len(data)}
