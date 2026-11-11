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

pack.bin contains mesh vertices (6 f32: x,y,z,1,u,v), u16 triangle-list indices and
level-0 BC bytes copied out of the Tegra block-linear layout into tight row-major BC1/BC3,
then permuted block-for-block into GXM's native swizzled UBC block order
(tools/mhxx/tex_gxm.py); every table lives in the generated C header.  Vertex/index blocks
start on 64-byte boundaries, texture blocks on 4096-byte boundaries.  Offsets in the header
are relative to pack.bin.  The pack carries every sheet the five stage MODs and the actor's
visible materials name; the renderer uploads it with sceGxmTextureInitSwizzled only and
refuses a sheet whose layout flag is absent (legacy row-major is never retried as Linear).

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
  * UV0 comes from tools/mhxx/vertex_layout.py: lookup_layout(prim + 0x14, stride)
    names the MFX attribute and read_uv0() reads FLOAT16x2 at its recorded offset.  The
    raw pair is kept (negative and >1 tiled UVs are original data); there is no byte
    scan, no coherence ranking, no derived sphere and no V flip.  A prim with no UV0 in
    its layout (the 17 em071 bridge prims) keeps its vertices/skin/primitive row but is
    not emitted into the main-colour index buffer; an unknown FVF refuses the pack.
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
_tex_blocklinear = importlib.import_module('tex_blocklinear')
_tex_gxm = importlib.import_module('tex_gxm')
_scene_layout = importlib.import_module('scene_layout')
_vertex_layout = importlib.import_module('vertex_layout')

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
STAGE_ARC = 'stage/m24d/a01.arc'  # fixed integrated stage: five MOD members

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
ACTOR_TEXTURE_MAX = 5                 # em071 visible material sheets (real set, may be <5)
STAGE_TEXTURE_MAX = 59                # 5 actor + 59 stage = 64 renderer slots
SKY_SHEET_KEY = 'sky'
DEFAULT_MEMBERS_TSV = REPO / 'build/mhgu-assets/store-v1/members.tsv'
# The stage arcs name their sheets on the member name: jimen = ground, enkei/kumo/sora/kiri =
# sky/haze/cloud.  Both lists are lower-case substrings.
GROUND_NAME_KEY = 'jimen'
SKY_NAME_KEYS = ('sky', 'kumo', 'kiri', 'enkei', 'sora')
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
# v56 layout flag in GxmSceneTexture.flags (gxm_scene.h names the same values).  Bits 0..2
# are the existing role flags; bit 3 is the only added bit and means the blob holds GXM's
# swizzled UBC block order.  The renderer refuses a sheet without it, and the packer only
# sets it after tex_gxm.py has proved the permutation is invertible.
TEX_FLAG_ALPHA_MASK = 1
TEX_FLAG_CUTOUT = 2
TEX_FLAG_SKY = 4
TEX_FLAG_GXM_SWIZZLED = 8
TEX_LAYOUT_PROFILE = _tex_gxm.LAYOUT_PROFILE
TEX_WORD1_EXPECTED = 0x200080A0  # the only TEX layout word1 this tool has proved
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
MODEL_WIDTH = 2.0   # the playable core's longest side, in model units
ACTOR_RAW_WORLD_UNIT = 14.880271  # source world units per actor raw s16/256 unit
GROUND_PROBE_RADIUS = 400.0        # raw stage units for the nearest-vertex fallback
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


def tex_is_cutout(info: TexInfo, max_blocks: int = 8192) -> dict:
    """BC1 3-colour blocks carry a transparent index; such a sheet is a cutout pass.

    BC1 stores colour0/colour1 at +4/+6 of each 8-byte block.  When colour0 <= colour1 the
    block is the three-colour + transparent mode.  A sheet with a non-trivial share of those
    blocks is drawn in the blended/cutout pass with UBC1_ABGR; a sheet without them stays
    opaque.  BC3's explicit alpha is handled by tex_is_alpha_mask above (white masks only),
    so a colour BC3 body is never blended just because it has an alpha channel.
    """
    if info.format_name != 'BC1':
        return {'cutout': False, 'reason': 'not BC1', 'blocks': 0, 'three_colour_share': 0.0}
    data = info.level0
    n = 0
    three = 0
    for off in range(0, len(data), 8):
        if off + 8 > len(data) or n >= max_blocks:
            break
        n += 1
        c0 = struct.unpack_from('<H', data, off + 4)[0]
        c1 = struct.unpack_from('<H', data, off + 6)[0]
        if c0 <= c1:
            three += 1
    share = (three / n) if n else 0.0
    # Measured boundary: every BC1 sheet in stage/m24d/a01 (including jimen/iseki terrain)
    # has 6-16% index-3 pixels in three-colour blocks, so that statistic is NOT an alpha
    # separator here.  No BC1 cutout sheet is proved; keep every BC1 sheet opaque rather than
    # blending terrain by a guess.  UBC1_ABGR is still the upload format, so a proven cutout
    # can turn the flag on later without changing the texture path.
    cutout = False
    return {'cutout': cutout, 'blocks': n, 'three_colour_blocks': three,
            'three_colour_share': round(share, 4),
            'reason': ('no BC1 cutout sheet is proved: three-colour index-3 pixels are '
                       'widespread on opaque terrain (6-16%) and are not used as a mask')}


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
    level0: bytes          # tight row-major BC blocks: classifier input, not the blob
    level0_raw: bytes      # stored Tegra block-linear level 0
    level_sizes: list[int]  # stored (padded) bytes per mip level
    byte_count: int        # len(level0) == bw*bh*block_bytes == len(gxm_level0)
    raw_sha256: str
    linear_sha256: str
    mask: bool = False
    cutout: bool = False
    sky: bool = False
    mask_evidence: dict | None = None
    cutout_evidence: dict | None = None
    # v56: final native bytes, set only by nativeize_textures() after the slot plan is fixed.
    gxm_level0: bytes | None = None
    gxm_sha256: str = ''
    layout_profile: dict | None = None
    layout_swizzled: bool = False

    @property
    def format_code(self) -> int:
        return 0 if self.format_name == 'BC3' else 1

    @property
    def flags(self) -> int:
        # Bits 0..2 keep the measured role semantics; bit 3 is the only layout bit and is
        # set exactly when the blob bytes have been permuted to GXM's block order.
        return ((TEX_FLAG_ALPHA_MASK if self.mask else 0) |
                (TEX_FLAG_CUTOUT if self.cutout else 0) |
                (TEX_FLAG_SKY if self.sky else 0) |
                (TEX_FLAG_GXM_SWIZZLED if self.layout_swizzled else 0))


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
    """Read the TEX\0 header, prove the whole mip table, and de-block-linearize level 0.

    The Switch payload is Tegra block-linear (512-byte GOBs, SwizzleTable sectors, a
    power-of-two block height).  `tools/mhxx/tex_blocklinear.py` copies every BC block to
    its row-major place without decoding.  This return value stays the tight row-major
    stream the alpha-mask/cutout classifiers read; the final blob is permuted to GXM's
    native block order by nativeize_textures() before it is written.  Every level's stored
    size is checked against the mip table (including the
    512-byte minimum mip), so a source padded size is never mistaken for w*h*bpp.

      +0x00  'TEX\0'
      +0x04  u32 0x200080a0 (the proved layout word; anything else is refused)
      +0x08  mip count + one set bit per dimension
      +0x0C  format id 0x17 BC3 / 0x13 BC1
      +0x10  stored payload bytes = sum(padded level sizes)
      +0x14  u32[N] level offsets, compared with level_source_offsets()
    """
    if len(data) < TEX_HEADER_MIN or data[:4] != TEX_MAGIC:
        raise PackError(f'{member}: not a TEX\\0 member ({len(data)} B)')
    words = list(struct.unpack_from('<5I', data, 0))
    if words[1] != TEX_WORD1_EXPECTED:
        raise PackError(f'{member}: TEX +0x04 {words[1]:#010x} is not the proved '
                        f'{TEX_WORD1_EXPECTED:#010x} block-linear layout')
    format_id = (words[3] >> 8) & 0xFF
    if format_id not in TEX_FORMAT_NAME:
        raise PackError(f'{member}: TEX format id {format_id:#04x} is not BC3/BC1 '
                        f'(word[3]={words[3]:#010x})')
    format_name, bpp = TEX_FORMAT_NAME[format_id]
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
    try:
        level_offsets = _tex_blocklinear.level_source_offsets(width, height, levels,
                                                              format_name)
    except _tex_blocklinear.TexLayoutError as exc:
        raise PackError(f'{member}: {exc}') from exc
    sizes = [size for _off, size in level_offsets]
    prefixes = [off for off, _size in level_offsets]
    table = list(struct.unpack_from(f'<{levels}I', data, TEX_TABLE_OFFSET))
    if table != prefixes:
        raise PackError(f'{member}: mip table {table} != padded level offsets {prefixes}')
    payload_start = TEX_TABLE_OFFSET + table_bytes
    header_data_size = words[4]
    if header_data_size != sum(sizes) or header_data_size != len(data) - payload_start:
        raise PackError(f'{member}: +0x10 payload {header_data_size} != sum(padded levels) '
                        f'{sum(sizes)} != member-payload_start {len(data) - payload_start}')
    payload = data[payload_start:payload_start + header_data_size]
    level0_raw = payload[:sizes[0]]
    try:
        level0 = _tex_blocklinear.linearize_level(level0_raw, width, height, format_name)
    except _tex_blocklinear.TexLayoutError as exc:
        raise PackError(f'{member}: block-linear level 0 refused: {exc}') from exc
    byte_count = _tex_blocklinear.tight_size(width, height, format_name)
    return TexInfo(entry_index, member, len(data), format_id, format_name, bpp,
                   width, height, levels, table_bytes, header_data_size,
                   level0, level0_raw, sizes, byte_count,
                   sha256(level0_raw), sha256(level0))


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
    """Every BC1/BC3 TEX member, keyed by member path; a bad header is skipped, not guessed."""
    out: dict[str, TexInfo] = {}
    for index, name, _hash, data in arc_members(arc, cache):
        if data[:4] != TEX_MAGIC:
            continue
        try:
            info = parse_tex(data, name, index)
        except PackError:
            continue
        info.mask = bool(tex_is_alpha_mask(info)['mask'])
        info.mask_evidence = tex_is_alpha_mask(info)
        info.cutout = bool(tex_is_cutout(info)['cutout'])
        info.cutout_evidence = tex_is_cutout(info)
        info.sky = any(key in name.split('\\')[-1].lower() for key in SKY_NAME_KEYS)
        out[name] = info
    return out


