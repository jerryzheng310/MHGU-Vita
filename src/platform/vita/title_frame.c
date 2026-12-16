/* title_frame.c -- native GXM frame boundary for decoded original title input.
 *
 * See title_frame.h for the caller contract.  This file owns only the GPU
 * resources listed below; the caller owns the program bytes, the textures and
 * the four vertices.  No generated GXP header, no guest hook and no decoder is
 * referenced here.
 *
 * The hard edges preserved from the accepted v64 scene path:
 *   - native_gxm owns sceGxmInitialize and the context rings; this unit only
 *     borrows the context, exactly like gxm_scene.c.
 *   - two colour blocks are CDRAM and 256 KiB-granular; each is a real
 *     SceGxmColorSurface.  Only the block that is not the verified front is
 *     ever cleared or rendered.
 *   - depth is a real tiled S8D24 surface; the UI state is CULL_NONE, depth
 *     func ALWAYS and depth write disabled on both faces.
 *   - the shader patcher owns private host/UBUF/VUSSE/FUSSE blocks.  Each draw
 *     binds its vertex/fragment program; the NV12 fragment path reserves one
 *     fragment default uniform buffer per draw and writes the caller's three
 *     rows.  A reserved buffer is never re-bound with Set*DefaultUniformBuffer.
 *   - the optional GUI Texture 2D extension uses the same patcher, context and
 *     render target.  Its programs are registered only by
 *     title_frame_enable_gui_2d, never by title_frame_init, so the runtime
 *     Boot/CG initialization is unchanged.  Each GUI draw reserves both
 *     default uniform buffers and writes every slot from the caller's exact
 *     source-size arrays; it too never calls Set*DefaultUniformBuffer.
 *   - EndScene -> sceGxmFinish -> SetFrameBuf(NEXTFRAME) -> WaitSetFrameBuf ->
 *     GetFrameBuf(IMMEDIATE) is the only present sequence.  A mismatch stops
 *     the backend without swapping the front/back indices.
 *
 * This source is compiled offline with the project's ARM flags but has not
 * been run on a Vita here.  A zero return from an SDK call is never reported
 * as a device, visual or original-flow acceptance.
 */
#include "title_frame.h"
#include "native_gxm.h"
#include "render_config.h"

#include <psp2/display.h>
#include <psp2/common_dialog.h>
#include <psp2/kernel/processmgr.h>
extern bool vita_keyboard_active(void);
static struct {
    uint64_t last, start, clear, draw, finish, wait;
    unsigned frames, chars;
} perf;
#include <psp2/gxm.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>

#include <float.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#define TF_W TITLE_FRAME_WIDTH
#define TF_H TITLE_FRAME_HEIGHT
#define TF_COLOR_BYTES (TF_W * TF_H * 4u)
/* LCD scanout needs one physically continuous varange; CDRAM allocates in
 * 256 KiB units, so the real allocation is 0x200000 for the 0x1FE000 payload. */
#define TF_COLOR_ALLOC_BYTES ((TF_COLOR_BYTES + 0x3FFFFu) & ~0x3FFFFu)
#define TF_DEPTH_W ((TF_W + SCE_GXM_TILE_SIZEX - 1u) & ~(SCE_GXM_TILE_SIZEX - 1u))
#define TF_DEPTH_H ((TF_H + SCE_GXM_TILE_SIZEY - 1u) & ~(SCE_GXM_TILE_SIZEY - 1u))
#define TF_DEPTH_BYTES (TF_DEPTH_W * TF_DEPTH_H * 4u)
#define TF_UBUF_BYTES 0x4000u
#define TF_USSE_BYTES 0x10000u
#define TF_HOST_BYTES 0x10000u
/* TF_GEO_BYTES is defined below, after the glyph staging areas it must cover. */
#define TF_VERTICES 4u
#define TF_INDICES 6u
#define TF_GUI_INDICES (6u * TITLE_FRAME_MAX_DRAWS - 2u)
#define TF_GEO_VERTEX_BYTES (TITLE_FRAME_MAX_DRAWS * TF_VERTICES * TITLE_FRAME_VERTEX_STRIDE)
#define TF_GEO_INDEX_OFFSET TF_GEO_VERTEX_BYTES
/* Two immutable u16 index sequences at the start of the index area: RGBA/YUV
 * {0,1,2,0,2,3} and GUI strip/fan {0,1,2,3}.  tf_init_geometry_indices writes
 * them once in init; no frame or draw order rewrites an index afterwards.
 * Both starts are 4-byte aligned in the same uncached geometry block. */
#define TF_GEO_INDEX_RGBA_OFFSET TF_GEO_INDEX_OFFSET
#define TF_GEO_INDEX_GUI_OFFSET (TF_GEO_INDEX_RGBA_OFFSET + TF_INDICES * 2u)
#define TF_GEO_INDEX_BYTES ((TF_INDICES + TF_GUI_INDICES) * 2u)
#define TF_GEO_NEED (TF_GEO_INDEX_OFFSET + TF_GEO_INDEX_BYTES)
/* The GUI extension packs 3+4+2 floats per vertex, 36 bytes, into the same
 * 160-byte per-draw slot (4 * TITLE_FRAME_VERTEX_STRIDE). */
#define TF_GUI_VERTEX_BYTES (TF_VERTICES * TITLE_FRAME_GUI_VERTEX_STRIDE)
/* Exact offline GXP default blocks: VS 104 bytes (26 registers), FS 56 bytes
 * (14 registers).  Evidence: title-gui-2d-gxp-inspect-v3/result.json. */
#define TF_GUI_VS_DEFAULT_BYTES 104u
#define TF_GUI_FS_DEFAULT_BYTES 56u
/* The glyph extension owns a third, separate staging area in the same uncached
 * geometry block, after the immutable index area:
 *   [TF_GEO_GLYPH_VERTEX_OFFSET] expanded stride-32 triangle-list vertices,
 *     allocated forward for the whole frame (s_tf.glyph_used);
 *   [TF_GEO_GLYPH_INDEX_OFFSET]  an immutable u16 ramp 0,1,2,..., written once
 *     by tf_init_geometry_indices and never rewritten.
 * A glyph draw therefore binds the pool base once and passes ramp + used as its
 * index pointer, so the index values it reads are exactly its own vertex
 * numbers; no draw ever rewrites another draw's vertex or an index. */
/* Align glyph staging after the actual strip and index capacity. The
 * resulting geometry block still comes from ordinary Vita USER memory. */
#define TF_GEO_GLYPH_VERTEX_OFFSET ((TF_GEO_NEED + 4095u) & ~4095u)
#define TF_GEO_GLYPH_VERTEX_BYTES \
    (TITLE_FRAME_GLYPH_MAX_VERTICES * TITLE_FRAME_GLYPH_VERTEX_STRIDE)
#define TF_GEO_GLYPH_INDEX_OFFSET \
    (TF_GEO_GLYPH_VERTEX_OFFSET + TF_GEO_GLYPH_VERTEX_BYTES)
#define TF_GEO_GLYPH_INDEX_BYTES (TITLE_FRAME_GLYPH_MAX_VERTICES * 2u)
#define TF_CLEAR_OFFSET ((TF_GEO_NEED + 63u) & ~63u)
_Static_assert(TF_CLEAR_OFFSET + 8u*8u*4u <= TF_GEO_GLYPH_VERTEX_OFFSET, "clear texture in index padding");
#define TF_GEO_BYTES (TF_GEO_GLYPH_INDEX_OFFSET + TF_GEO_GLYPH_INDEX_BYTES)
/* Exact offline glyph GXP blocks and logical sizes (the u32 at +8, which is what
 * sceGxmProgramGetSize returns).  Evidence: the two identical builds in
 * build/native-title-v243/title-glyph-gxp-{a3,b3}; VS 480 bytes = CBGPUParticleTex
 * (48) + CBViewProjection (432), PS 16 bytes = CBHDRFactor. */
#define TF_GLYPH_VS_DEFAULT_BYTES 480u
#define TF_GLYPH_FS_DEFAULT_BYTES 16u
#define TF_GLYPH_VS_GXP_LOGICAL_BYTES 1099u
#define TF_GLYPH_FS_GXP_LOGICAL_BYTES 350u
/* The reviewed glyph IB shape: {i, i+1, i+2, i+3, 0xffff} per quad, so four indices per
 * segment and six expanded vertices per quad. */
#define TF_GLYPH_QUAD_INDICES 4u
#define TF_GLYPH_QUAD_VERTICES 6u
/* sceGxmProgramGetSize returns the GXP container's logical program size (the
 * u32 at +8), not the file/array storage length.  Evidence:
 * docs/evidence/vita-original-shader-audit-v1/emulator-source-v1/SceGxm.cpp:3504..3508
 * returns program->size.  The v3 VS declares 532 bytes in a 532-byte file;
 * the v3 FS declares 626 bytes in a 628-byte file (2-byte trailing storage
 * alignment).  Both checks stay exact; no range or mask is accepted. */
#define TF_GUI_VS_GXP_LOGICAL_BYTES 532u
#define TF_GUI_FS_GXP_LOGICAL_BYTES 626u


typedef char TfVertexSizeCheck[(sizeof(TitleFrameVertex) == TITLE_FRAME_VERTEX_STRIDE) ? 1 : -1];
typedef char TfGeoSizeCheck[(TF_GEO_NEED <= TF_GEO_GLYPH_VERTEX_OFFSET) ? 1 : -1];
typedef char TfGeoIndexAlignCheck[
    ((TF_GEO_INDEX_RGBA_OFFSET % 4u) == 0u &&
     (TF_GEO_INDEX_GUI_OFFSET % 4u) == 0u) ? 1 : -1];
typedef char TfGuiVertexSizeCheck[(sizeof(TitleFrameGui2DVertex) == TITLE_FRAME_GUI_VERTEX_STRIDE) ? 1 : -1];
typedef char TfGuiVertexLayoutCheck[
    (offsetof(TitleFrameGui2DVertex, xyz) == 0u &&
     offsetof(TitleFrameGui2DVertex, rgba) == 12u &&
     offsetof(TitleFrameGui2DVertex, uv) == 28u) ? 1 : -1];
typedef char TfGuiVertexFitsCheck[(TF_GUI_VERTEX_BYTES <= TF_VERTICES * TITLE_FRAME_VERTEX_STRIDE) ? 1 : -1];
typedef char TfGlyphGeoCheck[
    (TF_GEO_INDEX_OFFSET + TF_GEO_INDEX_BYTES <= TF_GEO_GLYPH_VERTEX_OFFSET &&
     TF_GEO_GLYPH_VERTEX_OFFSET % 32u == 0u &&
     TF_GEO_GLYPH_INDEX_OFFSET % 4u == 0u) ? 1 : -1];
typedef char TfGuiUniformLayoutCheck[
    (offsetof(TitleFrameGui2DUniforms, matrix) == 0u &&
     offsetof(TitleFrameGui2DUniforms, world) == 64u &&
     offsetof(TitleFrameGui2DUniforms, proj) == 80u &&
     offsetof(TitleFrameGui2DUniforms, inv_size) == 96u &&
     offsetof(TitleFrameGui2DUniforms, uv_mode) == 104u &&
     offsetof(TitleFrameGui2DUniforms, rect) == 108u &&
     offsetof(TitleFrameGui2DUniforms, scale) == 124u &&
     offsetof(TitleFrameGui2DUniforms, ambient) == 140u &&
     sizeof(TitleFrameGui2DUniforms) == 156u) ? 1 : -1];

typedef enum TfPhase {
    TF_PHASE_EMPTY = 0,
    TF_PHASE_READY,
    TF_PHASE_IN_FRAME,
    TF_PHASE_FAILED,
    TF_PHASE_CLOSED
} TfPhase;

typedef enum TfBlockKind {
    TF_BLK_NONE = 0,
    TF_BLK_GXM,
    TF_BLK_VUSSE,
    TF_BLK_FUSSE
} TfBlockKind;

typedef struct TfBlock {
    SceUID uid;
    void *base;
    SceSize bytes;
    unsigned int usse_offset;
    TfBlockKind kind;
    bool owned;
    bool mapped;
    bool map_uncertain; /* Map/USSEMap returned nonzero; unmap is still attempted. */
} TfBlock;

typedef struct TfHostAlloc {
    unsigned char *base;
    size_t size;
    size_t used;
} TfHostAlloc;

typedef struct TfState {
    TfPhase phase;
    bool borrowed;
    bool retain_gpu; /* EndScene failed: GPU/driver ownership is unknown. */

    SceGxmContext *ctx;
    SceGxmShaderPatcher *patcher;
    SceGxmRenderTarget *rt;
    SceGxmVertexProgram *vp;
    SceGxmFragmentProgram *fp_rgba[2]; /* [0] opaque, [1] src-alpha */
    SceGxmFragmentProgram *fp_yuv[2];

    /* Optional GUI Texture 2D owner.  These are registered only by
     * title_frame_enable_gui_2d, never by title_frame_init. */
    const SceGxmProgram *gui_vs_program; /* borrowed identity for idempotency */
    const SceGxmProgram *gui_fs_program;
    SceGxmShaderPatcherId gui_vs_id;
    SceGxmShaderPatcherId gui_fs_id;
    bool gui_vs_registered;
    bool gui_fs_registered;
    SceGxmVertexProgram *gui_vp;
    SceGxmFragmentProgram *gui_fp[2]; /* [0] opaque, [1] src-alpha */
    const SceGxmProgramParameter *gui_matrix;
    const SceGxmProgramParameter *gui_world;
    const SceGxmProgramParameter *gui_proj;
    const SceGxmProgramParameter *gui_inv_size;
    const SceGxmProgramParameter *gui_rect;
    const SceGxmProgramParameter *gui_mode;
    const SceGxmProgramParameter *gui_scale;
    const SceGxmProgramParameter *gui_ambient;
    unsigned int gui_pos_reg;
    unsigned int gui_color_reg;
    unsigned int gui_uv_reg;
    unsigned int gui_tex_index;
    unsigned int gui_vs_default_bytes;
    unsigned int gui_fs_default_bytes;

    /* Optional glyph (TGPUParticle) owner.  These are registered only by
     * title_frame_enable_glyph, never by title_frame_init, and released by
     * tf_glyph_release_all() in the same order the GUI owner uses. */
    const SceGxmProgram *glyph_vs_program; /* borrowed identity for idempotency */
    const SceGxmProgram *glyph_fs_program;
    SceGxmShaderPatcherId glyph_vs_id;
    SceGxmShaderPatcherId glyph_fs_id;
    bool glyph_vs_registered;
    bool glyph_fs_registered;
    SceGxmVertexProgram *glyph_vp;
    SceGxmFragmentProgram *glyph_fp[2]; /* [0] opaque, [1] src-alpha */
    const SceGxmProgramParameter *glyph_particle;
    const SceGxmProgramParameter *glyph_view_proj;
    const SceGxmProgramParameter *glyph_hdr;
    unsigned int glyph_pos_reg;
    unsigned int glyph_color_reg;
    unsigned int glyph_sprite_reg;
    unsigned int glyph_corner_reg;
    unsigned int glyph_tex_index;
    unsigned int glyph_vs_default_bytes;
    unsigned int glyph_fs_default_bytes;
    /* Expanded glyph vertices already staged in this frame; reset by begin. */
    unsigned int glyph_used;

    SceGxmTexture black;
    TfBlock color[2];
    SceGxmSyncObject *sync[2];
    TfBlock depth;
    TfBlock host;
    TfBlock ubuf;
    TfBlock vusse;
    TfBlock fusse;
    TfBlock geo;

    SceGxmColorSurface color_surface[2];
    SceGxmDepthStencilSurface depth_surface;

    const SceGxmProgramParameter *yuv_row[3];
    unsigned int yuv_default_bytes;
    unsigned int rgba_tex_index;
    unsigned int yuv_tex_y_index;
    unsigned int yuv_tex_uv_index;

    unsigned int front;
    unsigned int back;
    bool front_valid;
    bool display_published;
    bool claim_scanout;
    bool claim_base_valid;
    void *claim_base; /* foreign front observed at the first Begin */

    unsigned int draw_count;
    bool clip_valid;
    TitleFrameClip clip;

    char detail[192];
} TfState;

static TfState s_tf;
static TfHostAlloc s_host;

static void tf_detail_clear(void)
{
    s_tf.detail[0] = '\0';
}

static void tf_detailf(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    (void)sceClibVsnprintf(s_tf.detail, sizeof s_tf.detail, fmt, ap);
    va_end(ap);
    s_tf.detail[sizeof s_tf.detail - 1u] = '\0';
}

static void tf_detail_appendf(const char *fmt, ...)
{
    SceSize used = sceClibStrnlen(s_tf.detail, sizeof s_tf.detail);
    va_list ap;

    if (used >= sizeof s_tf.detail - 1u) {
        return;
    }
    va_start(ap, fmt);
    (void)sceClibVsnprintf(s_tf.detail + used, (SceSize)(sizeof s_tf.detail - used), fmt, ap);
    va_end(ap);
    s_tf.detail[sizeof s_tf.detail - 1u] = '\0';
}

static TitleFrameResult tf_make(TitleFrameStatus status, int native_error)
{
    TitleFrameResult result;

    result.status = status;
    result.native_error = native_error;
    return result;
}

static void tf_display_queue_cb(const void *cb_data)
{
    (void)cb_data;
}

