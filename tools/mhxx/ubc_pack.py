#!/usr/bin/env python3
"""Build the offline UBC3 scene pack used by the Vita hardware probe.

Inputs (read-only):

  <arc-root>/enemy/em071_00.arc  MOD member 'enemy\\em071\\em071_00\\mod\\em071_00'
                                 (magic MOD\\0, 530,296 B) and TEX member
                                 'enemy\\em071\\em071_00\\mod\\em071_02_BM'
  <arc-root>/stage/m17d/a01.arc  largest MOD\\0 member and the largest TEX\\0
                                 member whose header format id is BC3
  build/vita-skin/em071_00.skin.json (read-only)
                                 the verified MOD node tree + per-vertex asset skin from
                                 tools/mhxx/mod_skin.py: 56 nodes, 69 prims / 10,512
                                 vertices, every prim decoded by its complete FVF

Outputs (the only files this tool writes):

  build/vita-ubc-scene/pack-v1/pack.bin
  build/vita-ubc-scene/pack-v1/manifest.json
  src/platform/vita/scene_pack_data.h

pack.bin contains only mesh vertices (6 f32: x,y,z,1,u,v), u16 triangle-list
indices and the original level-0 BC3 bytes; every table lives in the generated C
header.  Vertex/index blocks start on 64-byte boundaries, texture blocks on
4096-byte boundaries.  Offsets in the header are relative to pack.bin.  v43 packs
exactly two textures (monster sheet + stage ground): the sky is generated on the
device and no sky sheet is stored.

The v39 header also carries the skin tables for mesh 0:

  scene_pack_skin[vertex_count][8]    4 x u8 direct node row + 4 x u8 BRIDGE weight
                                      (kept for older readers; the asset path uses
                                      the f32 table below, never the bridge)
  scene_pack_skin_f32[vertex_count][4] v53: the original float weights, one row per
                                      blob vertex; zero-weight slots are 0.0f
  scene_pack_pivots[56][3]            v43: the centroid of each node's dominant-weight
                                      vertices, in raw mesh space; a node that owns no
                                      vertex takes its nearest such ancestor's position
                                      (scene_pack_pivot_direct / _from_ancestor /
                                      _bbox_center count the three cases, and every row
                                      is checked to be inside the mesh raw bbox)
  scene_pack_node_parent[56]          parent node index, 255 = root

The motion is procedural; it is not the asset's own animation (the LMT curves are
not decoded).

Decode rules (all deviations from the prose spec are recorded in the manifest):

  * vertex address = vbuf_section + vertexBufferOffset + absolute_index*stride.
    The prose spec omitted vertexBufferOffset; in em071_00 it is non-zero from
    primitive 2 onwards (0x78 is exactly the 10 vertices of stride 12 before it),
    and tools/mhxx/mod.py already uses the same form.
  * position: try 3*s16/256 and 3*f32.  If the MOD carries one 144-byte transform
    block per primitive (section 2 tail), a candidate whose bbox equals that
    block's float lo/hi wins; otherwise the 1e-3..1e4 sanity band is used.  Both
    matching or both sane without a block match is ambiguous and the primitive is
    skipped, never guessed.  This is what makes the map f32: its 45 transform
    blocks equal the 45 f32 vertex bboxes exactly (error 0.0), while the whole
    map spans +/-50,000 units and the literal 1e4 band would select byte noise.
  * UV: scan 4..stride-8 in steps of 4, readings 2*s16/65536, 2*u16/65536 and
    2*f32; score = 0.7*(both components in [0,1]) + 0.3*(distinct uv/vertices).
    Candidates whose 4-byte span overlaps the position attribute are not
    candidates at all (attributes do not overlap).  Below 0.9 the primitive gets
    a spherical UV derived from the position in normalized model-bbox space and
    is marked derived; no asset UV is claimed for it.
  * triangle strips are split on 0xFFFF, winding alternates, degenerate or
    out-of-range triangles are dropped and counted.

Usage: python3 -B tools/mhxx/ubc_pack.py
"""
from __future__ import annotations

import argparse
import hashlib
import importlib
import json
import math
import os
import re
import struct
import sys
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path

sys.dont_write_bytecode = True  # type: ignore[attr-defined]
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))  # type: ignore[attr-defined]
# tools/mhxx must be on sys.path before the sibling reader is imported; import_module keeps
# that ordering without a module-level import after code (E402).
_arc_mod = importlib.import_module('arc')
Arc = _arc_mod.Arc
ArcError = _arc_mod.ArcError
_mrl_bind = importlib.import_module('mrl_bind')

REPO = HERE.parents[1]
DEFAULT_ARC_ROOT = Path('/root/MHGU-Vita/references/repacks/switch_pack/updated/romfs/nativeNX/arc')
DEFAULT_OUT_DIR = REPO / 'build/vita-ubc-scene/pack-v1'
DEFAULT_HEADER = REPO / 'src/platform/vita/scene_pack_data.h'
DEFAULT_SKIN = REPO / 'build/vita-skin/em071_00.skin.json'
SKIN_STRIDE_OUT = 8          # 4 x u8 direct node row + 4 x u8 legacy bridge weight
SKIN_F32_STRIDE = 16         # 4 x f32 original asset weight per vertex
SKIN_WEIGHT_SUM = 255
SKIN_WEIGHT_NEG_TOL = 1e-6
SKIN_WEIGHT_SUM_TOL = 1e-5
NODE_PARENT_ROOT = 255

MOD_MAGIC = b'MOD\0'
TEX_MAGIC = b'TEX\0'
ENEMY_ARC = 'enemy/em071_00.arc'
ENEMY_MOD = 'enemy\\em071\\em071_00\\mod\\em071_00'
ENEMY_TEX = 'enemy\\em071\\em071_00\\mod\\em071_02_BM'
MAP_ARC = 'stage/m17d/a01.arc'   # v41: last resort only, when the inventory names nothing

# ---- v41 stage selection -------------------------------------------------------------
# The v39/v40 pack hard-coded stage/m17d/a01.arc (1,124,868 B MOD, 40,930 verts, 34,224 tris).
# v41 picks the heaviest stage chunk the asset inventory knows instead, but never lets the
# finished pack grow past what the probe stages into one GXM-mapped block on the device.
STAGE_MOD_MAX = 3 * 1024 * 1024       # a stage chunk is a candidate only at MOD <= 3 MiB
# v46: the whole blob budget.  v44 held 12 MiB and that is what cut 26 of the 41 sheets the
# stage's materials name -- and a cut sheet does not disappear, its geometry samples another
# sheet, which is what the device showed as wrong colours.  Every sheet the MRL names in this
# arc costs 14.9 MiB at level 0 (measured, texture_plan), the stage geometry 1.9 MiB and the
# monster sheet 64 KiB, so 24 MiB packs the chunk with NOTHING cut while staying well inside
# the 80 MiB texture budget the device reported (BUDGET_INFO in aot.log).
PACK_MAX_BYTES = 24 * 1024 * 1024

# ---- v42 stage merge ------------------------------------------------------------------
# v41 packed ONE MOD member of the heaviest stage arc.  MHGU splits a stage chunk into
# several MODs per arc (stage/m24d/a01.arc ships five: m24a01d, -a00, -c00, -c01, -sky), so a
# single member is one wall/bridge/arch segment, not the area -- which is exactly what the
# device reported ("only an arch-shaped model is visible").  v42 merges every MOD\0 member of
# the chosen arc into the stage, each at its OWN raw coordinates: all stage meshes share ONE
# model matrix built from the union bbox, never one model per chunk (a per-chunk model would
# put every chunk's centre on the origin and stack them).  One GXM mesh per MOD, because the
# merged vertex count (82,702 for m24d/a01) is past the u16 index limit a single mesh has.
#
# Still unsolved and documented in docs/textures.md: a whole MHGU terrain is assembled with
# per-chunk PLACEMENT matrices.  Those are not decoded here, so v42 only lays the same-arc
# segments side by side in their original coordinates.
STAGE_MERGE_MAX = 12 * 1024 * 1024    # merged stage geometry: verts*24 + indices*2
# One mesh per (MOD, sheet) group.  v44 needed 20 groups because most sheets were cut and
# their prims collapsed onto the fallback sheet; with every sheet present the groups are the
# real (chunk, material-sheet) pairs, which is more of them.  The renderer's GS_MAX_MESHES is
# this number plus the monster mesh, and both sides print the count it used.
STAGE_MOD_COUNT_MAX = 63
# v43: MHGU binds ONE texture per material and the pack does not know which sheet each prim
# names, so no single mapping can be right for all of them (the stage arc here is 74 prims
# over one shared sheet).  The terrain is therefore mapped MODEL-PLANAR with a fixed tile
# count: u = (x_model + 1) * n, v = (z_model + 1) * n over the 2-unit stage, so the sheet
# repeats 8 times instead of being stretched once across the whole chunk.  The derived-UV
# share is still counted, but only to be logged -- it no longer decides anything.
STAGE_UV_MODEL_TILES = 8              # repeats over the model-space x/z span of 2 units
# v44: the MRL names each material's sheet (tools/mhxx/mrl_bind.py decodes it), so the stage
# is no longer one sheet over every prim.  Every prim is grouped by the sheet its material
# names, and the pack emits as many of those sheets as the renderer's texture slots and the
# pack budget allow -- monster sheet plus at most STAGE_TEXTURE_MAX stage sheets.
#
# v45 (aot diagnostic-v44): v44 shipped 8 sheets and the ones the sky geometry sampled were
# the kiri/enkei masks -- sky02..sky09 never entered the pack at all.  The slot cap now equals
# the renderer's 16 GXM texture slots and every sheet a material names is a candidate.  The
# ORDER is (1) the sheets the MRL calls sky*, because they are what the sky geometry samples
# and exactly what v44 lost, then (2) everything else by REFERENCED TRIANGLE COUNT, which is
# the number that decides how much of the frame a sheet covers (v44 ranked by primitive count,
# and one 1024x1024 sheet can carry 33,000 triangles or 40).  A cut happens only when the slot
# cap or PACK_MAX_BYTES bites, and it is logged (`textures truncated: N`), never silent.  The
# same member named from two chunks is packed ONCE (v44 spent two slots on ki00 alone).
STAGE_TEXTURE_MAX = 63                # + monster = 64 = the renderer's textures[64]
SKY_SHEET_KEY = 'sky'                 # the real sky sheets: sky02..sky09 in the MRL list
DEFAULT_MEMBERS_TSV = REPO / 'build/mhgu-assets/store-v1/members.tsv'
# The stage arcs name their sheets on the member name: jimen = ground, enkei/kumo/sora/kiri =
# sky/haze/cloud.  Both lists are lower-case substrings.
GROUND_NAME_KEY = 'jimen'
SKY_NAME_KEYS = ('enkei', 'kumo', 'sora', 'kiri')
# Exactly <arc>/stage/<id>/<chunk>.arc: the stage root also holds the per-area item arcs
# (stage\m24d\m24d-item), which are not maps and must not win the byte ranking.
STAGE_ARC_RE = re.compile(r'/arc/(stage/[^/]+/[^/]+\.arc)$')

# TEX word[3] bits 8..15 in the Switch container.  0x17 is the BC3/DXT5 block
# (1.0 B/px) the probe wants; 0x13 is the 0.5 B/px BC1 block.  The level-0 byte
# count is checked against width*height*bpp, never assumed.
TEX_FORMAT_BC3 = 0x17
TEX_FORMAT_BC1 = 0x13
TEX_FORMAT_NAME = {TEX_FORMAT_BC3: ('BC3', 1.0), TEX_FORMAT_BC1: ('BC1', 0.5)}
# One 4x4 block of each format: BC3 16 B = 1.0 B/px, BC1 8 B = 0.5 B/px.  The self-check
# below multiplies these (integers, never the float bpp) so a level-0 size is either exact
# or an error -- there is no rounding to hide a mislabelled member behind.
TEX_BLOCK_BYTES = {'BC3': 16, 'BC1': 8}
TEX_FORMAT_BPP = {TEX_FORMAT_BC3: 1.0, TEX_FORMAT_BC1: 0.5}
# The fixed TEX fields end at +0x14, where the u32[N] mip table starts; the pixel payload
# follows the table at +0x14+4N.  (v44 assumed the payload began at +0x18, which shifted
# every sheet by 4N-4 bytes -- see parse_tex.)  TEX_HEADER_MIN is only the shortest header
# any sheet could have; the real header+mip-table size is 20+4N and parse_tex checks it
# against the member size and the +0x10 payload field.
TEX_TABLE_OFFSET = 20
TEX_HEADER_MIN = 24

# primitive + vertex-format facts measured on the two target members.
PRIM_BYTES = 48
TRANSFORM_BLOCK_BYTES = 144
POSITION_SANITY_LO = 1e-3
POSITION_SANITY_HI = 1e4
POSITION_BLOCK_REL_TOL = 1e-3
UV_SCORE_THRESHOLD = 0.9
# v47: f16 (IEEE half) leads.  The stage vertices are stride 24 = 3*f32 position +
# 4*u8 colour + 2*f16 UV at +16 (and a second f16 pair at +20), and the Switch container
# stores the UV as NVN `SEMI` (half).  Measured on m24a01d: f16@16 gives u[-4.14, 5.48]
# v[-4.48, 0.41] -- a tiling UV, negative and above 1 exactly as a tiled ground sheet must
# be -- while the SAME bytes read as u16/65536 give u[0.16, 0.77], which sits happily inside
# [0,1] and so scored BEST under the old in-range rule.  49 of 67 stage prims were mapped
# with that garbage; the device reported it as 'the texture does not match the model'.
# The u16@12 candidate is the vertex colour: its v component sits at 0.99 because the last
# two colour bytes are ~0xFF, and (R + G*256)/65536 spans the whole [0,1] -- the signature
# the scorer now rejects.
UV_READINGS = ('f16', 's16', 'u16', 'f32')
UV_KIND_RANK = {'f16': 0, 'u16': 1, 's16': 2, 'f32': 3}   # preference when several are valid
UV_SANITY_HI = 64.0     # no MHGU UV set we measured exceeds this in absolute value
# Coherence RANKS the valid candidates (see uv_coherence); it no longer rejects them.
# The 25 stage prims that fell to the derived mapping under a 0.25 floor all had their
# real f16 UV at 0.01..0.25, because an instanced prim repeats its few UV corners: many
# vertex pairs have delta_uv = 0 while delta_pos > 0, which drives the correlation down
# without the stream being wrong.  The guards that do reject are the sanity bound, the
# finite/pairs tests and the packed-colour signature, and every pick logs its coherence.
MODEL_WIDTH = 2.0   # the stage's longest side, in model units
GROUND_PROBE = 0.30  # model units around the actor searched for the ground it stands on
ACTOR_HEIGHT = 0.30  # the monster stands this tall in the same units (a creature in the scene)
VERTEX_STRIDE_OUT = 24
BLOB_ALIGN = 64
TEXTURE_ALIGN = 4096


class PackError(Exception):
    """A failure that names the arc/member/offset being decoded."""


# --------------------------------------------------------------------------------------
# small helpers
# --------------------------------------------------------------------------------------