def tex_member_info(arc: Arc, cache: dict[int, bytes], member: str) -> TexInfo:
    """One named TEX member, parsed with the same mask/cutout/sky classification."""
    for entry in arc.entries:
        if entry.name != member:
            continue
        if entry.index not in cache:
            cache[entry.index] = arc.member_data(entry)
        info = parse_tex(cache[entry.index], member, entry.index)
        info.mask_evidence = tex_is_alpha_mask(info)
        info.mask = bool(info.mask_evidence['mask'])
        info.cutout_evidence = tex_is_cutout(info)
        info.cutout = bool(info.cutout_evidence['cutout'])
        info.sky = any(key in member.split('\\')[-1].lower() for key in SKY_NAME_KEYS)
        return info
    raise PackError(f'{arc}: TEX member {member!r} not found')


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
    batches: list[dict] = field(default_factory=list)


def place_actor_in_map(actor: MeshBuild, stage_model: list[float], stage_scale: float,
                       ground: dict) -> None:
    """Put the actor on the probed terrain point in the stage's own world space.

    The actor's raw s16/256 body space is kept unchanged; one raw actor unit is
    14.880271 stage-world units (the measured header/body ratio) and the SAME stage scale
    then applies to both.  The actor therefore stops being a fixed 0.30-unit giant and its
    height follows the playable-core scale.

    probe_ground() returns RAW stage coordinates, while the actor is translated in the
    stage's MODEL space (the space where the stage spans MODEL_WIDTH).  The probed point
    therefore goes through the full row-major 3x4 stage_model first; subtracting a raw
    ground from a model-space actor is what put the actor at x~2280 with the stage at +/-1.
    """
    lo = actor.bbox['min']
    hi = actor.bbox['max']
    if not all(math.isfinite(v) for v in lo + hi):
        raise PackError(f'{actor.name}: raw bbox is not finite')
    scale = ACTOR_RAW_WORLD_UNIT * stage_scale
    if not math.isfinite(scale) or scale <= 0.0:
        raise PackError(f'{actor.name}: actor scale {scale} is not positive')
    if len(stage_model) < 12:
        raise PackError(f'{actor.name}: stage model has {len(stage_model)} floats, '
                        'expected a row-major 3x4')
    gx = (stage_model[0] * ground['x'] + stage_model[1] * ground['y']
          + stage_model[2] * ground['z'] + stage_model[3])
    gy = (stage_model[4] * ground['x'] + stage_model[5] * ground['y']
          + stage_model[6] * ground['z'] + stage_model[7])
    gz = (stage_model[8] * ground['x'] + stage_model[9] * ground['y']
          + stage_model[10] * ground['z'] + stage_model[11])
    if not all(math.isfinite(v) for v in (gx, gy, gz)):
        raise PackError(f'{actor.name}: stage model maps the raw ground to '
                        f'{(gx, gy, gz)}')
    cx = (lo[0] + hi[0]) * 0.5
    cz = (lo[2] + hi[2]) * 0.5
    tx = gx - cx * scale
    ty = gy - lo[1] * scale
    tz = gz - cz * scale
    model = [
        scale, 0.0, 0.0, tx,
        0.0, scale, 0.0, ty,
        0.0, 0.0, scale, tz,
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
        'rule': (f'actor raw space x {ACTOR_RAW_WORLD_UNIT} x stage scale, feet on the '
                 f'probed terrain triangle at SDL cameraCheckPos x/z'),
        'actor_raw_world_unit': ACTOR_RAW_WORLD_UNIT,
        'stage_scale': stage_scale,
        'scale': scale,
        'translate': [tx, ty, tz],
        'raw_ground': ground,
        'model_ground': {'x': gx, 'y': gy, 'z': gz},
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


def actor_texture_plan(binding, member: str, mod: ModInfo) -> dict:
    """The REAL visible material sheet set and the per-prim actor batch map.

    Only UV-bearing prims enter the main-colour index buffer.  The 17 em071 bridge prims
    keep their vertices, skin rows and primitive rows but map to None.  A material whose
    every prim is a bridge prim contributes no batch and no texture: the batch count is the
    visible sheet count (<= ACTOR_TEXTURE_MAX), never padded to five.
    """
    if binding is None:
        raise PackError('actor: MRL binding unavailable')
    per_material = binding.material_texture.get(member)
    if not per_material:
        raise PackError(f'actor: no MRL material table for {member}')
    pair = next(((mrl, mats) for mrl, mats in binding.pairs if mrl.member == member), None)
    if pair is None:
        raise PackError(f'actor: no MRL/MOD pair for {member}')
    mrl, mats = pair
    names = mats.material_names
    raw = Counter()
    visible = Counter()
    excluded = Counter()
    sheets: list[int] = []
    rows: list[tuple[int, int, int]] = []
    batch_of: dict[int, int | None] = {}
    for prim in mod.prims:
        mat = (prim.material_bits >> 12) & 0xFFF
        if mat >= len(per_material) or mat >= len(names):
            raise PackError(f'{member}: primitive {prim.index} names material {mat}, outside '
                            f'the {len(names)} MOD materials')
        raw[mat] += 1
        try:
            layout = _vertex_layout.lookup_layout(prim.u20, prim.stride)
        except _vertex_layout.VertexLayoutError as exc:
            raise PackError(f'{member}: primitive {prim.index}: {exc}') from exc
        tex = per_material[mat]
        if not layout.has_uv0:
            batch_of[prim.index] = None
            excluded[mat] += 1
            continue
        if tex is None or not 0 <= tex < mrl.texture_count:
            raise PackError(f'{member}: visible material {names[mat]} has no MRL sheet')
        if tex not in sheets:
            sheets.append(tex)
        visible[mat] += 1
        rows.append((prim.index, mat, tex))
    if not rows:
        raise PackError(f'{member}: no UV-bearing main-colour primitive')
    sheets.sort()
    if len(sheets) > ACTOR_TEXTURE_MAX:
        raise PackError(f'{member}: {len(sheets)} visible sheets exceed ACTOR_TEXTURE_MAX '
                        f'{ACTOR_TEXTURE_MAX}')
    slot_of = {tex: slot for slot, tex in enumerate(sheets)}
    for prim_index, _mat, tex in rows:
        batch_of[prim_index] = slot_of[tex]
    materials = []
    for mat, name in enumerate(names):
        tex = per_material[mat]
        leaf = (mrl.textures[tex].leaf
                if tex is not None and 0 <= tex < mrl.texture_count else None)
        materials.append({'material': mat, 'name': name, 'texture_index': tex,
                          'sheet': leaf, 'raw_prims': raw[mat],
                          'visible_prims': visible[mat], 'excluded_prims': excluded[mat],
                          'batch': (slot_of.get(tex) if visible[mat] and tex is not None
                                    else None)})
    member_paths = []
    for tex in sheets:
        path = binding.texture_of.get((member, tex))
        if path is None:
            raise PackError(f'{member}: MRL sheet {tex} has no member path')
        member_paths.append(path)
    return {'member': member,
            'sheets': [{'texture_index': tex, 'member': binding.texture_of[(member, tex)],
                        'slot': slot_of[tex]} for tex in sheets],
            'member_paths': member_paths, 'batch_of': batch_of, 'materials': materials,
            'raw_prims': len(mod.prims), 'visible_prims': sum(visible.values()),
            'bridge_prims': sum(excluded.values())}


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
        lower = leaf_of(member).lower()
        return any(key in lower for key in SKY_NAME_KEYS)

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
                f'64 texture slots including the five actor sheets')))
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
            'slots': 64,
            'sky_kept': sky_kept,
            'sky_dropped': [d for d in dropped if d.get('sky')],
            'textures_truncated': len(dropped),
            'remap_rule': ('a cut sheet samples the most-referenced kept sheet of its own '
                           'class (sky* vs the rest), never a silently substituted one')}