static int tf_block_alloc(TfBlock *block, const char *name, SceSize bytes,
                          SceKernelMemBlockType type, int *native_error)
{
    SceKernelAllocMemBlockOpt opt;
    SceUID uid;
    int rc;

    if (native_error != NULL) {
        *native_error = 0;
    }
    sceClibMemset(block, 0, sizeof *block);
    block->uid = -1;
    sceClibMemset(&opt, 0, sizeof opt);
    opt.size = (SceSize)sizeof opt;
    uid = sceKernelAllocMemBlock(name, type, bytes, &opt);
    if (uid < 0) {
        if (native_error != NULL) {
            *native_error = uid;
        }
        tf_detailf("alloc %s type=0x%08x bytes=%u rc=0x%08x", name, (unsigned)type,
                   (unsigned)bytes, (unsigned)uid);
        return -1;
    }
    block->uid = uid;
    block->bytes = bytes;
    block->owned = true;
    rc = sceKernelGetMemBlockBase(uid, &block->base);
    if (rc != 0 || block->base == NULL) {
        if (native_error != NULL) {
            *native_error = rc;
        }
        tf_detailf("getbase %s uid=%d rc=0x%08x base=%08x", name, (int)uid,
                   (unsigned)rc, (unsigned)(uintptr_t)block->base);
        return -1;
    }
    return 0;
}

static int tf_block_map(TfBlock *block, const char *name, SceGxmMemoryAttribFlags attrib,
                        TfBlockKind kind)
{
    int rc;

    block->kind = kind;
    rc = sceGxmMapMemory(block->base, block->bytes, attrib);
    if (rc != 0) {
        block->map_uncertain = true;
        tf_detailf("map %s base=%08x bytes=%u rc=0x%08x", name,
                   (unsigned)(uintptr_t)block->base, (unsigned)block->bytes,
                   (unsigned)rc);
        return rc;
    }
    block->mapped = true;
    block->map_uncertain = false;
    return 0;
}

static int tf_block_map_usse(TfBlock *block, const char *name, bool vertex_stage)
{
    int rc;

    block->kind = vertex_stage ? TF_BLK_VUSSE : TF_BLK_FUSSE;
    rc = vertex_stage
             ? sceGxmMapVertexUsseMemory(block->base, block->bytes, &block->usse_offset)
             : sceGxmMapFragmentUsseMemory(block->base, block->bytes, &block->usse_offset);
    if (rc != 0) {
        block->map_uncertain = true;
        tf_detailf("map-usse %s base=%08x bytes=%u rc=0x%08x", name,
                   (unsigned)(uintptr_t)block->base, (unsigned)block->bytes,
                   (unsigned)rc);
        return rc;
    }
    block->mapped = true;
    block->map_uncertain = false;
    return 0;
}

static bool tf_block_release(TfBlock *block, const char *name, int *first_error)
{
    int rc;

    if (!block->owned) {
        return true;
    }
    if (block->mapped || block->map_uncertain) {
        if (block->kind == TF_BLK_VUSSE) {
            rc = sceGxmUnmapVertexUsseMemory(block->base);
        } else if (block->kind == TF_BLK_FUSSE) {
            rc = sceGxmUnmapFragmentUsseMemory(block->base);
        } else {
            rc = sceGxmUnmapMemory(block->base);
        }
        if (rc != 0) {
            if (*first_error == 0) {
                *first_error = rc;
            }
            tf_detail_appendf(" %s unmap rc=0x%08x", name, (unsigned)rc);
            return false;
        }
        block->mapped = false;
        block->map_uncertain = false;
        block->kind = TF_BLK_NONE;
    }
    if (block->uid >= 0) {
        rc = sceKernelFreeMemBlock(block->uid);
        if (rc != 0) {
            if (*first_error == 0) {
                *first_error = rc;
            }
            tf_detail_appendf(" %s free uid=%d rc=0x%08x", name, (int)block->uid,
                              (unsigned)rc);
            return false;
        }
        block->owned = false;
        block->uid = -1;
        block->base = NULL;
        block->bytes = 0;
    }
    return true;
}

static void *tf_host_alloc(void *user, SceSize size)
{
    TfHostAlloc *host = (TfHostAlloc *)user;
    size_t aligned;

    if (host->base == NULL) {
        return NULL;
    }
    aligned = (host->used + 15u) & ~(size_t)15u;
    if (aligned + size > host->size) {
        return NULL;
    }
    host->used = aligned + size;
    return host->base + aligned;
}

static void tf_host_free(void *user, void *mem)
{
    (void)user;
    (void)mem;
}

static int tf_get_current(SceDisplayFrameBuf *current)
{
    sceClibMemset(current, 0, sizeof *current);
    current->size = (SceSize)sizeof *current;
    return sceDisplayGetFrameBuf(current, SCE_DISPLAY_SETBUF_IMMEDIATE);
}

static bool tf_is_our_base(const void *base)
{
    return base != NULL &&
           (base == s_tf.color[0].base || base == s_tf.color[1].base);
}

static TitleFrameResult tf_abort_scene(TitleFrameStatus status, int native_error,
                                       const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    (void)sceClibVsnprintf(s_tf.detail, sizeof s_tf.detail, fmt, ap);
    va_end(ap);
    s_tf.detail[sizeof s_tf.detail - 1u] = '\0';

    if (s_tf.phase == TF_PHASE_IN_FRAME && s_tf.ctx != NULL) {
        int end_rc = sceGxmEndScene(s_tf.ctx, NULL, NULL);

        if (end_rc != 0) {
            s_tf.retain_gpu = true;
            tf_detail_appendf(" end-scene rc=0x%08x", (unsigned)end_rc);
        }
        sceGxmFinish(s_tf.ctx);
    }
    s_tf.phase = TF_PHASE_FAILED;
    return tf_make(status, native_error);
}

static bool tf_clip_valid(const TitleFrameClip *clip)
{
    return clip->x0 < clip->x1 && clip->y0 < clip->y1 &&
           clip->x1 <= TF_W && clip->y1 <= TF_H;
}

static void tf_apply_clip(const TitleFrameClip *clip)
{
    if (s_tf.clip_valid &&
        s_tf.clip.x0 == clip->x0 && s_tf.clip.y0 == clip->y0 &&
        s_tf.clip.x1 == clip->x1 && s_tf.clip.y1 == clip->y1) {
        return;
    }
    /* The SDK header documents INSIDE as "clip tiles outside the region".
     * GXM's xMax/yMax are inclusive (the default-region helper maps xMax to the
     * last pixel), so the caller's exclusive x1/y1 become x1-1/y1-1 here. */
    bool full=!clip->x0 && !clip->y0 && clip->x1==TF_W && clip->y1==TF_H;
    sceGxmSetRegionClip(s_tf.ctx, full ? SCE_GXM_REGION_CLIP_NONE : SCE_GXM_REGION_CLIP_INSIDE,
                        clip->x0, clip->y0, clip->x1 - 1u, clip->y1 - 1u);
    s_tf.clip = *clip;
    s_tf.clip_valid = true;
}

static bool tf_y_format_ok(const SceGxmTexture *texture)
{
    SceGxmTextureFormat format = sceGxmTextureGetFormat(texture);

    /* All four put the stored U8 byte in .x; the canonical NV12 Y descriptor is
     * SCE_GXM_TEXTURE_FORMAT_U8_R.  A format whose .x is constant (000R/111R)
     * is refused instead of sampling a fabricated 0/1. */
    return format == SCE_GXM_TEXTURE_FORMAT_U8_R ||
           format == SCE_GXM_TEXTURE_FORMAT_U8_RRRR ||
           format == SCE_GXM_TEXTURE_FORMAT_U8_R000 ||
           format == SCE_GXM_TEXTURE_FORMAT_U8_R111;
}

static bool tf_uv_format_ok(const SceGxmTexture *texture)
{
    SceGxmTextureFormat format = sceGxmTextureGetFormat(texture);

    /* All four present the two stored bytes in .x/.y (GR and GRRR keep the
     * memory order; RGGG swaps it; GRGR also keeps .x/.y).  The 00GR/00RG
     * formats put constants in .x/.y and are refused. */
    return format == SCE_GXM_TEXTURE_FORMAT_U8U8_GR ||
           format == SCE_GXM_TEXTURE_FORMAT_U8U8_GRRR ||
           format == SCE_GXM_TEXTURE_FORMAT_U8U8_RGGG ||
           format == SCE_GXM_TEXTURE_FORMAT_U8U8_GRGR;
}

static bool tf_find_attribute(const SceGxmProgram *program, const char *name,
                              unsigned int components, unsigned int *reg)
{
    const SceGxmProgramParameter *parameter =
        sceGxmProgramFindParameterByName(program, name);

    if (parameter == NULL) {
        tf_detailf("vertex program has no %s", name);
        return false;
    }
    if (sceGxmProgramParameterGetCategory(parameter) != SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE ||
        sceGxmProgramParameterGetType(parameter) != SCE_GXM_PARAMETER_TYPE_F32 ||
        sceGxmProgramParameterGetComponentCount(parameter) != components) {
        tf_detailf("vertex parameter %s is not F32 x %u", name, components);
        return false;
    }
    *reg = sceGxmProgramParameterGetResourceIndex(parameter);
    if (*reg >= SCE_GXM_MAX_VERTEX_ATTRIBUTES) {
        tf_detailf("vertex parameter %s resource=%u exceeds %u", name, *reg,
                   (unsigned)SCE_GXM_MAX_VERTEX_ATTRIBUTES);
        return false;
    }
    return true;
}

static bool tf_find_sampler(const SceGxmProgram *program, const char *name,
                            unsigned int *index)
{
    const SceGxmProgramParameter *parameter =
        sceGxmProgramFindParameterByName(program, name);
    unsigned int resource;

    if (parameter == NULL) {
        tf_detailf("fragment program has no %s", name);
        return false;
    }
    if (sceGxmProgramParameterGetCategory(parameter) != SCE_GXM_PARAMETER_CATEGORY_SAMPLER) {
        tf_detailf("fragment parameter %s is not a sampler", name);
        return false;
    }
    resource = sceGxmProgramParameterGetResourceIndex(parameter);
    if (resource >= SCE_GXM_MAX_TEXTURE_UNITS) {
        tf_detailf("fragment sampler %s resource=%u exceeds %u", name, resource,
                   (unsigned)SCE_GXM_MAX_TEXTURE_UNITS);
        return false;
    }
    *index = resource;
    return true;
}

static bool tf_find_uniform_row(const SceGxmProgram *program, const char *name,
                                const SceGxmProgramParameter **out)
{
    const SceGxmProgramParameter *parameter =
        sceGxmProgramFindParameterByName(program, name);

    if (parameter == NULL) {
        tf_detailf("fragment program has no %s", name);
        return false;
    }
    if (sceGxmProgramParameterGetCategory(parameter) != SCE_GXM_PARAMETER_CATEGORY_UNIFORM ||
        sceGxmProgramParameterGetType(parameter) != SCE_GXM_PARAMETER_TYPE_F32 ||
        sceGxmProgramParameterGetComponentCount(parameter) != 4u) {
        tf_detailf("fragment uniform %s is not a float4", name);
        return false;
    }
    *out = parameter;
    return true;
}

static bool tf_gui_finite_array(const float *values, unsigned int count)
{
    unsigned int i;

    for (i = 0u; i < count; i++) {
        /* False for NaN and both infinities; finite negative values pass. */
        if (!(values[i] >= -FLT_MAX && values[i] <= FLT_MAX)) {
            return false;
        }
    }
    return true;
}

static bool tf_gui_vertices_finite(const TitleFrameGui2DVertex vertices[4])
{
    unsigned int i;

    for (i = 0u; i < 4u; i++) {
        if (!tf_gui_finite_array(vertices[i].xyz, 3u) ||
            !tf_gui_finite_array(vertices[i].rgba, 4u) ||
            !tf_gui_finite_array(vertices[i].uv, 2u)) {
            return false;
        }
    }
    return true;
}

static bool tf_gui_uniforms_finite(const TitleFrameGui2DUniforms *uniforms)
{
    return tf_gui_finite_array(uniforms->matrix, 16u) &&
           tf_gui_finite_array(uniforms->world, 4u) &&
           tf_gui_finite_array(uniforms->proj, 4u) &&
           tf_gui_finite_array(uniforms->inv_size, 2u) &&
           tf_gui_finite_array(uniforms->rect, 4u) &&
           tf_gui_finite_array(uniforms->scale, 4u) &&
           tf_gui_finite_array(uniforms->ambient, 4u);
}

static bool tf_gui_clip_ok(const TitleFrameClip *clip)
{
    /* GXM's region clip selects whole tiles.  A non-aligned edge would be
     * silently widened by the hardware, so it is refused instead. */
    return tf_clip_valid(clip) &&
           (clip->x0 % SCE_GXM_TILE_SIZEX) == 0u &&
           (clip->y0 % SCE_GXM_TILE_SIZEY) == 0u &&
           (clip->x1 % SCE_GXM_TILE_SIZEX) == 0u &&
           (clip->y1 % SCE_GXM_TILE_SIZEY) == 0u;
}

static bool tf_gui_find_attribute(const SceGxmProgram *program, const char *name,
                                  SceGxmParameterSemantic semantic,
                                  unsigned int expected_reg, unsigned int *reg_out)
{
    const SceGxmProgramParameter *parameter =
        sceGxmProgramFindParameterByName(program, name);
    unsigned int reg;

    if (parameter == NULL) {
        tf_detailf("GUI vertex program has no %s", name);
        return false;
    }
    if (sceGxmProgramParameterGetCategory(parameter) != SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE ||
        sceGxmProgramParameterGetType(parameter) != SCE_GXM_PARAMETER_TYPE_F32 ||
        sceGxmProgramParameterGetComponentCount(parameter) != 4u ||
        sceGxmProgramParameterGetArraySize(parameter) != 1u ||
        sceGxmProgramParameterGetSemantic(parameter) != semantic ||
        sceGxmProgramParameterGetSemanticIndex(parameter) != 0u) {
        tf_detailf("GUI attribute %s is not reflected F32 x4 semantic %d index 0",
                   name, (int)semantic);
        return false;
    }
    reg = sceGxmProgramParameterGetResourceIndex(parameter);
    if (reg != expected_reg || reg >= SCE_GXM_MAX_VERTEX_ATTRIBUTES) {
        tf_detailf("GUI attribute %s resource=%u, want %u", name, reg, expected_reg);
        return false;
    }
    *reg_out = reg;
    return true;
}

/* Same reflection contract as tf_gui_find_attribute, but with the semantic index written down,
 * because the glyph vertex stage declares two TEXCOORD attributes (index 0 for the sprite
 * words and index 1 for the corner).  The reflection still reports an F32 x4 slot for the
 * float3/float2 source, exactly as the GUI GXP does; the IA keeps the real component counts. */
static bool tf_glyph_find_attribute(const SceGxmProgram *program, const char *name,
                                    SceGxmParameterSemantic semantic,
                                    unsigned int semantic_index,
                                    unsigned int expected_reg, unsigned int *reg_out)
{
    const SceGxmProgramParameter *parameter =
        sceGxmProgramFindParameterByName(program, name);
    unsigned int reg;

    if (parameter == NULL) {
        tf_detailf("glyph vertex program has no %s", name);
        return false;
    }
    if (sceGxmProgramParameterGetCategory(parameter) != SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE ||
        sceGxmProgramParameterGetType(parameter) != SCE_GXM_PARAMETER_TYPE_F32 ||
        sceGxmProgramParameterGetComponentCount(parameter) != 4u ||
        sceGxmProgramParameterGetArraySize(parameter) != 1u ||
        sceGxmProgramParameterGetSemantic(parameter) != semantic ||
        sceGxmProgramParameterGetSemanticIndex(parameter) != semantic_index) {
        tf_detailf("glyph attribute %s is not reflected F32 x4 semantic %d index %u",
                   name, (int)semantic, semantic_index);
        return false;
    }
    reg = sceGxmProgramParameterGetResourceIndex(parameter);
    if (reg != expected_reg || reg >= SCE_GXM_MAX_VERTEX_ATTRIBUTES) {
        tf_detailf("glyph attribute %s resource=%u, want %u", name, reg, expected_reg);
        return false;
    }
    *reg_out = reg;
    return true;
}

static bool tf_gui_find_uniform(const SceGxmProgram *program, const char *name,
                                unsigned int components, unsigned int elements,
                                unsigned int expected_reg, unsigned int default_regs,
                                const SceGxmProgramParameter **out)
{
    const SceGxmProgramParameter *parameter =
        sceGxmProgramFindParameterByName(program, name);
    unsigned int reg;
    unsigned int span;

    if (parameter == NULL) {
        tf_detailf("GUI program has no %s", name);
        return false;
    }
    if (sceGxmProgramParameterGetCategory(parameter) != SCE_GXM_PARAMETER_CATEGORY_UNIFORM ||
        sceGxmProgramParameterGetType(parameter) != SCE_GXM_PARAMETER_TYPE_F32 ||
        sceGxmProgramParameterGetComponentCount(parameter) != components ||
        sceGxmProgramParameterGetArraySize(parameter) != elements) {
        tf_detailf("GUI uniform %s is not reflected F32 x%u x%u", name, components,
                   elements);
        return false;
    }
    reg = sceGxmProgramParameterGetResourceIndex(parameter);
    if (reg != expected_reg) {
        tf_detailf("GUI uniform %s resource=%u, want %u", name, reg, expected_reg);
        return false;
    }
    /* resource_index is the first 32-bit float slot in the default uniform
     * buffer.  The upload is contiguous, so the bound must be the exact
     * component count (matrix 16, inv_size 2, scalars/vectors exact), not a
     * vec4-rounded element count.  Arrays in this GUI GXP are vec4 only. */
    if (elements > 1u && components != 4u) {
        tf_detailf("GUI uniform %s array is not vec4", name);
        return false;
    }
    span = elements * components;
    if (reg > default_regs || span > default_regs - reg) {
        tf_detailf("GUI uniform %s span %u+%u exceeds %u float slots", name, reg,
                   span, default_regs);
        return false;
    }
    *out = parameter;
    return true;
}

