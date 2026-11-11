#!/usr/bin/env python3
"""Closed FVF -> vertex layout table for the MFX IA inputs used by the native scene.

MFX carries no FVF index, so each FVF below was matched to one input-assembler
declaration by stride and attribute offsets: 12 actor FVFs (1/2/4-weight skin bridges,
then TB/TBC/TBNLA variants) and 2 stage FVFs (IANonSkinBC 24 B, IANonSkinTBC 28 B).

The table is closed.  `lookup_layout()` raises on an unknown FVF or a stride that differs
from the recorded one; it never falls back to another FVF or to "first stream".  The three
bridge layouts have no UV0: `uv0_offset`/`uv0_kind` are explicitly None, and the converter
must not borrow UV bytes from a normal, joint, or weight attribute.

Position is source-format metadata only.  Actor positions are SNORM16 (MFX 0x1940, scale
32767); stage positions are FLOAT32 (MFX 0x1840).  em071's samples are all non-negative,
so s16/u16 happens to agree there, but "unsigned" is not proven and is not encoded.  This
module provides no position decode: the monster path's existing raw s16/256 representation
space stays as it is, and node-pivot composition is the packer seam, not this table.

UV0 is FLOAT16x2 (MFX 0x1080, UV set 0).  `read_uv0()` returns the raw pair, preserving
negative and >1 tiled values; there is no 0..1 scoring, no V flip, and no stream search.
This module resolves attributes only; it does not choose visible passes.
"""
from __future__ import annotations

import math
import struct
from dataclasses import dataclass

# MFX format code = (component_count << 11) | (type << 6) | uv_set.  These are the exact
# codes on the IA records named in LAYOUTS; the record is selected by FVF+stride, not by
# searching the MFX.
MFX_POSITION_S16N = 0x1940   # 3 x SNORM16, /32767, 6 B
MFX_POSITION_F32 = 0x1840    # 3 x FLOAT32, 12 B
MFX_UV0_F16 = 0x1080         # 2 x FLOAT16, UV set 0, 4 B

POSITION_COMPONENTS = 3
UV0_COMPONENTS = 2
HALF_BYTES = 2


class VertexLayoutError(Exception):
    """Unknown FVF, stride mismatch, missing UV0, or a malformed vertex read."""


@dataclass(frozen=True)
class VertexLayout:
    fvf: int
    stride: int                       # expected vertex stride in bytes
    ia: str                           # MFX input-assembler record name
    family: str                       # 'actor' | 'stage'
    position_kind: str                # 's16n' | 'f32' (source declaration only)
    position_offset: int
    position_scale: float | None      # 32767.0 for s16n, None for f32; never applied here
    mfx_position_format: int
    uv0_kind: str | None              # 'f16' when present, else None
    uv0_offset: int | None
    mfx_uv0_format: int | None

    @property
    def has_uv0(self) -> bool:
        return self.uv0_offset is not None


def _actor(fvf: int, stride: int, ia: str, uv0_offset: int | None) -> VertexLayout:
    return VertexLayout(
        fvf=fvf, stride=stride, ia=ia, family='actor',
        position_kind='s16n', position_offset=0, position_scale=32767.0,
        mfx_position_format=MFX_POSITION_S16N,
        uv0_kind='f16' if uv0_offset is not None else None,
        uv0_offset=uv0_offset,
        mfx_uv0_format=MFX_UV0_F16 if uv0_offset is not None else None,
    )


def _stage(fvf: int, stride: int, ia: str, uv0_offset: int) -> VertexLayout:
    return VertexLayout(
        fvf=fvf, stride=stride, ia=ia, family='stage',
        position_kind='f32', position_offset=0, position_scale=None,
        mfx_position_format=MFX_POSITION_F32,
        uv0_kind='f16', uv0_offset=uv0_offset, mfx_uv0_format=MFX_UV0_F16,
    )


# 12 actor FVFs.  The first three are the bridge records: joints/weights/normals only,
# no UV0 in the MFX declaration, so they stay None (do not derive a UV from other bytes).
LAYOUTS = (
    _actor(0xB0983013, 12, 'IASkinBridge1wt', None),
    _actor(0xDB7DA014, 16, 'IASkinBridge2wt', None),
    _actor(0x0CB68015, 20, 'IASkinBridge4wt', None),
    _actor(0xA8FAB018, 20, 'IASkinTB1wt', 16),
    _actor(0xA013501F, 28, 'IASkinTBC2wt', 16),
    _actor(0x77D87024, 32, 'IASkinTBC4wt', 20),
    _actor(0xD877801B, 32, 'IASkinTBNLA1wt', 16),
    _actor(0x707FB01C, 36, 'IASkinTBCNLA1wt', 16),
    _actor(0xB3921020, 36, 'IASkinTBNLA2wt', 20),
    _actor(0x1B9A2021, 40, 'IASkinTBCNLA2wt', 20),
    _actor(0x64593025, 40, 'IASkinTBNLA4wt', 20),
    _actor(0xCC510026, 44, 'IASkinTBCNLA4wt', 20),
    # 2 stage FVFs: float32 positions, no compression.
    _stage(0x207D603B, 24, 'IANonSkinBC', 16),
    _stage(0x49B4F02D, 28, 'IANonSkinTBC', 20),
)

_BY_FVF = {layout.fvf: layout for layout in LAYOUTS}


def lookup_layout(fvf: int, stride: int) -> VertexLayout:
    """Return the one recorded layout for (fvf, stride).

    Raises VertexLayoutError for an unknown FVF or a stride different from the recorded
    one: a mismatch means the caller is reading a different stream, not that another
    layout should be picked.
    """
    layout = _BY_FVF.get(fvf)
    if layout is None:
        raise VertexLayoutError(
            f'unknown FVF {fvf:#010x}: no MFX IA layout in the closed table')
    if stride != layout.stride:
        raise VertexLayoutError(
            f'FVF {fvf:#010x} is {layout.stride} B, not {stride} B ({layout.ia})')
    return layout


def read_uv0(data, vertex_offset: int, layout: VertexLayout) -> tuple[float, float]:
    """Read UV0 as '<2e' from the vertex at `vertex_offset`.

    The raw half values are returned unchanged: negative and >1 (tiled) values are valid
    data.  Only non-finite values are rejected.  There is no V flip and no 0..1 score.
    """
    if layout.uv0_offset is None or layout.uv0_kind != 'f16':
        raise VertexLayoutError(
            f'FVF {layout.fvf:#010x} ({layout.ia}) has no UV0 in its MFX declaration')
    if vertex_offset < 0:
        raise VertexLayoutError(f'negative vertex offset {vertex_offset}')
    field = vertex_offset + layout.uv0_offset
    need = UV0_COMPONENTS * HALF_BYTES
    if field + need > len(data):
        raise VertexLayoutError(f'UV0 at {field:#x} needs {need} B, data has {len(data)} B')
    u, v = struct.unpack_from('<2e', data, field)
    if not (math.isfinite(u) and math.isfinite(v)):
        raise VertexLayoutError(f'UV0 at {field:#x} is not finite: ({u!r}, {v!r})')
    return u, v


__all__ = [
    'LAYOUTS',
    'MFX_POSITION_F32',
    'MFX_POSITION_S16N',
    'MFX_UV0_F16',
    'VertexLayout',
    'VertexLayoutError',
    'lookup_layout',
    'read_uv0',
]