def build_stage_meshes(arc_path: Path, members: list[tuple[int, str, bytes]],
                       limit: int = STAGE_MERGE_MAX, binding=None, plan: dict | None = None,
                       tex_index_of: dict[tuple[str, int], int] | None = None,
                       placements: dict | None = None):
    """One mesh per (MOD member, MRL sheet), with the SDL placement applied to the vertices.

    Every prim must name a sheet; Scene_Material has no `_m00_` sheet by construction and
    is recorded in `excluded`, not drawn and not claimed lost.  No primitive is silently
    mapped to texture 0.  The five MOD members are all required; a cap failure raises.
    """
    if binding is None or plan is None or tex_index_of is None:
        raise PackError('stage: MRL binding/plan/texture slots are required (no texture-0 '
                        'fallback)')
    material_names = {mrl.member: mm.material_names for mrl, mm in binding.pairs}
    sheetless = {member: set(binding.sheetless_materials.get(member, []))
                 for member in material_names}
    stages: list[MeshBuild] = []
    kept: list[dict] = []
    excluded: list[dict] = []
    geometry_bytes = 0
    for index, name, data in members:
        try:
            mod = parse_mod(data, name, index)
        except PackError as exc:
            raise PackError(f'{arc_path}: {name}: {exc}') from exc
        groups: dict[int, list[Prim]] = {}
        for prim in mod.prims:
            tex = primitive_texture(binding, name, prim)
            if tex is None:
                mat = (prim.material_bits >> 12) & 0xFFF
                names = material_names.get(name, [])
                mat_name = names[mat] if 0 <= mat < len(names) else f'<material {mat}>'
                if mat_name in sheetless.get(name, set()):
                    excluded.append({'member': name, 'prim': prim.index,
                                     'material': mat_name,
                                     'verts': prim.vertex_count,
                                     'tris': prim_triangle_count(data, mod, prim),
                                     'reason': 'no MRL sheet (Scene_Material); not drawn'})
                    continue
                raise PackError(f'{name}: primitive {prim.index} material {mat_name} has no '
                                'MRL sheet')
            key = plan['remap'].get((name, tex), (name, tex))
            slot = tex_index_of.get(key)
            if slot is None:
                raise PackError(f'{name}: no pack texture slot for {(name, tex)}')
            groups.setdefault(slot, []).append(prim)
        leaf = name.split('\\')[-1]
        offset = (placements or {}).get(leaf, {}).get('pos', [0.0, 0.0, 0.0])
        for slot in sorted(groups):
            prims = groups[slot]
            label = f'{leaf}-t{slot}'
            mesh = build_mesh(label, arc_path, mod, data, slot, 0.0, prims)
            translate_mesh(mesh, offset)
            geom = len(mesh.verts) * VERTEX_STRIDE_OUT + len(mesh.indices) * 2
            if len(stages) >= STAGE_MOD_COUNT_MAX:
                raise PackError(f'{arc_path}: more than {STAGE_MOD_COUNT_MAX} sheet meshes')
            if geometry_bytes + geom > limit:
                raise PackError(f'{arc_path}: merged geometry would pass {limit} B')
            geometry_bytes += geom
            stages.append(mesh)
            kept.append({'member': name, 'source_entry_index': index,
                         'member_bytes': len(data), 'prim_count': len(prims),
                         'verts': len(mesh.verts), 'indices': len(mesh.indices),
                         'tris': mesh.triangles, 'texture_index': mesh.texture_index,
                         'geometry_bytes': geom, 'bbox': mesh.bbox,
                         'placement': offset})
    if not stages:
        raise PackError(f'{arc_path}: no stage mesh was built')
    return stages, kept, [], geometry_bytes, excluded


def translate_mesh(mesh: MeshBuild, offset) -> None:
    tx, ty, tz = (float(offset[0]), float(offset[1]), float(offset[2]))
    if tx == 0.0 and ty == 0.0 and tz == 0.0:
        return
    mesh.verts = [(v[0] + tx, v[1] + ty, v[2] + tz, v[3], v[4], v[5])
                  for v in mesh.verts]
    lo = [min(v[k] for v in mesh.verts) for k in range(3)]
    hi = [max(v[k] for v in mesh.verts) for k in range(3)]
    mesh.bbox = bbox_dict(lo, hi)
    mesh.manifest['bbox'] = mesh.bbox
    mesh.manifest['placed_offset'] = [tx, ty, tz]
    for prim in mesh.manifest['prims']:
        bb = prim.get('position_bbox')
        if not bb:
            continue
        for side in ('min', 'max'):
            bb[side] = [bb[side][k] + (tx, ty, tz)[k] for k in range(3)]
        bb['center'] = [(bb['min'][k] + bb['max'][k]) * 0.5 for k in range(3)]