static void tf_init_geometry_indices(void)
{
    /* The only writer of the index area.  The GPU mapping is READ-only and
     * every draw uses one of these two fixed bases, so an RGBA/YUV draw after
     * a GUI draw (or the reverse) cannot inherit a mutated prefix. */
    static const unsigned short rgba_indices[TF_INDICES] = {0u, 1u, 2u, 0u, 2u, 3u};
    unsigned char *base = (unsigned char *)s_tf.geo.base;
    unsigned short *ramp = (unsigned short *)(base + TF_GEO_GLYPH_INDEX_OFFSET);
    unsigned int i;

    sceClibMemcpy(base + TF_GEO_INDEX_RGBA_OFFSET, rgba_indices,
                  (SceSize)sizeof rgba_indices);
    unsigned short *gui = (unsigned short *)(base + TF_GEO_INDEX_GUI_OFFSET);
    for (i = 0; i < TF_GUI_INDICES; i++) {
        unsigned int lane = i % 6u;
        gui[i] = (unsigned short)((i / 6u) * 4u + (lane < 4u ? lane : lane - 1u));
    }
    /* The glyph ramp is the third immutable sequence: ramp[i] == i.  A glyph draw binds the
     * vertex pool base and passes ramp + used, so the values it reads are exactly its own
     * expanded vertex numbers; nothing at draw time writes an index. */
    for (i = 0u; i < TITLE_FRAME_GLYPH_MAX_VERTICES; i++) {
        ramp[i] = (unsigned short)i;
    }
}