def align_up(value: int, align: int) -> int:
    return ((value + align - 1) // align) * align


def eprint(*parts: str) -> None:
    """One diagnostic line on fd 2; keeps the module importable without sys stubs."""
    os.write(2, (' '.join(parts) + '\n').encode('utf-8', 'backslashreplace'))


def sha256(data: bytes | bytearray) -> str:
    return hashlib.sha256(data).hexdigest()


def finite3(p) -> bool:
    return math.isfinite(p[0]) and math.isfinite(p[1]) and math.isfinite(p[2])


def bbox_of(points) -> tuple[tuple[float, float, float], tuple[float, float, float]] | None:
    lo = [math.inf, math.inf, math.inf]
    hi = [-math.inf, -math.inf, -math.inf]
    for p in points:
        for i in range(3):
            lo[i] = min(lo[i], p[i])
            hi[i] = max(hi[i], p[i])
    if not all(math.isfinite(v) for v in lo + hi):
        return None
    return (lo[0], lo[1], lo[2]), (hi[0], hi[1], hi[2])


def bbox_diag(lo, hi) -> float:
    return math.sqrt(sum((hi[i] - lo[i]) ** 2 for i in range(3)))


def bbox_dict(lo, hi) -> dict:
    return {
        'min': [lo[0], lo[1], lo[2]],
        'max': [hi[0], hi[1], hi[2]],
        'center': [(lo[i] + hi[i]) * 0.5 for i in range(3)],
        'extent': [hi[i] - lo[i] for i in range(3)],
        'diagonal': bbox_diag(lo, hi),
    }


def bbox_matches_block(lo, hi, block_lo, block_hi) -> bool:
    """1e-3 relative equality, applied to all six float components."""
    for i in range(3):
        for a, b in ((lo[i], block_lo[i]), (hi[i], block_hi[i])):
            tol = POSITION_BLOCK_REL_TOL * max(1.0, abs(a), abs(b))
            if abs(a - b) > tol:
                return False
    return True


def fmt_float(value: float) -> str:
    if value == 0.0:
        return '0.0f'
    text = format(value, '.9g')
    if 'e' not in text and 'E' not in text and '.' not in text:
        text += '.0'
    return text + 'f'


def fmt_weight_f32(value: float) -> str:
    """A weight literal for a `float` table that round-trips the TARGET f32, not the source double.

    The skin JSON carries the source value as a double (128/255 is 0.5019607843137255) while
    the C table is `float`, so the compiler rounds whatever literal it is given to the nearest
    f32.  Formatting the double directly printed '.501960784f', whose f32 is 0x3f008080, but
    the asset's own f32 is 0x3f008081 -- one ULP away, on 185 weight literals.  Round to f32
    first (struct pack/unpack is IEEE round-to-nearest, the same cast the compiler does) and
    only then format: nine significant digits round-trip ANY float32 value, so the literal the
    compiler sees lands back on that exact f32.  The guarantee is about f32 values; it does
    not hold for arbitrary doubles, which is why fmt_float() stays as it is for the geometry,
    UV, texture, pivot and model tables, and only scene_pack_skin_f32 uses this.
    """
    return fmt_float(struct.unpack('<f', struct.pack('<f', value))[0])


# --------------------------------------------------------------------------------------
# ARC members and TEX headers
# --------------------------------------------------------------------------------------

def tex_is_alpha_mask(info: TexInfo, max_blocks: int = 4096) -> dict:
    """True when a BC3 sheet's colour is (near) white and its ALPHA carries the picture.

    Measured on stage/m24d/a01.arc on 2026-11-11 by decoding level-0 blocks:
    `kumo01` R=G=B=255.0 with sd 0.0 and alpha endpoints spanning 1..255, `kiri00` colour mean
    237/236/227 (minimum 213) with alpha endpoints 16/49, `sky09` 207/203/198 with alpha
    94..147 -- while the real content sheets sit far away from white (`sky05` 32/93/58,
    `jimen02` 70/87/88, `ki00` 59/105/130, all with sd 16..52).  A mask drawn without blending
    is a flat white quad, which is exactly the device report 'the sky has no texture': v44 and
    v46 sampled these sheets opaque.

    Only BC3 can be a mask (BC1 has no alpha channel), and the test reads the BC3 alpha
    endpoints plus the two BC1 colour endpoints of each sampled block -- no full decode.
    """
    if info.format_name != 'BC3':
        return {'mask': False, 'reason': 'BC1 has no alpha channel', 'blocks': 0}
    data = info.level0
    step = 16
    n = 0
    white_blocks = 0
    alpha_lo = 255
    alpha_hi = 0
    colour_min = 255
    for off in range(0, len(data), step):
        if off + step > len(data):
            break
        if n >= max_blocks:
            break
        n += 1
        c0 = struct.unpack_from('<H', data, off + 8)[0]
        c1 = struct.unpack_from('<H', data, off + 10)[0]
        lo = 255
        for col in (c0, c1):
            r = (col & 0x1F) * 255 // 31
            g = ((col >> 5) & 0x3F) * 255 // 63
            b = ((col >> 11) & 0x1F) * 255 // 31
            lo = min(lo, r, g, b)
        colour_min = min(colour_min, lo)
        if lo >= 200:
            white_blocks += 1
        a0 = data[off]
        a1 = data[off + 1]
        alpha_lo = min(alpha_lo, a0, a1)
        alpha_hi = max(alpha_hi, a0, a1)
    if n == 0:
        raise PackError(f'{info.member}: no BC3 blocks to classify')
    white_share = white_blocks / n
    # Thresholds from the measured split over the 15 stage BC3 sheets: the three atmospheric
    # layers sit at white_share 1.00 / 1.00 / 0.86 with colour_min 255 / 255 / 189, and the very
    # next sheet down (rock03) is at 0.002 / 16.  0.80 and 176 put the cut in that gap; sky09
    # (0.31 / 148) is deliberately NOT a mask -- it carries cloud colour, not just alpha.
    mask = white_share >= 0.80 and colour_min >= 176
    return {'mask': mask, 'blocks': n, 'white_block_share': round(white_share, 4),
            'colour_min_channel': colour_min,
            'alpha_endpoint_min': alpha_lo, 'alpha_endpoint_max': alpha_hi,
            'reason': ('colour is white on %.1f%% of sampled blocks: the alpha channel is the '
                       'image' % (white_share * 100.0)) if mask else 'colour carries the image'}


@dataclass
class TexInfo:
    entry_index: int
    member: str
    member_size: int
    format_id: int
    format_name: str
    bpp: float
    width: int
    height: int
    levels: int
    mip_table_bytes: int
    header_data_size: int
    level0: bytes
    mask: bool = False       # v47: alpha carries the picture (see tex_is_alpha_mask)
    mask_evidence: dict | None = None

    @property
    def byte_count(self) -> int:
        return round(self.width * self.height * self.bpp)

    @property
    def format_code(self) -> int:
        return 0 if self.format_name == 'BC3' else 1


def _tex_dim_field(value: int, lo: int, hi: int, bias: int, member: str,
                   what: str) -> int:
    """One power-of-two dimension stored as a single set bit at `lo + log2(dim)`.

    Two set bits, or none, is a header this decoder does not understand, so it raises: the
    alternative is to guess a size and ship a half-block-shifted sheet, which is exactly the
    bug that made v44's textures unreadable on the device.
    """
    found = -1
    for k in range(lo, hi + 1):
        if (value >> k) & 1:
            if found >= 0:
                raise PackError(f'{member}: TEX +0x08 {value:#010x} sets two bits in the '
                                f'{what} field (bits {lo}..{hi})')
            found = k
    if found < 0:
        raise PackError(f'{member}: TEX +0x08 {value:#010x} sets no bit in the {what} '
                        f'field (bits {lo}..{hi})')
    return 1 << (found - bias)


def parse_tex(data: bytes, member: str, entry_index: int) -> TexInfo:
    """Read the TEX\\0 container's own header and cut level 0 out of ITS payload.

    The layout below was measured on stage/m24d/a01.arc and enemy/em071_00.arc on
    2026-11-11, and every field is cross-checked against the container size and the mip
    table rather than assumed:

      +0x00  'TEX\\0'
      +0x04  u32 0x200080a0 on every sheet seen (constant here, not decoded)
      +0x08  u32:  bits 0..4  = mip count N = log2(max(w,h)) + 1
                    one bit at  6 + log2(width)   -> width
                    one bit at 19 + log2(height)  -> height
      +0x0C  u32:  bits 8..15 = format id (0x17 BC3 1.0 B/px, 0x13 BC1 0.5 B/px)
      +0x10  u32  pixel-payload bytes = member size - (20 + 4*N)
      +0x14  u32[N] level offsets, level 0 == 0, so the level-1 offset IS level 0's size
      +0x14+4N      the pixel payload: level 0, then the mips

    v44 and earlier read NEITHER dimension: `edge = 1 << (levels-1)` came from the byte
    count of everything trailing a 24-byte header, and level 0 was cut from +24.  Both were
    wrong, and both were visible on the device: 11 sheets in this one arc were refused
    because they are not square (m24a01d-iseki05 1024x512 with 33,794 triangles among them),
    and the payload really starts at 20+4N, so level 0 was cut 4N-4 = 28..40 bytes early --
    a half-block shift for every 1024-square sheet (N=11), which garbles BC blocks across
    the whole image.  Four sheets close exactly under the new rule (em071_02 89656-56,
    koke00 701504-64, kumo01 13876-52, sky09 24116-52 equal their +0x10 payload), and the
    level-1 offset equals w*h*bpp for all of them.
    """
    if len(data) < TEX_HEADER_MIN or data[:4] != TEX_MAGIC:
        raise PackError(f'{member}: not a TEX\\0 member ({len(data)} B)')
    words = list(struct.unpack_from('<5I', data, 0))
    format_id = (words[3] >> 8) & 0xFF
    if format_id not in TEX_FORMAT_NAME:
        raise PackError(f'{member}: TEX format id {format_id:#04x} is not BC3/BC1 '
                        f'(word[3]={words[3]:#010x})')
    format_name, bpp = TEX_FORMAT_NAME[format_id]
    block = TEX_BLOCK_BYTES[format_name]
    dimword = words[2]
    levels = dimword & 0x1F
    if levels < 1 or levels > 15:
        raise PackError(f'{member}: TEX +0x08 mip count {levels} is implausible '
                        f'(word[2]={dimword:#010x})')
    table_bytes = 4 * levels
    if len(data) < TEX_TABLE_OFFSET + table_bytes:
        raise PackError(f'{member}: {len(data)} B member cannot hold the 20+4*{levels} '
                        f'B header and mip table')
    width = _tex_dim_field(dimword, 6, 18, 6, member, 'width')
    height = _tex_dim_field(dimword, 19, 31, 19, member, 'height')
    if levels != max(width, height).bit_length():
        raise PackError(f'{member}: mip count {levels} != log2(max({width},{height}))+1 '
                        f'= {max(width, height).bit_length()}')
    if width % 4 or height % 4:
        raise PackError(f'{member}: {width}x{height} is not a multiple of the 4x4 BC block')
    level0_bytes = (width // 4) * (height // 4) * block
    payload_start = TEX_TABLE_OFFSET + table_bytes
    header_data_size = words[4]
    if header_data_size != len(data) - payload_start:
        raise PackError(f'{member}: +0x10 payload {header_data_size} != member {len(data)} '
                        f'- payload start {payload_start} = {len(data) - payload_start}')
    if levels > 1:
        level1 = struct.unpack_from('<I', data, TEX_TABLE_OFFSET + 4)[0]
        if level1 != level0_bytes:
            raise PackError(f'{member}: mip table level-1 offset {level1} != {width}x'
                            f'{height} {format_name} level 0 = {level0_bytes}')
    level0 = data[payload_start:payload_start + level0_bytes]
    if len(level0) != level0_bytes:
        raise PackError(f'{member}: only {len(level0)} B of level 0 available, header says '
                        f'{level0_bytes}')
    return TexInfo(entry_index, member, len(data), format_id, format_name, bpp,
                   width, height, levels, table_bytes, header_data_size, level0)


def arc_members(arc: Arc, cache: dict[int, bytes]) -> list[tuple[int, str, int, bytes]]:
    """(entry index, member name, type hash, decompressed bytes), cached per arc."""
    out = []
    for entry in arc.entries:
        if entry.index not in cache:
            cache[entry.index] = arc.member_data(entry)
        data = cache[entry.index]
        out.append((entry.index, entry.name, entry.type_hash, data))
    return out


def pick_mod(arc: Arc, cache: dict[int, bytes], exact: str | None,
             context: str) -> tuple[int, str, bytes]:
    """Select a MOD member by payload magic; exact name wins, otherwise largest."""
    found = []
    for index, name, _hash, data in arc_members(arc, cache):
        if data[:4] != MOD_MAGIC:
            continue
        if exact is not None and name != exact:
            continue
        found.append((index, name, data))
    if not found:
        what = f'member {exact!r}' if exact else 'any MOD\\0 member'
        raise PackError(f'{context}: no {what}')
    # Same member name can exist with several type hashes (em071_00 has a 9 KB
    # tail MOD under the same path); the probe wants the largest real one.
    found.sort(key=lambda row: (-len(row[2]), row[0]))
    index, name, data = found[0]
    return index, name, data


def pick_mod_members(arc: Arc, cache: dict[int, bytes],
                     context: str) -> list[tuple[int, str, bytes]]:
    """Every MOD\\0 member of the arc, heaviest first (v42).

    v41 kept only the largest member; MHGU splits one stage chunk into several MODs, so the
    largest one alone is a wall/bridge segment instead of the area.  The order is the merge
    order AND the truncation order: the heaviest members are kept when the cap bites.
    """
    found = []
    for index, name, _hash, data in arc_members(arc, cache):
        if data[:4] != MOD_MAGIC:
            continue
        found.append((index, name, data))
    if not found:
        raise PackError(f'{context}: no MOD\\0 member at all')
    found.sort(key=lambda row: (-len(row[2]), row[0]))
    return found


def pick_tex(arc: Arc, cache: dict[int, bytes], exact: str | None,
             largest_bc3: bool, context: str, prefer: str | None = None):
    """Return (TexInfo, all_candidates) for an exact member or the largest BC3.

    `prefer` is a lower-case member-name substring: among the BC3 candidates whose name
    contains it the largest is returned, and only when none matches does the plain
    largest-BC3 rule apply.  The stage arc ships wall, ground, sky and fog sheets at the
    same size; the probe wants the ground one.
    """
    candidates: list[TexInfo] = []
    for index, name, _hash, data in arc_members(arc, cache):
        if data[:4] != TEX_MAGIC:
            continue
        if exact is not None:
            if name != exact:
                continue
            candidates.append(parse_tex(data, name, index))
            continue
        try:
            info = parse_tex(data, name, index)
        except PackError:
            # An unreadable header is not a candidate; only a member that was
            # selected would ever make that fatal.
            continue
        # UBC3 and UBC1 both have a GXM format here, so both are candidates; the
        # pack records which one each texture became.
        if info.format_name in ('BC3', 'BC1'):
            candidates.append(info)
    if not candidates:
        what = f'member {exact!r}' if exact else 'BC3/BC1 TEX\\0 member'
        raise PackError(f'{context}: no {what}')
    if exact is not None:
        candidates.sort(key=lambda t: (-t.member_size, t.entry_index))
        return candidates[0], candidates
    if not largest_bc3:
        candidates.sort(key=lambda t: (-t.member_size, t.entry_index))
        return candidates[0], candidates
    if prefer is not None:
        preferred = [t for t in candidates if prefer in t.member.lower()]
        if preferred:
            candidates = preferred
    candidates.sort(key=lambda t: (-t.byte_count, -t.member_size, t.entry_index))
    best = candidates[0]
    tied = [t for t in candidates
            if t.byte_count == best.byte_count and t.member_size == best.member_size]
    return best, tied


def pick_sky_tex(arc: Arc, cache: dict[int, bytes], context: str,
                 keywords: tuple[str, ...] = SKY_NAME_KEYS):
    """The largest BC1/BC3 sheet whose member name says sky (enkei/kumo/sora/kiri).

    Same candidate rule as pick_tex (only headers that parse are candidates, BC1 and BC3
    both count), ranked by level-0 pixel bytes so a 1024-square beats a 512-square
    whatever the container size is.  `rule` in the result says whether the keywords
    decided it or whether no sheet is sky-named and the largest BC1/BC3 was taken.
    """
    named: list[TexInfo] = []
    others: list[TexInfo] = []
    for index, name, _hash, data in arc_members(arc, cache):
        if data[:4] != TEX_MAGIC:
            continue
        try:
            info = parse_tex(data, name, index)
        except PackError:
            continue  # an unreadable header is not a candidate
        if info.format_name not in ('BC3', 'BC1'):
            continue
        lower = name.lower()
        (named if any(key in lower for key in keywords) else others).append(info)
    pool = named if named else others
    if not pool:
        raise PackError(f'{context}: no BC3/BC1 TEX\\0 member for the sky')
    pool.sort(key=lambda t: (-t.byte_count, -t.member_size, t.entry_index))
    return pool[0], pool, ('name' if named else 'largest-bc')


def tex_by_member(arc: Arc, cache: dict[int, bytes]) -> dict[str, TexInfo]:
    """Every BC1/BC3 TEX\0 member of the arc, keyed by its member path (the same string the
    MRL texture list holds).  A member whose header does not parse is skipped, never guessed."""
    out: dict[str, TexInfo] = {}
    for index, name, _hash, data in arc_members(arc, cache):
        if data[:4] != TEX_MAGIC:
            continue
        try:
            info = parse_tex(data, name, index)
        except PackError:
            continue
        if info.format_name in ('BC3', 'BC1'):
            ev = tex_is_alpha_mask(info)
            info.mask = bool(ev['mask'])
            info.mask_evidence = ev
            out[name] = info
    return out


def stage_candidates(path: Path, limit: int = STAGE_MOD_MAX) -> list[dict]:
    """The stage chunks the inventory ranks by their largest single MOD, heaviest first.

    `members.tsv` is the store inventory (sha256, kind, bytes, arc, member, blob).  Only
    rows the inventory decoded as `mod` count, and only arcs whose path is exactly
    <arc>/stage/<id>/<chunk>.arc.  Entries above `limit` bytes are not candidates at all;
    the caller tries the rest in order and stops at the first one that packs.
    """
    best: dict[str, dict] = {}
    try:
        text = path.read_text(encoding='utf-8', errors='replace')
    except OSError as exc:
        raise PackError(f'{path}: cannot read the asset inventory: {exc}') from exc
    for line in text.splitlines():
        parts = line.split('\t')
        if len(parts) < 5 or parts[0] == 'sha256' or parts[1] != 'mod':
            continue
        match = STAGE_ARC_RE.search(parts[3])
        if not match:
            continue
        try:
            size = int(parts[2])
        except ValueError:
            continue
        rel = match.group(1)
        row = best.get(rel)
        if row is None or size > row['mod_bytes']:
            best[rel] = {'arc': rel, 'mod_bytes': size, 'member': parts[4]}
    rows = [row for row in best.values() if 0 < row['mod_bytes'] <= limit]
    rows.sort(key=lambda row: (-row['mod_bytes'], row['arc']))
    return rows


# --------------------------------------------------------------------------------------
# MOD container / primitive table
# --------------------------------------------------------------------------------------

@dataclass
class Prim:
    index: int
    flags: int
    vertex_count: int
    material_bits: int
    u08: int
    stride: int
    vtype: int
    vertex_start: int
    vertex_buffer_offset: int
    u20: int
    face_start: int
    face_count: int
    mesh: int
    base: int


@dataclass
class ModInfo:
    entry_index: int
    member: str
    size: int
    version: int
    prim_count: int
    material_count: int
    total_vertex: int
    total_index: int
    vertex_buffer_size: int
    sections: tuple[int, ...]
    prims: list[Prim]
    blocks: list[tuple[tuple[float, float, float], tuple[float, float, float]]]
    block_region: int


def parse_mod(data: bytes, member: str, entry_index: int) -> ModInfo:
    if len(data) < 0x40 or data[:4] != MOD_MAGIC:
        raise PackError(f'{member}: not a MOD\\0 member ({len(data)} B)')
    version = struct.unpack_from('<H', data, 4)[0]
    prim_count, material_count = struct.unpack_from('<HH', data, 8)
    total_vertex, total_index = struct.unpack_from('<II', data, 12)
    vertex_buffer_size = struct.unpack_from('<I', data, 24)[0]
    sections = struct.unpack_from('<6I', data, 0x28)
    joints, materials, prims_off, vbuf, ibuf, tail = sections
    if not (0x40 <= joints <= materials <= prims_off <= vbuf <= ibuf <= tail <= len(data)):
        raise PackError(f'{member}: section offsets are not ascending/inside the file: '
                        f'{[hex(x) for x in sections]}')
    if tail + 4 > len(data):
        raise PackError(f'{member}: tail section {tail:#x} exceeds the {len(data)} B member')
    prims_end = prims_off + prim_count * PRIM_BYTES
    if prims_end > vbuf:
        raise PackError(f'{member}: {prim_count} primitives end at {prims_end:#x}, '
                        f'past the vertex buffer {vbuf:#x}')
    if vbuf + vertex_buffer_size > len(data):
        raise PackError(f'{member}: vertex buffer {vertex_buffer_size} B at {vbuf:#x} '
                        f'exceeds the member')
    if ibuf + 2 * (total_index + 1) > len(data):
        raise PackError(f'{member}: index buffer ({total_index}+1 u16 at {ibuf:#x}) '
                        f'exceeds the member')
    block_region = vbuf - prims_end
    if block_region % TRANSFORM_BLOCK_BYTES:
        raise PackError(f'{member}: section-2 tail {block_region} B is not a multiple '
                        f'of {TRANSFORM_BLOCK_BYTES}')
    blocks = []
    for i in range(block_region // TRANSFORM_BLOCK_BYTES):
        off = prims_end + i * TRANSFORM_BLOCK_BYTES
        _ident, z0, z1, z2, *floats = struct.unpack_from('<4I32f', data, off)
        if z0 or z1 or z2 or not all(math.isfinite(x) for x in floats):
            raise PackError(f'{member}: transform block {i} at {off:#x} has bad padding '
                            f'or a non-finite float')
        lo = tuple(floats[4:7])
        hi = tuple(floats[8:11])
        if any(lo[k] > hi[k] + 1e-3 for k in range(3)):
            raise PackError(f'{member}: transform block {i} at {off:#x} has lo > hi')
        blocks.append((lo, hi))
    prims = []
    for i in range(prim_count):
        off = prims_off + i * PRIM_BYTES
        (flags, vertex_count, material_bits, u08, stride, vtype, vertex_start,
         vbo, u20, face_start, face_count, _u32, mesh, _u40, _u44) = \
            struct.unpack_from('<HHIHBBIIIIIIIII', data, off)
        if not 6 <= stride <= 256:
            raise PackError(f'{member}: primitive {i} stride {stride} outside 6..256')
        if vertex_count == 0:
            raise PackError(f'{member}: primitive {i} has zero vertices')
        if vertex_start + vertex_count > total_vertex:
            raise PackError(f'{member}: primitive {i} vertices '
                            f'{vertex_start}+{vertex_count} exceed totalVertex {total_vertex}')
        base = vbuf + vbo + vertex_start * stride
        if base < vbuf or base + vertex_count * stride > vbuf + vertex_buffer_size:
            raise PackError(f'{member}: primitive {i} vertex range '
                            f'{base:#x}+{vertex_count * stride} exceeds the vertex buffer '
                            f'{vbuf:#x}+{vertex_buffer_size}')
        if face_start + face_count > total_index + 1:
            raise PackError(f'{member}: primitive {i} index range '
                            f'{face_start}+{face_count} exceeds totalIndex+1 {total_index + 1}')
        prims.append(Prim(i, flags, vertex_count, material_bits, u08, stride, vtype,
                          vertex_start, vbo, u20, face_start, face_count, mesh, base))
    return ModInfo(entry_index, member, len(data), version, prim_count, material_count,
                   total_vertex, total_index, vertex_buffer_size, sections, prims,
                   blocks, block_region)


# --------------------------------------------------------------------------------------
# position decode / selection
# --------------------------------------------------------------------------------------

@dataclass
class PosCand:
    kind: str
    points: list[tuple[float, float, float]]
    lo: tuple[float, float, float] | None
    hi: tuple[float, float, float] | None
    diag: float | None
    finite: bool
    all_zero: bool


def read_positions(data: bytes, prim: Prim, kind: str) -> PosCand:
    points = []
    if kind == 's16':
        for k in range(prim.vertex_count):
            off = prim.base + k * prim.stride
            x, y, z = struct.unpack_from('<3h', data, off)
            points.append((x / 256.0, y / 256.0, z / 256.0))
    elif kind == 'f32':
        for k in range(prim.vertex_count):
            points.append(struct.unpack_from('<3f', data, prim.base + k * prim.stride))
    else:
        raise PackError(f'unknown position kind {kind!r}')
    finite = all(finite3(p) for p in points)
    bb = bbox_of(points) if finite else None
    lo, hi = bb if bb else (None, None)
    return PosCand(kind, points, lo, hi, bbox_diag(lo, hi) if bb else None, finite,
                   all(v == 0.0 for p in points for v in p))


def choose_position(data: bytes, mod: ModInfo, prim: Prim) -> dict:
    cands = {kind: read_positions(data, prim, kind) for kind in ('s16', 'f32')}
    block = mod.blocks[prim.index] if len(mod.blocks) == mod.prim_count else None
    matched = []
    if block is not None:
        for kind, cand in cands.items():
            if cand.finite and cand.lo is not None and \
                    bbox_matches_block(cand.lo, cand.hi, block[0], block[1]):
                matched.append(kind)
    info = {'candidates': {}, 'block': block is not None}
    for kind, cand in cands.items():
        info['candidates'][kind] = {
            'finite': cand.finite,
            'all_zero': cand.all_zero,
            'bbox': bbox_dict(cand.lo, cand.hi) if cand.lo is not None else None,
            'block_match': kind in matched,
        }
    if len(matched) == 1:
        kind = matched[0]
        return {'kind': kind, 'rule': f'{kind}-block-match', 'block_match': True,
                'ambiguous': False, 'candidates': info['candidates'],
                'points': cands[kind].points, 'bbox': info['candidates'][kind]['bbox'],
                'block': block}
    if len(matched) == 2:
        # The supervisor's rule: both matched, keep f32, but say it was ambiguous.
        kind = 'f32'
        return {'kind': kind, 'rule': 'f32-block-match-ambiguous', 'block_match': True,
                'ambiguous': True, 'candidates': info['candidates'],
                'points': cands[kind].points, 'bbox': info['candidates'][kind]['bbox'],
                'block': block}
    sane = [kind for kind, cand in cands.items()
            if cand.finite and cand.lo is not None and cand.diag is not None
            and not cand.all_zero
            and POSITION_SANITY_LO <= cand.diag <= POSITION_SANITY_HI]
    if len(sane) == 1:
        kind = sane[0]
        return {'kind': kind, 'rule': f'{kind}-sanity', 'block_match': False,
                'ambiguous': False, 'candidates': info['candidates'],
                'points': cands[kind].points, 'bbox': info['candidates'][kind]['bbox'],
                'block': block}
    if len(sane) == 2:
        rule = 'skipped-ambiguous-sanity'
    else:
        rule = 'skipped-no-candidate'
    return {'kind': None, 'rule': rule, 'block_match': False, 'ambiguous': True,
            'candidates': info['candidates'], 'points': None, 'bbox': None,
            'block': block}


def any_block_match(mod: ModInfo, cand: PosCand) -> bool:
    if not cand.finite or cand.lo is None:
        return False
    return any(bbox_matches_block(cand.lo, cand.hi, lo, hi) for lo, hi in mod.blocks)


# --------------------------------------------------------------------------------------
# UV decode / selection
# --------------------------------------------------------------------------------------

def uv_value(data: bytes, offset: int, kind: str):
    if kind == 'f16':
        return struct.unpack_from('<2e', data, offset)
    if kind == 's16':
        u, v = struct.unpack_from('<2h', data, offset)
        return u / 65536.0, v / 65536.0
    if kind == 'u16':
        u, v = struct.unpack_from('<2H', data, offset)
        return u / 65536.0, v / 65536.0
    if kind == 'f32':
        return struct.unpack_from('<2f', data, offset)
    raise PackError(f'unknown UV reading {kind!r}')


def uv_looks_like_packed_colour(uvs: list[tuple[float, float]]) -> bool:
    """True for the u16/65536 reading of 4*u8 vertex colour.

    A colour read that way pairs (R,G) into u and (B,A) into v: A is ~0xFF on opaque meshes,
    so v collapses against 1.0 while u still spans most of [0,1].  That signature scores
    perfectly on 'in range AND distinct', which is how it beat the real UV in v46.
    """
    vs = [v for _u, v in uvs]
    us = [u for u, _v in uvs]
    v_span = max(vs) - min(vs)
    u_span = max(us) - min(us)
    return min(vs) > 0.70 and v_span < 0.25 and u_span > 0.5
def uv_coherence(points: list[tuple[float, float, float]],
                 uvs: list[tuple[float, float]]) -> float:
    """How far |delta uv| tracks |delta position| over sampled vertex pairs, in [-1, 1].

    A real UV parameterises the surface, so two vertices far apart in 3D are far apart in UV
    and neighbours stay close; a vertex colour, a weight quad or a half-float read over someone
    else's bytes carries no such relation and scores near zero.  Deterministic: fixed-stride
    pairs, no random sampling.  Fewer than 4 vertices, or a degenerate spread, scores 0 (a
    candidate with no measurable structure cannot beat one that has some).
    """
    n = len(points)
    if n < 4 or len(uvs) != n:
        return 0.0
    step = max(1, n // 40)
    idx = list(range(0, n, step))[:40]
    dx: list[float] = []
    du: list[float] = []
    for a in range(len(idx)):
        for b in range(a + 1, len(idx)):
            i, j = idx[a], idx[b]
            dpx = points[i][0] - points[j][0]
            dpy = points[i][1] - points[j][1]
            dpz = points[i][2] - points[j][2]
            duv = math.hypot(uvs[i][0] - uvs[j][0], uvs[i][1] - uvs[j][1])
            dx.append(math.sqrt(dpx * dpx + dpy * dpy + dpz * dpz))
            du.append(duv)
    m = len(dx)
    if m < 3:
        return 0.0
    mx = sum(dx) / m
    mu = sum(du) / m
    vx = sum((x - mx) ** 2 for x in dx)
    vu = sum((x - mu) ** 2 for x in du)
    if vx <= 0.0 or vu <= 0.0:
        return 0.0
    cov = sum((dx[k] - mx) * (du[k] - mu) for k in range(m))
    return cov / math.sqrt(vx * vu)


def scan_uv(data: bytes, prim: Prim, position_kind: str,
            points: list[tuple[float, float, float]]):
    """Return (best candidate, every valid candidate, overlapping offsets skipped).

    v47 rule, replacing `0.7*in_range + 0.3*distinct`: in-range-ness is a property of atlases,
    not of UVs (a tiled ground UV is negative on one side and past 1 on the other), so it used
    to select the vertex colour and any half-float bytes that merely LOOKED small.  A reading
    is now VALID when it is finite, inside +/-UV_SANITY_HI on both components, distinct enough
    to be a mapping (>= half the vertices carry a different pair) and not the packed-colour
    signature above.  Among the valid ones the preference is by reading kind (f16 first, the
    format this container uses) and then by the lowest offset, because a stride-24 stage
    vertex carries its diffuse UV at +16 and a second set at +20 -- first-UV-wins is the
    convention, and the offset is logged per mesh so a wrong pick is visible on the device.
    """
    pos_size = 12 if position_kind == 'f32' else 6
    skipped_overlap = 0
    valid: list[dict] = []
    for offset in range(4, prim.stride - 8 + 1, 4):
        if offset < pos_size:
            skipped_overlap += 1
            continue
        for kind in UV_READINGS:
            uvs = []
            try:
                for k in range(prim.vertex_count):
                    u, v = uv_value(data, prim.base + k * prim.stride + offset, kind)
                    uvs.append((u, v))
            except struct.error as exc:
                raise PackError(f'primitive {prim.index}: UV read {kind}@{offset} '
                                f'failed: {exc}') from exc
            if not all(math.isfinite(u) and math.isfinite(v) for u, v in uvs):
                continue
            if max(max(abs(u), abs(v)) for u, v in uvs) > UV_SANITY_HI:
                continue
            # Only "not a mapping at all" is rejected: a repeated wall or fence prim reuses
            # its four UV corners across hundreds of vertices (m24a01d prims 34..37 have 5
            # distinct pairs over 133 vertices, max |uv| = 3.0 -- unmistakably a tiled UV), so
            # a distinctness RATIO throws away real UVs.  A ratio floor of 0.5 cost 8 prims.
            pairs = {(round(u, 4), round(v, 4)) for u, v in uvs}
            if len(pairs) < 2:
                continue
            distinct = len(pairs) / prim.vertex_count
            if uv_looks_like_packed_colour(uvs):
                continue
            in_range = sum(1 for u, v in uvs if 0.0 <= u <= 1.0 and 0.0 <= v <= 1.0)
            valid.append({
                'offset': offset,
                'reading': kind,
                'coherence': uv_coherence(points, uvs),
                'score': distinct,
                'in_range': in_range / prim.vertex_count,
                'distinct': distinct,
                'uvs': uvs,
            })
    if not valid:
        return None, [], skipped_overlap
    # Coherence first: it is the only test that asks the right question -- does this stream
    # move with the surface.  The reading kind only breaks ties (f16 is what this container
    # uses), because a rank-first order let a stray f16 over colour bytes beat the real UV.
    valid.sort(key=lambda c: (-c['coherence'], UV_KIND_RANK[c['reading']], c['offset']))
    return (valid[0], valid, skipped_overlap) if valid else (None, [], skipped_overlap)


def derived_uv(point, center, extent) -> tuple[float, float]:
    """Spherical mapping in normalized model-bbox space (never raw world units)."""
    dx = (point[0] - center[0]) / extent
    dy = (point[1] - center[1]) / extent
    dz = (point[2] - center[2]) / extent
    radius = math.sqrt(dx * dx + dy * dy + dz * dz)
    if radius <= 1e-12:
        return 0.5, 0.5
    u = math.atan2(dz, dx) / (2.0 * math.pi) + 0.5
    v = math.asin(max(-1.0, min(1.0, dy / radius))) / math.pi + 0.5
    return min(1.0, max(0.0, u)), min(1.0, max(0.0, v))


# --------------------------------------------------------------------------------------
# triangle strips
# --------------------------------------------------------------------------------------

def triangulate(data: bytes, mod: ModInfo, prim: Prim) -> dict:
    ibuf = mod.sections[4]
    raw = struct.unpack_from(f'<{prim.face_count}H', data, ibuf + prim.face_start * 2)
    triangles: list[tuple[int, int, int]] = []
    degenerate = 0
    out_of_range = 0
    strips = 0
    run: list[int] = []

    def flush(segment: list[int]) -> None:
        nonlocal degenerate, out_of_range, strips
        if len(segment) < 3:
            return
        strips += 1
        for i in range(len(segment) - 2):
            a = segment[i] - prim.vertex_start
            b = segment[i + 1] - prim.vertex_start
            c = segment[i + 2] - prim.vertex_start
            tri = (a, b, c) if i % 2 == 0 else (a, c, b)
            if a in (b, c) or b == c:
                degenerate += 1
            elif not (0 <= a < prim.vertex_count and 0 <= b < prim.vertex_count
                      and 0 <= c < prim.vertex_count):
                out_of_range += 1
            else:
                triangles.append(tri)

    for value in raw:
        if value == 0xFFFF:
            flush(run)
            run = []
        else:
            run.append(value)
    flush(run)
    return {'triangles': triangles, 'degenerate': degenerate,
            'out_of_range': out_of_range, 'strips': strips}


def prim_triangle_count(data: bytes, mod: ModInfo, prim: Prim) -> int:
    """How many triangles a primitive really contributes, without keeping them.

    Same run splitting, winding and filtering as triangulate() above (which is the rule the
    blob is built with), only the triangle itself is not stored: the texture plan ranks
    sheets by this number, so it has to be the number the pack actually draws, not
    face_count/3.
    """
    ibuf = mod.sections[4]
    raw = struct.unpack_from(f'<{prim.face_count}H', data, ibuf + prim.face_start * 2)
    total = 0
    run: list[int] = []

    def flush(segment: list[int]) -> None:
        nonlocal total
        if len(segment) < 3:
            return
        for i in range(len(segment) - 2):
            a = segment[i] - prim.vertex_start
            b = segment[i + 1] - prim.vertex_start
            c = segment[i + 2] - prim.vertex_start
            if a in (b, c) or b == c:
                continue
            if not (0 <= a < prim.vertex_count and 0 <= b < prim.vertex_count
                    and 0 <= c < prim.vertex_count):
                continue
            total += 1

    for value in raw:
        if value == 0xFFFF:
            flush(run)
            run = []
        else:
            run.append(value)
    flush(run)
    return total


# --------------------------------------------------------------------------------------
# mesh build
# --------------------------------------------------------------------------------------

@dataclass
class MeshBuild:
    name: str
    arc_path: str
    member: str
    member_size: int
    texture_index: int
    prims: list[Prim]
    verts: list[tuple[float, float, float, float, float, float]]
    indices: list[int]
    triangles: int
    model: list[float]
    bbox: dict
    model_bbox: dict
    manifest: dict
    skipped: int
    centre: list[float] = field(default_factory=lambda: [0.0, 0.0, 0.0])
    vertex_offset: int = 0
    index_offset: int = 0
    prim_base: dict[int, int] = field(default_factory=dict)  # prim index -> first blob row


def place_actor_in_map(actor: MeshBuild, stages: list[MeshBuild], stage_model: list[float],
                       stage_model_bbox: dict, height: float) -> None:
    """Compose the scene: the actor stands on the stage's ground, at the stage's centre.

    The two MODs have unrelated raw units (the monster is ~45 units tall, the stage spans
    ~118,000), so the actor is scaled and moved instead of shrinking the stage around it.
    `bbox` is raw-space, `model_bbox` is what the GPU sees; both are kept in step so the
    manifest and the header self-check stay honest.  v42 probes the ground over EVERY stage
    chunk (they share one model matrix), not just the one mesh v41 packed.
    """
    lo = actor.bbox['min']
    hi = actor.bbox['max']
    raw_h = hi[1] - lo[1]
    if not math.isfinite(raw_h) or raw_h <= 0.0:
        raise PackError(f'{actor.name}: cannot place an actor whose raw height is {raw_h}')
    centre = [(lo[k] + hi[k]) * 0.5 for k in range(3)]
    scale = height / raw_h
    stage_lo = stage_model_bbox['min']
    stage_hi = stage_model_bbox['max']
    translate = [(stage_lo[k] + stage_hi[k]) * 0.5 for k in range(3)]
    # Ground under the actor, not the stage's global minimum: the middle of a whole area is
    # usually a hill, and standing the actor on the lowest vertex of the chunk buries it.
    # The stage vertices within GROUND_PROBE of the centre decide, highest wins.
    ground = stage_lo[1]
    probed = 0
    for stage in stages:
        for v in stage.verts:
            mx = stage_model[0] * v[0] + stage_model[1] * v[1] + stage_model[2] * v[2] + stage_model[3]
            my = stage_model[4] * v[0] + stage_model[5] * v[1] + stage_model[6] * v[2] + stage_model[7]
            mz = stage_model[8] * v[0] + stage_model[9] * v[1] + stage_model[10] * v[2] + stage_model[11]
            if abs(mx - translate[0]) <= GROUND_PROBE and abs(mz - translate[2]) <= GROUND_PROBE:
                probed += 1
                ground = max(ground, my)
    translate[1] = ground + height * 0.5
    model = [
        scale, 0.0, 0.0, translate[0] - centre[0] * scale,
        0.0, scale, 0.0, translate[1] - centre[1] * scale,
        0.0, 0.0, scale, translate[2] - centre[2] * scale,
        0.0, 0.0, 0.0, 1.0,
    ]
    model_lo = [lo[k] * scale + model[4 * k + 3] for k in range(3)]
    model_hi = [hi[k] * scale + model[4 * k + 3] for k in range(3)]
    actor.model = model
    actor.model_bbox = bbox_dict(model_lo, model_hi)
    actor.centre = [(model_lo[k] + model_hi[k]) * 0.5 for k in range(3)]
    actor.manifest['model'] = model
    actor.manifest['model_bbox'] = actor.model_bbox
    actor.manifest['placement'] = {
        'rule': 'actor scaled to ACTOR_HEIGHT, stood on the highest stage vertex near the centre',
        'height': height,
        'scale': scale,
        'translate': translate,
        'ground_y': ground,
        'ground_probe_vertices': probed,
        'ground_probe_radius': GROUND_PROBE,
    }


def primitive_texture(binding, member: str, prim: Prim) -> int | None:
    """The MRL texture index a primitive samples: prim -> material -> sheet.

    `materialBits` bits 12..23 are the material index (v42 already used that field), and the
    MRL material record for that name carries the sheet index.  None means the material has
    no sheet (Scene_Material) or the chunk has no MRL record for it."""
    per_material = binding.material_texture.get(member) if binding is not None else None
    if not per_material:
        return None
    material = (prim.material_bits >> 12) & 0xFFF
    if material >= len(per_material):
        return None
    return per_material[material]


def stage_texture_plan(binding, mods: list[tuple[int, str, bytes]],
                       tex_by_member: dict[str, TexInfo],
                       reserve_bytes: int = 0) -> dict:
    """Which sheets the pack can carry, and the remap for the ones it cannot.

    A texture index is per chunk (each MOD ships its own MRL), so every weight here is keyed
    by (member, index) and never by a bare index.  The plan returns

      kept        one KEY per kept sheet, in pack slot order (slot 0 is the monster)
      remap       key -> kept key, for EVERY referenced key (kept ones map to themselves)
      dropped     one record per sheet that did not fit, with the rule that cut it

    Rules (v45): one pack slot per MEMBER, not per key -- ki00 is sheet 0 in one MOD and
    sheet 8 in another and must not take two slots.  Sky* sheets first, then by referenced
    triangle count.  A cut needs a reason: more than STAGE_TEXTURE_MAX stage sheets, or the
    sheets would push the blob past PACK_MAX_BYTES (`reserve_bytes` is the monster sheet
    plus the merged geometry the same blob has to hold).  A sheet that is cut is remapped
    to the most-referenced kept sheet of its own class (sky / not sky) and named in
    `dropped`; it is never silently replaced and no colour is ever adjusted here.
    """
    refs: dict[tuple[str, int], int] = {}
    groups: dict[tuple[str, int], int] = {}
    for index, name, data in mods:
        try:
            mod = parse_mod(data, name, index)
        except PackError:
            continue
        for prim in mod.prims:
            tex = primitive_texture(binding, name, prim)
            if tex is None:
                continue
            key = (name, tex)
            triangles = prim_triangle_count(data, mod, prim)
            refs[key] = refs.get(key, 0) + triangles
            groups[key] = groups.get(key, 0) + 1
    if not refs:
        raise PackError('stage: the MRL binding names no sheet for any primitive')

    def leaf_of(member: str) -> str:
        return member.split('\\')[-1]

    def is_sky(member: str) -> bool:
        return SKY_SHEET_KEY in leaf_of(member).lower()

    member_tris: dict[str, int] = {}
    member_prims: dict[str, int] = {}
    member_keys: dict[str, list[tuple[str, int]]] = {}
    for key, tris in refs.items():
        member = binding.texture_of.get(key, '')
        member_tris[member] = member_tris.get(member, 0) + tris
        member_prims[member] = member_prims.get(member, 0) + groups[key]
        member_keys.setdefault(member, []).append(key)

    ordered = sorted(member_tris,
                     key=lambda m: (not is_sky(m), -member_tris[m], m))
    budget = PACK_MAX_BYTES - reserve_bytes
    kept: list[str] = []
    dropped: list[dict] = []
    used_bytes = 0
    for member in ordered:
        info = tex_by_member.get(member)
        record = {'member': member, 'name': leaf_of(member),
                  'sky': is_sky(member),
                  'referenced_triangles': member_tris[member],
                  'referenced_prims': member_prims[member],
                  'keys': [f'{k[0]}|{k[1]}' for k in sorted(member_keys[member])]}
        if info is None:
            dropped.append(dict(record, reason=(
                'the arc holds no TEX member with a self-consistent header for this '
                'sheet (see texture_self_check)')
            ))
            continue
        record.update({'level0_bytes': info.byte_count,
                       'format': info.format_name,
                       'width': info.width, 'height': info.height})
        cost = align_up(info.byte_count, TEXTURE_ALIGN) + TEXTURE_ALIGN
        if len(kept) >= STAGE_TEXTURE_MAX:
            dropped.append(dict(record, reason=(
                f'more than {STAGE_TEXTURE_MAX} stage sheets: the renderer has '
                f'{STAGE_TEXTURE_MAX + 1} texture slots including the monster')))
            continue
        if used_bytes + cost > budget:
            dropped.append(dict(record, reason=(
                f'the sheets would pass the {PACK_MAX_BYTES} B pack budget '
                f'({budget} B left for sheets after the geometry and the monster)')))
            continue
        used_bytes += cost
        kept.append(member)

    dominant_sky = next((m for m in kept if is_sky(m)), kept[0])
    dominant_other = next((m for m in kept if not is_sky(m)), kept[0])
    representative = {member: min(member_keys[member]) for member in kept}
    remap: dict[tuple[str, int], tuple[str, int]] = {}
    for key in refs:
        member = binding.texture_of.get(key, '')
        if member in representative:
            remap[key] = representative[member]
        else:
            remap[key] = representative[dominant_sky if is_sky(member)
                                       else dominant_other]
    sky_kept = [representative[m] for m in kept if is_sky(m)]
    return {'kept': [representative[m] for m in kept],
            'kept_members': kept,
            'member_keys': member_keys,
            'member_tris': member_tris,
            'dropped': dropped,
            'remap': remap,
            'refs': refs,
            'bytes': used_bytes,
            'budget': budget,
            'reserve_bytes': reserve_bytes,
            'slots': STAGE_TEXTURE_MAX + 1,
            'sky_kept': sky_kept,
            'sky_dropped': [d for d in dropped if d.get('sky')],
            'textures_truncated': len(dropped),
            'remap_rule': ('a cut sheet samples the most-referenced kept sheet of its own '
                           'class (sky* vs the rest), never a silently substituted one')}


def build_stage_meshes(arc_path: Path, members: list[tuple[int, str, bytes]],
                       limit: int = STAGE_MERGE_MAX,
                       binding=None, plan: dict | None = None,
                       tex_index_of: dict[tuple[str, int], int] | None = None):
    """One mesh per MOD member of the stage arc, heaviest member first (v42).

    `members` comes from pick_mod_members, so the order is already heaviest-first: the cap
    (STAGE_MERGE_MAX merged geometry bytes, STAGE_MOD_COUNT_MAX meshes) therefore truncates
    the SMALLEST chunks first, which is the "keep the biggest volumes" rule.  A member whose
    primitives all fail to decode is dropped and named, never merged as an empty mesh.

    Each mesh keeps its own vertices; pack_blob lays their vertex_offset/index_offset out in
    this order, so "merged" means one pack, N chunks, one shared model matrix -- not one
    welded vertex buffer (82,702 merged vertices do not fit the u16 indices a mesh has).
    """
    stages: list[MeshBuild] = []
    kept: list[dict] = []
    dropped: list[dict] = []
    geometry_bytes = 0
    for index, name, data in members:
        try:
            mod = parse_mod(data, name, index)
        except PackError as exc:
            dropped.append({'member': name, 'bytes': len(data),
                            'reason': f'rejected: {exc}'})
            continue
        # v44: one mesh per (MOD, sheet).  Without a binding every prim lands in one group,
        # which is exactly the v43 behaviour, so the grouping degrades instead of failing.
        groups: dict[tuple[str, int], list[Prim]] = {}
        for prim in mod.prims:
            tex = primitive_texture(binding, name, prim)
            key = (name, 0 if tex is None else tex)
            if plan is not None:
                key = plan['remap'].get(key, key)
            groups.setdefault(key, []).append(prim)
        for group_key in sorted(groups, key=lambda k: k[1]):
            prims = groups[group_key]
            tex_index = group_key[1]
            label = name.split('\\')[-1]
            if len(groups) > 1:
                label = f'{label}-t{tex_index}'
            try:
                mesh = build_mesh(label, arc_path, mod, data,
                                  (tex_index_of or {}).get(group_key, 1), 0.0, prims)
            except PackError as exc:
                dropped.append({'member': name, 'texture_index': tex_index,
                                'bytes': len(data), 'reason': f'rejected: {exc}'})
                continue
            stage_tex = mesh
            if len(stages) >= STAGE_MOD_COUNT_MAX:
                dropped.append({'member': name, 'texture_index': tex_index,
                                'bytes': len(data),
                                'verts': len(stage_tex.verts), 'tris': stage_tex.triangles,
                                'reason': f'more than {STAGE_MOD_COUNT_MAX} meshes'})
                continue
            geom = len(stage_tex.verts) * VERTEX_STRIDE_OUT + len(stage_tex.indices) * 2
            if geometry_bytes + geom > limit:
                dropped.append({'member': name, 'texture_index': tex_index,
                                'bytes': len(data), 'geometry_bytes': geom,
                                'verts': len(stage_tex.verts), 'tris': stage_tex.triangles,
                                'reason': f'merged geometry would pass the {limit} B cap'})
                continue
            geometry_bytes += geom
            stages.append(stage_tex)
            kept.append({'member': name, 'source_entry_index': index,
                         'member_bytes': len(data), 'prim_count': len(prims),
                         'verts': len(stage_tex.verts), 'indices': len(stage_tex.indices),
                         'tris': stage_tex.triangles, 'texture_index': stage_tex.texture_index,
                         'geometry_bytes': geom, 'bbox': stage_tex.bbox})
    if not stages:
        raise PackError(f'{arc_path}: every MOD member was dropped; nothing to merge')
    return stages, kept, dropped, geometry_bytes


def stage_shared_model(stages: list[MeshBuild]) -> tuple[list[float], dict]:
    """One model matrix for every stage chunk, built from the UNION bbox (v42).

    build_mesh normalizes a mesh to MODEL_WIDTH around its OWN centre.  Applying that to each
    chunk would drop every chunk on the origin and stack them into one blob.  The merge only
    means something if the chunks keep their original relative coordinates, so they get the
    union's scale/centre instead.  The real per-chunk placement matrices of an MHGU terrain
    are NOT decoded; this is the same-arc segments laid out on their raw coordinates.
    """
    lo = [math.inf] * 3
    hi = [-math.inf] * 3
    for mesh in stages:
        for k in range(3):
            lo[k] = min(lo[k], mesh.bbox['min'][k])
            hi[k] = max(hi[k], mesh.bbox['max'][k])
    if not all(math.isfinite(v) for v in lo + hi):
        raise PackError('stage: the union bbox is not finite')
    centre = [(lo[k] + hi[k]) * 0.5 for k in range(3)]
    extent = max(hi[k] - lo[k] for k in range(3))
    if not math.isfinite(extent) or extent <= 0.0:
        raise PackError('stage: the union bbox has zero/non-finite extent')
    scale = MODEL_WIDTH / extent
    model = [
        scale, 0.0, 0.0, -centre[0] * scale,
        0.0, scale, 0.0, -centre[1] * scale,
        0.0, 0.0, scale, -centre[2] * scale,
        0.0, 0.0, 0.0, 1.0,
    ]
    union_lo = [lo[k] * scale + model[4 * k + 3] for k in range(3)]
    union_hi = [hi[k] * scale + model[4 * k + 3] for k in range(3)]
    for mesh in stages:
        mlo = [mesh.bbox['min'][k] * scale + model[4 * k + 3] for k in range(3)]
        mhi = [mesh.bbox['max'][k] * scale + model[4 * k + 3] for k in range(3)]
        mesh.model = model
        mesh.model_bbox = bbox_dict(mlo, mhi)
        mesh.centre = [(mlo[k] + mhi[k]) * 0.5 for k in range(3)]
        mesh.manifest['model'] = model
        mesh.manifest['model_bbox'] = mesh.model_bbox
        mesh.manifest['centre'] = mesh.centre
    return model, bbox_dict(union_lo, union_hi)


def apply_model_planar_uv(mesh: MeshBuild, model: list[float], tiles: int) -> None:
    """Replace a stage mesh's UVs with the v43 model-planar tiling.

    u = (x_model + 1) * tiles, v = (z_model + 1) * tiles, where x_model/z_model are the
    coordinates the GPU actually draws (model is the shared stage transform: scale on the
    diagonal, translation in column 3).  The stage spans 2 units on its longest side, so
    (x_model + 1) and (z_model + 1) run 0..2 and the sheet repeats `tiles` times per unit
    -- 8 repeats across the 2 units -- instead of one copy stretched over the whole chunk.
    v comes from z because the ground sheet is a floor texture.  This does NOT make the
    stage texture match the geometry: MHGU binds one sheet per material and that binding is
    unsolved here (see the header comment and docs/textures.md).
    """
    sx, tx = model[0], model[3]
    sz, tz = model[10], model[11]
    if not (sx != 0.0) or not (sz != 0.0):
        raise PackError(f'{mesh.name}: degenerate stage model scale, no model-planar UV')
    mesh.verts = [(v[0], v[1], v[2], v[3],
                   (sx * v[0] + tx + 1.0) * tiles,
                   (sz * v[2] + tz + 1.0) * tiles) for v in mesh.verts]
    mesh.manifest['uv']['rule'] = (f'model-planar: u=(x_model+1)*{tiles}, '
                                   f'v=(z_model+1)*{tiles}')
    mesh.manifest['uv']['tiles'] = tiles


def stage_uv_rule(stages: list[MeshBuild], model: list[float]) -> dict:
    """Keep the decoded per-prim UVs; rewrite model-planar only when most prims have none.

    v43/v44 rewrote EVERY stage vertex to `u=(x_model+1)*tiles, v=(z_model+1)*tiles`.  That
    was decided when one sheet covered all 74 prims and no mapping could be right; it stopped
    being right in v44, when the MRL binding gave each prim its own sheet -- and it threw the
    decoded UVs away to do it.  `scan_uv` finds a real u16 UV stream on 62 of the 74 stage
    prims (12 fall back to the derived spherical mapping), and a sheet that is bound to its
    own material is only drawn correctly with the UVs the asset ships.  So the rule is now
    one branch on the measured share: keep the asset UVs while most prims have them, and fall
    back to uniform model-planar tiling only when the decoded share collapses below half.
    Both branches are logged by the caller with their counts.
    """
    derived = sum(mesh.manifest['uv']['sources'].get('derived', 0) for mesh in stages)
    prims = sum(sum(mesh.manifest['uv']['sources'].values()) for mesh in stages)
    readings = Counter()
    for mesh in stages:
        readings.update(mesh.manifest['uv']['readings'])
    share = (derived / prims) if prims else 0.0
    keep_asset = prims > 0 and share <= 0.5
    if keep_asset:
        for mesh in stages:
            mesh.manifest['uv']['rule'] = 'asset (decoded u16/s16 stream; derived where the '\
                                          'scan found none)'
            mesh.manifest['uv']['tiles'] = 0
        rule, tiles = 'asset', 0
        note = (f'{prims - derived}/{prims} stage prims keep the UV stream the MOD ships '
                f'({derived} use the derived fallback); nothing is rewritten')
    else:
        for mesh in stages:
            apply_model_planar_uv(mesh, model, STAGE_UV_MODEL_TILES)
        rule, tiles = 'model-planar', STAGE_UV_MODEL_TILES
        note = (f'only {prims - derived}/{prims} prims have a decoded UV, so every stage '
                f'vertex is model-planar with {STAGE_UV_MODEL_TILES} tiles per model unit')
    return {'derived': derived, 'prims': prims, 'share': share, 'readings': dict(readings),
            'rule': rule, 'tiles': tiles,
            'binding': 'decoded from the MRL (tools/mhxx/mrl_bind.py): one sheet per '
                       'material, crc32 name hash + the parameter-block sheet index',
            'note': note}


def uv_format_key(prim: Prim, position_kind: str) -> tuple[int, str]:
    """The vertex-format identity a UV location is shared within."""
    return (prim.stride, position_kind)


def uv_pick_by_format(prim_list: list[Prim], choice_of: dict,
                      uv_candidates: dict[int, list[dict]]) -> dict:
    """Per (stride, position kind): the candidate with the best MEDIAN coherence.

    Median, not sum: one big prim with a plausible stream must not outvote the rest of the
    format, and a format whose prims agree on one offset should get that offset.
    """
    groups: dict = {}
    for prim in prim_list:
        choice = choice_of.get(prim.index)
        if choice is None or choice['kind'] is None:
            continue
        per = groups.setdefault(uv_format_key(prim, choice['kind']), {})
        for cand in uv_candidates.get(prim.index, []):
            per.setdefault((cand['reading'], cand['offset']), []).append(cand['coherence'])
    picked: dict = {}
    for key, per in groups.items():
        best_key = None
        best_stat = None
        for (reading, offset), scores in per.items():
            ordered = sorted(scores)
            mid = len(ordered) // 2
            median = ordered[mid] if len(ordered) % 2 else (ordered[mid - 1] + ordered[mid]) / 2.0
            stat = (median, len(ordered))
            if best_stat is None or stat > best_stat:
                best_stat, best_key = stat, (reading, offset)
        if best_key is not None and best_stat is not None:
            picked[key] = {'reading': best_key[0], 'offset': best_key[1],
                           'median_coherence': best_stat[0], 'prims': best_stat[1]}
    return picked


def uv_format_choice(prim: Prim, position_kind: str, valid: list[dict],
                     uv_format_pick: dict) -> dict | None:
    """The group winner's candidate for this prim, else its own best (list is sorted)."""
    if not valid:
        return None
    want = uv_format_pick.get(uv_format_key(prim, position_kind))
    if want is None:
        return valid[0]
    for cand in valid:
        if cand['reading'] == want['reading'] and cand['offset'] == want['offset']:
            return cand
    return valid[0]


def build_mesh(name: str, arc_path: Path, mod: ModInfo, data: bytes,
               texture_index: int, x_offset: float,
               prims: list[Prim] | None = None) -> MeshBuild:
    """One MeshBuild.  `prims` restricts it to a subset of the MOD's primitives: v44 calls
    this once per (MOD, sheet) group so every mesh samples exactly one texture."""
    prim_list = list(mod.prims if prims is None else prims)
    if not prim_list:
        raise PackError(f'{name}: empty primitive list')
    choices = []
    for prim in prim_list:
        choices.append(choose_position(data, mod, prim))

    # One vertex FORMAT carries its UV at one place, so the choice is made per
    # (stride, position kind) group and only then applied prim by prim.  Deciding per prim left
    # 30 of the 74 stage prims on a weak runner-up (s16@12, median coherence 0.18) while 44 of
    # their own stride-24/f32 siblings used f16@16 at median 0.96 -- one sheet drawn through two
    # mappings, which is what reads as 'the texture does not match the model'.  A prim whose
    # group winner is not valid for it keeps its own best candidate.
    choice_of = {prim.index: choice for prim, choice in zip(prim_list, choices, strict=True)}
    uv_candidates: dict[int, list[dict]] = {}
    uv_skips: dict[int, int] = {}
    for scan_prim in prim_list:
        scan_choice = choice_of.get(scan_prim.index)
        if scan_choice is None or scan_choice['kind'] is None:
            continue
        _best, valid, skips = scan_uv(data, scan_prim, scan_choice['kind'],
                                      scan_choice['points'])
        uv_candidates[scan_prim.index] = valid
        uv_skips[scan_prim.index] = skips
    uv_format_pick = uv_pick_by_format(prim_list, choice_of, uv_candidates)
    included = [i for i, ch in enumerate(choices) if ch['kind'] is not None]
    skipped = [i for i, ch in enumerate(choices) if ch['kind'] is None]

    # Merged bbox over included primitives: this defines the derived-UV space and
    # the model matrix.
    lo = [math.inf] * 3
    hi = [-math.inf] * 3
    for i in included:
        for p in choices[i]['points']:
            for k in range(3):
                lo[k] = min(lo[k], p[k])
                hi[k] = max(hi[k], p[k])
    if not included:
        raise PackError(f'{name}: every primitive was skipped; refusing an empty mesh')
    center = [(lo[k] + hi[k]) * 0.5 for k in range(3)]
    extent = max(hi[k] - lo[k] for k in range(3))
    if not math.isfinite(extent) or extent <= 0.0:
        raise PackError(f'{name}: merged bbox has zero/non-finite extent')
    longest = extent
    scale = MODEL_WIDTH / longest
    model = [
        scale, 0.0, 0.0, -center[0] * scale + x_offset,
        0.0, scale, 0.0, -center[1] * scale,
        0.0, 0.0, scale, -center[2] * scale,
        0.0, 0.0, 0.0, 1.0,
    ]

    verts: list[tuple[float, float, float, float, float, float]] = []
    indices: list[int] = []
    prim_manifest = []
    prim_base: dict[int, int] = {}
    uv_reading_count = Counter()
    uv_source_count = Counter()
    uv_scores = []
    position_rules = Counter()
    total_triangles = 0
    total_degenerate = 0
    total_oob = 0

    for i, prim in enumerate(prim_list):
        choice = choices[i]
        position_rules[choice['rule']] += 1
        if choice['kind'] is None:
            prim_manifest.append({
                'index': prim.index,
                'vertex_count': prim.vertex_count,
                'stride': prim.stride,
                'vtype': prim.vtype,
                'vertex_start': prim.vertex_start,
                'vertex_buffer_offset': prim.vertex_buffer_offset,
                'face_start': prim.face_start,
                'face_count': prim.face_count,
                'position_rule': choice['rule'],
                'block_match': False,
                'position_candidates': choice['candidates'],
                'skipped': True,
                'uv_source': None,
                'triangle_count': 0,
            })
            continue

        points = choice['points']
        uv_all = uv_candidates.get(prim.index) or []
        uv_best = uv_format_choice(prim, choice['kind'], uv_all, uv_format_pick)
        overlap_skipped = uv_skips.get(prim.index, 0)
        if uv_best is not None:
            uv_source = 'asset'
            uvs = uv_best['uvs']
            uv_manifest = {
                'source': 'asset',
                'offset': uv_best['offset'],
                'reading': uv_best['reading'],
                'score': uv_best['score'],
                'coherence': uv_best['coherence'],
                'in_range': uv_best['in_range'],
                'distinct': uv_best['distinct'],
            }
            uv_reading_count[uv_best['reading']] += 1
        else:
            uv_source = 'derived'
            uvs = [derived_uv(p, center, extent) for p in points]
            uv_manifest = {
                'source': 'derived',
                'offset': None,
                'reading': None,
                'score': uv_best['score'] if uv_best is not None else None,
                'coherence': uv_best['coherence'] if uv_best is not None else None,
                'best_offset': uv_best['offset'] if uv_best is not None else None,
                'best_reading': uv_best['reading'] if uv_best is not None else None,
                'reason': ('no non-overlapping candidate' if uv_best is None
                           else 'best score below 0.9'),
            }
            uv_reading_count['derived'] += 1
        uv_source_count[uv_source] += 1
        if uv_best is not None:
            uv_scores.append(uv_best['score'])

        tri = triangulate(data, mod, prim)
        total_triangles += len(tri['triangles'])
        total_degenerate += tri['degenerate']
        total_oob += tri['out_of_range']
        base_vertex = len(verts)
        prim_base[prim.index] = base_vertex
        if base_vertex + prim.vertex_count > 0xFFFF:
            raise PackError(f'{name}: primitive {prim.index} pushes the mesh past the '
                            f'u16 index limit ({base_vertex + prim.vertex_count})')
        for k in range(prim.vertex_count):
            p = points[k]
            u, v = uvs[k]
            verts.append((p[0], p[1], p[2], 1.0, u, v))
        for a, b, c in tri['triangles']:
            indices.extend((base_vertex + a, base_vertex + b, base_vertex + c))
        prim_manifest.append({
            'index': prim.index,
            'vertex_count': prim.vertex_count,
            'stride': prim.stride,
            'vtype': prim.vtype,
            'vertex_start': prim.vertex_start,
            'vertex_buffer_offset': prim.vertex_buffer_offset,
            'face_start': prim.face_start,
            'face_count': prim.face_count,
            'position_rule': choice['rule'],
            'block_match': choice['block_match'],
            'position_ambiguous': choice['ambiguous'],
            'position_bbox': choice['bbox'],
            'position_candidates': choice['candidates'],
            'uv_source': uv_manifest['source'],
            'uv': uv_manifest,
            'uv_overlap_offsets_skipped': overlap_skipped,
            'triangle_count': len(tri['triangles']),
            'degenerate_dropped': tri['degenerate'],
            'out_of_range_dropped': tri['out_of_range'],
            'strips': tri['strips'],
            'skipped': False,
        })

    if len(verts) > 0xFFFF:
        raise PackError(f'{name}: {len(verts)} vertices do not fit u16 indices')

    # bbox of exactly the vertices that go into the blob
    vlo = [min(v[k] for v in verts) for k in range(3)]
    vhi = [max(v[k] for v in verts) for k in range(3)]
    model_lo = [(vlo[k] - center[k]) * scale + (x_offset if k == 0 else 0.0)
                for k in range(3)]
    model_hi = [(vhi[k] - center[k]) * scale + (x_offset if k == 0 else 0.0)
                for k in range(3)]

    manifest = {
        'name': name,
        'source_arc': str(arc_path),
        'source_member': mod.member,
        'source_entry_index': mod.entry_index,
        'source_member_bytes': mod.size,
        'prim_count': len(prim_list),
        'prims_used': len(included),
        'skipped_prims': skipped,
        'skipped_count': len(skipped),
        'vertex_count': len(verts),
        'triangle_count': total_triangles,
        'index_count': len(indices),
        'positions': {
            'rules': dict(position_rules),
            'block_rule': ('per-prim 144-byte transform blocks' if len(mod.blocks) == mod.prim_count
                           else f'{len(mod.blocks)} transform blocks for {mod.prim_count} prims: no per-prim block mapping'),
        },
        'uv': {
            'sources': dict(uv_source_count),
            'readings': dict(uv_reading_count),
            'score_range': [min(uv_scores), max(uv_scores)] if uv_scores else None,
            'threshold': UV_SCORE_THRESHOLD,
            'overlap_rule': 'offset+4 must not intersect [0, position_size)',
        },
        'degenerate_triangles_dropped': total_degenerate,
        'out_of_range_triangles_dropped': total_oob,
        'bbox': bbox_dict(vlo, vhi),
        'model': model,
        'model_bbox': bbox_dict(model_lo, model_hi),
        'prims': prim_manifest,
    }
    return MeshBuild(name, str(arc_path), mod.member, mod.size, texture_index,
                     prim_list, verts, indices, total_triangles, model,
                     manifest['bbox'], manifest['model_bbox'], manifest,
                     len(skipped), prim_base=prim_base)


# --------------------------------------------------------------------------------------
# skin tables (node tree + per-vertex weights, from tools/mhxx/mod_skin.py)
# --------------------------------------------------------------------------------------

def _decode_skin(raw_mod: bytes) -> dict:
    """tools/mhxx/mod_skin.py's decode_skin() -- the reader the skin JSON came from."""
    reader = importlib.import_module('mod_skin')
    return reader.decode_skin(raw_mod)


@dataclass
class SkinTables:
    source: str
    sha256: str
    node_count: int
    parents: list[int]
    depths: list[int]
    pivots: list[tuple[float, float, float]]
    rows: bytearray             # node_count_vertices * 8: 4 x u8 node row + 4 x u8 bridge
    skinned: int
    fit: dict
    checks: dict
    joint_ids: list[int]
    entries: list[dict]
    # v49: the raw rest chain (rest_translation_world per node, chain units) and the raw
    # mesh0 bbox.  Shipped so the device can build the fitted variant at runtime instead of
    # the host baking one guess -- see gs_pivots_build in gxm_scene.c.
    chain: list[tuple[float, float, float]]
    mesh_bbox: tuple[tuple[float, float, float], tuple[float, float, float]]
    # v53: original f32 weights, one four-slot row per mesh0 vertex; the pack never derives
    # or fills a weight.  asset + derived + unknown == the vertex count.
    weights_f32: list[float]
    asset_vertices: int
    derived_vertices: int
    unknown_vertices: int
    weight_layouts: dict
    weight_stats: dict


def load_skin_tables(path: Path, monster: MeshBuild, mod: ModInfo,
                     raw_mod: bytes | None = None) -> SkinTables:
    """Read the verified skin JSON and turn it into the flat tables the C header carries.

    Facts this function enforces instead of assuming:
      * the per-vertex ids in the JSON are DIRECT node rows (0..55), not block rows;
        no blocks[id].nodeId permutation is applied anywhere;
      * the JSON's per-prim vertex ranges restart per prim (they equal prim.vertexStart),
        while the pack blob is one concatenated row per mesh vertex -- the row of a
        vertex is monster.prim_base[prim] + k, never the JSON vertex_start alone;
      * weights_f32 is required.  A JSON from the old 4u8-only decoder is refused, so a
        partial table cannot be passed off as an asset weight table.

    v43: when `raw_mod` is given, the JSON is re-decoded straight out of the MOD with
    tools/mhxx/mod_skin.py's decode_skin() and the two must agree (nodes, blocks, prims and
    every per-vertex 4+4 weight row).  The packer itself derives no weights: asset rows
    come from the file, and the renderer's derived mode is a separate runtime choice.
    """
    try:
        raw = path.read_bytes()
        data = json.loads(raw)
    except (OSError, ValueError) as exc:
        raise PackError(f'{path}: cannot read the skin JSON: {exc}') from exc

    joints = data.get('joints')
    blocks = data.get('blocks')
    node_count = data.get('nodeCount')
    if not isinstance(joints, list) or not isinstance(blocks, list):
        raise PackError(f'{path}: joints/blocks are missing')
    if node_count != len(joints):
        raise PackError(f'{path}: nodeCount {node_count} != {len(joints)} joints')
    if node_count <= 0 or node_count > 255:
        raise PackError(f'{path}: node count {node_count} does not fit u8')
    if any(not isinstance(b, dict) or 'nodeId' not in b for b in blocks):
        raise PackError(f'{path}: block table lacks nodeId fields')

    if raw_mod is not None:
        decoded = _decode_skin(raw_mod)
        if decoded['nodeCount'] != node_count:
            raise PackError(f'{path}: decode_skin says {decoded["nodeCount"]} nodes, the JSON '
                            f'{node_count}')
        for key in ('blocks', 'prims', 'skin'):
            if decoded.get(key) != data.get(key):
                raise PackError(f'{path}: decode_skin(mod) differs from the JSON in {key!r} '
                                '-- the pivots must come from the same skin data the pack '
                                'ships')

    parents: list[int] = []
    for i, joint in enumerate(joints):
        parent = joint.get('parent')
        if parent is None:
            parent = NODE_PARENT_ROOT
        if not isinstance(parent, int) or (parent != NODE_PARENT_ROOT
                                            and not 0 <= parent < node_count):
            raise PackError(f'{path}: joint {i} parent {parent!r} is not an index '
                            f'in 0..{node_count - 1} (or null for the root)')
        if parent != NODE_PARENT_ROOT and parent >= i:
            raise PackError(f'{path}: joint {i} parent {parent} is not an earlier index; '
                            f'the pack needs parents before children')
        parents.append(parent)
    roots = sum(1 for p in parents if p == NODE_PARENT_ROOT)
    if roots != 1:
        raise PackError(f'{path}: {roots} roots, expected exactly 1')
    depths: list[int] = []
    for i in range(node_count):
        depth = 0
        p = parents[i]
        while p != NODE_PARENT_ROOT:
            depth += 1
            p = parents[p]
            if depth > 16:
                raise PackError(f'{path}: node {i} parent chain does not terminate')
        depths.append(depth)
    if any(j.get('depth') != depths[i] for i, j in enumerate(joints)):
        raise PackError(f'{path}: joint depth fields disagree with the parent array')

    # v43 pivots: the centroid of each node's DOMINANT-weight vertices in raw mesh0 space.
    # v39..v42 fitted the node table's rest_translation_world cloud onto the mesh bbox and
    # then mirrored x; that cloud has nothing to do with where the vertices this node moves
    # actually are, so the skeleton sat nowhere near the body (and mesh0's raw bbox starts at
    # [0,0,0], so any rotation about the raw origin threw it out of the model entirely).  A
    # node that owns vertices now sits on the mean of exactly those vertices; a node that
    # owns none inherits the nearest ancestor that does, and only a node with no owning
    # ancestor at all falls back to the mesh bbox centre.  The table the renderer moves and
    # the table these pivots are computed from are the SAME bytes: `rows` below.
    mlo = monster.bbox['min']
    mhi = monster.bbox['max']
    skin_bbox = data.get('meshBbox')
    if isinstance(skin_bbox, dict):
        for k in range(3):
            for a, b in ((skin_bbox.get('min', [None] * 3)[k], mlo[k]),
                         (skin_bbox.get('max', [None] * 3)[k], mhi[k])):
                if a is None or abs(a - b) > 1e-6 * max(1.0, abs(a), abs(b)):
                    raise PackError(f'{path}: skin meshBbox differs from the pack mesh0 '
                                    f'bbox on axis {k} ({a} vs {b})')
    points = [j.get('rest_translation_world') for j in joints]
    if any(not isinstance(p, list) or len(p) != 3 for p in points):
        raise PackError(f'{path}: rest_translation_world missing from a joint')
    rows = bytearray(len(monster.verts) * SKIN_STRIDE_OUT)
    weights_f32 = [0.0] * (len(monster.verts) * 4)
    covered: set[int] = set()
    entry_manifest = []
    layouts: dict[str, dict] = {}
    outside_group = 0
    outside_examples: list[dict] = []
    max_sum_residual = 0.0
    min_weight = 1.0
    max_weight = 0.0
    positive_slots = zero_slots = 0
    prims_by_index = {prim.index: prim for prim in mod.prims}
    for entry in data.get('skin', []):
        prim_index = entry.get('prim')
        prim = prims_by_index.get(prim_index)
        base = monster.prim_base.get(prim_index)
        if prim is None or base is None:
            raise PackError(f'{path}: skinned prim {prim_index} is not a decoded mesh prim')
        count = entry.get('count')
        if count != prim.vertex_count:
            raise PackError(f'{path}: prim {prim_index} skin count {count} != '
                            f'vertexCount {prim.vertex_count}')
        if entry.get('stride') != prim.stride or entry.get('vtype') != prim.vtype:
            raise PackError(f'{path}: prim {prim_index} skin stride/vtype '
                            f'{entry.get("stride")}/{entry.get("vtype")} != '
                            f'{prim.stride}/{prim.vtype}')
        if entry.get('vertex_start') != prim.vertex_start:
            raise PackError(f'{path}: prim {prim_index} skin vertex_start '
                            f'{entry.get("vertex_start")} != {prim.vertex_start}')
        if entry.get('fvf') != prim.u20:
            raise PackError(f'{path}: prim {prim_index} skin FVF {entry.get("fvf")!r} != '
                            f'prim +0x14 {prim.u20:#010x}')
        indices = entry.get('indices')
        weights = entry.get('weights')
        f32_rows = entry.get('weights_f32')
        if not isinstance(indices, list) or not isinstance(weights, list) or \
                len(indices) != count or len(weights) != count:
            raise PackError(f'{path}: prim {prim_index} skin arrays do not hold {count} rows')
        if not isinstance(f32_rows, list) or len(f32_rows) != count:
            raise PackError(f'{path}: prim {prim_index} lacks weights_f32; regenerate the JSON '
                            'with the FVF asset decoder in tools/mhxx/mod_skin.py')
        group = set(entry.get('blockIds') or [])
        family = str(entry.get('family') or 'unknown')
        prim_outside = 0
        for k in range(count):
            row = base + k
            if row in covered:
                raise PackError(f'{path}: vertex row {row} is covered twice')
            covered.add(row)
            ids = indices[k]
            bridge = weights[k]
            fw = f32_rows[k]
            if not isinstance(ids, list) or not isinstance(bridge, list) or \
                    len(ids) != 4 or len(bridge) != 4:
                raise PackError(f'{path}: prim {prim_index} vertex {k} is not 4+4 slots')
            if not isinstance(fw, list) or len(fw) != 4 or \
                    any(not isinstance(x, (int, float)) for x in fw):
                raise PackError(f'{path}: prim {prim_index} vertex {k} weights_f32 is not '
                                'four numbers')
            if any(not math.isfinite(x) for x in fw):
                raise PackError(f'{path}: prim {prim_index} vertex {k} has a non-finite '
                                f'weight {fw}')
            if any(x < -SKIN_WEIGHT_NEG_TOL for x in fw):
                raise PackError(f'{path}: prim {prim_index} vertex {k} weight below '
                                f'-{SKIN_WEIGHT_NEG_TOL:g}: {fw}')
            total = sum(fw)
            if abs(total - 1.0) > SKIN_WEIGHT_SUM_TOL:
                raise PackError(f'{path}: prim {prim_index} vertex {k} float weight sum '
                                f'{total!r} outside 1 +/- {SKIN_WEIGHT_SUM_TOL:g}')
            if sum(bridge) != SKIN_WEIGHT_SUM:
                raise PackError(f'{path}: prim {prim_index} vertex {k} legacy bridge sums '
                                f'{sum(bridge)}, expected {SKIN_WEIGHT_SUM}')
            max_sum_residual = max(max_sum_residual, abs(total - 1.0))
            min_weight = min(min_weight, min(fw))
            max_weight = max(max_weight, max(fw))
            zero_slots += sum(1 for x in fw if x == 0.0)
            for j in range(4):
                value = float(fw[j])
                if value == 0.0:
                    continue
                node = ids[j]
                if not isinstance(node, int) or not 0 <= node < node_count:
                    raise PackError(f'{path}: prim {prim_index} vertex {k} names node '
                                    f'{node!r}, outside 0..{node_count - 1}')
                if not isinstance(bridge[j], int) or not 0 <= bridge[j] <= SKIN_WEIGHT_SUM:
                    raise PackError(f'{path}: prim {prim_index} vertex {k} bridge weight '
                                    f'{bridge[j]!r} is not 0..{SKIN_WEIGHT_SUM}')
                if value > 0.0:
                    positive_slots += 1
                    if node not in group:
                        outside_group += 1
                        prim_outside += 1
                        if len(outside_examples) < 8:
                            outside_examples.append({'prim': prim_index, 'vertex': k,
                                                     'slot': j, 'node': node})
                rows[row * SKIN_STRIDE_OUT + j] = node
                rows[row * SKIN_STRIDE_OUT + 4 + j] = bridge[j]
                weights_f32[row * 4 + j] = value
        stats = layouts.setdefault(family, {
            'prims': 0, 'vertices': 0, 'fvfs': [], 'positive_slots': 0,
            'outside_block_group': 0})
        stats['prims'] += 1
        stats['vertices'] += count
        stats['positive_slots'] += sum(1 for row in f32_rows for x in row if x > 0.0)
        stats['outside_block_group'] += prim_outside
        if entry.get('fvf') not in stats['fvfs']:
            stats['fvfs'].append(entry.get('fvf'))
            stats['fvfs'].sort()
        entry_manifest.append({'prim': prim_index, 'row_start': base, 'count': count,
                               'fvf': entry.get('fvf'), 'family': family,
                               'blocks_in_group': len(group),
                               'positive_slots_outside_block_group': prim_outside})

    skinned = sum(1 for i in range(len(monster.verts))
                  if any(weights_f32[i * 4 + j] != 0.0 for j in range(4)))
    if skinned != len(covered):
        raise PackError(f'{path}: {skinned} rows carry weight, {len(covered)} rows were '
                        'filled; a covered row has no weight')
    unknown_vertices = len(monster.verts) - len(covered)
    if unknown_vertices or skinned != len(monster.verts):
        raise PackError(f'{path}: asset weights cover {skinned}/{len(monster.verts)} mesh0 '
                        f'vertices ({unknown_vertices} unknown); refusing a partial asset '
                        'table instead of shipping a silent derived fallback (the runtime '
                        'SELECT derived path remains a separate choice)')
    weight_stats = {
        'source': 'asset',
        'sum_tolerance': SKIN_WEIGHT_SUM_TOL,
        'negative_tolerance': SKIN_WEIGHT_NEG_TOL,
        'max_sum_residual': max_sum_residual,
        'min_weight': min_weight,
        'max_weight': max_weight,
        'positive_slots': positive_slots,
        'zero_slots': zero_slots,
        'positive_slots_outside_block_group': outside_group,
        'outside_block_group_examples': outside_examples,
    }

    # ---- v43 pivots: centroid of each node's dominant-weight vertices ----------------
    # `rows` is the packed table itself, and monster.verts is the mesh0 vertex block the
    # renderer will upload, so the pivots are computed from the exact coordinates they have
    # to sit among -- no second decode, no fit, no mirror.
    sums: dict[int, list[float]] = {}
    counts: dict[int, int] = {}
    for index, vert in enumerate(monster.verts):
        fw = weights_f32[index * 4:(index + 1) * 4]
        best_weight = 0.0
        best_node = None
        for j in range(4):
            weight = fw[j]
            if weight > best_weight:
                best_weight = weight
                best_node = rows[index * SKIN_STRIDE_OUT + j]
        if best_node is None:
            continue
        acc = sums.setdefault(best_node, [0.0, 0.0, 0.0])
        for k in range(3):
            acc[k] += vert[k]
        counts[best_node] = counts.get(best_node, 0) + 1
    centroids: dict[int, tuple[float, float, float]] = {}
    for node, acc in sums.items():
        n = float(counts[node])
        centroids[node] = (acc[0] / n, acc[1] / n, acc[2] / n)

    bbox_centre: tuple[float, float, float] = ((mlo[0] + mhi[0]) * 0.5,
                                               (mlo[1] + mhi[1]) * 0.5,
                                               (mlo[2] + mhi[2]) * 0.5)
    pivots: list[tuple[float, float, float]] = []
    direct_nodes: list[int] = []
    ancestor_nodes: list[tuple[int, int]] = []
    bbox_nodes: list[int] = []
    for i in range(node_count):
        if i in centroids:
            pivots.append(centroids[i])
            direct_nodes.append(i)
            continue
        source = None
        p = parents[i]
        while p != NODE_PARENT_ROOT:
            if p in centroids:
                source = p
                break
            p = parents[p]
        if source is not None:
            pivots.append(centroids[source])
            ancestor_nodes.append((i, source))
        else:
            pivots.append(bbox_centre)
            bbox_nodes.append(i)

    # Self-check: 168 components, every one inside the raw mesh0 bbox.
    inside = 0
    inside_components = 0
    for i, pivot in enumerate(pivots):
        if not finite3(pivot):
            raise PackError(f'{path}: pivot {i} is not finite: {pivot}')
        ok = True
        for k in range(3):
            if mlo[k] - 1e-6 <= pivot[k] <= mhi[k] + 1e-6:
                inside_components += 1
            else:
                ok = False
        inside += int(ok)
    if inside != node_count:
        raise PackError(f'{path}: only {inside}/{node_count} pivots are inside the mesh raw '
                        f'bbox {bbox_dict(mlo, mhi)}; the weighted-vertex centroids must all '
                        'be in it')

    fit = {
        'kind': 'weighted-vertex-centroids',
        'method': ('per node: the mean raw mesh0 position of the vertices whose LARGEST weight '
                   'slot names that node (the dominant weight); nodes without any such vertex '
                   'take the position of the nearest ancestor that has one; a node with no such '
                   'ancestor falls back to the mesh raw bbox centre'),
        'target_bbox': bbox_dict(mlo, mhi),
        'pivot_space': 'raw mesh0 space, before scene_pack_meshes[0].model',
        'rule': 'pivots from weighted vertices (dominant node per vertex, mean position)',
        'source': 'scene_pack_skin_f32 (this function\'s `weights_f32`)',
        'direct_nodes': direct_nodes,
        'from_ancestor_nodes': ancestor_nodes,
        'bbox_center_nodes': bbox_nodes,
        'counts': {'direct': len(direct_nodes),
                   'from_ancestor': len(ancestor_nodes),
                   'bbox_center': len(bbox_nodes)},
        'inside_mesh_bbox': f'{inside}/{node_count}',
        'note': ('the -chain*128/S node->mesh mapping is still not solved, but the pivots no '
                 'longer come from that cloud: they are the vertices the node really owns, so '
                 'all of them land inside the mesh bbox.  The motion is procedural, not the '
                 'asset animation.'),
    }
    direct_node_rows_valid = all(
        any(weights_f32[row * 4 + j] != 0.0 for j in range(4))
        and all(rows[row * SKIN_STRIDE_OUT + j] < node_count
                for j in range(4) if weights_f32[row * 4 + j] != 0.0)
        for row in range(len(monster.verts)))
    bridge_sums_255 = all(
        sum(rows[row * SKIN_STRIDE_OUT + 4:row * SKIN_STRIDE_OUT + 8]) == SKIN_WEIGHT_SUM
        for row in range(len(monster.verts)))
    checks = {
        'rows_equal_mesh0_vertex_count': len(rows) == SKIN_STRIDE_OUT * len(monster.verts),
        'f32_rows_equal_mesh0_vertex_count': len(weights_f32) == 4 * len(monster.verts),
        'float_weight_sums_unit_tolerance': max_sum_residual <= SKIN_WEIGHT_SUM_TOL,
        'float_weights_finite_and_non_negative': min_weight >= -SKIN_WEIGHT_NEG_TOL,
        'direct_node_rows_valid': direct_node_rows_valid,
        'legacy_bridge_sums_255': bridge_sums_255,
        'positive_slots_outside_block_group': outside_group,
        'asset_vertices': skinned,
        'derived_vertices': 0,
        'unknown_vertices': unknown_vertices,
        'parents_before_children': all(p == NODE_PARENT_ROOT or p < i
                                       for i, p in enumerate(parents)),
        'single_root': roots == 1,
        'pivots_inside_mesh_bbox': inside == node_count,
        'pivots_inside_mesh_bbox_components': inside_components,
        'pivots_inside_mesh_bbox_components_total': node_count * 3,
        'direct_nodes': len(direct_nodes),
        'from_ancestor_nodes': len(ancestor_nodes),
        'bbox_center_nodes': len(bbox_nodes),
    }
    chain = [(float(p[0]), float(p[1]), float(p[2])) for p in points]
    return SkinTables(str(path), sha256(raw), node_count, parents, depths, pivots, rows,
                      skinned, fit, checks, [j.get('id') for j in joints],
                      entry_manifest, chain,
                      ((float(mlo[0]), float(mlo[1]), float(mlo[2])),
                       (float(mhi[0]), float(mhi[1]), float(mhi[2]))),
                      weights_f32, skinned, 0, unknown_vertices, layouts, weight_stats)

def check_skin_tables(skin: SkinTables, vertex_count: int) -> tuple[list[str], dict]:
    """Re-read the finished tables the way the C side will and report every mismatch."""
    errors = []
    stats = {'rows': 0, 'skinned': 0, 'asset_vertices': 0, 'derived_vertices': 0,
             'unknown_vertices': 0, 'float_weight_sums_unit': True,
             'float_weights_finite': True, 'float_weights_non_negative': True,
             'nonzero_nodes_in_range': True, 'bridge_sums_255': True,
             'rows_equal_vertex_count': False, 'f32_rows_equal_vertex_count': False,
             'parents_ok': True, 'pivots_finite': True,
             'pivots_inside_mesh_bbox': True,
             'positive_slots_outside_block_group': 0}
    if len(skin.rows) != vertex_count * SKIN_STRIDE_OUT:
        errors.append(f'skin: {len(skin.rows)} bytes for {vertex_count} vertices, expected '
                      f'{vertex_count * SKIN_STRIDE_OUT}')
    else:
        stats['rows_equal_vertex_count'] = True
    stats['rows'] = len(skin.rows) // SKIN_STRIDE_OUT
    if len(skin.weights_f32) != vertex_count * 4:
        errors.append(f'skin: f32 table holds {len(skin.weights_f32)} floats for '
                      f'{vertex_count} vertices, expected {vertex_count * 4}')
    else:
        stats['f32_rows_equal_vertex_count'] = True
    if len(skin.pivots) != skin.node_count:
        errors.append(f'skin: {len(skin.pivots)} pivots for {skin.node_count} nodes')
    if len(skin.parents) != skin.node_count:
        errors.append(f'skin: {len(skin.parents)} parents for {skin.node_count} nodes')
    for i in range(vertex_count):
        row = skin.rows[i * SKIN_STRIDE_OUT:(i + 1) * SKIN_STRIDE_OUT]
        fw = skin.weights_f32[i * 4:(i + 1) * 4]
        if len(fw) != 4:
            continue
        if any(not math.isfinite(x) for x in fw):
            stats['float_weights_finite'] = False
        if any(x < -SKIN_WEIGHT_NEG_TOL for x in fw):
            stats['float_weights_non_negative'] = False
        total = sum(fw)
        if abs(total - 1.0) > SKIN_WEIGHT_SUM_TOL:
            stats['float_weight_sums_unit'] = False
        if any(x != 0.0 for x in fw):
            stats['skinned'] += 1
            if any(row[j] >= skin.node_count for j, x in enumerate(fw) if x != 0.0):
                stats['nonzero_nodes_in_range'] = False
        if sum(row[4:8]) != SKIN_WEIGHT_SUM:
            stats['bridge_sums_255'] = False
    if stats['skinned'] != skin.skinned:
        errors.append(f'skin: {stats["skinned"]} weighted rows in the table, loader said '
                      f'{skin.skinned}')
    if not stats['float_weights_finite']:
        errors.append('skin: a float weight is not finite')
    if not stats['float_weights_non_negative']:
        errors.append('skin: a float weight is below the negative tolerance')
    if not stats['float_weight_sums_unit']:
        errors.append('skin: a float weight row does not sum to 1 within tolerance')
    if not stats['nonzero_nodes_in_range']:
        errors.append('skin: a non-zero float weight names a node outside 0..node_count-1')
    if not stats['bridge_sums_255']:
        errors.append('skin: a legacy u8 bridge row does not sum to 255')
    stats['asset_vertices'] = skin.asset_vertices
    stats['derived_vertices'] = skin.derived_vertices
    stats['unknown_vertices'] = skin.unknown_vertices
    if skin.unknown_vertices != 0:
        errors.append(f'skin: {skin.unknown_vertices} mesh0 vertices have no asset weight '
                      'table; the em071 asset path refuses a partial table')
    if skin.asset_vertices != vertex_count:
        errors.append(f'skin: asset weights cover {skin.asset_vertices}/{vertex_count} '
                      'mesh0 vertices; the em071 asset path requires all of them')
    stats['positive_slots_outside_block_group'] = skin.weight_stats.get(
        'positive_slots_outside_block_group', 0)
    if skin.asset_vertices + skin.derived_vertices + skin.unknown_vertices != vertex_count:
        errors.append(f'skin: asset {skin.asset_vertices} + derived {skin.derived_vertices} '
                      f'+ unknown {skin.unknown_vertices} != {vertex_count} vertices')
    for i, p in enumerate(skin.parents):
        if p != NODE_PARENT_ROOT and not 0 <= p < i:
            stats['parents_ok'] = False
    if not stats['parents_ok']:
        errors.append('skin: parent array is not ordered root-first')
    if not all(finite3(p) for p in skin.pivots):
        stats['pivots_finite'] = False
        errors.append('skin: a pivot is not finite')
    stats['pivots_inside_mesh_bbox'] = bool(skin.checks.get('pivots_inside_mesh_bbox'))
    stats['pivots_inside_mesh_bbox_text'] = skin.fit.get('inside_mesh_bbox', '?')
    stats['pivot_counts'] = dict(skin.fit.get('counts', {}))
    if not stats['pivots_inside_mesh_bbox']:
        errors.append(f'skin: pivots inside the mesh raw bbox: '
                      f'{stats["pivots_inside_mesh_bbox_text"]}, expected all of them')
    if sum(stats['pivot_counts'].values()) != skin.node_count:
        errors.append(f'skin: pivot sources {stats["pivot_counts"]} do not add up to '
                      f'{skin.node_count} nodes')
    return errors, stats


def parse_skin_header(text: str):
    """Read the skin tables back out of the generated C header text."""
    head = re.search(r'scene_pack_skin\[(\d+)\]\[8\] = \{(.*?)\n\};', text, re.DOTALL)
    if not head:
        raise PackError('generated header: scene_pack_skin initializer not found')
    rows_count = int(head.group(1))
    rows = bytearray()
    for match in re.finditer(r'\{([^}]*)\}', head.group(2)):
        values = [int(token.strip()) for token in match.group(1).split(',') if token.strip()]
        if len(values) != 8:
            raise PackError('generated header: a scene_pack_skin row is not 8 bytes')
        rows.extend(values)
    if len(rows) != rows_count * 8:
        raise PackError(f'generated header: scene_pack_skin holds {len(rows)} bytes, '
                        f'{rows_count} rows say {rows_count * 8}')
    f32 = re.search(r'scene_pack_skin_f32\[(\d+)\]\[4\] = \{(.*?)\n\};', text, re.DOTALL)
    if not f32:
        raise PackError('generated header: scene_pack_skin_f32 initializer not found')
    f32_count = int(f32.group(1))
    f32_rows = []
    for match in re.finditer(r'\{([^}]*)\}', f32.group(2)):
        values = [float(token.strip().rstrip('f'))
                  for token in match.group(1).split(',') if token.strip()]
        if len(values) != 4:
            raise PackError('generated header: a scene_pack_skin_f32 row is not four floats')
        f32_rows.append(tuple(values))
    if len(f32_rows) != f32_count or f32_count != rows_count:
        raise PackError(f'generated header: scene_pack_skin_f32 has {len(f32_rows)} rows, '
                        f'array says {f32_count}, scene_pack_skin says {rows_count}')
    piv = re.search(r'scene_pack_pivots\[(\d+)\]\[3\] = \{(.*?)\n\};', text, re.DOTALL)
    if not piv:
        raise PackError('generated header: scene_pack_pivots initializer not found')
    piv_count = int(piv.group(1))
    pivots = []
    for match in re.finditer(r'\{([^}]*)\}', piv.group(2)):
        values = [float(token.strip().rstrip('f'))
                  for token in match.group(1).split(',') if token.strip()]
        if len(values) != 3:
            raise PackError('generated header: a scene_pack_pivots row is not xyz')
        pivots.append(tuple(values))
    par = re.search(r'scene_pack_node_parent\[(\d+)\] = \{(.*?)\};', text, re.DOTALL)
    if not par:
        raise PackError('generated header: scene_pack_node_parent initializer not found')
    parents = [int(token.strip()) for token in par.group(2).split(',') if token.strip()]
    scalars = {}
    for name in ('scene_pack_skin_vertices', 'scene_pack_node_count',
                 'scene_pack_skinned_vertices', 'scene_pack_pivot_direct',
                 'scene_pack_pivot_from_ancestor', 'scene_pack_pivot_bbox_center',
                 'scene_pack_weight_asset_vertices',
                 'scene_pack_weight_derived_vertices',
                 'scene_pack_weight_unknown_vertices'):
        match = re.search(name + r' = (\d+)u;', text)
        if not match:
            raise PackError(f'generated header: {name} not found')
        scalars[name] = int(match.group(1))
    return rows_count, rows, f32_count, f32_rows, piv_count, pivots, parents, scalars


# --------------------------------------------------------------------------------------
# blob / C header / manifest
# --------------------------------------------------------------------------------------

def pack_blob(meshes: list[MeshBuild], textures: list[TexInfo]) -> tuple[bytearray, list[int]]:
    blob = bytearray()

    def pad(align: int) -> None:
        target = align_up(len(blob), align)
        blob.extend(b'\0' * (target - len(blob)))

    for mesh in meshes:
        pad(BLOB_ALIGN)
        mesh.vertex_offset = len(blob)
        packed = bytearray()
        for x, y, z, w, u, v in mesh.verts:
            packed.extend(struct.pack('<6f', x, y, z, w, u, v))
        blob.extend(packed)
        pad(BLOB_ALIGN)
        mesh.index_offset = len(blob)
        blob.extend(struct.pack(f'<{len(mesh.indices)}H', *mesh.indices))
    texture_offsets = []
    for tex in textures:
        pad(TEXTURE_ALIGN)
        texture_offsets.append(len(blob))
        blob.extend(tex.level0)
    return blob, texture_offsets


def c_header(blob: bytearray, meshes: list[MeshBuild], textures: list[TexInfo],
             texture_offsets: list[int], skin: SkinTables, stage: dict) -> str:
    lines = [
        '/* generated by tools/mhxx/ubc_pack.py -- do not edit */',
        '#ifndef MHGU_SCENE_PACK_DATA_H',
        '#define MHGU_SCENE_PACK_DATA_H',
        '',
        '#include "gxm_scene.h"',
        '',
        (f'static const unsigned char scene_pack_blob[{len(blob)}] '
         '__attribute__((aligned(64))) = {'),
    ]
    for start in range(0, len(blob), 16):
        chunk = blob[start:start + 16]
        tail = ',' if start + 16 < len(blob) else ''
        lines.append('    ' + ', '.join(f'0x{byte:02x}' for byte in chunk) + tail)
    lines += [
        '};',
        f'static const unsigned int scene_pack_blob_bytes = {len(blob)}u;',
        '',
        f'static const GxmSceneMesh scene_pack_meshes[{len(meshes)}] = {{',
    ]
    for mesh in meshes:
        model = ', '.join(fmt_float(value) for value in mesh.model)
        centre = ', '.join(fmt_float(value) for value in mesh.centre)
        lines.append(f'    {{ {mesh.vertex_offset}u, {len(mesh.verts)}u, '
                     f'{mesh.index_offset}u, {len(mesh.indices)}u, '
                     f'{mesh.texture_index}u, 0u,')
        lines.append(f'      {{ {centre} }}, 0.0f,')
        lines.append(f'      {{ {model} }} }},')
    lines += [
        '};',
        f'static const unsigned int scene_pack_mesh_count = {len(meshes)}u;',
        '',
        f'static const GxmSceneTexture scene_pack_textures[{len(textures)}] = {{',
    ]
    for tex, offset in zip(textures, texture_offsets, strict=True):
        lines.append(f'    {{ {offset}u, {tex.byte_count}u, {tex.width}u, '
                     f'{tex.height}u, {tex.format_code}u, '
                     f'{(1 if tex.mask else 0)}u }},')
    lines += [
        '};',
        f'static const unsigned int scene_pack_texture_count = {len(textures)}u;',
        '',
        ('/* v45: the sheet name behind each slot, so the device log can print the same\n'
         '   table the packer does ([gxm-scene] tex%u %s %ux%u %s bytes=%u).  Leaf names\n'
         '   only: the MRL path is already in the manifest. */'),
        f'static const char *const scene_pack_texture_names[{len(textures)}] = {{',
    ]
    for tex in textures:
        lines.append(f'    "{tex.member.split(chr(92))[-1]}",')
    lines += [
        '};',
        f'static const unsigned int scene_pack_textures_truncated = {stage["textures_truncated"]}u;',
        '',
        ('/* v43 stage merge + UV diagnosis, logged once by the renderer so each device\n'
         '   symptom gets one line: local_mods = MOD members merged into meshes[1..],\n'
         '   local_truncated = members the merge cap dropped, uv_prims = the stage\n'
         '   primitives the ONE packed sheet has to cover (the material->texture binding is\n'
         '   unsolved), uv_derived = prims whose decoded UV fell back to the spherical one,\n'
         '   uv_tiles = the model-planar repeats per model unit (u=(x_model+1)*n,\n'
         '   v=(z_model+1)*n). */'),
        f'static const unsigned int scene_pack_stage_mods = {stage["mods"]}u;',
        f'static const unsigned int scene_pack_stage_truncated = {stage["truncated"]}u;',
        f'static const unsigned int scene_pack_stage_uv_derived = {stage["uv_derived"]}u;',
        f'static const unsigned int scene_pack_stage_uv_prims = {stage["uv_prims"]}u;',
        f'static const unsigned int scene_pack_stage_uv_tiles = {stage["uv_tiles"]}u;',
        f'static const unsigned int scene_pack_sky_texture = {stage["sky_texture"]}u;',
        f'static const unsigned int scene_pack_sky_prims = {stage["sky_prims"]}u;',
        f'static const unsigned int scene_pack_texture_bindings = {stage["bindings"]}u;',
        '',
        ('/* v43 pivots: weight-derived, not fitted.  One row per node, raw mesh0 space,\n'
         '   before scene_pack_meshes[0].model; the count scalars say how each row was\n'
         '   obtained (direct = centroid of the node\'s dominant-weight vertices,\n'
         '   from_ancestor = nearest ancestor that has one, bbox_center = mesh raw bbox\n'
         '   centre).  direct + from_ancestor + bbox_center == scene_pack_node_count and\n'
         '   every one of them is inside the mesh raw bbox. */'),
        f'static const unsigned int scene_pack_pivot_direct = {stage["pivot_direct"]}u;',
        (f'static const unsigned int scene_pack_pivot_from_ancestor = '
         f'{stage["pivot_from_ancestor"]}u;'),
        (f'static const unsigned int scene_pack_pivot_bbox_center = '
         f'{stage["pivot_bbox_center"]}u;'),
        '',
        ('/* v53 skin tables.  One row per scene_pack_meshes[0] vertex, in blob order.\n'
         '   scene_pack_skin keeps 4 x u8 DIRECT node rows + 4 x u8 BRIDGE weights for\n'
         '   older readers; zero bridge weights are never a source for the runtime.\n'
         '   scene_pack_skin_f32 is the asset path: 4 original float weights per row,\n'
         '   never a u8 round.  The motion on screen is procedural, not asset animation. */'),
        (f'static const unsigned char scene_pack_skin[{len(skin.rows) // SKIN_STRIDE_OUT}]'
         '[8] = {'),
    ]
    for row in range(len(skin.rows) // SKIN_STRIDE_OUT):
        values = skin.rows[row * SKIN_STRIDE_OUT:(row + 1) * SKIN_STRIDE_OUT]
        lines.append('    { ' + ', '.join(str(value) for value in values) + ' },')
    lines += [
        '};',
        (f'static const float scene_pack_skin_f32[{len(skin.weights_f32) // 4}]'
         '[4] = {'),
    ]
    for row in range(len(skin.weights_f32) // 4):
        values = skin.weights_f32[row * 4:(row + 1) * 4]
        lines.append('    { ' + ', '.join(fmt_weight_f32(value) for value in values) + ' },')
    lines += [
        '};',
        (f'static const unsigned int scene_pack_weight_asset_vertices = '
         f'{skin.asset_vertices}u;'),
        (f'static const unsigned int scene_pack_weight_derived_vertices = '
         f'{skin.derived_vertices}u;'),
        (f'static const unsigned int scene_pack_weight_unknown_vertices = '
         f'{skin.unknown_vertices}u;'),
        f'static const float scene_pack_pivots[{skin.node_count}][3] = {{',
    ]
    for pivot in skin.pivots:
        lines.append('    { ' + ', '.join(fmt_float(value) for value in pivot) + ' },')
    lines.append('};')
    parent_tokens = [str(value) for value in skin.parents]
    parent_lines = ['    ' + ', '.join(parent_tokens[start:start + 16]) + ','
                    for start in range(0, len(parent_tokens), 16)]
    if parent_lines:
        parent_lines[-1] = parent_lines[-1][:-1]
    lines.append(f'static const unsigned char scene_pack_node_parent[{skin.node_count}] = {{')
    lines += parent_lines
    lines += [
        '};',
        '',
        ('/* 1 where the node has its OWN weighted-vertex centroid, 0 where the row was\n'
         '   inherited from an ancestor (or taken from the bbox centre).  An inherited row\n'
         '   is a duplicate position, so a bone line drawn to it is a line to somewhere the\n'
         '   joint is not -- the renderer draws only the edges whose BOTH ends are 1. */'),
        f'static const unsigned char scene_pack_pivot_measured[{skin.node_count}] = {{',
    ]
    measured = [0] * skin.node_count
    for node in skin.fit['direct_nodes']:
        measured[node] = 1
    measured_tokens = [str(value) for value in measured]
    measured_lines = ['    ' + ', '.join(measured_tokens[start:start + 24]) + ','
                      for start in range(0, len(measured_tokens), 24)]
    if measured_lines:
        measured_lines[-1] = measured_lines[-1][:-1]
    lines += measured_lines
    lines += [
        '};',
        '',
        ('/* v49: the asset rest chain in its own units (rest_translation_world per node) and\n'
         '   the raw mesh0 bbox.  The node->mesh mapping is NOT solved, so the renderer can build\n'
         '   the bbox-fitted variant from these two tables at runtime and the device decides\n'
         '   which one is right -- see gs_pivots_build. */'),
        f'static const float scene_pack_chain[{skin.node_count}][3] = {{',
    ]
    for point in skin.chain:
        lines.append('    { ' + ', '.join(fmt_float(v) for v in point) + ' },')
    mlo, mhi = skin.mesh_bbox
    lines += [
        '};',
        'static const float scene_pack_mesh0_bbox[6] = {',
        '    ' + ', '.join(fmt_float(v) for v in (*mlo, *mhi)),
        '};',
        (f'static const unsigned int scene_pack_skin_vertices = '
         f'{len(skin.rows) // SKIN_STRIDE_OUT}u;'),
        f'static const unsigned int scene_pack_node_count = {skin.node_count}u;',
        f'static const unsigned int scene_pack_skinned_vertices = {skin.skinned}u;',
        '',
        '#endif /* MHGU_SCENE_PACK_DATA_H */',
        '',
    ]
    return '\n'.join(lines)


def parse_generated_header(text: str):
    """Read the scalars/tables back out of the generated C initializer text."""
    match = re.search(r'scene_pack_blob_bytes = (\d+)u;', text)
    if not match:
        raise PackError('generated header: scene_pack_blob_bytes not found')
    blob_bytes = int(match.group(1))
    mesh_block = re.search(r'scene_pack_meshes\[(\d+)\] = \{(.*?)\n\};',
                           text, re.DOTALL)
    if not mesh_block:
        raise PackError('generated header: scene_pack_meshes initializer not found')
    mesh_count = int(mesh_block.group(1))
    mesh_entries = []
    # The initializer is: six unsigned counts, the model-space centre, a pad float, then
    # the 16-float model matrix (the packer writes it on two lines, so allow whitespace).
    pattern = re.compile(
        r'\{\s*(\d+)u,\s*(\d+)u,\s*(\d+)u,\s*(\d+)u,\s*(\d+)u,\s*0u,\s*'
        r'\{([^}]*)\}\s*,\s*[0-9.ef+-]+,\s*'
        r'\{([^}]*)\}\s*\}', re.DOTALL)
    for match in pattern.finditer(mesh_block.group(2)):
        values = [int(match.group(i)) for i in range(1, 6)]
        centre = [float(token.strip().rstrip('f'))
                  for token in match.group(6).split(',') if token.strip()]
        model = [float(token.strip().rstrip('f'))
                 for token in match.group(7).split(',') if token.strip()]
        if len(centre) != 3 or len(model) != 16:
            raise PackError('generated header: mesh centre/model sizes are '
                            f'{len(centre)}/{len(model)}, expected 3/16')
        mesh_entries.append((Values(*values), model))
    if len(mesh_entries) != mesh_count:
        raise PackError(f'generated header: {len(mesh_entries)} mesh initializers, '
                        f'array says {mesh_count}')
    tex_block = re.search(r'scene_pack_textures\[(\d+)\] = \{(.*?)\n\};', text, re.DOTALL)
    if not tex_block:
        raise PackError('generated header: scene_pack_textures initializer not found')
    tex_count = int(tex_block.group(1))
    tex_entries = []
    # v47: six fields -- data_offset, byte_count, width, height, format, flags
    # (bit 0 = the sheet's alpha channel IS the image, see tex_is_alpha_mask).
    tex_pattern = re.compile(r'\{\s*(\d+)u,\s*(\d+)u,\s*(\d+)u,\s*(\d+)u,\s*(\d+)u,'
                             r'\s*(\d+)u\s*\}')
    for match in tex_pattern.finditer(tex_block.group(2)):
        tex_entries.append(tuple(int(match.group(i)) for i in range(1, 7)))
    if len(tex_entries) != tex_count:
        raise PackError(f'generated header: {len(tex_entries)} texture initializers, '
                        f'array says {tex_count}')
    return blob_bytes, mesh_entries, tex_entries


@dataclass
class Values:
    vertex_offset: int
    vertex_count: int
    index_offset: int
    index_count: int
    texture_index: int


# --------------------------------------------------------------------------------------
# checks
# --------------------------------------------------------------------------------------

def texture_self_check(info: TexInfo, offset: int, blob_bytes: int) -> dict:
    """Prove one packed sheet is format/byte self-consistent, or refuse to pack it.

    The device reported the ground sampling a blue wash (aot diagnostic-v43/v44).  Before any
    colour is discussed, the bytes have to agree with the header that describes them: the
    declared TEX format id, the BC block size it implies, the exact level-0 byte count
    (w/4 * h/4 * block bytes, integer arithmetic), the length of the level-0 slice that goes
    into the blob, the 4096-byte texture offset and the blob boundary.  Every node of that
    chain is checked here and a mismatch RAISES (exit 90), never a warning: a silently
    mislabelled sheet is exactly what turns into 'every rc was 0 and the picture is wrong'.

    Returns the record that goes into the manifest, so the check is auditable after the run.
    """
    errors: list[str] = []
    block = TEX_BLOCK_BYTES.get(info.format_name)
    if block is None:
        errors.append(f'{info.member}: format {info.format_name!r} is not BC1/BC3')
    if info.format_id not in TEX_FORMAT_BPP:
        errors.append(f'{info.member}: format id {info.format_id:#04x} is not '
                      f'{TEX_FORMAT_BC3:#04x}(BC3)/{TEX_FORMAT_BC1:#04x}(BC1)')
    elif info.format_id not in TEX_FORMAT_NAME or \
            TEX_FORMAT_NAME[info.format_id][0] != info.format_name or \
            TEX_FORMAT_NAME[info.format_id][1] != info.bpp:
        errors.append(f'{info.member}: format id {info.format_id:#04x} implies '
                      f'{TEX_FORMAT_NAME[info.format_id]} but the record says '
                      f'({info.format_name}, {info.bpp})')
    expected = None
    if block is not None:
        if info.width % 4 or info.height % 4:
            errors.append(f'{info.member}: {info.width}x{info.height} is not a multiple of '
                          f'the 4x4 BC block')
        else:
            expected = (info.width // 4) * (info.height // 4) * block
            if expected != info.byte_count:
                errors.append(f'{info.member}: byte_count {info.byte_count} != '
                              f'{info.width}x{info.height}x{info.bpp} = {expected}')
    if len(info.level0) != info.byte_count:
        errors.append(f'{info.member}: level0 slice is {len(info.level0)} B, '
                      f'byte_count says {info.byte_count}')
    if info.header_data_size < info.byte_count:
        errors.append(f'{info.member}: TEX payload {info.header_data_size} B is smaller '
                      f'than level 0 ({info.byte_count} B)')
    if offset % TEXTURE_ALIGN:
        errors.append(f'{info.member}: data_offset {offset} is not {TEXTURE_ALIGN}-aligned')
    if offset + info.byte_count > blob_bytes:
        errors.append(f'{info.member}: data_offset {offset} + {info.byte_count} B runs past '
                      f'the {blob_bytes} B blob')
    if errors:
        raise PackError('; '.join(errors))
    return {
        'member': info.member,
        'name': info.member.split('\\')[-1],
        'format_id': f'{info.format_id:#04x}',
        'format': info.format_name,
        'bpp': info.bpp,
        'block_bytes': block,
        'width': info.width,
        'height': info.height,
        'byte_count': info.byte_count,
        'expected_byte_count': expected,
        'level0_bytes': len(info.level0),
        'data_offset': offset,
        'data_offset_aligned': True,
        'header_data_size': info.header_data_size,
        'mip_levels': info.levels,
        'mask': bool(info.mask),
        'mask_evidence': info.mask_evidence,
        'ok': True,
    }


def check_blob(blob: bytes | bytearray, meshes: list[MeshBuild], textures: list[TexInfo],
               texture_offsets: list[int]) -> list[str]:
    errors = []
    for mesh in meshes:
        if mesh.vertex_offset % BLOB_ALIGN:
            errors.append(f'{mesh.name}: vertex_offset {mesh.vertex_offset} not 64-aligned')
        if mesh.index_offset % BLOB_ALIGN:
            errors.append(f'{mesh.name}: index_offset {mesh.index_offset} not 64-aligned')
        if mesh.vertex_offset + len(mesh.verts) * VERTEX_STRIDE_OUT > len(blob):
            errors.append(f'{mesh.name}: vertex block exceeds the blob')
        if mesh.index_offset + len(mesh.indices) * 2 > len(blob):
            errors.append(f'{mesh.name}: index block exceeds the blob')
        if len(mesh.indices) != 3 * mesh.triangles:
            errors.append(f'{mesh.name}: {len(mesh.indices)} indices for '
                          f'{mesh.triangles} triangles')
        for index in mesh.indices:
            if index >= len(mesh.verts):
                errors.append(f'{mesh.name}: index {index} >= vertex_count {len(mesh.verts)}')
                break
        for x, y, z, w, u, v in mesh.verts:
            if not all(math.isfinite(q) for q in (x, y, z, w, u, v)):
                errors.append(f'{mesh.name}: non-finite vertex component')
                break
        for value in mesh.model:
            if not math.isfinite(value):
                errors.append(f'{mesh.name}: non-finite model matrix entry')
                break
    for tex, offset in zip(textures, texture_offsets, strict=True):
        if offset % TEXTURE_ALIGN:
            errors.append(f'{tex.member}: data_offset {offset} not 4096-aligned')
        if offset + tex.byte_count > len(blob):
            errors.append(f'{tex.member}: texture block exceeds the blob')
        if len(tex.level0) != tex.byte_count:
            errors.append(f'{tex.member}: level0 is {len(tex.level0)} B, '
                          f'expected {tex.byte_count}')
    return errors


def reverse_parse(header_path: Path, pack_path: Path, meshes: list[MeshBuild],
                  textures: list[TexInfo], skin: SkinTables,
                  stage: dict | None = None) -> list[str]:
    """Parse the generated C header, then read pack.bin through its numbers."""
    text = header_path.read_text()
    blob_bytes, header_meshes, header_textures = parse_generated_header(text)
    blob = pack_path.read_bytes()
    errors = []
    if stage is not None:
        # v42 stage scalars: the numbers the renderer logs must be the packed ones.
        stage_scalars = {}
        for key in ('scene_pack_stage_mods', 'scene_pack_stage_truncated',
                    'scene_pack_stage_uv_derived', 'scene_pack_stage_uv_prims',
                    'scene_pack_stage_uv_tiles'):
            match = re.search(key + r' = (\d+)u;', text)
            if not match:
                errors.append(f'reverse: {key} not found in the generated header')
                continue
            stage_scalars[key] = int(match.group(1))
        if stage_scalars:
            if stage_scalars['scene_pack_stage_mods'] != len(meshes) - 1:
                errors.append(f'reverse: scene_pack_stage_mods '
                              f'{stage_scalars["scene_pack_stage_mods"]} != {len(meshes) - 1} '
                              f'stage meshes')
            if stage_scalars['scene_pack_stage_truncated'] != stage['truncated']:
                errors.append('reverse: scene_pack_stage_truncated differs from the merge')
            if stage_scalars['scene_pack_stage_uv_derived'] != stage['uv_derived'] \
                    or stage_scalars['scene_pack_stage_uv_prims'] != stage['uv_prims'] \
                    or stage_scalars['scene_pack_stage_uv_tiles'] != stage['uv_tiles']:
                errors.append('reverse: scene_pack_stage_uv_* differs from the UV rule')
    if len(blob) != blob_bytes:
        errors.append(f'reverse: pack.bin is {len(blob)} B, header says {blob_bytes}')
    for i, (values, model) in enumerate(header_meshes):
        name = meshes[i].name if i < len(meshes) else f'mesh{i}'
        if values.vertex_offset % BLOB_ALIGN:
            errors.append(f'reverse: {name} vertex_offset not 64-aligned')
        if values.index_offset % BLOB_ALIGN:
            errors.append(f'reverse: {name} index_offset not 64-aligned')
        vend = values.vertex_offset + values.vertex_count * VERTEX_STRIDE_OUT
        iend = values.index_offset + values.index_count * 2
        if vend > len(blob) or iend > len(blob):
            errors.append(f'reverse: {name} block outside pack.bin')
            continue
        for v in range(values.vertex_count):
            x, y, z, w, u, vv = struct.unpack_from(
                '<6f', blob, values.vertex_offset + v * VERTEX_STRIDE_OUT)
            if not all(math.isfinite(q) for q in (x, y, z, w, u, vv)):
                errors.append(f'reverse: {name} vertex {v} non-finite')
                break
            if w != 1.0:
                errors.append(f'reverse: {name} vertex {v} w={w}')
                break
        indices = struct.unpack_from(f'<{values.index_count}H', blob, values.index_offset)
        bad = [index for index in indices if index >= values.vertex_count]
        if bad:
            errors.append(f'reverse: {name} index {bad[0]} >= vertex_count '
                          f'{values.vertex_count}')
        if values.index_count != 3 * meshes[i].triangles:
            errors.append(f'reverse: {name} index_count {values.index_count} != '
                          f'3*{meshes[i].triangles}')
        if model != meshes[i].model and any(
                abs(a - b) > 1e-6 for a, b in zip(model, meshes[i].model, strict=True)):
            errors.append(f'reverse: {name} model matrix differs from manifest')
        if values.texture_index >= len(header_textures):
            errors.append(f'reverse: {name} texture_index out of range')
    for i, (offset, byte_count, width, height, fmt, flags) in enumerate(header_textures):
        tex = textures[i] if i < len(textures) else None
        if offset % TEXTURE_ALIGN:
            errors.append(f'reverse: texture{i} offset not 4096-aligned')
        if offset + byte_count > len(blob):
            errors.append(f'reverse: texture{i} block outside pack.bin')
            continue
        if tex is None:
            continue
        if (byte_count, width, height, fmt, flags) != (tex.byte_count, tex.width, tex.height,
                                                       tex.format_code, 1 if tex.mask else 0):
            errors.append(f'reverse: texture{i} header fields differ from the source')
        if blob[offset:offset + byte_count] != tex.level0:
            errors.append(f'reverse: texture{i} bytes differ from source level 0')
    # Skin tables: read the generated C arrays back and compare them with the JSON-derived
    # tables byte for byte.  This is the check that the header the C compiler sees really
    # carries the mapping the packer validated.
    try:
        rows_count, rows, f32_count, f32_rows, piv_count, pivots, parents, scalars = \
            parse_skin_header(text)
    except PackError as exc:
        errors.append(f'reverse: {exc}')
        return errors
    if rows_count != len(skin.rows) // SKIN_STRIDE_OUT:
        errors.append(f'reverse: scene_pack_skin has {rows_count} rows, expected '
                      f'{len(skin.rows) // SKIN_STRIDE_OUT}')
    if bytes(rows) != bytes(skin.rows):
        errors.append('reverse: scene_pack_skin bytes differ from the skin table')
    expected_f32 = len(skin.weights_f32) // 4
    if f32_count != expected_f32 or len(f32_rows) != expected_f32:
        errors.append(f'reverse: scene_pack_skin_f32 has {f32_count}/{len(f32_rows)} rows, '
                      f'expected {expected_f32}')
    else:
        for i, row in enumerate(f32_rows):
            want = skin.weights_f32[i * 4:(i + 1) * 4]
            if any(struct.pack('<f', a) != struct.pack('<f', b)
                   for a, b in zip(row, want, strict=True)):
                errors.append(f'reverse: scene_pack_skin_f32 row {i} differs')
                break
    if piv_count != skin.node_count or len(pivots) != skin.node_count:
        errors.append(f'reverse: scene_pack_pivots has {piv_count}/{len(pivots)} rows, '
                      f'expected {skin.node_count}')
    else:
        for i, (a, b) in enumerate(zip(pivots, skin.pivots, strict=True)):
            if any(abs(x - y) > 1e-6 * max(1.0, abs(y)) for x, y in zip(a, b, strict=True)):
                errors.append(f'reverse: scene_pack_pivots row {i} differs')
                break
    if parents != skin.parents:
        errors.append('reverse: scene_pack_node_parent differs from the node tree')
    expected_scalars = {
        'scene_pack_skin_vertices': len(skin.rows) // SKIN_STRIDE_OUT,
        'scene_pack_node_count': skin.node_count,
        'scene_pack_skinned_vertices': skin.skinned,
        'scene_pack_weight_asset_vertices': skin.asset_vertices,
        'scene_pack_weight_derived_vertices': skin.derived_vertices,
        'scene_pack_weight_unknown_vertices': skin.unknown_vertices,
        'scene_pack_pivot_direct': skin.fit['counts']['direct'],
        'scene_pack_pivot_from_ancestor': skin.fit['counts']['from_ancestor'],
        'scene_pack_pivot_bbox_center': skin.fit['counts']['bbox_center'],
    }
    for name, value in expected_scalars.items():
        if scalars.get(name) != value:
            errors.append(f'reverse: {name} is {scalars.get(name)}, expected {value}')
    if scalars.get('scene_pack_weight_asset_vertices', 0) + \
            scalars.get('scene_pack_weight_derived_vertices', 0) + \
            scalars.get('scene_pack_weight_unknown_vertices', 0) != \
            len(skin.weights_f32) // 4:
        errors.append('reverse: asset + derived + unknown do not add up to the vertex count')
    if sum(scalars.get(name, -1) for name in ('scene_pack_pivot_direct',
                                              'scene_pack_pivot_from_ancestor',
                                              'scene_pack_pivot_bbox_center')) != skin.node_count:
        errors.append('reverse: the pivot source counts do not add up to node_count')
    if meshes and len(skin.weights_f32) != 4 * len(meshes[0].verts):
        errors.append(f'reverse: {len(skin.weights_f32) // 4} f32 skin rows for mesh0 with '
                      f'{len(meshes[0].verts)} vertices')
    return errors


# --------------------------------------------------------------------------------------
# main
# --------------------------------------------------------------------------------------

def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=(__doc__ or '').splitlines()[0])
    parser.add_argument('--arc-root', type=Path, default=DEFAULT_ARC_ROOT)
    parser.add_argument('--out-dir', type=Path, default=DEFAULT_OUT_DIR)
    parser.add_argument('--header', type=Path, default=DEFAULT_HEADER)
    parser.add_argument('--skin', type=Path, default=DEFAULT_SKIN,
                        help='node tree + per-vertex skin JSON from tools/mhxx/mod_skin.py')
    parser.add_argument('--members-tsv', type=Path, default=DEFAULT_MEMBERS_TSV,
                        help='store inventory the stage chunk is ranked from')
    args = parser.parse_args(argv)

    arc_root = args.arc_root
    out_dir = args.out_dir
    header_path = args.header
    enemy_arc_path = arc_root / ENEMY_ARC

    try:
        # ---- members ---------------------------------------------------------------
        enemy_arc = Arc(enemy_arc_path)
        enemy_cache: dict[int, bytes] = {}
        enemy_mod_index, enemy_mod_name, enemy_mod_data = pick_mod(
            enemy_arc, enemy_cache, ENEMY_MOD, str(enemy_arc_path))
        enemy_tex, _ = pick_tex(enemy_arc, enemy_cache, ENEMY_TEX, False,
                                str(enemy_arc_path))

        enemy_mod = parse_mod(enemy_mod_data, enemy_mod_name, enemy_mod_index)

        # ---- the supervisor-requested monster transform-block verification --------
        enemy_block_note = {
            'blocks': len(enemy_mod.blocks),
            'prims': enemy_mod.prim_count,
            'per_prim_rule': len(enemy_mod.blocks) == enemy_mod.prim_count,
            's16_any_block_matches': 0,
            'f32_any_block_matches': 0,
        }
        if enemy_mod.blocks:
            for prim in enemy_mod.prims:
                s16 = read_positions(enemy_mod_data, prim, 's16')
                f32 = read_positions(enemy_mod_data, prim, 'f32')
                enemy_block_note['s16_any_block_matches'] += int(any_block_match(enemy_mod, s16))
                enemy_block_note['f32_any_block_matches'] += int(any_block_match(enemy_mod, f32))
            enemy_block_note['note'] = (
                f'{len(enemy_mod.blocks)} blocks for {enemy_mod.prim_count} prims; '
                'no per-prim bbox equals a block bbox for either reading, so the blocks '
                'are not per-prim transform bounds for this member')

        # ---- stage selection (v41) / stage merge (v42) -------------------------------
        # v39/v40 hard-coded one map.  v41 ranks every <arc>/stage/<id>/<chunk>.arc by its
        # largest single MOD and takes the heaviest one <= STAGE_MOD_MAX whose finished pack
        # still fits PACK_MAX_BYTES.  v42 keeps that ranking but merges EVERY MOD member of
        # the chosen arc (see build_stage_meshes); every rejected candidate is recorded with
        # its reason.
        candidates = stage_candidates(args.members_tsv)
        if all(row['arc'] != MAP_ARC for row in candidates):
            # the v39/v40 map stays the last resort when the inventory cannot rank it
            candidates.append({'arc': MAP_ARC, 'mod_bytes': 0,
                               'member': '(not ranked by the inventory)'})
        if not candidates:
            raise PackError(f'{args.members_tsv}: no stage chunk below {STAGE_MOD_MAX} B')
        print(f'stage candidates: {len(candidates)} (ranked by largest single MOD, '
              f'{STAGE_MOD_MAX} B cap, merge cap {STAGE_MERGE_MAX} B, '
              f'pack budget {PACK_MAX_BYTES} B)')

        # ---- meshes ----------------------------------------------------------------
        monster = build_mesh('em071_00', enemy_arc_path, enemy_mod, enemy_mod_data,
                             0, 0.0)
        chosen: dict | None = None
        stage_trials: list[dict] = []
        tex_index_of: dict[tuple[str, int], int] = {}
        plan: dict | None = None
        for candidate in candidates:
            arc_path = arc_root / candidate['arc']
            try:
                arc = Arc(arc_path)
                cache: dict[int, bytes] = {}
                members = pick_mod_members(arc, cache, str(arc_path))
                ground_tex, ground_tied = pick_tex(arc, cache, None, True, str(arc_path),
                                                   prefer=GROUND_NAME_KEY)
                sky_tex, sky_pool, sky_rule = pick_sky_tex(arc, cache, str(arc_path))
                # v44: the MRL names every material's sheet; mrl_bind decodes it and this
                # plan decides which of those sheets the pack can carry.
                try:
                    binding = _mrl_bind.load_stage(arc_path)
                except (_mrl_bind.MrlBindError, ArcError, OSError, struct.error):
                    binding = None
                by_member = tex_by_member(arc, cache)
                # v45: the sheet plan is budgeted against the whole pack -- the monster sheet
                # and the merged stage geometry are already reserved out of PACK_MAX_BYTES.
                reserve_bytes = (len(monster.verts) * VERTEX_STRIDE_OUT
                                 + len(monster.indices) * 2
                                 + align_up(enemy_tex.byte_count, TEXTURE_ALIGN)
                                 + TEXTURE_ALIGN)
                plan = stage_texture_plan(binding, members, by_member, reserve_bytes) \
                    if binding is not None and binding.bound else None
                stage_textures: list[TexInfo] = []
                tex_index_of: dict[tuple[str, int], int] = {}
                if plan is not None:
                    for pos, member in enumerate(plan['kept_members']):
                        info = by_member.get(member)
                        if info is None:
                            raise PackError(f'stage: {member} has no TEX')
                        stage_textures.append(info)
                        for key in plan['member_keys'][member]:
                            tex_index_of[key] = 1 + pos  # +1: the monster sheet is 0
                stage_meshes, stage_mods, stage_dropped, stage_bytes = build_stage_meshes(
                    arc_path, members, binding=binding, plan=plan, tex_index_of=tex_index_of)
                # One model matrix for the whole merge: the chunks keep their own raw
                # coordinates instead of each being recentred on the origin.
                stage_model, stage_model_bbox = stage_shared_model(stage_meshes)
                stage_uv = stage_uv_rule(stage_meshes, stage_model)
                # place_actor_in_map moves the SAME monster object on every trial; the
                # rejected candidates leave it placed on a map that is not drawn, and the
                # next trial re-places it from the monster's own raw bbox.
                place_actor_in_map(monster, stage_meshes, stage_model, stage_model_bbox,
                                   ACTOR_HEIGHT)
                # v43: no sky sheet in the pack at all -- the device draws a procedural
                # gradient instead (see gxm_scene.c), so a two-texture pack is the layout.
                trial_textures = ([enemy_tex] + stage_textures) if stage_textures \
                    else [enemy_tex, ground_tex]
                blob_bytes, _offsets = pack_blob([monster] + stage_meshes, trial_textures)
            except (PackError, ArcError, OSError, struct.error, ValueError) as exc:
                stage_trials.append({'arc': candidate['arc'], 'mod_bytes': candidate['mod_bytes'],
                                     'verdict': f'rejected: {exc}'})
                print(f'stage: {candidate["arc"]} rejected -- {exc}')
                continue
            trial = {
                'arc': candidate['arc'],
                'mod_members': len(members),
                'mods_merged': len(stage_meshes),
                'mods_truncated': len(stage_dropped),
                'stage_geometry_bytes': stage_bytes,
                'vertex_count': sum(len(mesh.verts) for mesh in stage_meshes),
                'triangle_count': sum(mesh.triangles for mesh in stage_meshes),
                'skipped_prims': sum(mesh.skipped for mesh in stage_meshes),
                'stage_uv': {key: stage_uv[key] for key in
                             ('derived', 'prims', 'share', 'rule', 'tiles')},
                'ground_texture': ground_tex.member,
                'sky_texture_rejected': sky_tex.member,
                'pack_bytes': len(blob_bytes),
            }
            if len(blob_bytes) > PACK_MAX_BYTES:
                trial['verdict'] = (f'rejected: pack {len(blob_bytes)} B over the '
                                    f'{PACK_MAX_BYTES} B budget')
                stage_trials.append(trial)
                print(f'stage: {candidate["arc"]} rejected -- pack {len(blob_bytes)} B is '
                      f'over {PACK_MAX_BYTES} B')
                continue
            trial['verdict'] = 'chosen'
            stage_trials.append(trial)
            chosen = dict(trial, arc_path=arc_path, members=members, mods=stage_mods,
                          dropped=stage_dropped, meshes=stage_meshes, model=stage_model,
                          model_bbox=stage_model_bbox, uv=stage_uv,
                          ground_tex=ground_tex, ground_tied=ground_tied,
                          sky_tex=sky_tex, sky_pool=sky_pool, sky_rule=sky_rule,
                          binding=binding, plan=plan, textures=trial_textures,
                          tex_index_of=tex_index_of,
                          mod_index=members[0][0], mod_name=members[0][1],
                          mod_data=members[0][2],
                          mod=parse_mod(members[0][2], members[0][1], members[0][0]))
            break
        if chosen is None:
            raise PackError('every stage candidate was rejected; nothing to pack')

        map_arc_path = chosen['arc_path']
        map_mod_index = chosen['mod_index']
        map_mod_name = chosen['mod_name']
        map_mod_data = chosen['mod_data']
        map_mod = chosen['mod']
        stage_meshes = chosen['meshes']
        stage_mods = chosen['mods']
        stage_dropped = chosen['dropped']
        stage_uv = chosen['uv']
        map_tex = chosen['ground_tex']
        map_tied = chosen['ground_tied']
        sky_tex = chosen['sky_tex']
        sky_pool = chosen['sky_pool']
        sky_rule = chosen['sky_rule']
        binding = chosen['binding']
        plan = chosen['plan']
        textures = chosen['textures']
        stage_verts = sum(len(mesh.verts) for mesh in stage_meshes)
        stage_tris = sum(mesh.triangles for mesh in stage_meshes)
        stage_skipped = sum(mesh.skipped for mesh in stage_meshes)
        print(f'stage: {chosen["arc"]} {chosen["mod_members"]} MOD members -> '
              f'{len(stage_meshes)} merged, {len(stage_dropped)} truncated: '
              f'{stage_verts} verts / {stage_tris} tris, geometry '
              f'{chosen["stage_geometry_bytes"]} B (<= {STAGE_MERGE_MAX}), pack '
              f'{chosen["pack_bytes"]} B (<= {PACK_MAX_BYTES})')
        for i, mod in enumerate(stage_mods):
            bbox = mod['bbox']
            print(f'stage mod[{i}]: {mod["member"].split(chr(92))[-1]:<22} '
                  f'{mod["member_bytes"]:>8} B  verts={mod["verts"]:>6} '
                  f'tris={mod["tris"]:>6}  centre={[round(v, 1) for v in bbox["center"]]} '
                  f'extent={[round(v, 1) for v in bbox["extent"]]}')
        for mod in stage_dropped:
            print(f'stage truncated: {mod["member"].split(chr(92))[-1]} -- {mod["reason"]}')
        print(f'stage uv: derived {stage_uv["derived"]}/{stage_uv["prims"]} prims '
              f'({stage_uv["share"]:.1%}, informational) -> {stage_uv["rule"]} '
              f'tiles={stage_uv["tiles"]}; {stage_uv["binding"]}')
        for pos, tex in enumerate(textures):
            notes = 'monster' if pos == 0 else 'stage sheet'
            print(f'texture[{pos}]: {tex.member.split(chr(92))[-1]:<24} '
                  f'{tex.width}x{tex.height} {tex.format_name} {tex.byte_count} B ({notes})')
        if plan is not None:
            print(f'stage texture_bindings: {len(textures) - 1} sheet(s) kept of '
                  f'{len(plan["member_tris"])} distinct referenced members '
                  f'({len(plan["refs"])} keys), {plan["textures_truncated"]} truncated; '
                  f'{plan["bytes"]} B of sheet bytes (budget {plan["budget"]} B = '
                  f'{PACK_MAX_BYTES} - {plan["reserve_bytes"]} reserved), slots '
                  f'{len(textures)}/{plan["slots"]}')
            print(f'textures truncated: {plan["textures_truncated"]}')
            print('  sheets kept (pack slot order, sky* first then referenced triangles):')
            for pos, _member in enumerate(plan['kept_members']):
                info = textures[pos + 1]          # slot 0 is the monster sheet
                print(f'    tex{pos + 1:<2} {info.member.split(chr(92))[-1]:<24} '
                      f'{info.format_name:<3} {info.width}x{info.height} '
                      f'{info.byte_count:>8} B  tris={plan["member_tris"][_member]:>6}  '
                      f'{"sky" if SKY_SHEET_KEY in info.member.lower() else "stage"}')
            print('  sheets cut:')
            for record in plan['dropped']:
                print(f'    {record["name"]:<28} tris={record["referenced_triangles"]:>6} '
                      f'{record.get("level0_bytes", "-")!s:>8} '
                      f'-- {record["reason"]}')
        else:
            print(f'stage texture_bindings: none -- MRL binding unavailable, one sheet '
                  f'({map_tex.member.split(chr(92))[-1]}) covers every stage prim')
        print(f'scene: {monster.name} stands on {len(stage_meshes)} merged stage chunks '
              f'(actor height {ACTOR_HEIGHT} model units, stage width {MODEL_WIDTH})')
        meshes = [monster] + stage_meshes
        stage_meta = {
            'mods': len(stage_meshes),
            'truncated': len(stage_dropped),
            'uv_derived': stage_uv['derived'],
            'uv_prims': stage_uv['prims'],
            'uv_tiles': stage_uv['tiles'],
            'sky_texture': (tex_index_of[plan['sky_kept'][0]] if plan and plan['sky_kept']
                            else 0),
            'sky_prims': (sum(len(mesh.manifest['prims']) for mesh in stage_meshes
                              if mesh.texture_index == tex_index_of[plan['sky_kept'][0]])
                          if plan and plan['sky_kept'] else 0),
            'bindings': len(textures),
            'textures_truncated': (plan['textures_truncated'] if plan is not None else 0),
        }


        # ---- skin tables (v53): node tree + original FVF asset weights ----------------
        skin = load_skin_tables(args.skin, monster, enemy_mod, enemy_mod_data)
        skin_errors, skin_stats = check_skin_tables(skin, len(monster.verts))
        if skin_errors:
            for line in skin_errors:
                eprint(f'CHECK FAILED: {line}')
            return 1
        # assert-style guard: the two rows must equal mesh0's vertex count
        if len(skin.rows) != SKIN_STRIDE_OUT * len(meshes[0].verts):
            raise PackError(f'skin: {len(skin.rows) // SKIN_STRIDE_OUT} rows for mesh0 with '
                            f'{len(meshes[0].verts)} vertices')
        if len(skin.weights_f32) != 4 * len(meshes[0].verts):
            raise PackError(f'skin: {len(skin.weights_f32) // 4} f32 rows for mesh0 with '
                            f'{len(meshes[0].verts)} vertices')
        if skin.skinned != skin_stats['skinned']:
            raise PackError(f'skin: loader counted {skin.skinned}, re-check counted '
                            f'{skin_stats["skinned"]}')
        print(f'skin: {skin.node_count} nodes; asset weights '
              f'{skin.asset_vertices}/{len(monster.verts)} mesh0 vertices from f32, '
              f'derived {skin.derived_vertices}, unknown {skin.unknown_vertices}')
        print('skin layouts: ' + ', '.join(
            f'{name}: {stats["prims"]} prims / {stats["vertices"]} verts'
            for name, stats in sorted(skin.weight_layouts.items())))
        print(f'skin float check: max sum residual '
              f'{skin.weight_stats["max_sum_residual"]:g}, '
              f'outside block group '
              f'{skin.weight_stats["positive_slots_outside_block_group"]} (corroboration)')
        print(f'skin pivots: {skin.fit["rule"]}; sources '
              f'{skin_stats["pivot_counts"]["direct"]} direct, '
              f'{skin_stats["pivot_counts"]["from_ancestor"]} from ancestor, '
              f'{skin_stats["pivot_counts"]["bbox_center"]} bbox centre')
        # the renderer logs the same three numbers from the header, so they are also
        # carried there instead of only living in this printout.
        stage_meta['pivot_direct'] = skin_stats['pivot_counts']['direct']
        stage_meta['pivot_from_ancestor'] = skin_stats['pivot_counts']['from_ancestor']
        stage_meta['pivot_bbox_center'] = skin_stats['pivot_counts']['bbox_center']

        if stage_skipped:
            print(f'WARNING: the merged stage skipped {stage_skipped} primitives; the map is '
                  f'incomplete (see manifest)')

        # ---- blob / header / manifest ---------------------------------------------
        blob, texture_offsets = pack_blob(meshes, textures)
        errors = check_blob(blob, meshes, textures, texture_offsets)
        if errors:
            for line in errors:
                eprint(f'CHECK FAILED: {line}')
            return 1
        # v45: every sheet that reaches the GPU is format/byte self-consistent, or this
        # raises (exit 90) before anything is written.  No colour is adjusted anywhere --
        # the point is to prove the bytes, or to refuse them.
        texture_checks = [texture_self_check(tex, offset, len(blob))
                          for tex, offset in zip(textures, texture_offsets, strict=True)]

        out_dir.mkdir(parents=True, exist_ok=True)
        pack_path = out_dir / 'pack.bin'
        manifest_path = out_dir / 'manifest.json'
        pack_path.write_bytes(blob)
        digest = sha256(blob)

        header_text = c_header(blob, meshes, textures, texture_offsets, skin, stage_meta)
        header_path.parent.mkdir(parents=True, exist_ok=True)
        header_path.write_text(header_text)

        manifest = {
            'tool': 'tools/mhxx/ubc_pack.py',
            'inputs': {
                'arc_root': str(arc_root),
                'enemy_arc': str(enemy_arc_path),
                'enemy_mod': {'entry_index': enemy_mod_index, 'member': enemy_mod_name,
                              'bytes': len(enemy_mod_data)},
                'enemy_texture': enemy_tex.member,
                'members_tsv': str(args.members_tsv),
                'map_arc': str(map_arc_path),
                'map_mod': {'entry_index': map_mod_index, 'member': map_mod_name,
                            'bytes': len(map_mod_data)},
                'map_mods_merged': [mod['member'] for mod in stage_mods],
                'map_texture': map_tex.member,
                'sky_texture': sky_tex.member,
            },
            'stage_selection': {
                'rule': f'the heaviest <arc>/stage/<id>/<chunk>.arc single MOD <= '
                        f'{STAGE_MOD_MAX} B whose finished pack stays <= {PACK_MAX_BYTES} B, '
                        'tried heaviest first; v42 then merges EVERY MOD member of that arc',
                'stage_mod_cap_bytes': STAGE_MOD_MAX,
                'stage_merge_cap_bytes': STAGE_MERGE_MAX,
                'stage_mod_count_cap': STAGE_MOD_COUNT_MAX,
                'pack_budget_bytes': PACK_MAX_BYTES,
                'candidates_considered': len(stage_trials),
                'chosen': stage_trials[-1] if stage_trials else None,
                'trials': stage_trials,
                'merge': {
                    'rule': ('every MOD\\0 member of the chosen arc, heaviest first, one mesh '
                             'each, all sharing ONE model matrix built from the union bbox; '
                             'truncated smallest-first when the caps bite'),
                    'mod_members': len(chosen['members']),
                    'mods_merged': len(stage_meshes),
                    'mods_truncated': len(stage_dropped),
                    'geometry_bytes': chosen['stage_geometry_bytes'],
                    'geometry_cap_bytes': STAGE_MERGE_MAX,
                    'vertex_count': stage_verts,
                    'triangle_count': stage_tris,
                    'model': chosen['model'],
                    'model_bbox': chosen['model_bbox'],
                    'one_mesh_per_mod_reason': ('the merged vertex count does not fit the u16 '
                                                'indices of a single GXM mesh'),
                    'segments': stage_mods,
                    'truncated': stage_dropped,
                    'placement_note': ('a whole MHGU terrain is assembled with per-chunk '
                                       'PLACEMENT matrices that are not decoded; this version '
                                       'lays the same-arc segments side by side on their raw '
                                       'coordinates (see docs/textures.md)'),
                },
                'uv': {
                    'rule': stage_uv['rule'],
                    'tiles': stage_uv['tiles'],
                    'derived': stage_uv['derived'],
                    'prims': stage_uv['prims'],
                    'derived_share': stage_uv['share'],
                    'binding': stage_uv['binding'],
                    'readings': stage_uv['readings'],
                    'note': stage_uv['note'],
                },
                'ground': {
                    'member': map_tex.member,
                    'entry_index': map_tex.entry_index,
                    'format': map_tex.format_name,
                    'width': map_tex.width,
                    'height': map_tex.height,
                    'byte_count': map_tex.byte_count,
                    'rule': f'member name contains {GROUND_NAME_KEY!r}, else the largest '
                            'BC1/BC3 sheet',
                },
                'sky': {
                    # v43: the sheet is recorded but NOT packed.  v42 proved the bytes were
                    # exact and the panel was still a mosaic, i.e. kiri is a fog/cloud mask
                    # rather than a colour image; the renderer now generates a gradient.
                    'packed': False,
                    'texture_index': None,
                    'rejected_member': sky_tex.member,
                    'entry_index': sky_tex.entry_index,
                    'format': sky_tex.format_name,
                    'width': sky_tex.width,
                    'height': sky_tex.height,
                    'byte_count': sky_tex.byte_count,
                    'match': sky_rule,
                    'keywords': list(SKY_NAME_KEYS),
                    'rule': ('the keyword-named BC1/BC3 sheet the v42 pack chose; v43 '
                             'rejects it as a colour image and draws a procedural gradient '
                             '(8x64 U8U8U8U8) instead'),
                    'reason': ('v42 showed byte-exact dimensions/format/alignment and the '
                               'panel was still a mosaic, so kiri is a fog/cloud mask, not '
                               'the sky colour'),
                    'candidates': [
                        {'member': t.member, 'format': t.format_name, 'width': t.width,
                         'height': t.height, 'byte_count': t.byte_count,
                         'member_bytes': t.member_size} for t in sky_pool[:8]],
                },
            },
            'blob': {
                'path': str(pack_path),
                'bytes': len(blob),
                'sha256': digest,
            },
            'meshes': [mesh.manifest for mesh in meshes],
            'textures': [],
            'skin': {
                'source': skin.source,
                'sha256': skin.sha256,
                'node_count': skin.node_count,
                'skinned_vertices': skin.skinned,
                'vertex_count': len(monster.verts),
                'weight_sources': {
                    'asset': skin.asset_vertices,
                    'derived': skin.derived_vertices,
                    'unknown': skin.unknown_vertices,
                },
                'weight_layouts': skin.weight_layouts,
                'weight_validation': skin.weight_stats,
                'joint_ids': skin.joint_ids,
                'parents': skin.parents,
                'depths': skin.depths,
                'entries': skin.entries,
                'tables': {
                    'skin': {'rows': len(skin.rows) // SKIN_STRIDE_OUT,
                             'bytes': len(skin.rows),
                             'layout': '4 x u8 DIRECT node row + 4 x u8 legacy bridge '
                                       'weight per mesh0 vertex, blob order; zero bridge '
                                       'weights are not an asset source'},
                    'skin_f32': {'rows': len(skin.weights_f32) // 4,
                                 'bytes': len(skin.weights_f32) * 4,
                                 'layout': '4 x original f32 asset weight per mesh0 '
                                           'vertex, blob order; the runtime asset path'},
                    'pivots': {'count': skin.node_count,
                               'bytes': skin.node_count * 3 * 4},
                    'parents': {'count': skin.node_count, 'bytes': skin.node_count},
                },
                'node_index_rule': 'the JSON per-vertex ids are DIRECT node rows (0..55); '
                                   'no blocks[id].nodeId permutation is applied',
                'pivot_fit': skin.fit,
                'motion': 'procedural',
                'motion_note': 'v39 rotates nodes with Rz(0.12*sin(1.7t + 0.6*depth)) and '
                               'skins the weighted vertices with the same matrices; this '
                               'is NOT the asset animation (the LMT curves are undecoded). '
                               'The packer derives no weights: derived mode is a separate '
                               'runtime SELECT choice.',
                'checks': skin.checks,
            },
            'transform_blocks': {
                'em071_00': enemy_block_note,
                'stage': {
                    'blocks': len(map_mod.blocks),
                    'prims': map_mod.prim_count,
                    'per_prim_rule': len(map_mod.blocks) == map_mod.prim_count,
                    'note': ('block i bbox equals prim i f32 bbox where the counts agree '
                             '(reported for the heaviest merged member)'),
                },
            },
            'decode_decisions': {
                'vertex_address': 'vbuf_section + vertexBufferOffset + absolute_index*stride',
                'position': '144-byte transform-block bbox match first, then 1e-3..1e4 sanity; ambiguous skipped',
                'uv': 'scan 4..stride-8 step 4; offsets overlapping [0,position_size) excluded; <0.9 derived',
            },
            'checks': {},
        }
        # v44: one texture per (MOD, MRL sheet) group; index 0 is always the monster sheet.
        sky_slots = {tex_index_of[k] for k in (plan['sky_kept'] if plan else [])}
        for tex_index, (tex, offset) in enumerate(zip(textures, texture_offsets, strict=True)):
            if tex_index == 0:
                role = 'monster'
            elif tex_index in sky_slots:
                role = 'stage-sky'
            else:
                role = 'stage-sheet'
            manifest['textures'].append({
                'index': tex_index,
                'role': role,
                'source_arc': str(enemy_arc_path if tex_index == 0 else map_arc_path),
                'source_member': tex.member,
                'source_entry_index': tex.entry_index,
                'source_member_bytes': tex.member_size,
                'format_id': tex.format_id,
                'format_name': tex.format_name,
                'width': tex.width,
                'height': tex.height,
                'byte_count': tex.byte_count,
                'data_offset': offset,
                'mip_levels': tex.levels,
                'mip_table_bytes': tex.mip_table_bytes,
                'header_data_size': tex.header_data_size,
                'self_check': texture_checks[tex_index],
            })
        manifest['texture_plan'] = ({
            'rule': ('every sheet a material names is a candidate; sky* sheets first, then '
                     'by referenced triangle count; one slot per member; a cut needs the '
                     f'{STAGE_TEXTURE_MAX + 1}-slot cap or the {PACK_MAX_BYTES} B pack budget'),
            'slots': STAGE_TEXTURE_MAX + 1,
            'sheet_budget_bytes': plan['budget'],
            'reserve_bytes': plan['reserve_bytes'],
            'sheet_bytes': plan['bytes'],
            'distinct_members': len(plan['member_tris']),
            'keys': len(plan['refs']),
            'kept': [{'member': member, 'texture_index': 1 + pos,
                      'referenced_triangles': plan['member_tris'][member]}
                     for pos, member in enumerate(plan['kept_members'])],
            'dropped': plan['dropped'],
            'textures_truncated': plan['textures_truncated'],
            'sky_kept': [binding.texture_of[k].split('\\')[-1] for k in plan['sky_kept']]
                        if binding is not None else [],
            'sky_dropped': [d['name'] for d in plan['sky_dropped']],
            'remap_rule': plan['remap_rule'],
        } if plan is not None else None)
        manifest['texture_bindings'] = []
        for tex_index, tex in enumerate(textures):
            prims = sum(len(mesh.manifest['prims']) for mesh in meshes
                        if mesh.texture_index == tex_index)
            tris = sum(mesh.triangles for mesh in meshes
                       if mesh.texture_index == tex_index)
            manifest['texture_bindings'].append({
                'texture_index': tex_index,
                'name': tex.member.split('\\')[-1],
                'member': tex.member,
                'role': manifest['textures'][tex_index]['role'],
                'prims': prims,
                'tris': tris,
                'meshes': [mesh.name for mesh in meshes
                           if mesh.texture_index == tex_index],
            })
        manifest['mrl_binding'] = (binding.report() if binding is not None else None)
        if len(map_tied) > 1:
            manifest['textures'][1]['tied_largest_bc3'] = [
                {'member': t.member, 'bytes': t.member_size,
                 'width': t.width, 'height': t.height} for t in map_tied]
            manifest['textures'][1]['tie_break'] = 'lowest arc entry index'

        # manifest checks are filled before writing it
        manifest['checks'] = {
            'blob_bytes_match': len(blob) == manifest['blob']['bytes'],
            'sha256_match': sha256(blob) == manifest['blob']['sha256'],
            'index_limits': all(index < len(mesh.verts)
                                for mesh in meshes for index in mesh.indices),
            'offsets_aligned': all(mesh.vertex_offset % BLOB_ALIGN == 0
                                   and mesh.index_offset % BLOB_ALIGN == 0
                                   for mesh in meshes)
            and all(offset % TEXTURE_ALIGN == 0 for offset in texture_offsets),
            'no_non_finite': all(math.isfinite(q) for mesh in meshes
                                 for vert in mesh.verts for q in vert)
            and all(math.isfinite(q) for mesh in meshes for q in mesh.model),
            'map_skipped': stage_skipped,
            'stage_mods_merged': len(stage_meshes),
            'stage_mods_truncated': len(stage_dropped),
            'stage_merge_within_cap': chosen['stage_geometry_bytes'] <= STAGE_MERGE_MAX,
            'stage_meshes_one_per_mod': len(stage_meshes) + len(stage_dropped)
                                       == len(chosen['members']),
            'stage_uv_rule': stage_uv['rule'],
            'skin_rows_equal_mesh0_vertex_count':
                len(skin.rows) == SKIN_STRIDE_OUT * len(monster.verts),
            'skin_f32_rows_equal_mesh0_vertex_count':
                len(skin.weights_f32) == 4 * len(monster.verts),
            'skin_float_weight_sums_unit': skin_stats['float_weight_sums_unit'],
            'skin_float_weights_finite': skin_stats['float_weights_finite'],
            'skin_float_weights_non_negative': skin_stats['float_weights_non_negative'],
            'skin_nonzero_nodes_in_range': skin_stats['nonzero_nodes_in_range'],
            'skin_bridge_sums_255': skin_stats['bridge_sums_255'],
            'skin_asset_vertices': skin.asset_vertices,
            'skin_derived_vertices': skin.derived_vertices,
            'skin_unknown_vertices': skin.unknown_vertices,
            'skin_positive_slots_outside_block_group':
                skin.weight_stats['positive_slots_outside_block_group'],
            'skin_parents_root_first': skin_stats['parents_ok'],
            'skin_pivots_finite': skin_stats['pivots_finite'],
            'pack_within_budget': len(blob) <= PACK_MAX_BYTES,
            'stage_mod_within_cap': len(map_mod_data) <= STAGE_MOD_MAX,
            'texture_count_within_renderer_slots': len(textures) <= STAGE_TEXTURE_MAX + 1,
            'texture_slots': f'{len(textures)}/{STAGE_TEXTURE_MAX + 1}',
            'texture_formats_self_consistent': all(check['ok'] for check in texture_checks),
            'texture_bytes_match_wh_bpp': all(
                check['byte_count'] == check['expected_byte_count']
                for check in texture_checks),
            'texture_offsets_4096_aligned': all(
                check['data_offset'] % TEXTURE_ALIGN == 0 for check in texture_checks),
            'textures_truncated': (plan['textures_truncated'] if plan is not None else 0),
            'every_prim_has_a_texture_index': all(
                0 <= mesh.texture_index < len(textures) for mesh in meshes),
            'textures_referenced_equal_textures_emitted': (
                len({mesh.texture_index for mesh in meshes}) == len(textures)),
            'mrl_binding_decoded': bool(binding is not None and binding.bound),
            'sky_uses_original_geometry': bool(plan and plan['sky_kept']),
            'sky_texture_slot': stage_meta['sky_texture'],
            'sky_prims': stage_meta['sky_prims'],
            'skin_pivots_inside_mesh_bbox': skin_stats['pivots_inside_mesh_bbox'],
            'skin_pivots_inside_mesh_bbox_components':
                f"{skin.checks['pivots_inside_mesh_bbox_components']}"
                f"/{skin.checks['pivots_inside_mesh_bbox_components_total']}",
            'skin_pivot_sources': skin_stats['pivot_counts'],
        }
        manifest_path.write_text(json.dumps(manifest, indent=2) + '\n')

        # ---- reverse parse: read the generated header, then pack.bin ------------
        reverse_errors = reverse_parse(header_path, pack_path, meshes, textures, skin,
                                       stage_meta)

        # ---- report ---------------------------------------------------------------
        print('ubc_pack: inputs')
        print(f'  monster MOD: {enemy_mod_index} {enemy_mod_name} '
              f'({len(enemy_mod_data)} B, {enemy_mod.prim_count} prims, version '
              f'{enemy_mod.version})')
        print(f'  monster TEX: {enemy_tex.entry_index} {enemy_tex.member} '
              f'({enemy_tex.member_size} B, format {enemy_tex.format_id:#04x} '
              f'{enemy_tex.format_name} {enemy_tex.width}x{enemy_tex.height}, '
              f'{enemy_tex.levels} levels)')
        print(f'  map MOD:     {map_mod_index} {map_mod_name} '
              f'({len(map_mod_data)} B, {map_mod.prim_count} prims, version '
              f'{map_mod.version})')
        print(f'  map TEX:     {map_tex.entry_index} {map_tex.member} '
              f'({map_tex.member_size} B, format {map_tex.format_id:#04x} '
              f'{map_tex.format_name} {map_tex.width}x{map_tex.height}, '
              f'{map_tex.levels} levels)')
        print(f'  stage SEL:  {stage_trials[-1]["arc"]}: {stage_trials[-1]["mod_members"]} MOD '
              f'members -> {stage_trials[-1]["mods_merged"]} merged, '
              f'{stage_trials[-1]["mods_truncated"]} truncated, '
              f'{stage_trials[-1]["vertex_count"]} verts, '
              f'{stage_trials[-1]["triangle_count"]} tris, '
              f'geometry {stage_trials[-1]["stage_geometry_bytes"]} B')
        print(f'  stage uv:   derived {stage_uv["derived"]}/{stage_uv["prims"]} prims '
              f'({stage_uv["share"]:.1%}, informational) -> {stage_uv["rule"]} '
              f'tiles={stage_uv["tiles"]}; {stage_uv["binding"]}')
        print(f'  stage ground: {map_tex.member} {map_tex.width}x{map_tex.height} '
              f'{map_tex.format_name} {map_tex.byte_count} B')
        print(f'  stage sky:  {sky_tex.member} (v42/v43 fallback pick) -- the pack now '
              f'carries the MRL sky sheets, see the sheet table above')
        print(f'  transform blocks: monster {len(enemy_mod.blocks)} for '
              f'{enemy_mod.prim_count} prims; map {len(map_mod.blocks)} for '
              f'{map_mod.prim_count} prims')
        print()
        print(f'{"mesh":<10} {"prims":>5} {"verts":>6} {"tris":>6} '
              f'{"position rules":<28} {"uv readings":<26} {"uv best":<13} texture')
        for mesh in meshes:
            tex = textures[mesh.texture_index]
            pos_counts = Counter({'s16': 0, 'f32': 0, 'skipped': 0})
            for prim in mesh.manifest['prims']:
                rule = prim['position_rule']
                if prim['skipped']:
                    pos_counts['skipped'] += 1
                elif rule.startswith('s16'):
                    pos_counts['s16'] += 1
                else:
                    pos_counts['f32'] += 1
            uv_counts = {kind: mesh.manifest['uv']['readings'].get(kind, 0)
                         for kind in ('f16', 's16', 'u16', 'f32', 'derived')}
            pos = f's16={pos_counts["s16"]} f32={pos_counts["f32"]}'
            if pos_counts['skipped']:
                pos += f' skipped={pos_counts["skipped"]}'
            uv = ' '.join(f'{kind}={count}' for kind, count in uv_counts.items())
            score = mesh.manifest['uv']['score_range']
            score_text = 'none' if score is None else f'{score[0]:.3f}..{score[1]:.3f}'
            print(f'{mesh.name:<10} {mesh.manifest["prim_count"]:>5} '
                  f'{len(mesh.verts):>6} {mesh.triangles:>6} '
                  f'{pos:<24} {uv:<36} {score_text:<13} '
                  f'{tex.width}x{tex.height}/{tex.byte_count}B/{tex.format_name}')
        print()
        for mesh in meshes:
            print(f'{mesh.name}: bbox min={mesh.bbox["min"]} max={mesh.bbox["max"]}')
            print(f'{mesh.name}: model bbox min={mesh.model_bbox["min"]} '
                  f'max={mesh.model_bbox["max"]}')
            print(f'{mesh.name}: model={mesh.model}')
        print()
        print(f'blob: {pack_path} bytes={len(blob)} sha256={digest}')
        print(f'manifest: {manifest_path} bytes={manifest_path.stat().st_size}')
        print(f'header:   {header_path} bytes={header_path.stat().st_size}')
        print()
        print('self-check:')
        print(f'  every index < vertex_count: {manifest["checks"]["index_limits"]}')
        print(f'  no NaN/Inf: {manifest["checks"]["no_non_finite"]}')
        print(f'  offsets aligned (64/64/4096): {manifest["checks"]["offsets_aligned"]}')
        print(f'  blob bytes == manifest: {manifest["checks"]["blob_bytes_match"]}')
        print(f'  sha256 == manifest: {manifest["checks"]["sha256_match"]}')
        print(f'  map skipped: {stage_skipped}')
        print(f'  stage merge: {len(chosen["members"])} MOD members -> '
              f'{len(stage_meshes)} meshes merged, {len(stage_dropped)} truncated; '
              f'geometry {chosen["stage_geometry_bytes"]} B <= {STAGE_MERGE_MAX} B: '
              f'{manifest["checks"]["stage_merge_within_cap"]}')
        print(f'  stage uv: {stage_uv["prims"] - stage_uv["derived"]}/{stage_uv["prims"]} '
              f'prims keep the asset UV ({stage_uv["derived"]} derived, '
              f'{stage_uv["share"]:.1%}) -> {stage_uv["rule"]} tiles={stage_uv["tiles"]}; '
              f'sheet per material comes from the MRL binding (see texture_bindings)')
        print(f'  skin rows == mesh0 vertex_count: '
              f'{manifest["checks"]["skin_rows_equal_mesh0_vertex_count"]}'
              f' ({len(skin.rows) // SKIN_STRIDE_OUT} rows)')
        print(f'  skin f32 rows == mesh0 vertex_count: '
              f'{manifest["checks"]["skin_f32_rows_equal_mesh0_vertex_count"]}'
              f' ({len(skin.weights_f32) // 4} rows)')
        print(f'  skin float weight sums within tolerance: '
              f'{manifest["checks"]["skin_float_weight_sums_unit"]}'
              f' (max residual {skin.weight_stats["max_sum_residual"]:g})')
        print(f'  skin float weights finite/non-negative: '
              f'{manifest["checks"]["skin_float_weights_finite"]}/'
              f'{manifest["checks"]["skin_float_weights_non_negative"]}')
        print(f'  skin non-zero nodes in 0..{skin.node_count - 1}: '
              f'{manifest["checks"]["skin_nonzero_nodes_in_range"]}')
        print(f'  skin asset/derived/unknown: {skin.asset_vertices}/'
              f'{skin.derived_vertices}/{skin.unknown_vertices} of {len(monster.verts)}')
        print(f'  skin bridge sums 255 (legacy only): '
              f'{manifest["checks"]["skin_bridge_sums_255"]}')
        print(f'  skin positive slots outside block group: '
              f'{manifest["checks"]["skin_positive_slots_outside_block_group"]} '
              f'(corroboration only)')
        print(f'  skin parents root-first: {manifest["checks"]["skin_parents_root_first"]}'
              f' (root {skin.parents.index(255)})')
        print(f'  skin pivots finite: {manifest["checks"]["skin_pivots_finite"]}')
        print(f'  pivots inside mesh raw bbox: '
              f'{skin_stats["pivots_inside_mesh_bbox_text"]} nodes '
              f'({manifest["checks"]["skin_pivots_inside_mesh_bbox_components"]} '
              f'components, every one checked)')
        print(f'  pivot sources: {skin_stats["pivot_counts"]["direct"]} direct, '
              f'{skin_stats["pivot_counts"]["from_ancestor"]} from ancestor, '
              f'{skin_stats["pivot_counts"]["bbox_center"]} bbox centre '
              f'(= {skin.node_count} nodes)')
        print(f'  skin tables: skin={len(skin.rows)} B ({len(skin.rows) // SKIN_STRIDE_OUT}'
              f' rows x 8), f32={len(skin.weights_f32) * 4} B '
              f'({len(skin.weights_f32) // 4} rows x 4), pivots={skin.node_count * 12} B, '
              f'parents={skin.node_count} B')
        print(f'  stage candidates <= {STAGE_MOD_MAX} B: {len(candidates)} ranked, '
              f'{len(stage_trials)} tried; blob {len(blob)} B <= {PACK_MAX_BYTES} B: '
              f'{len(blob) <= PACK_MAX_BYTES}')
        print(f'  textures: {len(textures)} ({", ".join(tex.member.split(chr(92))[-1] for tex in textures)})')
        print(f'  every prim has a texture index in range: '
              f'{manifest["checks"]["every_prim_has_a_texture_index"]} '
              f'({len(meshes)} meshes over {len(textures)} textures)')
        print(f'  textures referenced == textures emitted: '
              f'{manifest["checks"]["textures_referenced_equal_textures_emitted"]} '
              f'({len({mesh.texture_index for mesh in meshes})} referenced, '
              f'{len(textures)} emitted)')
        print(f'  sky: original geometry via texture {stage_meta["sky_texture"]} '
              f'({stage_meta["sky_prims"]} prims); MRL binding decoded: '
              f'{manifest["checks"]["mrl_binding_decoded"]}')
        print(f'  texture slots: {len(textures)}/{STAGE_TEXTURE_MAX + 1} '
              f'({manifest["checks"]["texture_count_within_renderer_slots"]}), '
              f'truncated {stage_meta["textures_truncated"]}')
        for check in texture_checks:
            print(f'  tex {check["name"]:<24} {check["format"]:<3} '
                  f'{check["width"]}x{check["height"]} block={check["block_bytes"]} B '
                  f'bytes={check["byte_count"]} == w*h*bpp={check["expected_byte_count"]} '
                  f'off={check["data_offset"]} ('
                  f'{check["data_offset"] % TEXTURE_ALIGN == 0}): ok={check["ok"]}')
        if reverse_errors:
            for line in reverse_errors:
                eprint(f'REVERSE CHECK FAILED: {line}')
            return 1
        print(f'  reverse parse of {header_path.name} -> {pack_path.name}: OK')
        print(f'  reverse: {len(meshes)} meshes, {len(textures)} textures, '
              f'indices and texture bytes agree')
        print(f'  reverse: skin tables agree ({len(skin.rows) // SKIN_STRIDE_OUT} rows, '
              f'{len(skin.weights_f32) // 4} f32 rows, {skin.node_count} pivots, '
              f'{skin.node_count} parents; asset/derived/unknown '
              f'{skin.asset_vertices}/{skin.derived_vertices}/{skin.unknown_vertices})')
        return 0
    except (PackError, ArcError, OSError, struct.error, ValueError) as exc:
        eprint(f'ubc_pack: {exc}')
        return 90


if __name__ == '__main__':
    raise SystemExit(main())