def probe_ground(stages: list[MeshBuild], seed, sky_slots: set[int],
                 prefer_member: str | None = None) -> dict:
    """Real triangle probe at seed x/z; no floating actor, no invented height."""
    x = float(seed[0])
    z = float(seed[2])
    pools = []
    if prefer_member is not None:
        pools.append([m for m in stages
                      if m.member == prefer_member and m.texture_index not in sky_slots])
    pools.append([m for m in stages if m.texture_index not in sky_slots])
    for pool in pools:
        best = None
        for mesh in pool:
            verts = mesh.verts
            idx = mesh.indices
            for t in range(0, len(idx), 3):
                a = verts[idx[t]]
                b = verts[idx[t + 1]]
                c = verts[idx[t + 2]]
                den = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2])
                if abs(den) < 1e-9:
                    continue
                l1 = ((b[2] - c[2]) * (x - c[0]) + (c[0] - b[0]) * (z - c[2])) / den
                l2 = ((c[2] - a[2]) * (x - c[0]) + (a[0] - c[0]) * (z - c[2])) / den
                l3 = 1.0 - l1 - l2
                if l1 < -1e-6 or l2 < -1e-6 or l3 < -1e-6:
                    continue
                y = l1 * a[1] + l2 * b[1] + l3 * c[1]
                if best is None or y > best['y']:
                    best = {'x': x, 'z': z, 'y': y, 'rule': 'triangle-hit',
                            'member': mesh.member, 'triangle': t // 3}
        if best is not None:
            return best
    best_vertex = None
    for mesh in stages:
        if mesh.texture_index in sky_slots:
            continue
        for v in mesh.verts:
            d2 = (v[0] - x) ** 2 + (v[2] - z) ** 2
            if best_vertex is None or d2 < best_vertex[0]:
                best_vertex = (d2, v[0], v[1], v[2], mesh.member)
    if best_vertex is not None and best_vertex[0] <= GROUND_PROBE_RADIUS * GROUND_PROBE_RADIUS:
        return {'x': best_vertex[1], 'z': best_vertex[3], 'y': best_vertex[2],
                'rule': 'nearest-vertex', 'distance': math.sqrt(best_vertex[0]),
                'member': best_vertex[4]}
    raise PackError(f'stage: no terrain triangle/vertex near the actor seed ({x},{z})')


def stage_playable_core(stages: list[MeshBuild], main_member: str, sky_slots: set[int],
                        textures: list[TexInfo]) -> dict:
    """Main-MOD, non-sky core: anchor = largest-vertex terrain prim (iseki05).

    The 936k union bbox was sky07's own bbox, not the terrain.  This core is a framing
    heuristic, not an asset-exact region boundary: the main MOD's non-sky prims whose 3-D
    bbox centre is within one anchor diagonal of the anchor.  Every map component still
    shares the same world scale/translation.
    """
    rows = []
    for mesh in stages:
        if mesh.member != main_member or mesh.texture_index in sky_slots:
            continue
        sheet = (textures[mesh.texture_index].member.split('\\')[-1]
                 if mesh.texture_index < len(textures) else '?')
        for prim in mesh.manifest['prims']:
            bb = prim.get('position_bbox')
            if prim.get('skipped') or not bb:
                continue
            rows.append({'prim': prim['index'], 'sheet': sheet, 'verts': prim['vertex_count'],
                         'diag': bb['diagonal'], 'center': bb['center'], 'bbox': bb})
    if not rows:
        raise PackError('stage: no non-sky main-MOD primitive for the playable core')
    anchor = max(rows, key=lambda r: r['verts'])
    core = [r for r in rows
            if math.dist(r['center'], anchor['center']) <= anchor['diag']]
    lo = [min(r['bbox']['min'][k] for r in core) for k in range(3)]
    hi = [max(r['bbox']['max'][k] for r in core) for k in range(3)]
    return {'anchor': {'prim': anchor['prim'], 'sheet': anchor['sheet'],
                       'verts': anchor['verts'], 'diagonal': anchor['diag'],
                       'center': anchor['center']},
            'prims': len(core), 'verts': sum(r['verts'] for r in core),
            'bbox': bbox_dict(lo, hi),
            'rule': ('main MOD, non-sky; anchor = largest-vertex terrain prim; include a '
                     'prim when its 3-D bbox centre is within 1x the anchor diagonal')}


def stage_shared_model(stages: list[MeshBuild], core_bbox: dict) -> tuple[list[float], dict]:
    """One model matrix for every map component, scaled/centred on the PLAYABLE core."""
    lo = core_bbox['min']
    hi = core_bbox['max']
    if not all(math.isfinite(v) for v in lo + hi):
        raise PackError('stage: the playable-core bbox is not finite')
    centre = [(lo[k] + hi[k]) * 0.5 for k in range(3)]
    extent = max(hi[k] - lo[k] for k in range(3))
    if not math.isfinite(extent) or extent <= 0.0:
        raise PackError('stage: the playable-core bbox has zero/non-finite extent')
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
               prims: list[Prim] | None = None,
               batch_of: dict[int, int | None] | None = None) -> MeshBuild:
    """One MeshBuild.  `batch_of` maps an actor prim to its material-sheet slot; a None
    value keeps its vertices/skin row but excludes it from the main-colour index buffer.
    Without `batch_of` every prim is one group (a stage sheet mesh)."""
    prim_list = list(mod.prims if prims is None else prims)
    if not prim_list:
        raise PackError(f'{name}: empty primitive list')
    choices = []
    for prim in prim_list:
        choices.append(choose_position(data, mod, prim))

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
    batch_indices: dict[int, list[int]] = {}
    prim_manifest = []
    prim_base: dict[int, int] = {}
    uv_reading_count = Counter()
    uv_source_count = Counter()
    position_rules = Counter()
    total_triangles = 0
    excluded_triangles = 0
    total_degenerate = 0
    total_oob = 0

    for i, prim in enumerate(prim_list):
        choice = choices[i]
        position_rules[choice['rule']] += 1
        try:
            layout = _vertex_layout.lookup_layout(prim.u20, prim.stride)
        except _vertex_layout.VertexLayoutError as exc:
            raise PackError(f'{name}: primitive {prim.index}: {exc}') from exc
        group = None if batch_of is None else batch_of.get(prim.index)
        draw = batch_of is None or group is not None
        group_key = 0 if group is None else group
        if choice['kind'] is None:
            prim_manifest.append({
                'index': prim.index,
                'vertex_count': prim.vertex_count,
                'stride': prim.stride,
                'vtype': prim.vtype,
                'fvf': prim.u20,
                'layout': layout.ia,
                'vertex_start': prim.vertex_start,
                'vertex_buffer_offset': prim.vertex_buffer_offset,
                'face_start': prim.face_start,
                'face_count': prim.face_count,
                'position_rule': choice['rule'],
                'block_match': False,
                'position_candidates': choice['candidates'],
                'skipped': True,
                'drawn': False,
                'uv_source': None,
                'triangle_count': 0,
            })
            continue

        points = choice['points']
        if layout.has_uv0:
            uvs = []
            for k in range(prim.vertex_count):
                try:
                    uvs.append(_vertex_layout.read_uv0(
                        data, prim.base + k * prim.stride, layout))
                except _vertex_layout.VertexLayoutError as exc:
                    raise PackError(f'{name}: primitive {prim.index} UV0: {exc}') from exc
            uv_source = 'native-fvf'
        else:
            uvs = [(0.0, 0.0)] * prim.vertex_count
            uv_source = 'no-uv0'
            if draw:
                raise PackError(f'{name}: primitive {prim.index} is in the main-colour draw '
                                f'but FVF {prim.u20:#010x} has no UV0')
        uv_manifest = {'source': uv_source, 'offset': layout.uv0_offset,
                       'reading': layout.uv0_kind, 'fvf': prim.u20, 'ia': layout.ia,
                       'has_uv0': layout.has_uv0}
        uv_reading_count[layout.uv0_kind or 'none'] += 1
        uv_source_count[uv_source] += 1

        tri = triangulate(data, mod, prim)
        drawn = tri['triangles'] if draw else []
        total_triangles += len(drawn)
        if not draw:
            excluded_triangles += len(tri['triangles'])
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
        if draw:
            batch_indices.setdefault(group_key, []).extend(
                base_vertex + index for tri_indices in drawn for index in tri_indices)
        prim_manifest.append({
            'index': prim.index,
            'vertex_count': prim.vertex_count,
            'stride': prim.stride,
            'vtype': prim.vtype,
            'fvf': prim.u20,
            'layout': layout.ia,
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
            'drawn': draw,
            'excluded_reason': None if draw else 'no UV0 (bridge primitive)',
            'triangle_count': len(drawn),
            'degenerate_dropped': tri['degenerate'],
            'out_of_range_dropped': tri['out_of_range'],
            'strips': tri['strips'],
            'skipped': False,
        })

    if len(verts) > 0xFFFF:
        raise PackError(f'{name}: {len(verts)} vertices do not fit u16 indices')

    indices: list[int] = []
    batches: list[dict] = []
    for group_key in sorted(batch_indices):
        index_offset = len(indices) * 2
        count = len(batch_indices[group_key])
        if count == 0:
            raise PackError(f'{name}: empty index batch {group_key}')
        indices.extend(batch_indices[group_key])
        batches.append({'texture_index': (texture_index if batch_of is None else group_key),
                        'index_offset': index_offset, 'index_count': count})
    if len(indices) != 3 * total_triangles:
        raise PackError(f'{name}: {len(indices)} indices for {total_triangles} drawn '
                        f'triangles')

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
        'excluded_triangle_count': excluded_triangles,
        'index_count': len(indices),
        'batches': batches,
        'positions': {
            'rules': dict(position_rules),
            'block_rule': ('per-prim 144-byte transform blocks' if len(mod.blocks) == mod.prim_count
                           else f'{len(mod.blocks)} transform blocks for {mod.prim_count} prims: no per-prim block mapping'),
        },
        'uv': {
            'rule': ('UV0 from vertex_layout.lookup_layout(prim+0x14, stride); raw f16 pair, '
                     'negative and >1 values kept, no V flip'),
            'sources': dict(uv_source_count),
            'readings': dict(uv_reading_count),
            'score_range': None,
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
                     len(skipped), prim_base=prim_base, batches=batches)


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