static TitleFrameResult tf_programs_init(const TitleFrameConfig *config)
{
    SceGxmShaderPatcherId vs_id = NULL;
    SceGxmShaderPatcherId rgba_id = NULL;
    SceGxmShaderPatcherId yuv_id = NULL;
    SceGxmVertexAttribute attrs[3];
    SceGxmVertexStream stream;
    SceGxmBlendInfo opaque;
    SceGxmBlendInfo src_alpha;
    unsigned int pos_reg;
    unsigned int uv_reg;
    unsigned int color_reg;
    unsigned int vs_default;
    unsigned int rgba_default;
    unsigned int yuv_default;
    int rc;

    /* Validate the raw GXP bytes before any parameter-table walk. */
    rc = sceGxmProgramCheck(config->vertex_program);
    if (rc != 0) {
        tf_detailf("program check vertex rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    rc = sceGxmProgramCheck(config->rgba_fragment_program);
    if (rc != 0) {
        tf_detailf("program check rgba rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    rc = sceGxmProgramCheck(config->yuv_fragment_program);
    if (rc != 0) {
        tf_detailf("program check yuv rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (sceGxmProgramGetType(config->vertex_program) != SCE_GXM_VERTEX_PROGRAM ||
        sceGxmProgramGetType(config->rgba_fragment_program) != SCE_GXM_FRAGMENT_PROGRAM ||
        sceGxmProgramGetType(config->yuv_fragment_program) != SCE_GXM_FRAGMENT_PROGRAM) {
        tf_detailf("program stage mismatch (want vertex, fragment, fragment)");
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }

    vs_default = sceGxmProgramGetDefaultUniformBufferSize(config->vertex_program);
    rgba_default = sceGxmProgramGetDefaultUniformBufferSize(config->rgba_fragment_program);
    yuv_default = sceGxmProgramGetDefaultUniformBufferSize(config->yuv_fragment_program);
    if (vs_default != 0u) {
        tf_detailf("vertex shader has an unexpected default uniform block (%u bytes)",
                   vs_default);
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    if (rgba_default != 0u) {
        tf_detailf("RGBA fragment shader has an unexpected default uniform block (%u bytes)",
                   rgba_default);
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    if (yuv_default < 3u * 4u * (unsigned int)sizeof(float)) {
        tf_detailf("YUV fragment default uniform block is %u bytes, need at least %u",
                   yuv_default, (unsigned)(3u * 4u * sizeof(float)));
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    s_tf.yuv_default_bytes = yuv_default;

    /* The generated title_frame_v GXP reflects in_uv as ATTRIBUTE/F32 with 4
     * components (reg PA4) although the .cg source declares float2.  Evidence:
     * build/native-title-v243/evidence/title-frame-gxp-reflection/stdout.bin
     * ("in_uv", category 0, F32, 4 components, reg 4).  Only this gate accepts
     * that exact reflected width; the active buffer stream keeps 2 components at
     * offset 16 (attrs[1] below) and every other check is unchanged. */
    if (!tf_find_attribute(config->vertex_program, "in_pos", 4u, &pos_reg) ||
        !tf_find_attribute(config->vertex_program, "in_uv", 4u, &uv_reg) ||
        !tf_find_attribute(config->vertex_program, "in_color", 4u, &color_reg)) {
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    if (!tf_find_sampler(config->rgba_fragment_program, "tex", &s_tf.rgba_tex_index) ||
        !tf_find_sampler(config->yuv_fragment_program, "tex_y", &s_tf.yuv_tex_y_index) ||
        !tf_find_sampler(config->yuv_fragment_program, "tex_uv", &s_tf.yuv_tex_uv_index) ||
        !tf_find_uniform_row(config->yuv_fragment_program, "yuv_row0", &s_tf.yuv_row[0]) ||
        !tf_find_uniform_row(config->yuv_fragment_program, "yuv_row1", &s_tf.yuv_row[1]) ||
        !tf_find_uniform_row(config->yuv_fragment_program, "yuv_row2", &s_tf.yuv_row[2])) {
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    if (s_tf.yuv_tex_y_index == s_tf.yuv_tex_uv_index) {
        tf_detailf("YUV samplers share texture resource %u", s_tf.yuv_tex_y_index);
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }

    rc = sceGxmShaderPatcherRegisterProgram(s_tf.patcher, config->vertex_program, &vs_id);
    if (rc != 0) {
        tf_detailf("register vertex rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (vs_id == NULL) {
        tf_detailf("register vertex rc=0 id=NULL (local refusal)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }
    rc = sceGxmShaderPatcherRegisterProgram(s_tf.patcher, config->rgba_fragment_program,
                                            &rgba_id);
    if (rc != 0) {
        tf_detailf("register rgba rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (rgba_id == NULL) {
        tf_detailf("register rgba rc=0 id=NULL (local refusal)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }
    rc = sceGxmShaderPatcherRegisterProgram(s_tf.patcher, config->yuv_fragment_program,
                                            &yuv_id);
    if (rc != 0) {
        tf_detailf("register yuv rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (yuv_id == NULL) {
        tf_detailf("register yuv rc=0 id=NULL (local refusal)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }

    sceClibMemset(attrs, 0, sizeof attrs);
    attrs[0].streamIndex = 0u;
    attrs[0].offset = 0u;
    attrs[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    attrs[0].componentCount = 4u;
    attrs[0].regIndex = (uint16_t)pos_reg;
    attrs[1].streamIndex = 0u;
    attrs[1].offset = 16u;
    attrs[1].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    attrs[1].componentCount = 2u;
    attrs[1].regIndex = (uint16_t)uv_reg;
    attrs[2].streamIndex = 0u;
    attrs[2].offset = 24u;
    attrs[2].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    attrs[2].componentCount = 4u;
    attrs[2].regIndex = (uint16_t)color_reg;
    stream.stride = TITLE_FRAME_VERTEX_STRIDE;
    stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    rc = sceGxmShaderPatcherCreateVertexProgram(s_tf.patcher, vs_id, attrs, 3u, &stream, 1u,
                                                &s_tf.vp);
    if (rc != 0) {
        tf_detailf("create vertex program rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (s_tf.vp == NULL) {
        tf_detailf("create vertex program rc=0 ptr=NULL (local refusal)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }

    sceClibMemset(&opaque, 0, sizeof opaque);
    opaque.colorMask = SCE_GXM_COLOR_MASK_ALL;
    opaque.colorFunc = SCE_GXM_BLEND_FUNC_NONE;
    opaque.alphaFunc = SCE_GXM_BLEND_FUNC_NONE;
    opaque.colorSrc = SCE_GXM_BLEND_FACTOR_ZERO;
    opaque.colorDst = SCE_GXM_BLEND_FACTOR_ZERO;
    opaque.alphaSrc = SCE_GXM_BLEND_FACTOR_ZERO;
    opaque.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;

    sceClibMemset(&src_alpha, 0, sizeof src_alpha);
    src_alpha.colorMask = SCE_GXM_COLOR_MASK_ALL;
    src_alpha.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
    src_alpha.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
    src_alpha.colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
    src_alpha.colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    src_alpha.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
    src_alpha.alphaDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;

    rc = sceGxmShaderPatcherCreateFragmentProgram(
        s_tf.patcher, rgba_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, MHGU_RENDER_MSAA,
        &opaque, sceGxmVertexProgramGetProgram(s_tf.vp), &s_tf.fp_rgba[0]);
    if (rc != 0) {
        tf_detailf("create rgba opaque rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (s_tf.fp_rgba[0] == NULL) {
        tf_detailf("create rgba opaque rc=0 ptr=NULL (local refusal)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }
    rc = sceGxmShaderPatcherCreateFragmentProgram(
        s_tf.patcher, rgba_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, MHGU_RENDER_MSAA,
        &src_alpha, sceGxmVertexProgramGetProgram(s_tf.vp), &s_tf.fp_rgba[1]);
    if (rc != 0) {
        tf_detailf("create rgba src-alpha rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (s_tf.fp_rgba[1] == NULL) {
        tf_detailf("create rgba src-alpha rc=0 ptr=NULL (local refusal)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }
    rc = sceGxmShaderPatcherCreateFragmentProgram(
        s_tf.patcher, yuv_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, MHGU_RENDER_MSAA,
        &opaque, sceGxmVertexProgramGetProgram(s_tf.vp), &s_tf.fp_yuv[0]);
    if (rc != 0) {
        tf_detailf("create yuv opaque rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (s_tf.fp_yuv[0] == NULL) {
        tf_detailf("create yuv opaque rc=0 ptr=NULL (local refusal)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }
    rc = sceGxmShaderPatcherCreateFragmentProgram(
        s_tf.patcher, yuv_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, MHGU_RENDER_MSAA,
        &src_alpha, sceGxmVertexProgramGetProgram(s_tf.vp), &s_tf.fp_yuv[1]);
    if (rc != 0) {
        tf_detailf("create yuv src-alpha rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (s_tf.fp_yuv[1] == NULL) {
        tf_detailf("create yuv src-alpha rc=0 ptr=NULL (local refusal)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }

    /* Re-read the default block size from the patched RGBA/YUV programs.  The
     * RGBA path has no uniforms; the YUV path needs at least its three rows.
     * This catches a patcher layout that differs from the registered GXP. */
    if (sceGxmProgramGetDefaultUniformBufferSize(sceGxmFragmentProgramGetProgram(s_tf.fp_rgba[0])) != 0u) {
        tf_detailf("patched RGBA program gained a default uniform block");
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    {
        unsigned int patched_yuv_default =
            sceGxmProgramGetDefaultUniformBufferSize(
                sceGxmFragmentProgramGetProgram(s_tf.fp_yuv[0]));

        if (patched_yuv_default < 3u * 4u * (unsigned int)sizeof(float)) {
            tf_detailf("patched YUV default block is %u bytes, need at least %u",
                       patched_yuv_default, (unsigned)(3u * 4u * sizeof(float)));
            return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
        }
        s_tf.yuv_default_bytes = patched_yuv_default;
    }

    return tf_make(TITLE_FRAME_OK, 0);
}

TitleFrameResult title_frame_init(const TitleFrameConfig *config)
{
    NgxConfig ngx;
    mhgu_aot_result nr;
    SceGxmShaderPatcherParams pp;
    SceGxmRenderTargetParams rt;
    int rc;
    unsigned int i;

    if (s_tf.phase != TF_PHASE_EMPTY && s_tf.phase != TF_PHASE_CLOSED) {
        tf_detail_clear();
        tf_detailf("init while phase=%d", (int)s_tf.phase);
        return tf_make(TITLE_FRAME_STATE, 0);
    }
    sceClibMemset(&s_tf, 0, sizeof s_tf);
    sceClibMemset(&s_host, 0, sizeof s_host);
    s_tf.phase = TF_PHASE_FAILED; /* provisional: every early return is stopped */
    tf_detail_clear();

    if (config == NULL) {
        tf_detailf("config is NULL");
        return tf_make(TITLE_FRAME_INVALID, 0);
    }
    if (config->vertex_program == NULL || config->rgba_fragment_program == NULL ||
        config->yuv_fragment_program == NULL) {
        tf_detailf("one or more program pointers are NULL");
        return tf_make(TITLE_FRAME_INVALID, 0);
    }
    if ((((uintptr_t)config->vertex_program) & 3u) != 0u ||
        (((uintptr_t)config->rgba_fragment_program) & 3u) != 0u ||
        (((uintptr_t)config->yuv_fragment_program) & 3u) != 0u) {
        tf_detailf("a GXP pointer is not 4-byte aligned");
        return tf_make(TITLE_FRAME_INVALID, 0);
    }
    s_tf.claim_scanout = config->claim_scanout;

    /* 1. The provider owns sceGxmInitialize and the context rings.  ALREADY is
     * accepted only as provider-owned; borrow_begin remains the real gate. */
    sceClibMemset(&ngx, 0, sizeof ngx);
    ngx.init.flags = (unsigned int)SCE_GXM_INITIALIZE_FLAG_DEFAULT;
    ngx.init.displayQueueMaxPendingCount = 2u;
    ngx.init.displayQueueCallback = tf_display_queue_cb;
    ngx.init.displayQueueCallbackDataSize = sizeof(void *);
    ngx.init.parameterBufferSize = 0x100000;
    ngx.blocks[NGX_BLOCK_HOST].bytes = 0x1000u;
    ngx.blocks[NGX_BLOCK_HOST].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    ngx.blocks[NGX_BLOCK_VDM].bytes = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
    ngx.blocks[NGX_BLOCK_VDM].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    ngx.blocks[NGX_BLOCK_VERTEX].bytes = SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
    ngx.blocks[NGX_BLOCK_VERTEX].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    ngx.blocks[NGX_BLOCK_FRAGMENT].bytes = SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
    ngx.blocks[NGX_BLOCK_FRAGMENT].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    ngx.blocks[NGX_BLOCK_USSE].bytes = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    ngx.blocks[NGX_BLOCK_USSE].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    for (i = 0u; i < 3u; i++) {
        ngx.attrs[i] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                                 SCE_GXM_MEMORY_ATTRIB_WRITE);
    }
    nr = ngx_start(&ngx);
    if (nr.status != MHGU_AOT_OK && nr.status != MHGU_AOT_ERR_ALREADY) {
        tf_detailf("ngx_start status=%d rc=0x%08x", (int)nr.status,
                   (unsigned)nr.platform_error);
        return tf_make(nr.platform_error != 0 ? TITLE_FRAME_GXM : TITLE_FRAME_STATE,
                       nr.platform_error);
    }
    nr = ngx_borrow_begin(&s_tf.ctx);
    if (nr.status != MHGU_AOT_OK || s_tf.ctx == NULL) {
        if (nr.status == MHGU_AOT_OK && s_tf.ctx == NULL) {
            /* Provider contract says OK writes a real context.  If it did not,
             * release the borrow it just granted instead of leaking the pin. */
            (void)ngx_borrow_end();
        }
        tf_detailf("ngx_borrow_begin status=%d rc=0x%08x ctx=%d", (int)nr.status,
                   (unsigned)nr.platform_error, s_tf.ctx != NULL);
        return tf_make(nr.platform_error != 0 ? TITLE_FRAME_GXM : TITLE_FRAME_STATE,
                       nr.platform_error);
    }
    s_tf.borrowed = true;

    /* 2. Two CDRAM scanouts and a real tiled depth surface.  Only the back
     * colour is ever cleared/rendered; the front is whatever was latched. */
    if (tf_block_alloc(&s_tf.color[0], "tf_color0", (SceSize)TF_COLOR_ALLOC_BYTES,
                       SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, &rc) != 0) {
        return tf_make(TITLE_FRAME_ALLOC, rc);
    }
    rc = tf_block_map(&s_tf.color[0], "color0",
                      (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                                SCE_GXM_MEMORY_ATTRIB_WRITE),
                      TF_BLK_GXM);
    if (rc != 0) {
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (tf_block_alloc(&s_tf.color[1], "tf_color1", (SceSize)TF_COLOR_ALLOC_BYTES,
                       SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, &rc) != 0) {
        return tf_make(TITLE_FRAME_ALLOC, rc);
    }
    rc = tf_block_map(&s_tf.color[1], "color1",
                      (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                                SCE_GXM_MEMORY_ATTRIB_WRITE),
                      TF_BLK_GXM);
    if (rc != 0) {
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (tf_block_alloc(&s_tf.depth, "tf_depth", (SceSize)TF_DEPTH_BYTES,
                       SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, &rc) != 0) {
        return tf_make(TITLE_FRAME_ALLOC, rc);
    }
    rc = tf_block_map(&s_tf.depth, "depth",
                      (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                                SCE_GXM_MEMORY_ATTRIB_WRITE),
                      TF_BLK_GXM);
    if (rc != 0) {
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (tf_block_alloc(&s_tf.geo, "tf_geo", (SceSize)TF_GEO_BYTES,
                       SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, &rc) != 0) {
        return tf_make(TITLE_FRAME_ALLOC, rc);
    }
    rc = tf_block_map(&s_tf.geo, "geometry",
                      (SceGxmMemoryAttribFlags)SCE_GXM_MEMORY_ATTRIB_READ, TF_BLK_GXM);
    if (rc != 0) {
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    tf_init_geometry_indices();
    void *black=(unsigned char *)s_tf.geo.base+TF_CLEAR_OFFSET;
    sceClibMemset(black,0,8u*8u*4u);
    rc=sceGxmTextureInitLinear(&s_tf.black,black,SCE_GXM_TEXTURE_FORMAT_A8B8G8R8,8,8,1);
    if (rc) return tf_make(TITLE_FRAME_GXM,rc);

    if (tf_block_alloc(&s_tf.ubuf, "tf_ubuf", (SceSize)TF_UBUF_BYTES,
                       SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, &rc) != 0) {
        return tf_make(TITLE_FRAME_ALLOC, rc);
    }
    rc = tf_block_map(&s_tf.ubuf, "ubuf",
                      (SceGxmMemoryAttribFlags)SCE_GXM_MEMORY_ATTRIB_READ, TF_BLK_GXM);
    if (rc != 0) {
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (tf_block_alloc(&s_tf.vusse, "tf_vusse", (SceSize)TF_USSE_BYTES,
                       SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, &rc) != 0) {
        return tf_make(TITLE_FRAME_ALLOC, rc);
    }
    rc = tf_block_map_usse(&s_tf.vusse, "vusse", true);
    if (rc != 0) {
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (tf_block_alloc(&s_tf.fusse, "tf_fusse", (SceSize)TF_USSE_BYTES,
                       SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, &rc) != 0) {
        return tf_make(TITLE_FRAME_ALLOC, rc);
    }
    rc = tf_block_map_usse(&s_tf.fusse, "fusse", false);
    if (rc != 0) {
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (tf_block_alloc(&s_tf.host, "tf_host", (SceSize)TF_HOST_BYTES,
                       SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, &rc) != 0) {
        return tf_make(TITLE_FRAME_ALLOC, rc);
    }
    s_host.base = (unsigned char *)s_tf.host.base;
    s_host.size = s_tf.host.bytes;
    s_host.used = 0u;

    for (i = 0u; i < 2u; i++) {
        rc = sceGxmColorSurfaceInit(&s_tf.color_surface[i], SCE_GXM_COLOR_FORMAT_A8B8G8R8,
                                    SCE_GXM_COLOR_SURFACE_LINEAR,
                                    SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                    SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, TF_W, TF_H, TF_W,
                                    s_tf.color[i].base);
        if (rc != 0) {
            tf_detailf("color surface %u rc=0x%08x", i, (unsigned)rc);
            return tf_make(TITLE_FRAME_GXM, rc);
        }
        if (sceGxmColorSurfaceGetData(&s_tf.color_surface[i]) != s_tf.color[i].base ||
            sceGxmColorSurfaceGetStrideInPixels(&s_tf.color_surface[i]) != TF_W) {
            tf_detailf("color surface %u data/stride mismatch (local guard)", i);
            return tf_make(TITLE_FRAME_LOCAL, 0);
        }
    }
    rc = sceGxmDepthStencilSurfaceInit(&s_tf.depth_surface, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24,
                                       SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, TF_DEPTH_W,
                                       s_tf.depth.base, NULL);
    if (rc != 0) {
        tf_detailf("depth surface rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    sceGxmDepthStencilSurfaceSetBackgroundDepth(&s_tf.depth_surface, 1.0f);
    sceGxmDepthStencilSurfaceSetForceLoadMode(&s_tf.depth_surface,
                                              SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);

    sceClibMemset(&rt, 0, sizeof rt);
    rt.width = (uint16_t)TF_W;
    rt.height = (uint16_t)TF_H;
    rt.scenesPerFrame = 1u;
    rt.multisampleMode = MHGU_RENDER_MSAA;
    rt.driverMemBlock = (SceUID)-1;
    rc = sceGxmCreateRenderTarget(&rt, &s_tf.rt);
    if (rc != 0 || s_tf.rt == NULL) {
        tf_detailf("create render target rc=0x%08x ptr=%d", (unsigned)rc,
                   s_tf.rt != NULL);
        return tf_make(rc != 0 ? TITLE_FRAME_GXM : TITLE_FRAME_LOCAL, rc);
    }

    for (unsigned i=0;i<2;i++) {
        rc=sceGxmSyncObjectCreate(&s_tf.sync[i]);
        if (rc) return tf_make(TITLE_FRAME_GXM,rc);
    }

    /* 3. Patcher with private blocks.  The context ring is not re-created or
     * re-bound; these are this consumer's UBUF/VUSSE/FUSSE allocations. */
    sceClibMemset(&pp, 0, sizeof pp);
    pp.userData = &s_host;
    pp.hostAllocCallback = tf_host_alloc;
    pp.hostFreeCallback = tf_host_free;
    pp.bufferMem = s_tf.ubuf.base;
    pp.bufferMemSize = s_tf.ubuf.bytes;
    pp.vertexUsseMem = s_tf.vusse.base;
    pp.vertexUsseMemSize = s_tf.vusse.bytes;
    pp.vertexUsseOffset = s_tf.vusse.usse_offset;
    pp.fragmentUsseMem = s_tf.fusse.base;
    pp.fragmentUsseMemSize = s_tf.fusse.bytes;
    pp.fragmentUsseOffset = s_tf.fusse.usse_offset;
    rc = sceGxmShaderPatcherCreate(&pp, &s_tf.patcher);
    if (rc != 0 || s_tf.patcher == NULL) {
        tf_detailf("create patcher rc=0x%08x ptr=%d", (unsigned)rc,
                   s_tf.patcher != NULL);
        return tf_make(rc != 0 ? TITLE_FRAME_GXM : TITLE_FRAME_LOCAL, rc);
    }

    {
        TitleFrameResult program_result = tf_programs_init(config);

        if (program_result.status != TITLE_FRAME_OK) {
            return program_result;
        }
    }

    /* The optional GUI Texture 2D program pair is deliberately not registered
     * here.  title_frame_enable_gui_2d is the only entry point, so a normal
     * Boot/CG init pays no GUI patcher cost and no runtime program is
     * auto-initialized. */
    s_tf.front = 0u;
    s_tf.back = 0u;
    s_tf.front_valid = false;
    s_tf.display_published = false;
    s_tf.draw_count = 0u;
    s_tf.clip_valid = false;
    s_tf.phase = TF_PHASE_READY;
    tf_detail_clear();
    return tf_make(TITLE_FRAME_OK, 0);
}

TitleFrameResult title_frame_enable_gui_2d(const SceGxmProgram *vs,
                                           const SceGxmProgram *fs)
{
    SceGxmVertexAttribute attrs[3];
    SceGxmVertexStream stream;
    SceGxmBlendInfo opaque;
    SceGxmBlendInfo src_alpha;
    unsigned int vs_default;
    unsigned int fs_default;
    int rc;

    tf_detail_clear();
    if (s_tf.phase != TF_PHASE_READY) {
        tf_detailf("enable_gui_2d while phase=%d", (int)s_tf.phase);
        return tf_make(TITLE_FRAME_STATE, 0);
    }

    /* A repeat with the exact same two borrowed objects is an explicit local
     * no-op.  No registration field is read back on this path. */
    if (s_tf.gui_vp != NULL || s_tf.gui_fp[0] != NULL || s_tf.gui_fp[1] != NULL ||
        s_tf.gui_vs_registered || s_tf.gui_fs_registered) {
        if (s_tf.gui_vp != NULL && s_tf.gui_fp[0] != NULL && s_tf.gui_fp[1] != NULL &&
            s_tf.gui_vs_program == vs && s_tf.gui_fs_program == fs) {
            return tf_make(TITLE_FRAME_OK, 0);
        }
        tf_detailf("enable_gui_2d duplicate (already enabled or partially retained)");
        return tf_make(TITLE_FRAME_STATE, 0);
    }

    if (vs == NULL || fs == NULL) {
        tf_detailf("enable_gui_2d program pointer is NULL");
        return tf_make(TITLE_FRAME_INVALID, 0);
    }
    if ((((uintptr_t)vs) & 3u) != 0u || (((uintptr_t)fs) & 3u) != 0u) {
        tf_detailf("enable_gui_2d GXP pointer is not 4-byte aligned");
        return tf_make(TITLE_FRAME_INVALID, 0);
    }
    if (s_tf.patcher == NULL || s_tf.ctx == NULL) {
        tf_detailf("enable_gui_2d without the owner patcher/context");
        return tf_make(TITLE_FRAME_STATE, 0);
    }

    /* The caller passes the two arrays from the offline build material
     * src/platform/vita/title_gui_2d_gxp.h.  This unit does not include or
     * auto-register that header. */
    rc = sceGxmProgramCheck(vs);
    if (rc != 0) {
        tf_detailf("GUI vertex program check rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    rc = sceGxmProgramCheck(fs);
    if (rc != 0) {
        tf_detailf("GUI fragment program check rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (sceGxmProgramGetType(vs) != SCE_GXM_VERTEX_PROGRAM ||
        sceGxmProgramGetType(fs) != SCE_GXM_FRAGMENT_PROGRAM) {
        tf_detailf("GUI program stage mismatch (want vertex, fragment)");
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    if (sceGxmProgramGetSize(vs) != TF_GUI_VS_GXP_LOGICAL_BYTES ||
        sceGxmProgramGetSize(fs) != TF_GUI_FS_GXP_LOGICAL_BYTES) {
        tf_detailf("GUI GXP logical size vs=%u fs=%u, want %u/%u",
                   sceGxmProgramGetSize(vs), sceGxmProgramGetSize(fs),
                   (unsigned)TF_GUI_VS_GXP_LOGICAL_BYTES,
                   (unsigned)TF_GUI_FS_GXP_LOGICAL_BYTES);
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }

    vs_default = sceGxmProgramGetDefaultUniformBufferSize(vs);
    fs_default = sceGxmProgramGetDefaultUniformBufferSize(fs);
    if (vs_default != TF_GUI_VS_DEFAULT_BYTES || fs_default != TF_GUI_FS_DEFAULT_BYTES) {
        tf_detailf("GUI default blocks vs=%u fs=%u, want %u/%u", vs_default, fs_default,
                   (unsigned)TF_GUI_VS_DEFAULT_BYTES, (unsigned)TF_GUI_FS_DEFAULT_BYTES);
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }

    /* The evidence in title-gui-2d-gxp-inspect-v3/stdout.bin reflects the
     * attributes as F32 x4 at registers 0/4/8 although the .cg source declares
     * float3/float4/float2.  The stream below keeps the source's actual 3/4/2
     * components at offsets 0/12/28 with stride 36. */
    if (!tf_gui_find_attribute(vs, "in_pos", SCE_GXM_PARAMETER_SEMANTIC_POSITION, 0u,
                               &s_tf.gui_pos_reg) ||
        !tf_gui_find_attribute(vs, "in_color", SCE_GXM_PARAMETER_SEMANTIC_COLOR, 4u,
                               &s_tf.gui_color_reg) ||
        !tf_gui_find_attribute(vs, "in_uv", SCE_GXM_PARAMETER_SEMANTIC_TEXCOORD, 8u,
                               &s_tf.gui_uv_reg)) {
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    /* Exact register positions and array spans from the compiled v3 GXP. */
    if (!tf_gui_find_uniform(vs, "u_gui_m", 4u, 4u, 0u, vs_default / 4u,
                             &s_tf.gui_matrix) ||
        !tf_gui_find_uniform(vs, "u_gui_world", 4u, 1u, 16u, vs_default / 4u,
                             &s_tf.gui_world) ||
        !tf_gui_find_uniform(vs, "u_gui_proj", 4u, 1u, 20u, vs_default / 4u,
                             &s_tf.gui_proj) ||
        !tf_gui_find_uniform(vs, "u_gui_inv_size", 2u, 1u, 24u, vs_default / 4u,
                             &s_tf.gui_inv_size) ||
        !tf_gui_find_uniform(fs, "u_gui_uv_rect", 4u, 1u, 0u, fs_default / 4u,
                             &s_tf.gui_rect) ||
        !tf_gui_find_uniform(fs, "u_gui_uv_mode", 1u, 1u, 4u, fs_default / 4u,
                             &s_tf.gui_mode) ||
        !tf_gui_find_uniform(fs, "u_gui_color_scale", 4u, 1u, 6u, fs_default / 4u,
                             &s_tf.gui_scale) ||
        !tf_gui_find_uniform(fs, "u_gui_color_ambient", 4u, 1u, 10u, fs_default / 4u,
                             &s_tf.gui_ambient)) {
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    if (!tf_find_sampler(fs, "tex", &s_tf.gui_tex_index)) {
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    if (s_tf.gui_tex_index != 0u) {
        tf_detailf("GUI sampler tex resource=%u, want 0", s_tf.gui_tex_index);
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }

    s_tf.gui_vs_program = vs;
    s_tf.gui_fs_program = fs;
    s_tf.gui_vs_default_bytes = vs_default;
    s_tf.gui_fs_default_bytes = fs_default;
    s_tf.phase = TF_PHASE_FAILED; /* provisional once an owner can be acquired */

    rc = sceGxmShaderPatcherRegisterProgram(s_tf.patcher, vs, &s_tf.gui_vs_id);
    if (rc != 0) {
        tf_detailf("GUI register vertex rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    s_tf.gui_vs_registered = true;
    if (s_tf.gui_vs_id == NULL) {
        tf_detailf("GUI register vertex rc=0 id=NULL (local refusal, patcher retained)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }
    rc = sceGxmShaderPatcherRegisterProgram(s_tf.patcher, fs, &s_tf.gui_fs_id);
    if (rc != 0) {
        tf_detailf("GUI register fragment rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    s_tf.gui_fs_registered = true;
    if (s_tf.gui_fs_id == NULL) {
        tf_detailf("GUI register fragment rc=0 id=NULL (local refusal, patcher retained)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }

    sceClibMemset(attrs, 0, sizeof attrs);
    attrs[0].streamIndex = 0u;
    attrs[0].offset = (uint16_t)offsetof(TitleFrameGui2DVertex, xyz);
    attrs[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    attrs[0].componentCount = 3u;
    attrs[0].regIndex = (uint16_t)s_tf.gui_pos_reg;
    attrs[1].streamIndex = 0u;
    attrs[1].offset = (uint16_t)offsetof(TitleFrameGui2DVertex, rgba);
    attrs[1].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    attrs[1].componentCount = 4u;
    attrs[1].regIndex = (uint16_t)s_tf.gui_color_reg;
    attrs[2].streamIndex = 0u;
    attrs[2].offset = (uint16_t)offsetof(TitleFrameGui2DVertex, uv);
    attrs[2].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    attrs[2].componentCount = 2u;
    attrs[2].regIndex = (uint16_t)s_tf.gui_uv_reg;
    stream.stride = TITLE_FRAME_GUI_VERTEX_STRIDE;
    stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    rc = sceGxmShaderPatcherCreateVertexProgram(s_tf.patcher, s_tf.gui_vs_id, attrs, 3u,
                                                &stream, 1u, &s_tf.gui_vp);
    if (rc != 0) {
        tf_detailf("GUI create vertex program rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (s_tf.gui_vp == NULL) {
        tf_detailf("GUI create vertex program rc=0 ptr=NULL (patcher retained)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }

    sceClibMemset(&opaque, 0, sizeof opaque);
    opaque.colorMask = SCE_GXM_COLOR_MASK_ALL;
    opaque.colorFunc = SCE_GXM_BLEND_FUNC_NONE;
    opaque.alphaFunc = SCE_GXM_BLEND_FUNC_NONE;
    opaque.colorSrc = SCE_GXM_BLEND_FACTOR_ZERO;
    opaque.colorDst = SCE_GXM_BLEND_FACTOR_ZERO;
    opaque.alphaSrc = SCE_GXM_BLEND_FACTOR_ZERO;
    opaque.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;

    sceClibMemset(&src_alpha, 0, sizeof src_alpha);
    src_alpha.colorMask = SCE_GXM_COLOR_MASK_ALL;
    src_alpha.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
    src_alpha.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
    src_alpha.colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
    src_alpha.colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    src_alpha.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
    src_alpha.alphaDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;

    rc = sceGxmShaderPatcherCreateFragmentProgram(
        s_tf.patcher, s_tf.gui_fs_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
        MHGU_RENDER_MSAA, &opaque, sceGxmVertexProgramGetProgram(s_tf.gui_vp),
        &s_tf.gui_fp[0]);
    if (rc != 0) {
        tf_detailf("GUI create opaque fragment rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (s_tf.gui_fp[0] == NULL) {
        tf_detailf("GUI create opaque fragment rc=0 ptr=NULL (patcher retained)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }
    rc = sceGxmShaderPatcherCreateFragmentProgram(
        s_tf.patcher, s_tf.gui_fs_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
        MHGU_RENDER_MSAA, &src_alpha, sceGxmVertexProgramGetProgram(s_tf.gui_vp),
        &s_tf.gui_fp[1]);
    if (rc != 0) {
        tf_detailf("GUI create src-alpha fragment rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (s_tf.gui_fp[1] == NULL) {
        tf_detailf("GUI create src-alpha fragment rc=0 ptr=NULL (patcher retained)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }

    /* Re-read the patched layout instead of trusting the registered GXP.  Both
     * fragment variants (opaque and src-alpha) must keep the exact F32
     * default block size; neither is allowed to drift. */
    if (sceGxmProgramGetDefaultUniformBufferSize(
            sceGxmVertexProgramGetProgram(s_tf.gui_vp)) != vs_default ||
        sceGxmProgramGetDefaultUniformBufferSize(
            sceGxmFragmentProgramGetProgram(s_tf.gui_fp[0])) != fs_default ||
        sceGxmProgramGetDefaultUniformBufferSize(
            sceGxmFragmentProgramGetProgram(s_tf.gui_fp[1])) != fs_default) {
        tf_detailf("GUI patched default blocks differ from the registered GXP");
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }

    s_tf.phase = TF_PHASE_READY;
    tf_detail_clear();
    return tf_make(TITLE_FRAME_OK, 0);
}

TitleFrameResult title_frame_enable_glyph(const SceGxmProgram *vs,
                                          const SceGxmProgram *fs)
{
    SceGxmVertexAttribute attrs[4];
    SceGxmVertexStream stream;
    SceGxmBlendInfo opaque;
    SceGxmBlendInfo src_alpha;
    unsigned int vs_default;
    unsigned int fs_default;
    int rc;

    tf_detail_clear();
    if (s_tf.phase != TF_PHASE_READY) {
        tf_detailf("enable_glyph while phase=%d", (int)s_tf.phase);
        return tf_make(TITLE_FRAME_STATE, 0);
    }

    /* A repeat with the exact same two borrowed objects is an explicit local no-op, exactly
     * like the GUI extension.  No registration field is read back on this path. */
    if (s_tf.glyph_vp != NULL || s_tf.glyph_fp[0] != NULL || s_tf.glyph_fp[1] != NULL ||
        s_tf.glyph_vs_registered || s_tf.glyph_fs_registered) {
        if (s_tf.glyph_vp != NULL && s_tf.glyph_fp[0] != NULL && s_tf.glyph_fp[1] != NULL &&
            s_tf.glyph_vs_program == vs && s_tf.glyph_fs_program == fs) {
            return tf_make(TITLE_FRAME_OK, 0);
        }
        tf_detailf("enable_glyph duplicate (already enabled or partially retained)");
        return tf_make(TITLE_FRAME_STATE, 0);
    }

    if (vs == NULL || fs == NULL) {
        tf_detailf("enable_glyph program pointer is NULL");
        return tf_make(TITLE_FRAME_INVALID, 0);
    }
    if ((((uintptr_t)vs) & 3u) != 0u || (((uintptr_t)fs) & 3u) != 0u) {
        tf_detailf("enable_glyph GXP pointer is not 4-byte aligned");
        return tf_make(TITLE_FRAME_INVALID, 0);
    }
    if (s_tf.patcher == NULL || s_tf.ctx == NULL) {
        tf_detailf("enable_glyph without the owner patcher/context");
        return tf_make(TITLE_FRAME_STATE, 0);
    }

    /* The caller passes the two arrays from the offline build material
     * src/platform/vita/title_glyph_gxp.h.  This unit does not include or auto-register that
     * header, exactly like the GUI extension. */
    rc = sceGxmProgramCheck(vs);
    if (rc != 0) {
        tf_detailf("glyph vertex program check rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    rc = sceGxmProgramCheck(fs);
    if (rc != 0) {
        tf_detailf("glyph fragment program check rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (sceGxmProgramGetType(vs) != SCE_GXM_VERTEX_PROGRAM ||
        sceGxmProgramGetType(fs) != SCE_GXM_FRAGMENT_PROGRAM) {
        tf_detailf("glyph program stage mismatch (want vertex, fragment)");
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    if (sceGxmProgramGetSize(vs) != TF_GLYPH_VS_GXP_LOGICAL_BYTES ||
        sceGxmProgramGetSize(fs) != TF_GLYPH_FS_GXP_LOGICAL_BYTES) {
        tf_detailf("glyph GXP logical size vs=%u fs=%u, want %u/%u",
                   sceGxmProgramGetSize(vs), sceGxmProgramGetSize(fs),
                   (unsigned)TF_GLYPH_VS_GXP_LOGICAL_BYTES,
                   (unsigned)TF_GLYPH_FS_GXP_LOGICAL_BYTES);
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }

    vs_default = sceGxmProgramGetDefaultUniformBufferSize(vs);
    fs_default = sceGxmProgramGetDefaultUniformBufferSize(fs);
    if (vs_default != TF_GLYPH_VS_DEFAULT_BYTES || fs_default != TF_GLYPH_FS_DEFAULT_BYTES) {
        tf_detailf("glyph default blocks vs=%u fs=%u, want %u/%u", vs_default, fs_default,
                   (unsigned)TF_GLYPH_VS_DEFAULT_BYTES, (unsigned)TF_GLYPH_FS_DEFAULT_BYTES);
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }

    /* The reflection reports F32 x4 at float slots 0/4/8/12 although the source declares
     * float3/float4/float4/float2 (the same widening the accepted GUI GXP shows).  The stream
     * below keeps the original IAGPUParticle element formats, offsets and the stride-32 pitch:
     * R32G32B32_SFLOAT at 0, R8G8B8A8_UNORM at 12, R16G16B16A16_UINT at 16 and R16G16_SNORM at
     * 24.  The fifth element (R32_SFLOAT at 28) is not read by this program family, so it is
     * not bound at all.  U16 and S16N are the two GXM formats whose IA conversion matches the
     * original: unsigned 16-bit to float is the original's I2F of that channel, and S16N is
     * exactly R16G16_SNORM. */
    if (!tf_glyph_find_attribute(vs, "in_pos", SCE_GXM_PARAMETER_SEMANTIC_POSITION, 0u, 0u,
                                 &s_tf.glyph_pos_reg) ||
        !tf_glyph_find_attribute(vs, "in_color", SCE_GXM_PARAMETER_SEMANTIC_COLOR, 0u, 4u,
                                 &s_tf.glyph_color_reg) ||
        !tf_glyph_find_attribute(vs, "in_sprite", SCE_GXM_PARAMETER_SEMANTIC_TEXCOORD, 0u, 8u,
                                 &s_tf.glyph_sprite_reg) ||
        !tf_glyph_find_attribute(vs, "in_corner", SCE_GXM_PARAMETER_SEMANTIC_TEXCOORD, 1u, 12u,
                                 &s_tf.glyph_corner_reg)) {
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    /* Exact float-slot positions and array spans of the accepted offline glyph GXP.  Their
     * registers are what makes the verbatim CB upload correct: u_particle at slot 0 covers the
     * 48-byte CBGPUParticleTex and u_view_proj at slot 12 the 432-byte CBViewProjection, so
     * every original c4 byte offset keeps its own address in the reserved buffer. */
    if (!tf_gui_find_uniform(vs, "u_particle", 4u, 3u, 0u, vs_default / 4u,
                             &s_tf.glyph_particle) ||
        !tf_gui_find_uniform(vs, "u_view_proj", 4u, 27u, 12u, vs_default / 4u,
                             &s_tf.glyph_view_proj) ||
        !tf_gui_find_uniform(fs, "u_hdr", 4u, 1u, 0u, fs_default / 4u, &s_tf.glyph_hdr)) {
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    if (!tf_find_sampler(fs, "tex", &s_tf.glyph_tex_index)) {
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }
    if (s_tf.glyph_tex_index != 0u) {
        tf_detailf("glyph sampler tex resource=%u, want 0", s_tf.glyph_tex_index);
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }

    s_tf.glyph_vs_program = vs;
    s_tf.glyph_fs_program = fs;
    s_tf.glyph_vs_default_bytes = vs_default;
    s_tf.glyph_fs_default_bytes = fs_default;
    s_tf.phase = TF_PHASE_FAILED; /* provisional once an owner can be acquired */

    rc = sceGxmShaderPatcherRegisterProgram(s_tf.patcher, vs, &s_tf.glyph_vs_id);
    if (rc != 0) {
        tf_detailf("glyph register vertex rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    s_tf.glyph_vs_registered = true;
    if (s_tf.glyph_vs_id == NULL) {
        tf_detailf("glyph register vertex rc=0 id=NULL (local refusal, patcher retained)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }
    rc = sceGxmShaderPatcherRegisterProgram(s_tf.patcher, fs, &s_tf.glyph_fs_id);
    if (rc != 0) {
        tf_detailf("glyph register fragment rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    s_tf.glyph_fs_registered = true;
    if (s_tf.glyph_fs_id == NULL) {
        tf_detailf("glyph register fragment rc=0 id=NULL (local refusal, patcher retained)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }

    sceClibMemset(attrs, 0, sizeof attrs);
    attrs[0].streamIndex = 0u;
    attrs[0].offset = 0u;
    attrs[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    attrs[0].componentCount = 3u;
    attrs[0].regIndex = (uint16_t)s_tf.glyph_pos_reg;
    attrs[1].streamIndex = 0u;
    attrs[1].offset = 12u;
    attrs[1].format = SCE_GXM_ATTRIBUTE_FORMAT_U8N;
    attrs[1].componentCount = 4u;
    attrs[1].regIndex = (uint16_t)s_tf.glyph_color_reg;
    attrs[2].streamIndex = 0u;
    attrs[2].offset = 16u;
    attrs[2].format = SCE_GXM_ATTRIBUTE_FORMAT_U16;
    attrs[2].componentCount = 4u;
    attrs[2].regIndex = (uint16_t)s_tf.glyph_sprite_reg;
    attrs[3].streamIndex = 0u;
    attrs[3].offset = 24u;
    attrs[3].format = SCE_GXM_ATTRIBUTE_FORMAT_S16N;
    attrs[3].componentCount = 2u;
    attrs[3].regIndex = (uint16_t)s_tf.glyph_corner_reg;
    stream.stride = TITLE_FRAME_GLYPH_VERTEX_STRIDE;
    stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    rc = sceGxmShaderPatcherCreateVertexProgram(s_tf.patcher, s_tf.glyph_vs_id, attrs, 4u,
                                                &stream, 1u, &s_tf.glyph_vp);
    if (rc != 0) {
        tf_detailf("glyph create vertex program rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (s_tf.glyph_vp == NULL) {
        tf_detailf("glyph create vertex program rc=0 ptr=NULL (patcher retained)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }

    /* The two blend states are the same two documented states the GUI extension uses; the
     * glyph draw's own state comes from its recorded fixed-function receipt, never from a
     * default chosen here. */
    sceClibMemset(&opaque, 0, sizeof opaque);
    opaque.colorMask = SCE_GXM_COLOR_MASK_ALL;
    opaque.colorFunc = SCE_GXM_BLEND_FUNC_NONE;
    opaque.alphaFunc = SCE_GXM_BLEND_FUNC_NONE;
    opaque.colorSrc = SCE_GXM_BLEND_FACTOR_ZERO;
    opaque.colorDst = SCE_GXM_BLEND_FACTOR_ZERO;
    opaque.alphaSrc = SCE_GXM_BLEND_FACTOR_ZERO;
    opaque.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;

    sceClibMemset(&src_alpha, 0, sizeof src_alpha);
    src_alpha.colorMask = SCE_GXM_COLOR_MASK_ALL;
    src_alpha.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
    src_alpha.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
    src_alpha.colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
    src_alpha.colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    src_alpha.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
    src_alpha.alphaDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;

    rc = sceGxmShaderPatcherCreateFragmentProgram(
        s_tf.patcher, s_tf.glyph_fs_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
        MHGU_RENDER_MSAA, &opaque, sceGxmVertexProgramGetProgram(s_tf.glyph_vp),
        &s_tf.glyph_fp[0]);
    if (rc != 0) {
        tf_detailf("glyph create opaque fragment rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (s_tf.glyph_fp[0] == NULL) {
        tf_detailf("glyph create opaque fragment rc=0 ptr=NULL (patcher retained)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }
    rc = sceGxmShaderPatcherCreateFragmentProgram(
        s_tf.patcher, s_tf.glyph_fs_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
        MHGU_RENDER_MSAA, &src_alpha, sceGxmVertexProgramGetProgram(s_tf.glyph_vp),
        &s_tf.glyph_fp[1]);
    if (rc != 0) {
        tf_detailf("glyph create src-alpha fragment rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (s_tf.glyph_fp[1] == NULL) {
        tf_detailf("glyph create src-alpha fragment rc=0 ptr=NULL (patcher retained)");
        return tf_make(TITLE_FRAME_LOCAL, 0);
    }

    /* Re-read the patched layout instead of trusting the registered GXP, as the GUI extension
     * does.  Both fragment variants must keep the exact 16-byte default block. */
    if (sceGxmProgramGetDefaultUniformBufferSize(
            sceGxmVertexProgramGetProgram(s_tf.glyph_vp)) != vs_default ||
        sceGxmProgramGetDefaultUniformBufferSize(
            sceGxmFragmentProgramGetProgram(s_tf.glyph_fp[0])) != fs_default ||
        sceGxmProgramGetDefaultUniformBufferSize(
            sceGxmFragmentProgramGetProgram(s_tf.glyph_fp[1])) != fs_default) {
        tf_detailf("glyph patched default blocks differ from the registered GXP");
        return tf_make(TITLE_FRAME_UNSUPPORTED, 0);
    }

    s_tf.phase = TF_PHASE_READY;
    tf_detail_clear();
    return tf_make(TITLE_FRAME_OK, 0);
}

#include "title_player.inc"

TitleFrameResult title_frame_begin(void)
{
    SceDisplayFrameBuf current;
    unsigned int back;
    int rc;

    tf_detail_clear();
    if (s_tf.phase != TF_PHASE_READY) {
        tf_detailf("begin while phase=%d", (int)s_tf.phase);
        return tf_make(TITLE_FRAME_STATE, 0);
    }

    /* No second writer: after one latched present, the front this backend
     * published must still be the display's current base. */
    if (s_tf.front_valid) {
        rc = tf_get_current(&current);
        if (rc != 0) {
            s_tf.phase = TF_PHASE_FAILED;
            tf_detailf("begin GetFrameBuf rc=0x%08x", (unsigned)rc);
            return tf_make(TITLE_FRAME_GXM, rc);
        }
        if (current.base != s_tf.color[s_tf.front].base) {
            s_tf.phase = TF_PHASE_FAILED;
            tf_detailf("begin scanout foreign current=%08x front=%08x",
                       (unsigned)(uintptr_t)current.base,
                       (unsigned)(uintptr_t)s_tf.color[s_tf.front].base);
            return tf_make(TITLE_FRAME_SCANOUT_FOREIGN, 0);
        }
    } else {
        rc = tf_get_current(&current);
        if (rc != 0) {
            s_tf.phase = TF_PHASE_FAILED;
            tf_detailf("begin GetFrameBuf rc=0x%08x", (unsigned)rc);
            return tf_make(TITLE_FRAME_GXM, rc);
        }
        if (current.base != NULL && !tf_is_our_base(current.base) &&
            !s_tf.claim_scanout) {
            s_tf.phase = TF_PHASE_FAILED;
            tf_detailf("begin first present foreign current=%08x; claim_scanout=0",
                       (unsigned)(uintptr_t)current.base);
            return tf_make(TITLE_FRAME_SCANOUT_FOREIGN, 0);
        }
        s_tf.claim_base = current.base;
        s_tf.claim_base_valid = true;
    }

    back = s_tf.front_valid ? (s_tf.front ^ 1u) : 0u;
    perf.start=sceKernelGetProcessTimeWide();
    rc = sceGxmBeginScene(s_tf.ctx, 0u, s_tf.rt, NULL, NULL, vita_keyboard_active() ? s_tf.sync[back] : NULL,
                          &s_tf.color_surface[back], &s_tf.depth_surface);
    if (rc != 0) {
        s_tf.phase = TF_PHASE_FAILED;
        tf_detailf("begin scene rc=0x%08x back=%u", (unsigned)rc, back);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    s_tf.back = back;
    s_tf.draw_count = 0u;
    s_tf.glyph_used = 0u;
    s_tf.clip_valid = false;
    s_tf.phase = TF_PHASE_IN_FRAME;

    sceGxmSetVertexProgram(s_tf.ctx, s_tf.vp);
    sceGxmSetCullMode(s_tf.ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthFunc(s_tf.ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetBackDepthFunc(s_tf.ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(s_tf.ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetBackDepthWriteEnable(s_tf.ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetViewport(s_tf.ctx, 480.0f, 480.0f, 272.0f, 272.0f, 0.5f, 0.5f);
    /* Use the existing native opaque program to clear the back buffer.
     * Do not touch the displayed CDRAM allocation from the CPU. */
    static const TitleFrameVertex clear[4]={
        {{-1,-1,0,1},{0,0},{1,1,1,1}}, {{1,-1,0,1},{1,0},{1,1,1,1}},
        {{1,1,0,1},{1,1},{1,1,1,1}}, {{-1,1,0,1},{0,1},{1,1,1,1}}
    };
    TitleFrameResult result=title_frame_draw_rgba(clear,&s_tf.black,TITLE_FRAME_BLEND_OPAQUE,NULL);
    perf.clear+=sceKernelGetProcessTimeWide()-perf.start;
    return result;
}

static inline void tf_clear_uniform(void *ptr, unsigned bytes)
{
    unsigned char *dst = ptr;
    while (bytes >= 32u) {
        __builtin_memset_inline(dst,0,32);
        dst += 32;
        bytes -= 32;
    }
    if (bytes & 16u) { __builtin_memset_inline(dst,0,16); dst+=16; }
    if (bytes & 8u) { __builtin_memset_inline(dst,0,8); dst+=8; }
    if (bytes & 4u) { __builtin_memset_inline(dst,0,4); dst+=4; }
    if (bytes & 2u) { __builtin_memset_inline(dst,0,2); dst+=2; }
    if (bytes & 1u) *dst=0;
}

static TitleFrameResult tf_draw(const TitleFrameVertex vertices[4],
                                const SceGxmTexture *texture0,
                                const SceGxmTexture *texture1,
                                const float yuv_to_rgb[3][4],
                                bool yuv, TitleFrameBlend blend,
                                const TitleFrameClip *clip)
{
    SceGxmFragmentProgram *program;
    const void *indices;
    const void *stream;
    TitleFrameClip full;
    const TitleFrameClip *use_clip;
    unsigned int draw;
    void *uniform = NULL;
    bool blended;
    int rc;

    if (s_tf.phase != TF_PHASE_IN_FRAME) {
        tf_detailf("draw while phase=%d", (int)s_tf.phase);
        return tf_make(TITLE_FRAME_STATE, 0);
    }
    if (vertices == NULL || texture0 == NULL || (yuv && (texture1 == NULL || yuv_to_rgb == NULL))) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0, "draw argument is NULL (yuv=%d)",
                              yuv ? 1 : 0);
    }
    if (blend != TITLE_FRAME_BLEND_OPAQUE && blend != TITLE_FRAME_BLEND_SRC_ALPHA) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0, "draw blend=%d", (int)blend);
    }
    if (s_tf.draw_count >= TITLE_FRAME_MAX_DRAWS) {
        return tf_abort_scene(TITLE_FRAME_FULL, 0, "draw limit %u reached",
                              (unsigned)TITLE_FRAME_MAX_DRAWS);
    }
    if (clip == NULL) {
        full.x0 = 0u;
        full.y0 = 0u;
        full.x1 = TF_W;
        full.y1 = TF_H;
        use_clip = &full;
    } else {
        if (!tf_clip_valid(clip)) {
            return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                                  "clip %u,%u-%u,%u outside panel", clip->x0, clip->y0,
                                  clip->x1, clip->y1);
        }
        use_clip = clip;
    }

    if (yuv) {
        if (!tf_y_format_ok(texture0) || !tf_uv_format_ok(texture1)) {
            return tf_abort_scene(TITLE_FRAME_UNSUPPORTED, 0,
                                  "YUV formats y=0x%08x uv=0x%08x (need U8 .x / U8U8 .xy)",
                                  (unsigned)sceGxmTextureGetFormat(texture0),
                                  (unsigned)sceGxmTextureGetFormat(texture1));
        }
        rc = sceGxmTextureValidate(texture0);
        if (rc != 0) {
            return tf_abort_scene(TITLE_FRAME_GXM, rc, "texture validate y rc=0x%08x",
                                  (unsigned)rc);
        }
        rc = sceGxmTextureValidate(texture1);
        if (rc != 0) {
            return tf_abort_scene(TITLE_FRAME_GXM, rc, "texture validate uv rc=0x%08x",
                                  (unsigned)rc);
        }
    } else {
        rc = sceGxmTextureValidate(texture0);
        if (rc != 0) {
            return tf_abort_scene(TITLE_FRAME_GXM, rc, "texture validate rgba rc=0x%08x",
                                  (unsigned)rc);
        }
    }

    draw = s_tf.draw_count;
    tf_apply_clip(use_clip);
    blended = blend == TITLE_FRAME_BLEND_SRC_ALPHA;
    program = yuv ? s_tf.fp_yuv[blended ? 1u : 0u] : s_tf.fp_rgba[blended ? 1u : 0u];
    if (program == NULL) {
        return tf_abort_scene(TITLE_FRAME_LOCAL, 0, "draw program is NULL");
    }
    sceGxmSetFragmentProgram(s_tf.ctx, program);

    if (yuv) {
        rc = sceGxmReserveFragmentDefaultUniformBuffer(s_tf.ctx, &uniform);
        if (rc != 0) {
            return tf_abort_scene(TITLE_FRAME_GXM, rc, "reserve yuv uniform rc=0x%08x",
                                  (unsigned)rc);
        }
        if (uniform == NULL) {
            return tf_abort_scene(TITLE_FRAME_LOCAL, 0,
                                  "reserve yuv uniform rc=0 buffer=NULL (local refusal)");
        }
        tf_clear_uniform(uniform, s_tf.yuv_default_bytes);
        rc = sceGxmSetUniformDataF(uniform, s_tf.yuv_row[0], 0u, 4u, yuv_to_rgb[0]);
        if (rc == 0) {
            rc = sceGxmSetUniformDataF(uniform, s_tf.yuv_row[1], 0u, 4u, yuv_to_rgb[1]);
        }
        if (rc == 0) {
            rc = sceGxmSetUniformDataF(uniform, s_tf.yuv_row[2], 0u, 4u, yuv_to_rgb[2]);
        }
        if (rc != 0) {
            return tf_abort_scene(TITLE_FRAME_GXM, rc, "set yuv uniform rc=0x%08x",
                                  (unsigned)rc);
        }
    }

    memcpy((unsigned char *)s_tf.geo.base + draw * (TF_VERTICES * TITLE_FRAME_VERTEX_STRIDE),
                  vertices, TF_VERTICES * TITLE_FRAME_VERTEX_STRIDE);
    stream = (const void *)((const unsigned char *)s_tf.geo.base +
                            draw * (TF_VERTICES * TITLE_FRAME_VERTEX_STRIDE));
    indices = (const void *)((const unsigned char *)s_tf.geo.base +
                             TF_GEO_INDEX_RGBA_OFFSET);

    rc = sceGxmSetVertexStream(s_tf.ctx, 0u, stream);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "set vertex stream rc=0x%08x",
                              (unsigned)rc);
    }
    if (yuv) {
        rc = sceGxmSetFragmentTexture(s_tf.ctx, s_tf.yuv_tex_y_index, texture0);
        if (rc == 0) {
            rc = sceGxmSetFragmentTexture(s_tf.ctx, s_tf.yuv_tex_uv_index, texture1);
        }
        if (rc != 0) {
            return tf_abort_scene(TITLE_FRAME_GXM, rc, "set yuv texture rc=0x%08x",
                                  (unsigned)rc);
        }
    } else {
        rc = sceGxmSetFragmentTexture(s_tf.ctx, s_tf.rgba_tex_index, texture0);
        if (rc != 0) {
            return tf_abort_scene(TITLE_FRAME_GXM, rc, "set rgba texture rc=0x%08x",
                                  (unsigned)rc);
        }
    }
    rc = sceGxmDraw(s_tf.ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
                    indices, TF_INDICES);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "draw rc=0x%08x draw=%u",
                              (unsigned)rc, draw);
    }
    s_tf.draw_count++;
    return tf_make(TITLE_FRAME_OK, 0);
}

TitleFrameResult title_frame_draw_rgba(const TitleFrameVertex vertices[4],
                                       const SceGxmTexture *texture,
                                       TitleFrameBlend blend,
                                       const TitleFrameClip *clip)
{
    tf_detail_clear();
    return tf_draw(vertices, texture, NULL, NULL, false, blend, clip);
}

TitleFrameResult title_frame_draw_yuv(const TitleFrameVertex vertices[4],
                                      const SceGxmTexture *y_plane,
                                      const SceGxmTexture *uv_plane,
                                      const float yuv_to_rgb[3][4],
                                      TitleFrameBlend blend,
                                      const TitleFrameClip *clip)
{
    tf_detail_clear();
    return tf_draw(vertices, y_plane, uv_plane, yuv_to_rgb, true, blend, clip);
}

static TitleFrameResult tf_gui_run(const TitleFrameGui2DVertex *vertices, unsigned int quads,
                                         const SceGxmTexture *texture,
                                         const TitleFrameGui2DUniforms *uniforms,
                                         TitleFrameBlend blend,
                                         TitleFrameGui2DPrimitive primitive,
                                         const TitleFrameClip *clip)
{
    SceGxmFragmentProgram *program;
    SceGxmPrimitiveType gxm_primitive;
    TitleFrameClip full;
    const TitleFrameClip *use_clip;
    const void *stream;
    const void *indices;
    void *vuniform = NULL;
    void *funiform = NULL;
    float uv_mode_value;
    unsigned int draw;
    int rc;

    tf_detail_clear();
    if (s_tf.phase != TF_PHASE_IN_FRAME) {
        tf_detailf("GUI draw while phase=%d", (int)s_tf.phase);
        return tf_make(TITLE_FRAME_STATE, 0);
    }
    if (s_tf.gui_vp == NULL || s_tf.gui_fp[0] == NULL || s_tf.gui_fp[1] == NULL) {
        return tf_abort_scene(TITLE_FRAME_STATE, 0,
                              "GUI draw before a successful title_frame_enable_gui_2d");
    }
    if (vertices == NULL || texture == NULL || uniforms == NULL) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                              "GUI draw argument vertices/texture/uniforms is NULL");
    }
    if (blend != TITLE_FRAME_BLEND_OPAQUE && blend != TITLE_FRAME_BLEND_SRC_ALPHA) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                              "GUI draw blend=%d (only OPAQUE/SRC_ALPHA)", (int)blend);
    }
    if (primitive != TITLE_FRAME_GUI_STRIP && primitive != TITLE_FRAME_GUI_FAN) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                              "GUI draw primitive=%d (only STRIP/FAN)", (int)primitive);
    }
    if (!quads || quads > TITLE_FRAME_MAX_DRAWS - s_tf.draw_count) {
        return tf_abort_scene(TITLE_FRAME_FULL, 0, "GUI draw limit %u reached",
                              (unsigned)TITLE_FRAME_MAX_DRAWS);
    }
    if (clip == NULL) {
        full.x0 = 0u;
        full.y0 = 0u;
        full.x1 = TF_W;
        full.y1 = TF_H;
        use_clip = &full;
    } else {
        if (!tf_gui_clip_ok(clip)) {
            return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                                  "GUI clip %u,%u-%u,%u is outside panel or not %ux%u "
                                  "tile-aligned", clip->x0, clip->y0, clip->x1, clip->y1,
                                  (unsigned)SCE_GXM_TILE_SIZEX,
                                  (unsigned)SCE_GXM_TILE_SIZEY);
        }
        use_clip = clip;
    }
    for (unsigned int i = 0; i < quads; i++) {
        if (tf_gui_vertices_finite(vertices + i * 4u)) continue;
        return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                              "GUI vertex contains NaN or infinity");
    }
    if (!tf_gui_uniforms_finite(uniforms)) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                              "GUI uniform contains NaN or infinity");
    }
    if (uniforms->uv_mode != TITLE_FRAME_GUI_UV_BASIC &&
        uniforms->uv_mode != TITLE_FRAME_GUI_UV_WRAP &&
        uniforms->uv_mode != TITLE_FRAME_GUI_UV_CLAMP) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                              "GUI uv_mode=%d (want 0 basic, 1 wrap, 2 clamp)",
                              (int)uniforms->uv_mode);
    }
    if (uniforms->uv_mode == TITLE_FRAME_GUI_UV_WRAP &&
        (uniforms->rect[2] <= uniforms->rect[0] ||
         uniforms->rect[3] <= uniforms->rect[1])) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                              "GUI wrap rectangle has a non-positive period");
    }
    rc = sceGxmTextureValidate(texture);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "GUI texture validate rc=0x%08x",
                              (unsigned)rc);
    }

    draw = s_tf.draw_count;
    tf_apply_clip(use_clip);
    program = s_tf.gui_fp[blend == TITLE_FRAME_BLEND_SRC_ALPHA ? 1u : 0u];
    sceGxmSetVertexProgram(s_tf.ctx, s_tf.gui_vp);
    sceGxmSetFragmentProgram(s_tf.ctx, program);

    /* Reserve both default uniform buffers after binding the GUI programs.
     * The reserved pointers are written directly; this unit never rebinds a
     * ring buffer with sceGxmSet*DefaultUniformBuffer. */
    rc = sceGxmReserveVertexDefaultUniformBuffer(s_tf.ctx, &vuniform);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "GUI reserve vertex uniform rc=0x%08x",
                              (unsigned)rc);
    }
    if (vuniform == NULL) {
        return tf_abort_scene(TITLE_FRAME_LOCAL, 0,
                              "GUI reserve vertex uniform rc=0 buffer=NULL (local refusal)");
    }
    rc = sceGxmReserveFragmentDefaultUniformBuffer(s_tf.ctx, &funiform);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "GUI reserve fragment uniform rc=0x%08x",
                              (unsigned)rc);
    }
    if (funiform == NULL) {
        return tf_abort_scene(TITLE_FRAME_LOCAL, 0,
                              "GUI reserve fragment uniform rc=0 buffer=NULL (local refusal)");
    }

    tf_clear_uniform(vuniform, s_tf.gui_vs_default_bytes);
    tf_clear_uniform(funiform, s_tf.gui_fs_default_bytes);
    uv_mode_value = (float)uniforms->uv_mode;
    rc = sceGxmSetUniformDataF(vuniform, s_tf.gui_matrix, 0u, 16u, uniforms->matrix);
    if (rc == 0) {
        rc = sceGxmSetUniformDataF(vuniform, s_tf.gui_world, 0u, 4u, uniforms->world);
    }
    if (rc == 0) {
        rc = sceGxmSetUniformDataF(vuniform, s_tf.gui_proj, 0u, 4u, uniforms->proj);
    }
    if (rc == 0) {
        rc = sceGxmSetUniformDataF(vuniform, s_tf.gui_inv_size, 0u, 2u, uniforms->inv_size);
    }
    if (rc == 0) {
        rc = sceGxmSetUniformDataF(funiform, s_tf.gui_rect, 0u, 4u, uniforms->rect);
    }
    if (rc == 0) {
        rc = sceGxmSetUniformDataF(funiform, s_tf.gui_mode, 0u, 1u, &uv_mode_value);
    }
    if (rc == 0) {
        rc = sceGxmSetUniformDataF(funiform, s_tf.gui_scale, 0u, 4u, uniforms->scale);
    }
    if (rc == 0) {
        rc = sceGxmSetUniformDataF(funiform, s_tf.gui_ambient, 0u, 4u, uniforms->ambient);
    }
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "GUI set uniform rc=0x%08x",
                              (unsigned)rc);
    }

    /* Reserve quads consecutive 160-byte slots. The GXM stream itself
     * is tightly packed at 144 bytes per quad, with no gaps. */
    unsigned char *dst = (unsigned char *)s_tf.geo.base +
                         draw * (TF_VERTICES * TITLE_FRAME_VERTEX_STRIDE);
    /* Keep writes to the mapped stream in guest ARM code. A variable-size
     * libc copy can cross protected GXM pages inside the host HLE. */
    for (unsigned i=0; i<quads; ++i)
        __builtin_memcpy_inline(dst + i * TF_GUI_VERTEX_BYTES,
                                vertices + i * 4u, TF_GUI_VERTEX_BYTES);
    stream = (const void *)((const unsigned char *)s_tf.geo.base +
                            draw * (TF_VERTICES * TITLE_FRAME_VERTEX_STRIDE));
    indices = (const void *)((const unsigned char *)s_tf.geo.base +
                             TF_GEO_INDEX_GUI_OFFSET);

    rc = sceGxmSetVertexStream(s_tf.ctx, 0u, stream);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "GUI set vertex stream rc=0x%08x",
                              (unsigned)rc);
    }
    rc = sceGxmSetFragmentTexture(s_tf.ctx, s_tf.gui_tex_index, texture);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "GUI set texture rc=0x%08x",
                              (unsigned)rc);
    }
    gxm_primitive = primitive == TITLE_FRAME_GUI_FAN
                        ? SCE_GXM_PRIMITIVE_TRIANGLE_FAN
                        : SCE_GXM_PRIMITIVE_TRIANGLE_STRIP;
    rc = sceGxmDraw(s_tf.ctx, gxm_primitive, SCE_GXM_INDEX_FORMAT_U16, indices,
                    6u * quads - 2u);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "GUI draw rc=0x%08x draw=%u",
                              (unsigned)rc, draw);
    }
    s_tf.draw_count += quads;
    /* title_frame_begin binds s_tf.vp once.  A GUI draw replaced it, so restore
     * it for the unchanged RGBA/YUV tf_draw path.  This bind is void in the
     * SDK and is not treated as an rc. */
    sceGxmSetVertexProgram(s_tf.ctx, s_tf.vp);
    return tf_make(TITLE_FRAME_OK, 0);
}

TitleFrameResult title_frame_draw_gui_2d(const TitleFrameGui2DVertex vertices[4],
                                         const SceGxmTexture *texture,
                                         const TitleFrameGui2DUniforms *uniforms,
                                         TitleFrameBlend blend,
                                         TitleFrameGui2DPrimitive primitive,
                                         const TitleFrameClip *clip)
{
    return tf_gui_run(vertices, 1u, texture, uniforms, blend, primitive, clip);
}

TitleFrameResult title_frame_draw_gui_strip(const TitleFrameGui2DVertex *vertices,
                                            unsigned int quads, const SceGxmTexture *texture,
                                            const TitleFrameGui2DUniforms *uniforms,
                                            TitleFrameBlend blend)
{
    return tf_gui_run(vertices, quads, texture, uniforms, blend, TITLE_FRAME_GUI_STRIP, NULL);
}

/* The glyph staging base and its immutable ramp, both inside the one mapped geometry block. */
static unsigned char *tf_glyph_vertices(void)
{
    return (unsigned char *)s_tf.geo.base + TF_GEO_GLYPH_VERTEX_OFFSET;
}

static const unsigned short *tf_glyph_ramp(void)
{
    return (const unsigned short *)((const unsigned char *)s_tf.geo.base +
                                    TF_GEO_GLYPH_INDEX_OFFSET);
}

TitleFrameResult title_frame_draw_glyph(const TitleFrameGlyphDraw *draw,
                                        unsigned int *quads)
{
    SceGxmFragmentProgram *program;
    TitleFrameClip full;
    const TitleFrameClip *use_clip;
    const unsigned char *src;
    unsigned char *dst;
    const unsigned short *ramp;
    const void *stream;
    const void *indices;
    void *vuniform = NULL;
    void *funiform = NULL;
    unsigned int segment[TF_GLYPH_QUAD_INDICES];
    const unsigned int tri[TF_GLYPH_QUAD_VERTICES] = {0u, 1u, 2u, 0u, 2u, 3u};
    unsigned int segment_len = 0u;
    unsigned int quad_count = 0u;
    unsigned int highest = 0u;
    unsigned int i;
    unsigned int k;
    unsigned int written;
    int rc;

    tf_detail_clear();
    if (quads != NULL) {
        *quads = 0u;
    }
    if (s_tf.phase != TF_PHASE_IN_FRAME) {
        tf_detailf("glyph draw while phase=%d", (int)s_tf.phase);
        return tf_make(TITLE_FRAME_STATE, 0);
    }
    if (s_tf.glyph_vp == NULL || s_tf.glyph_fp[0] == NULL || s_tf.glyph_fp[1] == NULL) {
        return tf_abort_scene(TITLE_FRAME_STATE, 0,
                              "glyph draw before a successful title_frame_enable_glyph");
    }
    if (draw == NULL || draw->vertices == NULL || draw->indices == NULL ||
        draw->particle_cb == NULL || draw->view_proj == NULL || draw->hdr_cb == NULL ||
        draw->texture == NULL) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                              "glyph draw argument is NULL (vertices/indices/texture/CBs)");
    }
    if (draw->blend != TITLE_FRAME_BLEND_OPAQUE &&
        draw->blend != TITLE_FRAME_BLEND_SRC_ALPHA) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0, "glyph draw blend=%d (only OPAQUE/SRC_ALPHA)",
                              (int)draw->blend);
    }
    if (draw->vertex_count == 0u || draw->vertex_count > TITLE_FRAME_GLYPH_MAX_VERTICES ||
        draw->index_count == 0u || draw->index_count > TITLE_FRAME_GLYPH_MAX_INDICES) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                              "glyph draw vertex_count=%u index_count=%u (limits %u/%u)",
                              draw->vertex_count, draw->index_count,
                              (unsigned)TITLE_FRAME_GLYPH_MAX_VERTICES,
                              (unsigned)TITLE_FRAME_GLYPH_MAX_INDICES);
    }
    if (s_tf.draw_count >= TITLE_FRAME_MAX_DRAWS) {
        return tf_abort_scene(TITLE_FRAME_FULL, 0, "glyph draw limit %u reached",
                              (unsigned)TITLE_FRAME_MAX_DRAWS);
    }
    if (draw->clip == NULL) {
        full.x0 = 0u;
        full.y0 = 0u;
        full.x1 = TF_W;
        full.y1 = TF_H;
        use_clip = &full;
    } else {
        if (!tf_gui_clip_ok(draw->clip)) {
            return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                                  "glyph clip %u,%u-%u,%u is outside panel or not %ux%u "
                                  "tile-aligned", draw->clip->x0, draw->clip->y0,
                                  draw->clip->x1, draw->clip->y1,
                                  (unsigned)SCE_GXM_TILE_SIZEX,
                                  (unsigned)SCE_GXM_TILE_SIZEY);
        }
        use_clip = draw->clip;
    }
    rc = sceGxmTextureValidate(draw->texture);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "glyph texture validate rc=0x%08x",
                              (unsigned)rc);
    }

    /* Worst case before anything is written: a quad needs four indices plus one separator, so
     * this bound cannot be exceeded by a well-formed span that still fits the frame budget. */
    if (draw->index_count >
        (TITLE_FRAME_GLYPH_MAX_VERTICES / TF_GLYPH_QUAD_VERTICES) *
            (TF_GLYPH_QUAD_INDICES + 1u)) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                              "glyph index_count %u cannot fit the %u-vertex frame budget",
                              draw->index_count, (unsigned)TITLE_FRAME_GLYPH_MAX_VERTICES);
    }
    if (s_tf.glyph_used >= TITLE_FRAME_GLYPH_MAX_VERTICES) {
        return tf_abort_scene(TITLE_FRAME_FULL, 0,
                              "glyph frame vertex budget %u already used", s_tf.glyph_used);
    }

    /* Split the index span on 0xffff and expand in the same walk.  GXM has no primitive restart
     * (the SDK's SceGxmPrimitiveType has no restart value and there is no restart setter), so
     * the restart the original IB carries is resolved here.  Every segment must be exactly four
     * indices and the span must end on a separator, because the reviewed IB writer emits
     * {i,i+1,i+2,i+3,0xffff} per quad; anything else is a refusal, never a guess, and a refusal
     * here advances nothing: the scene closes and no draw is issued.  Each quad's four absolute
     * vertices are range-checked against the caller's span before that quad is copied, so no
     * copy can read past it. */
    dst = tf_glyph_vertices() + s_tf.glyph_used * TITLE_FRAME_GLYPH_VERTEX_STRIDE;
    for (i = 0u; i < draw->index_count; i++) {
        unsigned short value = draw->indices[i];

        if (value != 0xFFFFu) {
            if (segment_len >= TF_GLYPH_QUAD_INDICES) {
                return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                                      "glyph IB segment at index %u exceeds %u indices", i,
                                      (unsigned)TF_GLYPH_QUAD_INDICES);
            }
            segment[segment_len] = (unsigned int)value + draw->base_vertex;
            segment_len++;
            continue;
        }
        if (segment_len != TF_GLYPH_QUAD_INDICES) {
            return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                                  "glyph IB segment at index %u has %u indices, want %u", i,
                                  segment_len, (unsigned)TF_GLYPH_QUAD_INDICES);
        }
        highest = segment[0];
        for (k = 1u; k < TF_GLYPH_QUAD_INDICES; k++) {
            if (segment[k] > highest) {
                highest = segment[k];
            }
        }
        if (highest >= draw->vertex_count) {
            return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                                  "glyph index %u (baseVertex %u) is outside vertex_count %u",
                                  highest, draw->base_vertex, draw->vertex_count);
        }
        /* Expand the quad into the triangle list {0,1,2, 0,2,3}: six stride-32 verbatim copies.
         * The whole 32-byte cell is copied, including the element at offset 28 this shader does
         * not read, so the IA sees the original vertex bytes. */
        for (k = 0u; k < TF_GLYPH_QUAD_VERTICES; k++) {
            src = draw->vertices + segment[tri[k]] * TITLE_FRAME_GLYPH_VERTEX_STRIDE;
            memcpy(dst + k * TITLE_FRAME_GLYPH_VERTEX_STRIDE, src,
                          (SceSize)TITLE_FRAME_GLYPH_VERTEX_STRIDE);
        }
        dst += TF_GLYPH_QUAD_VERTICES * TITLE_FRAME_GLYPH_VERTEX_STRIDE;
        quad_count++;
        segment_len = 0u;
    }
    if (segment_len != 0u) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                              "glyph IB ends %u indices after its last 0xffff, want a separator",
                              segment_len);
    }
    if (quad_count == 0u) {
        return tf_abort_scene(TITLE_FRAME_INVALID, 0, "glyph IB names no quad");
    }
    if (s_tf.glyph_used + quad_count * TF_GLYPH_QUAD_VERTICES >
        TITLE_FRAME_GLYPH_MAX_VERTICES) {
        return tf_abort_scene(TITLE_FRAME_FULL, 0,
                              "glyph frame vertex budget %u exhausted by %u quads at %u used",
                              (unsigned)TITLE_FRAME_GLYPH_MAX_VERTICES, quad_count,
                              s_tf.glyph_used);
    }

    tf_apply_clip(use_clip);
    program = s_tf.glyph_fp[draw->blend == TITLE_FRAME_BLEND_SRC_ALPHA ? 1u : 0u];
    sceGxmSetVertexProgram(s_tf.ctx, s_tf.glyph_vp);
    sceGxmSetFragmentProgram(s_tf.ctx, program);

    /* Reserve both default uniform buffers after binding the glyph programs and write the three
     * original constant blocks into them verbatim: 48 + 432 bytes into the vertex block at the
     * offsets the reflection proves, 16 bytes into the fragment block.  Like every other path
     * here, a reserved buffer is never re-bound with sceGxmSet*DefaultUniformBuffer. */
    rc = sceGxmReserveVertexDefaultUniformBuffer(s_tf.ctx, &vuniform);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "glyph reserve vertex uniform rc=0x%08x",
                              (unsigned)rc);
    }
    if (vuniform == NULL) {
        return tf_abort_scene(TITLE_FRAME_LOCAL, 0,
                              "glyph reserve vertex uniform rc=0 buffer=NULL (local refusal)");
    }
    rc = sceGxmReserveFragmentDefaultUniformBuffer(s_tf.ctx, &funiform);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "glyph reserve fragment uniform rc=0x%08x",
                              (unsigned)rc);
    }
    if (funiform == NULL) {
        return tf_abort_scene(TITLE_FRAME_LOCAL, 0,
                              "glyph reserve fragment uniform rc=0 buffer=NULL (local refusal)");
    }

    tf_clear_uniform(vuniform, s_tf.glyph_vs_default_bytes);
    tf_clear_uniform(funiform, s_tf.glyph_fs_default_bytes);
    rc = sceGxmSetUniformDataF(vuniform, s_tf.glyph_particle, 0u,
                               TITLE_FRAME_GLYPH_PARTICLE_BYTES / 4u,
                               (const float *)draw->particle_cb);
    if (rc == 0) {
        rc = sceGxmSetUniformDataF(vuniform, s_tf.glyph_view_proj, 0u,
                                   TITLE_FRAME_GLYPH_VIEW_PROJ_BYTES / 4u,
                                   (const float *)draw->view_proj);
    }
    if (rc == 0) {
        rc = sceGxmSetUniformDataF(funiform, s_tf.glyph_hdr, 0u,
                                   TITLE_FRAME_GLYPH_HDR_BYTES / 4u,
                                   (const float *)draw->hdr_cb);
    }
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "glyph set uniform rc=0x%08x",
                              (unsigned)rc);
    }

    /* The stream is the pool base and the index pointer is ramp + used, whose values are
     * exactly this draw's own vertex numbers, so no draw can read another draw's vertices. */
    stream = tf_glyph_vertices();
    ramp = (const unsigned short *)tf_glyph_ramp();
    written = s_tf.glyph_used;
    indices = (const void *)(ramp + written);
    rc = sceGxmSetVertexStream(s_tf.ctx, 0u, stream);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "glyph set vertex stream rc=0x%08x",
                              (unsigned)rc);
    }
    rc = sceGxmSetFragmentTexture(s_tf.ctx, s_tf.glyph_tex_index, draw->texture);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "glyph set texture rc=0x%08x", (unsigned)rc);
    }
    rc = sceGxmDraw(s_tf.ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices,
                    quad_count * TF_GLYPH_QUAD_VERTICES);
    if (rc != 0) {
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "glyph draw rc=0x%08x quads=%u",
                              (unsigned)rc, quad_count);
    }
    s_tf.glyph_used = written + quad_count * TF_GLYPH_QUAD_VERTICES;
    s_tf.draw_count++;
    /* As after a GUI draw: title_frame_begin bound the base vertex program once, so restore it
     * for the unchanged RGBA/YUV path.  This bind is void in the SDK and is not an rc. */
    sceGxmSetVertexProgram(s_tf.ctx, s_tf.vp);
    if (quads != NULL) {
        *quads = quad_count;
    }
    return tf_make(TITLE_FRAME_OK, 0);
}

TitleFrameResult title_frame_end(void)
{
    SceDisplayFrameBuf fb;
    SceDisplayFrameBuf current;
    unsigned int draw;
    int rc;
    int wait_rc;

    tf_detail_clear();
    if (s_tf.phase != TF_PHASE_IN_FRAME) {
        tf_detailf("end while phase=%d", (int)s_tf.phase);
        return tf_make(TITLE_FRAME_STATE, 0);
    }
    if (s_tf.draw_count <= 1u) {
        /* No caller draw reached the GPU.  Abort the scene before any
         * EndScene/Finish/present so an empty frame is never published. */
        return tf_abort_scene(TITLE_FRAME_INVALID, 0,
                              "end with zero draws; scene aborted before publication");
    }

    rc = pm_end_frame();
    uint64_t submitted=sceKernelGetProcessTimeWide();
    perf.draw+=submitted-perf.start;
    if (rc != 0)
        return tf_abort_scene(TITLE_FRAME_GXM, rc, "player draw rc=0x%08x", (unsigned)rc);

    rc = sceGxmEndScene(s_tf.ctx, NULL, NULL);
    if (rc != 0) {
        s_tf.retain_gpu = true;
        s_tf.phase = TF_PHASE_FAILED;
        tf_detailf("end scene rc=0x%08x (GPU owner retained)", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    /* sceGxmFinish is void; no rc is fabricated for it. */
    sceGxmFinish(s_tf.ctx);
    draw = s_tf.back;
    uint64_t finished=sceKernelGetProcessTimeWide();
    perf.finish+=finished-submitted;
    if (vita_keyboard_active()) {
        SceCommonDialogUpdateParam p={0};
        p.renderTarget.colorSurfaceData=s_tf.color[draw].base;
        p.renderTarget.colorFormat=SCE_GXM_COLOR_FORMAT_A8B8G8R8;
        p.renderTarget.surfaceType=SCE_GXM_COLOR_SURFACE_LINEAR;
        p.renderTarget.width=p.renderTarget.strideInPixels=TF_W;
        p.renderTarget.height=TF_H;
        p.displaySyncObject=s_tf.sync[draw];
        rc=sceCommonDialogUpdate(&p);
        if (!rc) rc=sceGxmDisplayQueueAddEntry(s_tf.sync[draw^1],s_tf.sync[draw],&s_tf.color[draw].base);
        if (!rc) rc=sceGxmDisplayQueueFinish();
        if (rc) return tf_make(TITLE_FRAME_GXM,rc);
    }

    rc = tf_get_current(&current);
    if (rc != 0) {
        s_tf.phase = TF_PHASE_FAILED;
        tf_detailf("end GetFrameBuf rc=0x%08x", (unsigned)rc);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (s_tf.front_valid) {
        if (current.base != s_tf.color[s_tf.front].base) {
            s_tf.phase = TF_PHASE_FAILED;
            tf_detailf("end scanout foreign current=%08x front=%08x",
                       (unsigned)(uintptr_t)current.base,
                       (unsigned)(uintptr_t)s_tf.color[s_tf.front].base);
            return tf_make(TITLE_FRAME_SCANOUT_FOREIGN, 0);
        }
    } else if (current.base != NULL && !tf_is_our_base(current.base)) {
        if (!s_tf.claim_scanout) {
            s_tf.phase = TF_PHASE_FAILED;
            tf_detailf("end first present foreign current=%08x; claim_scanout=0",
                       (unsigned)(uintptr_t)current.base);
            return tf_make(TITLE_FRAME_SCANOUT_FOREIGN, 0);
        }
        if (!s_tf.claim_base_valid || current.base != s_tf.claim_base) {
            s_tf.phase = TF_PHASE_FAILED;
            tf_detailf("end scanout changed during frame current=%08x begin=%08x",
                       (unsigned)(uintptr_t)current.base,
                       (unsigned)(uintptr_t)s_tf.claim_base);
            return tf_make(TITLE_FRAME_SCANOUT_FOREIGN, 0);
        }
    }

    sceClibMemset(&fb, 0, sizeof fb);
    fb.size = (SceSize)sizeof fb;
    fb.base = s_tf.color[draw].base;
    fb.pitch = TF_W;
    fb.width = TF_W;
    fb.height = TF_H;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    rc = sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    if (rc != 0) {
        s_tf.phase = TF_PHASE_FAILED;
        tf_detailf("SetFrameBuf rc=0x%08x base=%08x pitch=%u", (unsigned)rc,
                   (unsigned)(uintptr_t)fb.base, (unsigned)fb.pitch);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    s_tf.display_published = true;

    wait_rc = sceDisplayWaitSetFrameBuf();
    if (wait_rc != 0) {
        s_tf.phase = TF_PHASE_FAILED;
        tf_detailf("WaitSetFrameBuf rc=0x%08x requested=%08x", (unsigned)wait_rc,
                   (unsigned)(uintptr_t)fb.base);
        return tf_make(TITLE_FRAME_GXM, wait_rc);
    }
    rc = tf_get_current(&current);
    if (rc != 0) {
        s_tf.phase = TF_PHASE_FAILED;
        tf_detailf("GetFrameBuf after wait rc=0x%08x requested=%08x", (unsigned)rc,
                   (unsigned)(uintptr_t)fb.base);
        return tf_make(TITLE_FRAME_GXM, rc);
    }
    if (current.base != fb.base) {
        int wait2_rc = sceDisplayWaitVblankStartMulti(1u);

        if (wait2_rc != 0) {
            s_tf.phase = TF_PHASE_FAILED;
            tf_detailf("latch retry wait rc=0x%08x requested=%08x",
                       (unsigned)wait2_rc, (unsigned)(uintptr_t)fb.base);
            return tf_make(TITLE_FRAME_GXM, wait2_rc);
        }
        rc = tf_get_current(&current);
        if (rc != 0) {
            s_tf.phase = TF_PHASE_FAILED;
            tf_detailf("latch requery rc=0x%08x requested=%08x", (unsigned)rc,
                       (unsigned)(uintptr_t)fb.base);
            return tf_make(TITLE_FRAME_GXM, rc);
        }
        if (current.base != fb.base) {
            s_tf.phase = TF_PHASE_FAILED;
            tf_detailf("latch mismatch requested=%08x current=%08x after retry (local refusal)",
                       (unsigned)(uintptr_t)fb.base, (unsigned)(uintptr_t)current.base);
            /* No SDK call failed here; rc 0 is not fabricated as an SDK rc. */
            return tf_make(TITLE_FRAME_LATCH, 0);
        }
    }

    uint64_t now=sceKernelGetProcessTimeWide();
    perf.wait+=now-finished;
    if (!perf.frames) perf.last=perf.start;
    if (++perf.frames==128) {
        char line[160];
        sceClibSnprintf(line,sizeof line,"[frame] 128 in %u ms player=%u us clear=%u submit=%u finish=%u display=%u\n",
            (unsigned)((now-perf.last)/1000),perf.chars,(unsigned)(perf.clear/128),
            (unsigned)((perf.draw-perf.clear)/128),(unsigned)(perf.finish/128),(unsigned)(perf.wait/128));
        mhgu_aot_log_line(line);
        memset(&perf,0,sizeof perf);
    }
    s_tf.front = draw;
    s_tf.front_valid = true;
    s_tf.back = draw ^ 1u;
    s_tf.claim_base_valid = false;
    s_tf.claim_base = NULL;
    s_tf.phase = TF_PHASE_READY;
    return tf_make(TITLE_FRAME_OK, 0);
}

static bool tf_gui_release_all(int *first_error)
{
    bool clean = true;
    int rc;

    if (s_tf.patcher == NULL) {
        if (s_tf.gui_vp != NULL || s_tf.gui_fp[0] != NULL || s_tf.gui_fp[1] != NULL ||
            s_tf.gui_vs_registered || s_tf.gui_fs_registered) {
            tf_detail_appendf(" GUI owner without a patcher");
            return false;
        }
        return true;
    }

    /* After Finish: release the patched GUI programs first, then unregister
     * their ids, then the caller may destroy the shared patcher.  A failed
     * release keeps the object and the patcher for a later retry; nothing is
     * reacquired or unmapped early. */
    if (s_tf.gui_fp[1] != NULL) {
        rc = sceGxmShaderPatcherReleaseFragmentProgram(s_tf.patcher, s_tf.gui_fp[1]);
        if (rc != 0) {
            clean = false;
            if (*first_error == 0) {
                *first_error = rc;
            }
            tf_detail_appendf(" GUI release blend fp rc=0x%08x", (unsigned)rc);
        } else {
            s_tf.gui_fp[1] = NULL;
        }
    }
    if (s_tf.gui_fp[0] != NULL) {
        rc = sceGxmShaderPatcherReleaseFragmentProgram(s_tf.patcher, s_tf.gui_fp[0]);
        if (rc != 0) {
            clean = false;
            if (*first_error == 0) {
                *first_error = rc;
            }
            tf_detail_appendf(" GUI release opaque fp rc=0x%08x", (unsigned)rc);
        } else {
            s_tf.gui_fp[0] = NULL;
        }
    }
    if (s_tf.gui_vp != NULL) {
        rc = sceGxmShaderPatcherReleaseVertexProgram(s_tf.patcher, s_tf.gui_vp);
        if (rc != 0) {
            clean = false;
            if (*first_error == 0) {
                *first_error = rc;
            }
            tf_detail_appendf(" GUI release vp rc=0x%08x", (unsigned)rc);
        } else {
            s_tf.gui_vp = NULL;
        }
    }
    if (!clean) {
        tf_detail_appendf(" GUI programs retained");
        return false;
    }

    if (s_tf.gui_fs_registered) {
        if (s_tf.gui_fs_id == NULL) {
            clean = false;
            tf_detail_appendf(" GUI fragment id is NULL");
        } else {
            rc = sceGxmShaderPatcherUnregisterProgram(s_tf.patcher, s_tf.gui_fs_id);
            if (rc != 0) {
                clean = false;
                if (*first_error == 0) {
                    *first_error = rc;
                }
                tf_detail_appendf(" GUI unregister fs rc=0x%08x", (unsigned)rc);
            } else {
                s_tf.gui_fs_registered = false;
                s_tf.gui_fs_id = NULL;
            }
        }
    }
    if (s_tf.gui_vs_registered) {
        if (s_tf.gui_vs_id == NULL) {
            clean = false;
            tf_detail_appendf(" GUI vertex id is NULL");
        } else {
            rc = sceGxmShaderPatcherUnregisterProgram(s_tf.patcher, s_tf.gui_vs_id);
            if (rc != 0) {
                clean = false;
                if (*first_error == 0) {
                    *first_error = rc;
                }
                tf_detail_appendf(" GUI unregister vs rc=0x%08x", (unsigned)rc);
            } else {
                s_tf.gui_vs_registered = false;
                s_tf.gui_vs_id = NULL;
            }
        }
    }
    if (!clean) {
        tf_detail_appendf(" GUI program ids retained");
    }
    return clean;
}

/* The glyph owner is released in the same order the GUI owner is: patched fragment programs,
 * then the vertex program, then the two registered ids.  A failed release keeps that object and
 * the patcher for a later retry, and nothing is unmapped or freed early. */
static bool tf_glyph_release_all(int *first_error)
{
    bool clean = true;
    unsigned int pass;
    int rc;

    if (s_tf.patcher == NULL) {
        if (s_tf.glyph_vp != NULL || s_tf.glyph_fp[0] != NULL || s_tf.glyph_fp[1] != NULL ||
            s_tf.glyph_vs_registered || s_tf.glyph_fs_registered) {
            tf_detail_appendf(" glyph owner without a patcher");
            return false;
        }
        return true;
    }

    for (pass = 0u; pass < 2u; pass++) {
        unsigned int slot = 1u - pass; /* blend first, then opaque, as the GUI owner does */
        const char *tag = slot == 1u ? " blend" : " opaque";

        if (s_tf.glyph_fp[slot] == NULL) {
            continue;
        }
        rc = sceGxmShaderPatcherReleaseFragmentProgram(s_tf.patcher, s_tf.glyph_fp[slot]);
        if (rc != 0) {
            clean = false;
            if (*first_error == 0) {
                *first_error = rc;
            }
            tf_detail_appendf(" glyph release%s fp rc=0x%08x", tag, (unsigned)rc);
        } else {
            s_tf.glyph_fp[slot] = NULL;
        }
    }
    if (s_tf.glyph_vp != NULL) {
        rc = sceGxmShaderPatcherReleaseVertexProgram(s_tf.patcher, s_tf.glyph_vp);
        if (rc != 0) {
            clean = false;
            if (*first_error == 0) {
                *first_error = rc;
            }
            tf_detail_appendf(" glyph release vp rc=0x%08x", (unsigned)rc);
        } else {
            s_tf.glyph_vp = NULL;
        }
    }
    if (!clean) {
        tf_detail_appendf(" glyph programs retained");
        return false;
    }

    if (s_tf.glyph_fs_registered) {
        if (s_tf.glyph_fs_id == NULL) {
            clean = false;
            tf_detail_appendf(" glyph fragment id is NULL");
        } else {
            rc = sceGxmShaderPatcherUnregisterProgram(s_tf.patcher, s_tf.glyph_fs_id);
            if (rc != 0) {
                clean = false;
                if (*first_error == 0) {
                    *first_error = rc;
                }
                tf_detail_appendf(" glyph unregister fs rc=0x%08x", (unsigned)rc);
            } else {
                s_tf.glyph_fs_registered = false;
                s_tf.glyph_fs_id = NULL;
            }
        }
    }
    if (s_tf.glyph_vs_registered) {
        if (s_tf.glyph_vs_id == NULL) {
            clean = false;
            tf_detail_appendf(" glyph vertex id is NULL");
        } else {
            rc = sceGxmShaderPatcherUnregisterProgram(s_tf.patcher, s_tf.glyph_vs_id);
            if (rc != 0) {
                clean = false;
                if (*first_error == 0) {
                    *first_error = rc;
                }
                tf_detail_appendf(" glyph unregister vs rc=0x%08x", (unsigned)rc);
            } else {
                s_tf.glyph_vs_registered = false;
                s_tf.glyph_vs_id = NULL;
            }
        }
    }
    if (!clean) {
        tf_detail_appendf(" glyph program ids retained");
    }
    return clean;
}

TitleFrameResult title_frame_shutdown(void)
{
    bool retain_gpu;
    bool retain_patcher = false;
    bool retain_color = false;
    bool blocks_clean = true;
    bool clean;
    int first_error = 0;
    int rc;
    mhgu_aot_result nr;

    tf_detail_clear();
    if (s_tf.phase == TF_PHASE_EMPTY || s_tf.phase == TF_PHASE_CLOSED) {
        s_tf.phase = TF_PHASE_CLOSED;
        return tf_make(TITLE_FRAME_OK, 0);
    }

    retain_gpu = s_tf.retain_gpu;
    if (s_tf.phase == TF_PHASE_IN_FRAME && s_tf.ctx != NULL) {
        rc = sceGxmEndScene(s_tf.ctx, NULL, NULL);
        if (rc != 0) {
            retain_gpu = true;
            s_tf.retain_gpu = true;
            first_error = rc;
            tf_detailf("shutdown end-scene rc=0x%08x", (unsigned)rc);
        }
    }
    if (s_tf.ctx != NULL) {
        sceGxmFinish(s_tf.ctx);
    }

    if (retain_gpu) {
        if (s_tf.detail[0] == '\0') {
            tf_detailf("shutdown retained GPU owner after an incomplete scene");
        } else {
            tf_detail_appendf(" (GPU owner retained)");
        }
        s_tf.phase = TF_PHASE_FAILED;
        return tf_make(TITLE_FRAME_RETAINED, first_error);
    }

    /* Never free a surface before the display has accepted and waited on a
     * NULL NEXTFRAME request.  A failed request keeps both colour blocks. */
    if (s_tf.display_published) {
        int black_rc = sceDisplaySetFrameBuf(NULL, SCE_DISPLAY_SETBUF_NEXTFRAME);

        if (black_rc != 0) {
            retain_color = true;
            first_error = black_rc;
            tf_detailf("blackout SetFrameBuf rc=0x%08x; colour blocks retained",
                       (unsigned)black_rc);
        } else {
            int black_wait_rc = sceDisplayWaitSetFrameBuf();

            if (black_wait_rc != 0) {
                retain_color = true;
                first_error = black_wait_rc;
                tf_detailf("blackout WaitSetFrameBuf rc=0x%08x; colour blocks retained",
                           (unsigned)black_wait_rc);
            } else {
                s_tf.display_published = false;
            }
        }
    }

    if (!pm_cleanup(&first_error)) {
        retain_patcher = true;
        if (!first_error) first_error = -1;
    }
    if (!tf_gui_release_all(&first_error)) {
        retain_patcher = true;
    }
    if (!tf_glyph_release_all(&first_error)) {
        retain_patcher = true;
    }

    if (s_tf.fp_yuv[1] != NULL) {
        rc = sceGxmShaderPatcherReleaseFragmentProgram(s_tf.patcher, s_tf.fp_yuv[1]);
        if (rc != 0) {
            retain_patcher = true;
            first_error = first_error != 0 ? first_error : rc;
            tf_detail_appendf(" release yuv blend rc=0x%08x", (unsigned)rc);
        } else {
            s_tf.fp_yuv[1] = NULL;
        }
    }
    if (s_tf.fp_yuv[0] != NULL) {
        rc = sceGxmShaderPatcherReleaseFragmentProgram(s_tf.patcher, s_tf.fp_yuv[0]);
        if (rc != 0) {
            retain_patcher = true;
            first_error = first_error != 0 ? first_error : rc;
            tf_detail_appendf(" release yuv opaque rc=0x%08x", (unsigned)rc);
        } else {
            s_tf.fp_yuv[0] = NULL;
        }
    }
    if (s_tf.fp_rgba[1] != NULL) {
        rc = sceGxmShaderPatcherReleaseFragmentProgram(s_tf.patcher, s_tf.fp_rgba[1]);
        if (rc != 0) {
            retain_patcher = true;
            first_error = first_error != 0 ? first_error : rc;
            tf_detail_appendf(" release rgba blend rc=0x%08x", (unsigned)rc);
        } else {
            s_tf.fp_rgba[1] = NULL;
        }
    }
    if (s_tf.fp_rgba[0] != NULL) {
        rc = sceGxmShaderPatcherReleaseFragmentProgram(s_tf.patcher, s_tf.fp_rgba[0]);
        if (rc != 0) {
            retain_patcher = true;
            first_error = first_error != 0 ? first_error : rc;
            tf_detail_appendf(" release rgba opaque rc=0x%08x", (unsigned)rc);
        } else {
            s_tf.fp_rgba[0] = NULL;
        }
    }
    if (s_tf.vp != NULL) {
        rc = sceGxmShaderPatcherReleaseVertexProgram(s_tf.patcher, s_tf.vp);
        if (rc != 0) {
            retain_patcher = true;
            first_error = first_error != 0 ? first_error : rc;
            tf_detail_appendf(" release vertex program rc=0x%08x", (unsigned)rc);
        } else {
            s_tf.vp = NULL;
        }
    }

    for (unsigned i=0;i<2;i++) if (s_tf.sync[i]) {
        rc=sceGxmSyncObjectDestroy(s_tf.sync[i]);
        if (!rc) s_tf.sync[i]=NULL;
        else if (!first_error) first_error=rc;
    }
    if (s_tf.rt != NULL) {
        rc = sceGxmDestroyRenderTarget(s_tf.rt);
        if (rc != 0) {
            first_error = first_error != 0 ? first_error : rc;
            tf_detail_appendf(" destroy render target rc=0x%08x", (unsigned)rc);
        } else {
            s_tf.rt = NULL;
        }
    }
    if (s_tf.patcher != NULL) {
        if (retain_patcher) {
            tf_detail_appendf(" patcher retained");
        } else {
            rc = sceGxmShaderPatcherDestroy(s_tf.patcher);
            if (rc != 0) {
                retain_patcher = true;
                first_error = first_error != 0 ? first_error : rc;
                tf_detail_appendf(" destroy patcher rc=0x%08x", (unsigned)rc);
            } else {
                s_tf.patcher = NULL;
            }
        }
    }

    if (!retain_patcher) {
        if (!tf_block_release(&s_tf.fusse, "fusse", &first_error)) {
            blocks_clean = false;
        }
        if (!tf_block_release(&s_tf.vusse, "vusse", &first_error)) {
            blocks_clean = false;
        }
        if (!tf_block_release(&s_tf.ubuf, "ubuf", &first_error)) {
            blocks_clean = false;
        }
        if (!tf_block_release(&s_tf.host, "host", &first_error)) {
            blocks_clean = false;
        }
    } else {
        blocks_clean = false;
        tf_detail_appendf(" host/ubuf/vusse/fusse retained");
    }
    if (!tf_block_release(&s_tf.geo, "geometry", &first_error)) {
        blocks_clean = false;
    }
    if (!tf_block_release(&s_tf.depth, "depth", &first_error)) {
        blocks_clean = false;
    }
    if (!retain_color) {
        if (!tf_block_release(&s_tf.color[1], "color1", &first_error)) {
            blocks_clean = false;
        }
        if (!tf_block_release(&s_tf.color[0], "color0", &first_error)) {
            blocks_clean = false;
        }
    } else {
        blocks_clean = false;
        tf_detail_appendf(" colour blocks retained");
    }

    if (s_tf.borrowed) {
        nr = ngx_borrow_end();
        if (nr.status != MHGU_AOT_OK) {
            blocks_clean = false;
            first_error = first_error != 0 ? first_error : nr.platform_error;
            tf_detail_appendf(" borrow_end status=%d rc=0x%08x", (int)nr.status,
                              (unsigned)nr.platform_error);
        } else {
            s_tf.borrowed = false;
        }
    }

    clean = s_tf.rt == NULL && s_tf.patcher == NULL && !retain_color &&
            !s_tf.display_published && blocks_clean && !s_tf.borrowed &&
            s_tf.gui_vp == NULL && s_tf.gui_fp[0] == NULL && s_tf.gui_fp[1] == NULL &&
            !s_tf.gui_vs_registered && !s_tf.gui_fs_registered;
    s_tf.phase = clean ? TF_PHASE_CLOSED : TF_PHASE_FAILED;
    if (clean) {
        return tf_make(TITLE_FRAME_OK, 0);
    }
    if (s_tf.detail[0] == '\0') {
        tf_detailf("shutdown retained an owner");
    }
    return tf_make(TITLE_FRAME_RETAINED, first_error);
}

const char *title_frame_last_error(void)
{
    return s_tf.detail[0] != '\0' ? s_tf.detail : "title_frame: no error recorded";
}