def nativeize_textures(textures: list[TexInfo]) -> None:
    """Give every selected sheet its final GXM swizzled level 0, in place.

    `parse_tex()` deliberately keeps returning the tight row-major bytes: the alpha-mask and
    cutout classifiers read THAT stream and their thresholds must not move.  The permutation
    happens here, once, after the slots are chosen and before any blob is written.  It is
    length-preserving and block-for-block, so order/byte counts/role flags are unchanged;
    the only flag that changes is bit 3 (GXM_SWIZZLED).  A sheet that cannot be proved
    (unsupported format/size, wrong length, non-invertible mapping, changed BC block) raises
    and refuses the pack -- there is no legacy-linear fallback.
    """
    for tex in textures:
        if tex.layout_swizzled:
            continue
        try:
            swizzled = _tex_gxm.swizzle_level(tex.level0, tex.width, tex.height,
                                              tex.format_name)
            restored = _tex_gxm.unswizzle_level(swizzled, tex.width, tex.height,
                                                 tex.format_name)
            profile = _tex_gxm.layout_profile(tex.width, tex.height, tex.format_name)
        except _tex_gxm.TexGxmError as exc:
            raise PackError(f'{tex.member}: GXM swizzle refused: {exc}') from exc
        if restored != tex.level0:
            raise PackError(f'{tex.member}: GXM swizzle round-trip changed BC block bytes')
        if len(swizzled) != tex.byte_count:
            raise PackError(f'{tex.member}: GXM-swizzled level 0 is {len(swizzled)} B, '
                            f'expected {tex.byte_count}')
        profile_name = profile.get('profile')
        if profile_name != TEX_LAYOUT_PROFILE:
            raise PackError(f'{tex.member}: layout profile {profile_name!r} is not '
                            f'{TEX_LAYOUT_PROFILE!r}')
        tex.gxm_level0 = swizzled
        tex.gxm_sha256 = sha256(swizzled)
        tex.layout_profile = profile
        tex.layout_swizzled = True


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
        # v56: the blob carries the FINAL GXM block order.  A sheet that was never
        # nativeized is refused here instead of silently writing the legacy row-major bytes
        # PSV GXM rejects (0x805b0009); nothing is guessed or retried.
        if not tex.layout_swizzled or tex.gxm_level0 is None:
            raise PackError(f'{tex.member}: no GXM-swizzled level 0; legacy row-major is '
                            f'refused, not guessed')
        if len(tex.gxm_level0) != tex.byte_count:
            raise PackError(f'{tex.member}: GXM-swizzled level 0 is {len(tex.gxm_level0)} B, '
                            f'expected {tex.byte_count}')
        pad(TEXTURE_ALIGN)
        texture_offsets.append(len(blob))
        blob.extend(tex.gxm_level0)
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
        (f'static const GxmSceneActorBatch scene_pack_actor_batches[{len(meshes[0].batches)}]'
         ' = {'),
    ]
    for batch in meshes[0].batches:
        lines.append(f'    {{ {batch["index_offset"]}u, {batch["index_count"]}u, '
                     f'{batch["texture_index"]}u, 0u }},')
    lines += [
        '};',
        (f'static const unsigned int scene_pack_actor_batch_count = '
         f'{len(meshes[0].batches)}u;'),
        (f'static const unsigned int scene_pack_actor_prim_count = '
         f'{stage["actor_prim_count"]}u;'),
        (f'static const unsigned int scene_pack_actor_bridge_prims = '
         f'{stage["actor_bridge_prims"]}u;'),
        '',
        ('/* v56: six fields, layout unchanged.  flags bit 3 = the bytes are in GXM\'s\n'
         '   swizzled UBC block order; the renderer refuses a sheet without it. */'),
        f'static const GxmSceneTexture scene_pack_textures[{len(textures)}] = {{',
    ]
    for tex, offset in zip(textures, texture_offsets, strict=True):
        lines.append(f'    {{ {offset}u, {tex.byte_count}u, {tex.width}u, '
                     f'{tex.height}u, {tex.format_code}u, '
                     f'{tex.flags}u }},')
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
        f'static const unsigned int scene_pack_stage_scene_prims = {stage["scene_prims"]}u;',
        '',
        'static const float scene_pack_stage_playable_bbox[6] = {',
        '    ' + ', '.join(fmt_float(value) for value in stage['playable_bbox']),
        '};',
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
    # v47: six fields -- data_offset, byte_count, width, height, format, flags.
    # v56: bit 0 = alpha mask, bit 1 = cutout, bit 2 = sky, bit 3 = GXM swizzled block
    # order.  The reverse check refuses a header without bit 3.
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
    if info.header_data_size < info.level_sizes[0]:
        errors.append(f'{info.member}: TEX payload {info.header_data_size} B is smaller '
                      f'than the stored level 0 ({info.level_sizes[0]} B)')
    if sha256(info.level0_raw) != info.raw_sha256:
        errors.append(f'{info.member}: stored level-0 hash differs from the parsed source')
    if sha256(info.level0) != info.linear_sha256:
        errors.append(f'{info.member}: linearized level-0 hash differs from the parsed block copy')
    if not info.layout_swizzled or info.gxm_level0 is None:
        errors.append(f'{info.member}: no GXM-swizzled level 0 (legacy row-major refused)')
    else:
        if len(info.gxm_level0) != info.byte_count:
            errors.append(f'{info.member}: GXM-swizzled level 0 is '
                          f'{len(info.gxm_level0)} B, byte_count says {info.byte_count}')
        if sha256(info.gxm_level0) != info.gxm_sha256:
            errors.append(f'{info.member}: GXM-swizzled level-0 hash differs from the '
                          f'parsed permutation')
        try:
            restored = _tex_gxm.unswizzle_level(info.gxm_level0, info.width, info.height,
                                                info.format_name)
        except _tex_gxm.TexGxmError as exc:
            errors.append(f'{info.member}: GXM swizzle is not invertible: {exc}')
        else:
            if restored != info.level0:
                errors.append(f'{info.member}: unswizzled bytes differ from the tight '
                              f'row-major BC blocks')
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
        'source_level0_bytes': info.level_sizes[0],
        'raw_sha256': info.raw_sha256,
        'linear_sha256': info.linear_sha256,
        'gxm_sha256': info.gxm_sha256,
        'gxm_swizzled_bytes': len(info.gxm_level0) if info.gxm_level0 is not None else 0,
        'layout_profile': info.layout_profile,
        'layout_swizzled': bool(info.layout_swizzled),
        'data_offset': offset,
        'data_offset_aligned': True,
        'header_data_size': info.header_data_size,
        'mip_levels': info.levels,
        'mask': bool(info.mask),
        'cutout': bool(info.cutout),
        'sky': bool(info.sky),
        'flags': info.flags,
        'mask_evidence': info.mask_evidence,
        'cutout_evidence': info.cutout_evidence,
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
        if not tex.layout_swizzled or tex.gxm_level0 is None:
            errors.append(f'{tex.member}: no GXM-swizzled level 0')
        elif len(tex.gxm_level0) != tex.byte_count:
            errors.append(f'{tex.member}: GXM-swizzled level0 is {len(tex.gxm_level0)} B, '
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
            if stage_scalars['scene_pack_stage_mods'] != stage['mods']:
                errors.append(f'reverse: scene_pack_stage_mods '
                              f'{stage_scalars["scene_pack_stage_mods"]} != {stage["mods"]} '
                              f'stage MOD members')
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
                abs(a - b) > 1e-6
                for a, b in zip(model, meshes[i].model, strict=True)):
            errors.append(f'reverse: {name} model matrix differs from manifest')
        if values.texture_index >= len(header_textures):
            errors.append(f'reverse: {name} texture_index out of range')
    batch_block = re.search(r'scene_pack_actor_batches\[(\d+)\] = \{(.*?)\n\};', text,
                            re.DOTALL)
    stage_info = stage if stage is not None else {}
    if not batch_block:
        errors.append('reverse: scene_pack_actor_batches initializer not found')
    else:
        batch_count = int(batch_block.group(1))
        batches = []
        for match in re.finditer(r'\{\s*(\d+)u,\s*(\d+)u,\s*(\d+)u,\s*0u\s*\}',
                                 batch_block.group(2)):
            batches.append(tuple(int(match.group(i)) for i in range(1, 4)))
        if batch_count != len(meshes[0].batches) or batch_count != len(batches):
            errors.append(f'reverse: {batch_count} actor batches in the header, expected '
                          f'{len(meshes[0].batches)}')
        expected = [(b['index_offset'], b['index_count'], b['texture_index'])
                    for b in meshes[0].batches]
        if batches != expected:
            errors.append('reverse: actor batch table differs from meshes[0].batches')
        total = 0
        for offset, count, tex_index in batches:
            if count == 0 or offset % 2 or offset + count * 2 > len(meshes[0].indices) * 2:
                errors.append(f'reverse: actor batch {offset}+{count} is empty/misaligned/'
                              'outside mesh0')
            if tex_index >= len(header_textures):
                errors.append(f'reverse: actor batch texture {tex_index} out of range')
            total += count
        if total != len(meshes[0].indices):
            errors.append(f'reverse: actor batches cover {total} indices, mesh0 has '
                          f'{len(meshes[0].indices)}')
        for scalar, value in (('scene_pack_actor_batch_count', batch_count),
                              ('scene_pack_actor_prim_count', stage_info['actor_prim_count']),
                              ('scene_pack_actor_bridge_prims',
                               stage_info['actor_bridge_prims']),
                              ('scene_pack_stage_scene_prims', stage_info['scene_prims'])):
            match = re.search(scalar + r' = (\d+)u;', text)
            if not match or int(match.group(1)) != value:
                errors.append(f'reverse: {scalar} differs from the pack')
        bbox = re.search(r'scene_pack_stage_playable_bbox\[6\] = \{([^}]*)\};', text)
        if not bbox:
            errors.append('reverse: scene_pack_stage_playable_bbox not found')
        else:
            values = [float(token.strip().rstrip('f'))
                      for token in bbox.group(1).split(',') if token.strip()]
            if len(values) != 6 or any(abs(a - b) > 1e-6 for a, b in
                                       zip(values, stage_info['playable_bbox'], strict=True)):
                errors.append('reverse: playable bbox differs from the pack')
        if not all(index < len(meshes[0].verts) for index in meshes[0].indices):
            errors.append('reverse: actor index >= mesh0 vertex_count')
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
                                                       tex.format_code, tex.flags):
            errors.append(f'reverse: texture{i} header fields differ from the source')
        if (flags & TEX_FLAG_GXM_SWIZZLED) == 0:
            errors.append(f'reverse: texture{i} header layout flag is not GXM_SWIZZLED')
        if not tex.layout_swizzled or tex.gxm_level0 is None:
            errors.append(f'reverse: texture{i} has no GXM-swizzled source bytes')
            continue
        final_bytes = blob[offset:offset + byte_count]
        if sha256(final_bytes) != tex.gxm_sha256:
            errors.append(f'reverse: texture{i} blob hash differs from the GXM-swizzled '
                          f'source')
        if tex.level0_raw == tex.level0 and tex.level_sizes[0] != tex.byte_count:
            errors.append(f'reverse: texture{i} raw/linear bytes are indistinguishable')
        if final_bytes != tex.gxm_level0:
            errors.append(f'reverse: texture{i} bytes differ from the GXM-swizzled source')
        try:
            restored = _tex_gxm.unswizzle_level(final_bytes, tex.width, tex.height,
                                                tex.format_name)
        except _tex_gxm.TexGxmError as exc:
            errors.append(f'reverse: texture{i} cannot be unswizzled: {exc}')
        else:
            if restored != tex.level0:
                errors.append(f'reverse: texture{i} unswizzled bytes differ from the '
                              f'parsed BC blocks')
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

        # ---- fixed stage: no ranking; stage/m24d/a01.arc is the integrated area ------
        print(f'stage: fixed {STAGE_ARC} (5 MOD members, SDL placement, pack budget '
              f'{PACK_MAX_BYTES} B)')

        # ---- actor: real visible material sheets, one skinned mesh ----------------
        try:
            enemy_binding = _mrl_bind.load_stage(enemy_arc_path)
        except (_mrl_bind.MrlBindError, ArcError, OSError, struct.error) as exc:
            raise PackError(f'actor: MRL binding unavailable: {exc}') from exc
        actor_plan = actor_texture_plan(enemy_binding, enemy_mod_name, enemy_mod)
        actor_textures = [tex_member_info(enemy_arc, enemy_cache, path)
                          for path in actor_plan['member_paths']]
        monster = build_mesh('em071_00', enemy_arc_path, enemy_mod, enemy_mod_data,
                             0, 0.0, batch_of=actor_plan['batch_of'])
        if len(monster.verts) != 10512:
            raise PackError(f'actor: {len(monster.verts)} mesh0 vertices, expected 10512')
        if not actor_textures or len(monster.batches) != len(actor_textures):
            raise PackError(f'actor: {len(monster.batches)} batches for '
                            f'{len(actor_textures)} visible sheets')
        if any(batch['index_count'] == 0 for batch in monster.batches):
            raise PackError('actor: an empty material batch is not allowed')
        if len(actor_textures) > ACTOR_TEXTURE_MAX:
            raise PackError(f'actor: {len(actor_textures)} visible sheets > '
                            f'{ACTOR_TEXTURE_MAX}')
        monster.texture_index = 0
        enemy_tex = actor_textures[0]

        # ---- fixed stage: all five MOD members, SDL placement ---------------------
        stage_arc_path = arc_root / STAGE_ARC
        if not stage_arc_path.is_file():
            raise PackError(f'{stage_arc_path}: the fixed stage arc is missing')
        arc = Arc(stage_arc_path)
        cache: dict[int, bytes] = {}
        members = pick_mod_members(arc, cache, str(stage_arc_path))
        if len(members) != 5:
            raise PackError(f'{stage_arc_path}: {len(members)} MOD members, expected 5')
        try:
            binding = _mrl_bind.load_stage(stage_arc_path)
        except (_mrl_bind.MrlBindError, ArcError, OSError, struct.error) as exc:
            raise PackError(f'stage: MRL binding unavailable: {exc}') from exc
        if binding is None or not binding.bound:
            raise PackError('stage: MRL binding is not complete; refusing a texture-0 fallback')
        sdl_members = {}
        for entry in arc.entries:
            if entry.index not in cache:
                cache[entry.index] = arc.member_data(entry)
            if cache[entry.index][:4] == b'SDL\0':
                sdl_members[entry.name] = cache[entry.index]
        leaves = [name.split('\\')[-1] for _i, name, _d in members]
        try:
            placements, placement_evidence = _scene_layout.find_placements(sdl_members, leaves)
            camera_pos, camera_evidence = _scene_layout.camera_check_pos(sdl_members)
        except _scene_layout.SceneLayoutError as exc:
            raise PackError(f'stage: SDL placement: {exc}') from exc
        by_member = tex_by_member(arc, cache)
        stage_geom_estimate = 0
        for index, name, data in members:
            mod = parse_mod(data, name, index)
            stage_geom_estimate += sum(p.vertex_count * VERTEX_STRIDE_OUT + p.face_count * 2
                                       for p in mod.prims)
        reserve_bytes = (len(monster.verts) * VERTEX_STRIDE_OUT + len(monster.indices) * 2
                         + sum(align_up(t.byte_count, TEXTURE_ALIGN) + TEXTURE_ALIGN
                               for t in actor_textures)
                         + stage_geom_estimate)
        plan = stage_texture_plan(binding, members, by_member, reserve_bytes)
        if plan['dropped']:
            raise PackError('stage: sheets cut by the pack budget: '
                            + ', '.join(record['name'] for record in plan['dropped']))
        stage_textures = [by_member[member] for member in plan['kept_members']]
        textures = actor_textures + stage_textures
        # v56: the selected sheets are permuted once, before any blob is written.  The
        # classifiers above already consumed tex.level0 (tight row-major); parse_tex's
        # return value is not changed.  Lengths and role flags are preserved.
        nativeize_textures(textures)
        tex_index_of: dict[tuple[str, int], int] = {}
        for pos, member in enumerate(plan['kept_members']):
            for key in plan['member_keys'][member]:
                tex_index_of[key] = len(actor_textures) + pos
        stage_meshes, stage_mods, stage_dropped, stage_bytes, scene_excluded = \
            build_stage_meshes(stage_arc_path, members, binding=binding, plan=plan,
                               tex_index_of=tex_index_of, placements=placements)
        sky_slots = {i for i, tex in enumerate(textures) if tex.sky}
        playable = stage_playable_core(stage_meshes, members[0][1], sky_slots, textures)
        stage_model, stage_model_bbox = stage_shared_model(stage_meshes, playable['bbox'])
        seed = camera_pos if camera_pos is not None else [
            (playable['bbox']['min'][0] + playable['bbox']['max'][0]) * 0.5, 0.0,
            (playable['bbox']['min'][2] + playable['bbox']['max'][2]) * 0.5]
        ground = probe_ground(stage_meshes, seed, sky_slots, prefer_member=members[0][1])
        place_actor_in_map(monster, stage_model, stage_model[0], ground)
        # Hard gate: the actor's raw feet, through its own model matrix, must land exactly
        # where the shared stage model puts the raw ground; and the actor's model bbox must
        # really overlap the union of the stage meshes' model bboxes.  Both numbers are
        # computed from the matrices/bboxes just built -- nothing is asserted as a constant.
        raw_lo = monster.bbox['min']
        raw_hi = monster.bbox['max']
        feet_raw = [(raw_lo[0] + raw_hi[0]) * 0.5, raw_lo[1],
                    (raw_lo[2] + raw_hi[2]) * 0.5]
        am = monster.model
        feet_model = [
            am[0] * feet_raw[0] + am[1] * feet_raw[1] + am[2] * feet_raw[2] + am[3],
            am[4] * feet_raw[0] + am[5] * feet_raw[1] + am[6] * feet_raw[2] + am[7],
            am[8] * feet_raw[0] + am[9] * feet_raw[1] + am[10] * feet_raw[2] + am[11],
        ]
        expected_ground = [
            stage_model[0] * ground['x'] + stage_model[1] * ground['y']
            + stage_model[2] * ground['z'] + stage_model[3],
            stage_model[4] * ground['x'] + stage_model[5] * ground['y']
            + stage_model[6] * ground['z'] + stage_model[7],
            stage_model[8] * ground['x'] + stage_model[9] * ground['y']
            + stage_model[10] * ground['z'] + stage_model[11],
        ]
        feet_error = max(abs(a - b) for a, b in
                         zip(feet_model, expected_ground, strict=True))
        stage_lo = [min(mesh.model_bbox['min'][k] for mesh in stage_meshes)
                    for k in range(3)]
        stage_hi = [max(mesh.model_bbox['max'][k] for mesh in stage_meshes)
                    for k in range(3)]
        actor_lo = monster.model_bbox['min']
        actor_hi = monster.model_bbox['max']
        actor_on_stage = all(actor_lo[k] <= stage_hi[k] and actor_hi[k] >= stage_lo[k]
                             for k in range(3))
        if feet_error > 1e-6:
            raise PackError(f'actor: raw feet through actor.model {feet_model} != stage '
                            f'model ground {expected_ground} (max error {feet_error:g} > '
                            '1e-6)')
        if not actor_on_stage:
            raise PackError(f'actor: model bbox {actor_lo}..{actor_hi} does not intersect '
                            f'the stage model bbox {stage_lo}..{stage_hi}')
        placement_gate = {
            'feet_raw': feet_raw,
            'feet_model': feet_model,
            'model_ground': expected_ground,
            'feet_error': feet_error,
            'tolerance': 1e-6,
            'actor_model_bbox': {'min': actor_lo, 'max': actor_hi},
            'stage_model_bbox': {'min': stage_lo, 'max': stage_hi},
            'actor_bbox_intersects_stage_model': actor_on_stage,
        }
        monster.manifest['placement']['model_gate'] = placement_gate
        print(f'actor placement: raw feet {[round(v, 3) for v in feet_raw]} -> model '
              f'{[round(v, 6) for v in feet_model]} (stage model ground '
              f'{[round(v, 6) for v in expected_ground]}, error {feet_error:.2e} <= '
              f'1e-6); model bbox intersects stage: {actor_on_stage}')
        stage_uv = {
            'derived': 0,
            'prims': sum(len(mesh.manifest['prims']) for mesh in stage_meshes),
            'share': 0.0, 'rule': 'native-fvf', 'tiles': 0,
            'readings': {'f16': sum(len(mesh.manifest['prims']) for mesh in stage_meshes)},
            'binding': 'MRL material -> sheet (mrl_bind); UV0 from vertex_layout',
            'note': 'raw UV0, no scan/coherence/derived/planar rewrite',
        }
        first_stage = next((tex for tex in stage_textures
                            if GROUND_NAME_KEY in tex.member.lower()),
                           next((tex for tex in stage_textures if not tex.sky),
                                stage_textures[0]))
        first_sky = next((tex for tex in stage_textures if tex.sky), first_stage)
        chosen = {
            'arc': STAGE_ARC, 'mod_members': len(members), 'mods_merged': len(stage_meshes),
            'mods_truncated': 0, 'stage_geometry_bytes': stage_bytes,
            'vertex_count': sum(len(mesh.verts) for mesh in stage_meshes),
            'triangle_count': sum(mesh.triangles for mesh in stage_meshes),
            'skipped_prims': sum(mesh.skipped for mesh in stage_meshes),
            'stage_uv': {key: stage_uv[key] for key in
                         ('derived', 'prims', 'share', 'rule', 'tiles')},
            'ground_texture': first_stage.member, 'sky_texture_rejected': first_sky.member,
            'pack_bytes': 0, 'verdict': 'chosen', 'arc_path': stage_arc_path,
            'members': members, 'mods': stage_mods, 'dropped': stage_dropped,
            'meshes': stage_meshes, 'model': stage_model, 'model_bbox': stage_model_bbox,
            'uv': stage_uv, 'ground_tex': first_stage, 'ground_tied': [],
            'sky_tex': first_sky, 'sky_pool': [], 'sky_rule': 'MRL sky sheet',
            'binding': binding, 'plan': plan, 'textures': textures,
            'tex_index_of': tex_index_of, 'mod_index': members[0][0],
            'mod_name': members[0][1], 'mod_data': members[0][2],
            'mod': parse_mod(members[0][2], members[0][1], members[0][0]),
        }
        trial = {key: chosen[key] for key in
                 ('arc', 'mod_members', 'mods_merged', 'mods_truncated',
                  'stage_geometry_bytes', 'vertex_count', 'triangle_count',
                  'skipped_prims', 'stage_uv', 'ground_texture', 'sky_texture_rejected',
                  'pack_bytes', 'verdict')}
        stage_trials = [trial]
        blob_bytes, _offsets = pack_blob([monster] + stage_meshes, textures)
        chosen['pack_bytes'] = len(blob_bytes)
        stage_trials[0]['pack_bytes'] = chosen['pack_bytes']
        if len(blob_bytes) > PACK_MAX_BYTES:
            raise PackError(f'pack {len(blob_bytes)} B over the {PACK_MAX_BYTES} B budget')
        actor_meta = {'plan': actor_plan, 'textures': actor_textures}
        placement_meta = {'placements': placements, 'evidence': placement_evidence,
                          'camera_check': camera_evidence, 'playable': playable,
                          'scene_excluded': scene_excluded, 'ground': ground,
                          'model_gate': placement_gate}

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
            notes = 'actor sheet' if pos < len(actor_textures) else 'stage sheet'
            print(f'texture[{pos}]: {tex.member.split(chr(92))[-1]:<24} '
                  f'{tex.width}x{tex.height} {tex.format_name} {tex.byte_count} B ({notes})')
        if plan is not None:
            print(f'stage texture_bindings: {len(actor_textures)} actor sheet(s) + '
                  f'{len(textures) - len(actor_textures)} stage sheet(s); '
                  f'{len(plan["member_tris"])} distinct referenced members '
                  f'({len(plan["refs"])} keys), {plan["textures_truncated"]} truncated; '
                  f'{plan["bytes"]} B of sheet bytes (budget {plan["budget"]} B = '
                  f'{PACK_MAX_BYTES} - {plan["reserve_bytes"]} reserved), slots '
                  f'{len(textures)}/{plan["slots"]}')
            print(f'textures truncated: {plan["textures_truncated"]}')
            print('  sheets kept (pack slot order, sky* first then referenced triangles):')
            for pos, _member in enumerate(plan['kept_members']):
                slot = len(actor_textures) + pos
                info = textures[slot]
                print(f'    tex{slot:<2} {info.member.split(chr(92))[-1]:<24} '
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
        print(f'scene: {monster.name} stands on {len(stage_meshes)} sheet meshes over '
              f'{len(chosen["members"])} stage MODs (actor raw unit '
              f'{ACTOR_RAW_WORLD_UNIT} x stage scale, stage width {MODEL_WIDTH})')
        meshes = [monster] + stage_meshes
        pmin = playable['bbox']['min']
        pmax = playable['bbox']['max']
        playable_model = [stage_model[0] * pmin[0] + stage_model[3],
                          stage_model[5] * pmin[1] + stage_model[7],
                          stage_model[10] * pmin[2] + stage_model[11],
                          stage_model[0] * pmax[0] + stage_model[3],
                          stage_model[5] * pmax[1] + stage_model[7],
                          stage_model[10] * pmax[2] + stage_model[11]]
        stage_meta = {
            'mods': len(chosen['members']),
            'truncated': 0,
            'uv_derived': 0,
            'uv_prims': stage_uv['prims'],
            'uv_tiles': 0,
            'sky_texture': min(sky_slots) if sky_slots else 0,
            'sky_prims': sum(len(mesh.manifest['prims']) for mesh in stage_meshes
                             if mesh.texture_index in sky_slots),
            'bindings': len(textures),
            'textures_truncated': 0,
            'actor_prim_count': enemy_mod.prim_count,
            'actor_bridge_prims': actor_plan['bridge_prims'],
            'actor_texture_count': len(actor_textures),
            'scene_prims': len(scene_excluded),
            'playable_bbox': playable_model,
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
                'enemy_textures': [tex.member for tex in actor_textures],
                'members_tsv': str(args.members_tsv),
                'map_arc': str(map_arc_path),
                'map_mod': {'entry_index': map_mod_index, 'member': map_mod_name,
                            'bytes': len(map_mod_data)},
                'map_mods_merged': [mod['member'] for mod in stage_mods],
                'map_texture': map_tex.member,
                'sky_texture': sky_tex.member,
            },
            'native_integration': {
                'actor': {
                    'materials': actor_meta['plan']['materials'],
                    'batches': [{'texture_index': b['texture_index'],
                                 'index_offset': b['index_offset'],
                                 'index_count': b['index_count'],
                                 'triangles': b['index_count'] // 3}
                                for b in monster.batches],
                    'sheet_members': [tex.member for tex in actor_textures],
                    'visible_prims': actor_meta['plan']['visible_prims'],
                    'bridge_prims': actor_meta['plan']['bridge_prims'],
                    'vertices_kept': len(monster.verts),
                },
                'stage': {
                    'arc': STAGE_ARC,
                    'member_count': len(chosen['members']),
                    'members': [{'member': name, 'entry_index': index, 'bytes': len(data),
                                 'placement': placement_meta['placements'].get(
                                     name.split('\\')[-1], {})}
                                for index, name, data in chosen['members']],
                    'placements': placement_meta['evidence'],
                    'camera_check': placement_meta['camera_check'],
                    'playable_core': placement_meta['playable'],
                    'ground': placement_meta['ground'],
                    'actor_model_gate': placement_meta['model_gate'],
                    'scene_excluded': placement_meta['scene_excluded'],
                },
                'textures': {
                    'layout': ('Tegra block-linear -> tight row-major BC1/BC3 '
                               '(tex_blocklinear.py) -> GXM native swizzled UBC block '
                               'order (tex_gxm.py); sceGxmTextureInitSwizzled only, '
                               'flags bit 3 set; legacy row-major refused'),
                    'layout_profile': TEX_LAYOUT_PROFILE,
                    'source_and_linear_hashes': [
                        {'index': i, 'member': tex.member, 'raw_sha256': tex.raw_sha256,
                         'linear_sha256': tex.linear_sha256,
                         'gxm_sha256': tex.gxm_sha256,
                         'gxm_swizzled_bytes': tex.byte_count,
                         'layout_profile': tex.layout_profile,
                         'source_level0_bytes': tex.level_sizes[0],
                         'linear_bytes': tex.byte_count, 'flags': tex.flags}
                        for i, tex in enumerate(textures)],
                },
                'unimplemented': ['grass PGRS', 'items/effects', 'complete fog/lightmap',
                                  'full material alpha rules', 'asset LMT animation'],
            },
            'stage_selection': {
                'rule': f'FIXED {STAGE_ARC}: five MOD members, SDL placement, no ranking',
                'stage_mod_cap_bytes': STAGE_MOD_MAX,
                'stage_merge_cap_bytes': STAGE_MERGE_MAX,
                'stage_mod_count_cap': STAGE_MOD_COUNT_MAX,
                'pack_budget_bytes': PACK_MAX_BYTES,
                'candidates_considered': len(stage_trials),
                'chosen': stage_trials[-1] if stage_trials else None,
                'trials': stage_trials,
                'merge': {
                    'rule': ('all five MOD members of the fixed arc, one mesh per (member, '
                             'MRL sheet), one shared model matrix built from the playable '
                             'core; SDL placement applied to c00/c01; no truncation'),
                    'mod_members': len(chosen['members']),
                    'mods_merged': len(chosen['members']),
                    'sheet_meshes': len(stage_meshes),
                    'mods_truncated': len(stage_dropped),
                    'geometry_bytes': chosen['stage_geometry_bytes'],
                    'geometry_cap_bytes': STAGE_MERGE_MAX,
                    'vertex_count': stage_verts,
                    'triangle_count': stage_tris,
                    'model': chosen['model'],
                    'model_bbox': chosen['model_bbox'],
                    'one_mesh_per_mod_reason': ('one mesh per MOD member x MRL sheet; the '
                                                'masked 10,512-vertex actor stays mesh0'),
                    'segments': stage_mods,
                    'truncated': stage_dropped,
                    'placement_note': ('c00/c01 use their SDL mPos records; main/a00/sky are '
                                       'proved world coordinates; a non-zero mAngle or '
                                       'non-1 mScale would be refused'),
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
                    'packed': bool(sky_slots),
                    'texture_index': min(sky_slots) if sky_slots else None,
                    'member': first_sky.member,
                    'format': first_sky.format_name,
                    'width': first_sky.width,
                    'height': first_sky.height,
                    'byte_count': first_sky.byte_count,
                    'rule': ('sky/cloud/haze sheets from the MRL are packed and drawn in '
                             'the background pass; the CPU gradient stays behind them'),
                    'reason': 'native integration',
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
                'uv': ('native UV0: vertex_layout.lookup_layout(prim+0x14, stride) and '
                       'read_uv0; no scan/coherence/derived/planar rewrite'),
            },
            'checks': {},
        }
        # Actor sheets occupy slots 0..actor_count-1; stage sheets follow in plan order.
        for tex_index, (tex, offset) in enumerate(zip(textures, texture_offsets, strict=True)):
            if tex_index < len(actor_textures):
                role = 'actor-sheet'
            elif tex_index in sky_slots:
                role = 'stage-sky'
            else:
                role = 'stage-sheet'
            manifest['textures'].append({
                'index': tex_index,
                'role': role,
                'source_arc': str(enemy_arc_path if tex_index < len(actor_textures)
                                  else map_arc_path),
                'source_member': tex.member,
                'source_entry_index': tex.entry_index,
                'source_member_bytes': tex.member_size,
                'format_id': tex.format_id,
                'format_name': tex.format_name,
                'width': tex.width,
                'height': tex.height,
                'byte_count': tex.byte_count,
                'source_level0_bytes': tex.level_sizes[0],
                'raw_sha256': tex.raw_sha256,
                'linear_sha256': tex.linear_sha256,
                'gxm_sha256': tex.gxm_sha256,
                'gxm_swizzled_bytes': (len(tex.gxm_level0)
                                       if tex.gxm_level0 is not None else 0),
                'layout_profile': tex.layout_profile,
                'layout_flag': TEX_FLAG_GXM_SWIZZLED,
                'flags': tex.flags,
                'data_offset': offset,
                'mip_levels': tex.levels,
                'mip_table_bytes': tex.mip_table_bytes,
                'header_data_size': tex.header_data_size,
                'self_check': texture_checks[tex_index],
            })
        manifest['texture_plan'] = ({
            'rule': ('every sheet a material names is a candidate; actor sheets occupy the '
                     'first slots, then stage sky* sheets, then referenced triangle count; '
                     f'a cut needs the 64-slot cap or the {PACK_MAX_BYTES} B pack budget'),
            'slots': 64,
            'sheet_budget_bytes': plan['budget'],
            'reserve_bytes': plan['reserve_bytes'],
            'sheet_bytes': plan['bytes'],
            'distinct_members': len(plan['member_tris']),
            'keys': len(plan['refs']),
            'kept': [{'member': member, 'texture_index': len(actor_textures) + pos,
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
            if tex_index < len(actor_textures):
                prims = sum(1 for prim in enemy_mod.prims
                            if actor_plan['batch_of'].get(prim.index) == tex_index)
                tris = sum(batch['index_count'] // 3 for batch in monster.batches
                           if batch['texture_index'] == tex_index)
                names = ['em071_00']
            else:
                prims = sum(len(mesh.manifest['prims']) for mesh in meshes
                            if mesh.texture_index == tex_index)
                tris = sum(mesh.triangles for mesh in meshes
                           if mesh.texture_index == tex_index)
                names = [mesh.name for mesh in meshes if mesh.texture_index == tex_index]
            manifest['texture_bindings'].append({
                'texture_index': tex_index,
                'name': tex.member.split('\\')[-1],
                'member': tex.member,
                'role': manifest['textures'][tex_index]['role'],
                'prims': prims,
                'tris': tris,
                'meshes': names,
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
            'stage_mods_merged': len(chosen['members']),
            'stage_mods_truncated': 0,
            'stage_merge_within_cap': chosen['stage_geometry_bytes'] <= STAGE_MERGE_MAX,
            'stage_sheet_meshes': len(stage_meshes),
            'stage_uv_rule': stage_uv['rule'],
            'actor_visible_sheets': len(actor_textures),
            'actor_batches': len(monster.batches),
            'actor_batches_nonempty': all(batch['index_count'] > 0
                                          for batch in monster.batches),
            'actor_batch_ranges_valid': all(
                batch['index_offset'] % 2 == 0 and
                batch['index_offset'] + batch['index_count'] * 2 <= len(monster.indices) * 2
                for batch in monster.batches),
            'actor_batch_indices_in_range': all(index < len(monster.verts)
                                                for index in monster.indices),
            'actor_vertices_kept': len(monster.verts),
            'actor_feet_on_stage_model':
                placement_gate['feet_error'] <= placement_gate['tolerance'],
            'actor_bbox_intersects_stage_model':
                placement_gate['actor_bbox_intersects_stage_model'],
            'stage_scene_excluded_prims': len(scene_excluded),
            'textures_linearized': all(len(tex.level0) == tex.byte_count and
                                       sha256(tex.level0) == tex.linear_sha256
                                       for tex in textures),
            'textures_gxm_swizzled': all(
                tex.layout_swizzled and tex.gxm_level0 is not None and
                len(tex.gxm_level0) == tex.byte_count and
                sha256(tex.gxm_level0) == tex.gxm_sha256 for tex in textures),
            'texture_gxm_layout_flags': all(
                (tex.flags & TEX_FLAG_GXM_SWIZZLED) != 0 for tex in textures),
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
            'texture_count_within_renderer_slots': len(textures) <= 64,
            'texture_slots': f'{len(textures)}/64',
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
                len({mesh.texture_index for mesh in meshes}
                    | {batch['texture_index'] for batch in monster.batches})
                == len(textures)),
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
        print(f'  stage: fixed {STAGE_ARC}, {len(chosen["members"])} MOD members, '
              f'{len(stage_meshes)} sheet meshes; blob {len(blob)} B <= {PACK_MAX_BYTES} B: '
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
        print(f'  texture slots: {len(textures)}/64 '
              f'({manifest["checks"]["texture_count_within_renderer_slots"]}), '
              f'truncated {stage_meta["textures_truncated"]}')
        for check in texture_checks:
            print(f'  tex {check["name"]:<24} {check["format"]:<3} '
                  f'{check["width"]}x{check["height"]} block={check["block_bytes"]} B '
                  f'bytes={check["byte_count"]} == w*h*bpp={check["expected_byte_count"]} '
                  f'off={check["data_offset"]} ('
                  f'{check["data_offset"] % TEXTURE_ALIGN == 0}): ok={check["ok"]}')
        gxm_ok = manifest['checks']['textures_gxm_swizzled']
        flag_ok = manifest['checks']['texture_gxm_layout_flags']
        print(f'  texture layout: GXM-swizzled {gxm_ok} ({len(textures)} sheets), layout '
              f'flag on every slot {flag_ok}; legacy row-major refused')
        if reverse_errors:
            for line in reverse_errors:
                eprint(f'REVERSE CHECK FAILED: {line}')
            return 1
        print(f'  reverse parse of {header_path.name} -> {pack_path.name}: OK')
        print(f'  reverse: {len(meshes)} meshes, {len(textures)} textures, '
              f'indices agree and GXM-swizzled texture bytes agree (unswizzle == linear)')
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
