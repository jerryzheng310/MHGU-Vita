#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

#include "avc_probe_video.h"
#include "debug_ui_gxp.h"
#include "native_gxm.h"

#define AVC_PREVIEW_SCANOUT_COUNT 2u
#define AVC_PREVIEW_SCANOUT_BYTES (2u * 1024u * 1024u)
#define AVC_PREVIEW_UBUF_BYTES 0x4000u
#define AVC_PREVIEW_USSE_BYTES 0x10000u
#define AVC_PREVIEW_HOST_BYTES 0x10000u
#define AVC_PREVIEW_DEPTH_BYTES \
    (AVC_PROBE_VIDEO_WIDTH * AVC_PROBE_VIDEO_HEIGHT * 4u)
#define AVC_PREVIEW_VERT_BYTES 0x1000u
#define AVC_PREVIEW_INDEX_BYTES 0x1000u
#define AVC_PREVIEW_PROG_BYTES 4096u
#define AVC_PREVIEW_PROG_VS_OFFSET 0u
#define AVC_PREVIEW_PROG_FS_OFFSET 512u
#define AVC_PREVIEW_WAIT_SLICE_US 2000u

/* Fixed probe geometry: 960*4 == 3840 byte rows, 960*544*4 == 2088960
 * bytes, and one 2 MiB CDRAM scanout holds that coded frame. */
static_assert(AVC_PROBE_VIDEO_STRIDE_BYTES == 3840u,
              "coded 960 RGBA must stay a 3840-byte row");
static_assert(AVC_PROBE_VIDEO_FRAME_BYTES == 2088960u,
              "coded 960x544 RGBA frame size changed");
static_assert(AVC_PREVIEW_SCANOUT_BYTES >= AVC_PROBE_VIDEO_FRAME_BYTES,
              "one CDRAM scanout must hold the coded frame");

typedef struct AvcPreviewBlock {
    SceUID uid;
    void *base;
    uint32_t bytes;
    int owned;
    int mapped;
    int usse_mapped;
    int map_uncertain;
} AvcPreviewBlock;

typedef struct AvcPreviewHostAlloc {
    unsigned char *base;
    size_t size;
    size_t used;
} AvcPreviewHostAlloc;

typedef struct AvcPreviewVertex {
    float x;
    float y;
    float z;
    float w;
    float u;
    float v;
} AvcPreviewVertex;

/* Probe vertex layout: in_pos float4 at offset 0, in_uv float2 at 16,
 * one 24-byte stream. */
static_assert(sizeof(AvcPreviewVertex) == 24u,
              "probe vertex must stay in_pos float4 + in_uv float2");

/* One-shot present ladder modes.  Only V1 and V3 can become the adopted video
 * texture; V2 and V4 are diagnostic and never publish a picture. */
typedef enum AvcPreviewTexMode {
    AVC_PREVIEW_TEX_V1_STRIDED = 1,
    AVC_PREVIEW_TEX_V2_NONE = 2,
    AVC_PREVIEW_TEX_V3_LINEAR = 3,
    AVC_PREVIEW_TEX_V4_STRIDED_OTHERMEM = 4
} AvcPreviewTexMode;

/* Depth surface bound by an adopted draw.  W1/W3 use the SDK's disabled
 * object; W2 and every later frame after a W2 adoption use the real S8D24
 * tiled block, matching the accepted gxm_scene route. */
typedef enum AvcPreviewDepthMode {
    AVC_PREVIEW_DEPTH_DISABLED_OBJ = 0,
    AVC_PREVIEW_DEPTH_REAL_S8D24 = 1
} AvcPreviewDepthMode;

typedef struct AvcPreviewVariant {
    const char *name;
    int tex_mode;
    int depth_mode;
    int adoptable;
    int skip_uniform_write;
} AvcPreviewVariant;

typedef struct AvcPreviewState {
    int started;
    int failed;
    int finished;
    int shutdown_logged;
    int last_rc;
    int local_failure;
    AvcProbeVideoLogFn log_fn;
    SceGxmContext *ctx;
    int context_borrowed;
    SceGxmRenderTarget *rt;
    SceGxmShaderPatcher *patcher;
    SceGxmVertexProgram *vp;
    SceGxmFragmentProgram *fp;
    SceGxmTexture tex;
    SceGxmColorSurface color[AVC_PREVIEW_SCANOUT_COUNT];
    SceGxmDepthStencilSurface depth_disabled;
    SceGxmDepthStencilSurface depth;
    const SceGxmProgramParameter *mvp_param;
    const SceGxmProgramParameter *tint_param;
    unsigned int tex_unit;
    AvcPreviewBlock scanout[AVC_PREVIEW_SCANOUT_COUNT];
    AvcPreviewBlock staging;
    AvcPreviewBlock verts;
    AvcPreviewBlock indices;
    AvcPreviewBlock ubuf;
    AvcPreviewBlock vusse;
    AvcPreviewBlock fusse;
    AvcPreviewBlock depth_mem;
    AvcPreviewBlock prog_mem;
    AvcPreviewBlock host;
    AvcPreviewHostAlloc host_alloc;
    unsigned int front;
    int front_valid;
    uint32_t frames;
    int ladder_done;
    int tex_variant;
    int tex_ready;
    int depth_real;
    int depth_mode;
} AvcPreviewState;

static AvcPreviewState g_video;

/* The generated GXP headers are plain byte arrays with no alignment
 * guarantee.  In the v4 standalone ELF the real VS landed at 0x810112f6 and
 * FS at 0x8101142a (mod 16 = 6 and 10), and hardware rejected the first VS
 * check with 0x805B0005 before any draw.  Keep one process-lifetime copy of
 * the complete original bytes at chosen alignment 16 (a stable storage
 * alignment covering the basic 4/8/16 constraints, not an SDK-published
 * program alignment constant).  The real ProgramCheck rc below stays
 * authoritative.
 *
 * v8 W1 baseline: that copy now lives in the uncached, GPU-mapped memblock
 * mhgu_avc_prog (USER_RW_UNCACHE, sceGxmMapMemory READ) instead of cached
 * .bss.  ProgramCheck, ShaderPatcherRegisterProgram and CreateProgram are all
 * CPU-side reads of the program bytes; sceGxmDraw is the first GPU-side read
 * of them.  A memcpy into cached .bss without a cache clean can leave the GPU
 * reading something other than the real copy, while the accepted scene
 * registers .rodata program bytes written at load time (no dirty run-time
 * cache lines).  v7 already excluded texture, texture layout and the CDRAM
 * texture source, and psp2common/kernel/sysmem.h:47,48 shows every other
 * GPU-visible block here is already uncached, so this cached program copy was
 * the remaining structural difference.  VS at offset 0, FS at offset 512 of
 * the same 4096-byte block: both 16-aligned, non-overlapping, and both
 * programs (308 and 320 bytes) fit. */
static_assert(AVC_PREVIEW_PROG_VS_OFFSET % 16u == 0u,
              "program VS offset must stay 16-aligned");
static_assert(AVC_PREVIEW_PROG_FS_OFFSET % 16u == 0u,
              "program FS offset must stay 16-aligned");
static_assert(sizeof(debug_ui_vs_gxp) <=
                  AVC_PREVIEW_PROG_FS_OFFSET - AVC_PREVIEW_PROG_VS_OFFSET,
              "VS bytes must not reach the FS offset");
static_assert(AVC_PREVIEW_PROG_FS_OFFSET + sizeof(debug_ui_fs_gxp) <=
                  AVC_PREVIEW_PROG_BYTES,
              "FS bytes must fit the program block");
static int g_prog_backing_ready;

static void avc_display_queue_cb(const void *data)
{
    (void)data;
}

static void avc_vlog(const char *fmt, ...)
{
    char buf[640];
    va_list ap;
    int n;

    if (g_video.log_fn == NULL || fmt == NULL) {
        return;
    }
    va_start(ap, fmt);
    n = sceClibVsnprintf(buf, (SceSize)sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((unsigned int)n >= (unsigned int)sizeof buf - 1u) {
        n = (int)sizeof buf - 1;
        buf[n - 1] = '\n';
        buf[n] = '\0';
    } else {
        buf[n] = '\n';
        buf[n + 1] = '\0';
    }
    /* The callback writes one complete line; this leaf never opens a log. */
    g_video.log_fn(buf);
}

static int avc_fail(const char *stage, int rc)
{
    int local = g_video.local_failure;

    g_video.failed = 1;
    g_video.local_failure = 0;
    if (local) {
        rc = 0;
    }
    g_video.last_rc = rc;
    if (rc != 0) {
        avc_vlog("PLAY error stage=%s rc=0x%08X owner_retained=1 "
                 "no_fake_success=1", stage, (unsigned int)rc);
        return AVC_PROBE_VIDEO_ERR_SDK;
    }
    avc_vlog("PLAY error stage=%s local_refusal=1 no_sdk_rc=1 "
             "owner_retained=1", stage);
    return AVC_PROBE_VIDEO_ERR_LOCAL;
}

static int avc_block_alloc(AvcPreviewBlock *block, const char *name,
                           SceKernelMemBlockType type, uint32_t bytes,
                           const char *tag)
{
    SceUID uid;
    int rc;

    block->uid = -1;
    block->base = NULL;
    block->bytes = 0u;
    block->owned = 0;
    block->mapped = 0;
    block->usse_mapped = 0;
    block->map_uncertain = 0;

    uid = sceKernelAllocMemBlock(name, type, (SceSize)bytes, NULL);
    avc_vlog("PLAY mem alloc tag=%s name=%s type=0x%08X bytes=%u uid=%d",
             tag, name, (unsigned int)type, (unsigned int)bytes, (int)uid);
    if (uid < 0) {
        return (int)uid;
    }
    block->uid = uid;
    block->owned = 1;
    block->bytes = bytes;

    rc = sceKernelGetMemBlockBase(uid, &block->base);
    avc_vlog("PLAY mem base tag=%s uid=%d rc=0x%08X base=0x%08X",
             tag, (int)uid, (unsigned int)rc,
             (unsigned int)(uintptr_t)block->base);
    if (rc != 0 || block->base == NULL) {
        avc_vlog("PLAY mem base-fail tag=%s owned=1 retained=1 no_free=1",
                 tag);
        if (rc != 0) {
            return rc;
        }
        g_video.local_failure = 1;
        return -1;
    }
    return 0;
}

static int avc_block_map(AvcPreviewBlock *block, SceGxmMemoryAttribFlags attr,
                         const char *tag)
{
    int rc;

    if (block->base == NULL || block->bytes == 0u) {
        avc_vlog("PLAY map-refused tag=%s local_null=1", tag);
        g_video.local_failure = 1;
        return -1;
    }
    rc = sceGxmMapMemory(block->base, (SceSize)block->bytes, attr);
    avc_vlog("PLAY mem map tag=%s base=0x%08X bytes=%u attr=0x%X rc=0x%08X",
             tag, (unsigned int)(uintptr_t)block->base,
             (unsigned int)block->bytes, (unsigned int)attr,
             (unsigned int)rc);
    if (rc == 0) {
        block->mapped = 1;
        block->map_uncertain = 0;
    } else {
        block->map_uncertain = 1;
    }
    return rc;
}

static int avc_block_map_usse(AvcPreviewBlock *block, int vertex_stage,
                              unsigned int *out_offset, const char *tag)
{
    int rc;

    if (block->base == NULL || block->bytes == 0u || out_offset == NULL) {
        avc_vlog("PLAY usse-map-refused tag=%s local_null=1", tag);
        g_video.local_failure = 1;
        return -1;
    }
    rc = vertex_stage
             ? sceGxmMapVertexUsseMemory(block->base, (SceSize)block->bytes,
                                         out_offset)
             : sceGxmMapFragmentUsseMemory(block->base, (SceSize)block->bytes,
                                           out_offset);
    avc_vlog("PLAY mem usse-map tag=%s stage=%s base=0x%08X bytes=%u "
             "offset=%u rc=0x%08X",
             tag, vertex_stage ? "vertex" : "fragment",
             (unsigned int)(uintptr_t)block->base, (unsigned int)block->bytes,
             (unsigned int)*out_offset, (unsigned int)rc);
    if (rc == 0) {
        block->usse_mapped = 1;
        block->map_uncertain = 0;
    } else {
        block->map_uncertain = 1;
    }
    return rc;
}

static void *avc_host_alloc(void *user, SceSize size)
{
    AvcPreviewHostAlloc *alloc = (AvcPreviewHostAlloc *)user;
    size_t aligned;

    if (alloc == NULL || alloc->base == NULL) {
        return NULL;
    }
    aligned = (alloc->used + 15u) & ~(size_t)15u;
    if (aligned + (size_t)size > alloc->size) {
        return NULL;
    }
    alloc->used = aligned + (size_t)size;
    return alloc->base + aligned;
}

static void avc_host_free(void *user, void *mem)
{
    (void)user;
    (void)mem;
}

/* One complete scene for one texture mode.  The texture object is rebuilt
 * during the ladder and then reused; the caller decides whether the result is
 * publishable.  A real failure keeps the original scene-abort log and never
 * becomes a synthetic success. */
static int avc_scene_draw(unsigned int draw, int tex_mode, int depth_mode,
                          int skip_uniform_write, int trace,
                          const char **out_stage, int *out_end_rc)
{
    static const float mvp[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    static const float tint[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    SceGxmTexture other_tex;
    SceGxmTexture *tex = &g_video.tex;
    const void *tex_data = g_video.staging.base;
    void *vbuf = NULL;
    void *fbuf = NULL;
    const char *stage = "texture-init";
    int end_rc = 0;
    int rc;

    if (out_stage != NULL) {
        *out_stage = stage;
    }
    if (out_end_rc != NULL) {
        *out_end_rc = 0;
    }

    if (tex_mode != AVC_PREVIEW_TEX_V2_NONE) {
        int linear = tex_mode == AVC_PREVIEW_TEX_V3_LINEAR;
        int need_init = !g_video.ladder_done || !g_video.tex_ready ||
                        tex_mode != g_video.tex_variant;

        if (tex_mode == AVC_PREVIEW_TEX_V4_STRIDED_OTHERMEM) {
            tex = &other_tex;
            tex_data = g_video.scanout[draw ^ 1u].base;
            need_init = 1;
        }
        if (need_init) {
            memset(tex, 0, sizeof *tex);
            if (linear) {
                rc = sceGxmTextureInitLinear(
                    tex, tex_data, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,
                    AVC_PROBE_VIDEO_WIDTH, AVC_PROBE_VIDEO_HEIGHT, 1u);
            } else {
                rc = sceGxmTextureInitLinearStrided(
                    tex, tex_data, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,
                    AVC_PROBE_VIDEO_WIDTH, AVC_PROBE_VIDEO_HEIGHT,
                    AVC_PROBE_VIDEO_STRIDE_BYTES);
            }
            if (trace) {
                avc_vlog("PLAY ladder texture mode=%s data=0x%08X "
                         "texture_bytes=%u stride=%u mip=1 rc=0x%08X",
                         linear ? "linear" : "linear-strided",
                         (unsigned int)(uintptr_t)tex_data,
                         (unsigned int)AVC_PROBE_VIDEO_FRAME_BYTES,
                         (unsigned int)AVC_PROBE_VIDEO_STRIDE_BYTES,
                         (unsigned int)rc);
            }
            if (rc != 0) {
                return rc;
            }
            rc = sceGxmTextureSetMagFilter(tex,
                                           SCE_GXM_TEXTURE_FILTER_POINT);
            if (trace) {
                avc_vlog("PLAY ladder texture-mag rc=0x%08X",
                         (unsigned int)rc);
            }
            if (rc != 0) {
                avc_vlog("PLAY texture mag rc=0x%08X fatal=0 continue=1 "
                         "sampler_state=partial", (unsigned int)rc);
            }
            rc = sceGxmTextureSetUAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
            if (trace) {
                avc_vlog("PLAY ladder texture-uaddr rc=0x%08X",
                         (unsigned int)rc);
            }
            if (rc != 0) {
                avc_vlog("PLAY texture uaddr rc=0x%08X fatal=0 continue=1 "
                         "sampler_state=partial", (unsigned int)rc);
            }
            rc = sceGxmTextureSetVAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
            if (trace) {
                avc_vlog("PLAY ladder texture-vaddr rc=0x%08X",
                         (unsigned int)rc);
            }
            if (rc != 0) {
                avc_vlog("PLAY texture vaddr rc=0x%08X fatal=0 continue=1 "
                         "sampler_state=partial", (unsigned int)rc);
            }
        }
    }

    stage = "begin-scene";
    if (out_stage != NULL) {
        *out_stage = stage;
    }
    rc = sceGxmBeginScene(
        g_video.ctx, 0u, g_video.rt, NULL, NULL, NULL, &g_video.color[draw],
        (depth_mode == AVC_PREVIEW_DEPTH_REAL_S8D24 && g_video.depth_real)
            ? &g_video.depth
            : &g_video.depth_disabled);
    if (trace) {
        avc_vlog("PLAY ladder begin-scene scanout=%u rc=0x%08X", draw,
                 (unsigned int)rc);
    } else {
        avc_vlog("PLAY begin-scene scanout=%u rc=0x%08X", draw,
                 (unsigned int)rc);
    }
    if (rc != 0) {
        return rc;
    }
    if (depth_mode == AVC_PREVIEW_DEPTH_REAL_S8D24 && g_video.depth_real) {
        /* Same calibration-triangle depth state as accepted gxm_scene
         * (gxm_scene.c:2825-2840): depth test always passes and writes off. */
        sceGxmSetFrontDepthFunc(g_video.ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetBackDepthFunc(g_video.ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetFrontDepthWriteEnable(g_video.ctx,
                                       SCE_GXM_DEPTH_WRITE_DISABLED);
        sceGxmSetBackDepthWriteEnable(g_video.ctx,
                                      SCE_GXM_DEPTH_WRITE_DISABLED);
        if (trace) {
            avc_vlog("PLAY ladder depth-state mode=REAL_S8D24 "
                     "front_back_func=ALWAYS front_back_write=DISABLED "
                     "source=gxm_scene.c:2825-2840 calibration_tri");
        }
    }

    sceGxmSetVertexProgram(g_video.ctx, g_video.vp);
    sceGxmSetFragmentProgram(g_video.ctx, g_video.fp);
    sceGxmSetCullMode(g_video.ctx, SCE_GXM_CULL_NONE);
    sceGxmSetViewport(g_video.ctx, 480.0f, 480.0f, 272.0f, 272.0f,
                      0.5f, 0.5f);

    stage = "reserve-vertex";
    if (out_stage != NULL) {
        *out_stage = stage;
    }
    rc = sceGxmReserveVertexDefaultUniformBuffer(g_video.ctx, &vbuf);
    if (trace) {
        avc_vlog("PLAY ladder stage=%s rc=0x%08X", stage, (unsigned int)rc);
    }
    if (rc != 0) {
        goto scene_failed;
    }
    if (vbuf == NULL) {
        stage = "reserve-vertex-null";
        if (out_stage != NULL) {
            *out_stage = stage;
        }
        rc = 0;
        goto scene_failed;
    }

    stage = "set-mvp";
    if (out_stage != NULL) {
        *out_stage = stage;
    }
    if (skip_uniform_write) {
        if (trace) {
            avc_vlog("PLAY ladder stage=%s skipped=1 "
                     "reason=W3_no_uniform_write", stage);
        }
    } else {
        rc = sceGxmSetUniformDataF(vbuf, g_video.mvp_param, 0u, 16u, mvp);
        if (trace) {
            avc_vlog("PLAY ladder stage=%s rc=0x%08X", stage,
                     (unsigned int)rc);
        }
        if (rc != 0) {
            goto scene_failed;
        }
    }

    stage = "reserve-fragment";
    if (out_stage != NULL) {
        *out_stage = stage;
    }
    rc = sceGxmReserveFragmentDefaultUniformBuffer(g_video.ctx, &fbuf);
    if (trace) {
        avc_vlog("PLAY ladder stage=%s rc=0x%08X", stage, (unsigned int)rc);
    }
    if (rc != 0) {
        goto scene_failed;
    }
    if (fbuf == NULL) {
        stage = "reserve-fragment-null";
        if (out_stage != NULL) {
            *out_stage = stage;
        }
        rc = 0;
        goto scene_failed;
    }

    stage = "set-tint";
    if (out_stage != NULL) {
        *out_stage = stage;
    }
    if (skip_uniform_write) {
        if (trace) {
            avc_vlog("PLAY ladder stage=%s skipped=1 "
                     "reason=W3_no_uniform_write", stage);
        }
    } else {
        rc = sceGxmSetUniformDataF(fbuf, g_video.tint_param, 0u, 4u, tint);
        if (trace) {
            avc_vlog("PLAY ladder stage=%s rc=0x%08X", stage,
                     (unsigned int)rc);
        }
        if (rc != 0) {
            goto scene_failed;
        }
    }

    stage = "set-vertex-stream";
    if (out_stage != NULL) {
        *out_stage = stage;
    }
    rc = sceGxmSetVertexStream(g_video.ctx, 0u, g_video.verts.base);
    if (trace) {
        avc_vlog("PLAY ladder stage=%s rc=0x%08X", stage, (unsigned int)rc);
    }
    if (rc != 0) {
        goto scene_failed;
    }

    if (tex_mode != AVC_PREVIEW_TEX_V2_NONE) {
        stage = "set-fragment-texture";
        if (out_stage != NULL) {
            *out_stage = stage;
        }
        rc = sceGxmSetFragmentTexture(g_video.ctx, g_video.tex_unit, tex);
        if (trace) {
            avc_vlog("PLAY ladder stage=%s rc=0x%08X", stage,
                     (unsigned int)rc);
        }
        if (rc != 0) {
            goto scene_failed;
        }
    }

    stage = "draw";
    if (out_stage != NULL) {
        *out_stage = stage;
    }
    rc = sceGxmDraw(g_video.ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP,
                    SCE_GXM_INDEX_FORMAT_U16, g_video.indices.base, 4u);
    if (trace) {
        avc_vlog("PLAY ladder stage=%s rc=0x%08X", stage, (unsigned int)rc);
    }
    if (rc != 0) {
        goto scene_failed;
    }

    stage = "end-scene";
    rc = sceGxmEndScene(g_video.ctx, NULL, NULL);
    end_rc = rc;
    if (out_end_rc != NULL) {
        *out_end_rc = end_rc;
    }
    if (trace) {
        avc_vlog("PLAY ladder end-scene scanout=%u rc=0x%08X", draw,
                 (unsigned int)rc);
    } else {
        avc_vlog("PLAY end-scene scanout=%u rc=0x%08X", draw,
                 (unsigned int)rc);
    }
    if (rc != 0) {
        return rc;
    }
    sceGxmFinish(g_video.ctx);
    if (trace) {
        avc_vlog("PLAY ladder gpu-finish scanout=%u rc=void", draw);
    }
    if (out_stage != NULL) {
        *out_stage = NULL;
    }
    return 0;

scene_failed:
    end_rc = sceGxmEndScene(g_video.ctx, NULL, NULL);
    if (out_end_rc != NULL) {
        *out_end_rc = end_rc;
    }
    avc_vlog("PLAY scene-abort stage=%s rc=0x%08X end_rc=0x%08X",
             stage, (unsigned int)rc, (unsigned int)end_rc);
    return rc;
}

static int avc_publish(unsigned int scanout_index)
{
    SceDisplayFrameBuf fb;
    SceDisplayFrameBuf cur;
    int rc;
    int wait_rc;
    int get_rc;

    memset(&fb, 0, sizeof fb);
    fb.size = (SceSize)sizeof fb;
    fb.base = g_video.scanout[scanout_index].base;
    fb.pitch = AVC_PROBE_VIDEO_WIDTH;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = AVC_PROBE_VIDEO_WIDTH;
    fb.height = AVC_PROBE_VIDEO_HEIGHT;

    rc = sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    avc_vlog("PLAY display set scanout=%u base=0x%08X pitch=%u rc=0x%08X",
             scanout_index, (unsigned int)(uintptr_t)fb.base,
             (unsigned int)fb.pitch, (unsigned int)rc);
    if (rc != 0) {
        return avc_fail("display-set", rc);
    }

    wait_rc = sceDisplayWaitSetFrameBuf();
    avc_vlog("PLAY display wait-set rc=0x%08X", (unsigned int)wait_rc);
    if (wait_rc != 0) {
        return avc_fail("display-wait", wait_rc);
    }

    memset(&cur, 0, sizeof cur);
    cur.size = (SceSize)sizeof cur;
    get_rc = sceDisplayGetFrameBuf(&cur, SCE_DISPLAY_SETBUF_IMMEDIATE);
    avc_vlog("PLAY display get requested=0x%08X current=0x%08X rc=0x%08X",
             (unsigned int)(uintptr_t)fb.base,
             (unsigned int)(uintptr_t)cur.base, (unsigned int)get_rc);
    if (get_rc != 0) {
        return avc_fail("display-get", get_rc);
    }
    if (cur.base != fb.base) {
        SceDisplayFrameBuf cur2;
        int wait2_rc = sceDisplayWaitVblankStartMulti(1u);
        int get2_rc;

        avc_vlog("PLAY display latch-retry requested=0x%08X current=0x%08X "
                 "wait=0x%08X", (unsigned int)(uintptr_t)fb.base,
                 (unsigned int)(uintptr_t)cur.base, (unsigned int)wait2_rc);
        if (wait2_rc != 0) {
            return avc_fail("display-latch-wait", wait2_rc);
        }
        memset(&cur2, 0, sizeof cur2);
        cur2.size = (SceSize)sizeof cur2;
        get2_rc = sceDisplayGetFrameBuf(&cur2, SCE_DISPLAY_SETBUF_IMMEDIATE);
        avc_vlog("PLAY display latch-get requested=0x%08X current=0x%08X "
                 "rc=0x%08X", (unsigned int)(uintptr_t)fb.base,
                 (unsigned int)(uintptr_t)cur2.base, (unsigned int)get2_rc);
        if (get2_rc != 0) {
            return avc_fail("display-latch-get", get2_rc);
        }
        if (cur2.base != fb.base) {
            avc_vlog("PLAY display latch-mismatch requested=0x%08X "
                     "current=0x%08X local_refusal=1 no_requery=1",
                     (unsigned int)(uintptr_t)fb.base,
                     (unsigned int)(uintptr_t)cur2.base);
            return avc_fail("display-latch", 0);
        }
    }
    return AVC_PROBE_VIDEO_OK;
}

int avc_probe_video_start(AvcProbeVideoLogFn log_fn)
{
    NgxConfig cfg;
    mhgu_aot_result nr;
    SceGxmRenderTargetParams rt;
    SceGxmShaderPatcherParams pp;
    SceGxmVertexAttribute attrs[2];
    SceGxmVertexStream stream;
    SceGxmBlendInfo blend;
    const SceGxmProgram *vs_prog;
    const SceGxmProgram *fs_prog;
    const SceGxmProgramParameter *p_pos;
    const SceGxmProgramParameter *p_uv;
    const SceGxmProgramParameter *p_mvp;
    const SceGxmProgramParameter *p_tint;
    const SceGxmProgramParameter *p_tex;
    SceGxmShaderPatcherId vs_id;
    SceGxmShaderPatcherId fs_id;
    AvcPreviewVertex *verts;
    uint16_t *indices;
    unsigned int vusse_offset = 0u;
    unsigned int fusse_offset = 0u;
    unsigned int i;
    int rc;

    if (g_video.started) {
        return AVC_PROBE_VIDEO_OK;
    }
    if (g_video.failed) {
        return g_video.last_rc != 0 ? AVC_PROBE_VIDEO_ERR_SDK
                                    : AVC_PROBE_VIDEO_ERR_LOCAL;
    }
    if (log_fn == NULL) {
        return AVC_PROBE_VIDEO_ERR_INPUT;
    }

    memset(&g_video, 0, sizeof g_video);
    g_video.log_fn = log_fn;
    g_video.last_rc = 0;
    avc_vlog("PLAY start coded=%ux%u visible=%ux%u stride_bytes=%u "
             "pixel_bytes=%u", (unsigned int)AVC_PROBE_VIDEO_WIDTH,
             (unsigned int)AVC_PROBE_VIDEO_HEIGHT,
             (unsigned int)AVC_PROBE_VIDEO_WIDTH,
             (unsigned int)AVC_PROBE_VIDEO_VISIBLE_HEIGHT,
             (unsigned int)AVC_PROBE_VIDEO_STRIDE_BYTES,
             (unsigned int)AVC_PROBE_VIDEO_PIXEL_BYTES);

    memset(&cfg, 0, sizeof cfg);
    cfg.init.flags = (unsigned int)SCE_GXM_INITIALIZE_FLAG_DEFAULT;
    cfg.init.displayQueueMaxPendingCount = 2u;
    cfg.init.displayQueueCallback = avc_display_queue_cb;
    cfg.init.displayQueueCallbackDataSize = sizeof(void *);
    cfg.init.parameterBufferSize = 0x100000u;
    cfg.blocks[NGX_BLOCK_HOST].bytes = 0x1000u;
    cfg.blocks[NGX_BLOCK_HOST].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg.blocks[NGX_BLOCK_VDM].bytes = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_VDM].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    cfg.blocks[NGX_BLOCK_VERTEX].bytes = SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_VERTEX].type =
        SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    cfg.blocks[NGX_BLOCK_FRAGMENT].bytes =
        SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_FRAGMENT].type =
        SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    cfg.blocks[NGX_BLOCK_USSE].bytes =
        SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_USSE].type =
        SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    cfg.attrs[0] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                             SCE_GXM_MEMORY_ATTRIB_WRITE);
    cfg.attrs[1] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                             SCE_GXM_MEMORY_ATTRIB_WRITE);
    cfg.attrs[2] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                             SCE_GXM_MEMORY_ATTRIB_WRITE);

    nr = ngx_start(&cfg);
    avc_vlog("PLAY ngx_start status=%d raw=0x%08X flags=0x%08X PB=0x100000 "
             "rings=4xUNCACHED+host_cached",
             (int)nr.status, (unsigned int)nr.platform_error,
             (unsigned int)cfg.init.flags);
    if (nr.status != MHGU_AOT_OK) {
        return avc_fail("ngx-start", nr.platform_error);
    }
    nr = ngx_borrow_begin(&g_video.ctx);
    avc_vlog("PLAY ngx_borrow status=%d raw=0x%08X ctx=0x%08X",
             (int)nr.status, (unsigned int)nr.platform_error,
             (unsigned int)(uintptr_t)g_video.ctx);
    if (nr.status != MHGU_AOT_OK || g_video.ctx == NULL) {
        return avc_fail("ngx-borrow", nr.platform_error);
    }
    g_video.context_borrowed = 1;

    for (i = 0u; i < AVC_PREVIEW_SCANOUT_COUNT; i++) {
        const char *name = i == 0u ? "mhgu_avc_scan0" : "mhgu_avc_scan1";
        const char *tag = i == 0u ? "scanout0" : "scanout1";

        rc = avc_block_alloc(&g_video.scanout[i], name,
                             SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                             AVC_PREVIEW_SCANOUT_BYTES, tag);
        if (rc != 0) {
            return avc_fail("scanout-alloc", rc);
        }
        memset(g_video.scanout[i].base, 0, AVC_PREVIEW_SCANOUT_BYTES);
        rc = avc_block_map(&g_video.scanout[i],
                           (SceGxmMemoryAttribFlags)(
                               SCE_GXM_MEMORY_ATTRIB_READ |
                               SCE_GXM_MEMORY_ATTRIB_WRITE),
                           tag);
        if (rc != 0) {
            return avc_fail("scanout-map", rc);
        }
    }

    rc = avc_block_alloc(&g_video.staging, "mhgu_avc_stage",
                         SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                         AVC_PROBE_VIDEO_FRAME_BYTES, "staging");
    if (rc != 0) {
        return avc_fail("staging-alloc", rc);
    }
    rc = avc_block_map(&g_video.staging, SCE_GXM_MEMORY_ATTRIB_READ,
                       "staging");
    if (rc != 0) {
        return avc_fail("staging-map", rc);
    }

    rc = avc_block_alloc(&g_video.verts, "mhgu_avc_verts",
                         SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                         AVC_PREVIEW_VERT_BYTES, "verts");
    if (rc != 0) {
        return avc_fail("verts-alloc", rc);
    }
    rc = avc_block_map(&g_video.verts, SCE_GXM_MEMORY_ATTRIB_READ, "verts");
    if (rc != 0) {
        return avc_fail("verts-map", rc);
    }

    rc = avc_block_alloc(&g_video.indices, "mhgu_avc_indices",
                         SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                         AVC_PREVIEW_INDEX_BYTES, "indices");
    if (rc != 0) {
        return avc_fail("indices-alloc", rc);
    }
    rc = avc_block_map(&g_video.indices, SCE_GXM_MEMORY_ATTRIB_READ,
                       "indices");
    if (rc != 0) {
        return avc_fail("indices-map", rc);
    }

    rc = avc_block_alloc(&g_video.ubuf, "mhgu_avc_ubuf",
                         SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                         AVC_PREVIEW_UBUF_BYTES, "ubuf");
    if (rc != 0) {
        return avc_fail("ubuf-alloc", rc);
    }
    rc = avc_block_map(&g_video.ubuf, SCE_GXM_MEMORY_ATTRIB_READ, "ubuf");
    if (rc != 0) {
        return avc_fail("ubuf-map", rc);
    }

    rc = avc_block_alloc(&g_video.vusse, "mhgu_avc_vus",
                         SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                         AVC_PREVIEW_USSE_BYTES, "vusse");
    if (rc != 0) {
        return avc_fail("vusse-alloc", rc);
    }
    rc = avc_block_map_usse(&g_video.vusse, 1, &vusse_offset, "vusse");
    if (rc != 0) {
        return avc_fail("vusse-map", rc);
    }

    rc = avc_block_alloc(&g_video.fusse, "mhgu_avc_fus",
                         SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                         AVC_PREVIEW_USSE_BYTES, "fusse");
    if (rc != 0) {
        return avc_fail("fusse-alloc", rc);
    }
    rc = avc_block_map_usse(&g_video.fusse, 0, &fusse_offset, "fusse");
    if (rc != 0) {
        return avc_fail("fusse-map", rc);
    }

    rc = avc_block_alloc(&g_video.host, "mhgu_avc_host",
                         SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
                         AVC_PREVIEW_HOST_BYTES, "host");
    if (rc != 0) {
        return avc_fail("host-alloc", rc);
    }
    g_video.host_alloc.base = (unsigned char *)g_video.host.base;
    g_video.host_alloc.size = (size_t)g_video.host.bytes;
    g_video.host_alloc.used = 0u;

    /* Required, unlike the optional depth block below: the GXP programs are the
     * only program storage now and there is no fallback.  A failed alloc/map
     * records the real rc and keeps the owner retained here; the block is then
     * never unmapped or freed ahead of process exit. */
    rc = avc_block_alloc(&g_video.prog_mem, "mhgu_avc_prog",
                         SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                         AVC_PREVIEW_PROG_BYTES, "prog");
    if (rc != 0) {
        return avc_fail("prog-alloc", rc);
    }
    rc = avc_block_map(&g_video.prog_mem, SCE_GXM_MEMORY_ATTRIB_READ, "prog");
    if (rc != 0) {
        return avc_fail("prog-map", rc);
    }

    /* Optional real depth: every failure here is logged with its real SDK rc,
     * leaves depth_real=0, keeps the owner retained, and does not abort the
     * presenter.  Only W2 then skips. */
    rc = avc_block_alloc(&g_video.depth_mem, "mhgu_avc_depth",
                         SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                         AVC_PREVIEW_DEPTH_BYTES, "depth");
    if (rc != 0) {
        avc_vlog("PLAY depth-real alloc-fail rc=0x%08X depth_real=0 "
                 "owner_retained=1 presenter_continue=1",
                 (unsigned int)rc);
    } else {
        rc = avc_block_map(&g_video.depth_mem,
                           (SceGxmMemoryAttribFlags)(
                               SCE_GXM_MEMORY_ATTRIB_READ |
                               SCE_GXM_MEMORY_ATTRIB_WRITE),
                           "depth");
        if (rc != 0) {
            avc_vlog("PLAY depth-real map-fail rc=0x%08X depth_real=0 "
                     "owner_retained=1 presenter_continue=1",
                     (unsigned int)rc);
        } else {
            rc = sceGxmDepthStencilSurfaceInit(
                &g_video.depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24,
                SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, AVC_PROBE_VIDEO_WIDTH,
                g_video.depth_mem.base, NULL);
            avc_vlog("PLAY depth-real surface format=S8D24 tiled stride=%u "
                     "bytes=%u base=0x%08X rc=0x%08X",
                     (unsigned int)AVC_PROBE_VIDEO_WIDTH,
                     (unsigned int)AVC_PREVIEW_DEPTH_BYTES,
                     (unsigned int)(uintptr_t)g_video.depth_mem.base,
                     (unsigned int)rc);
            if (rc != 0) {
                avc_vlog("PLAY depth-real init-fail rc=0x%08X depth_real=0 "
                         "owner_retained=1 presenter_continue=1",
                         (unsigned int)rc);
            } else {
                sceGxmDepthStencilSurfaceSetBackgroundDepth(&g_video.depth,
                                                            1.0f);
                g_video.depth_real = 1;
                avc_vlog("PLAY depth-real ready=1 background=1.0 "
                         "depth_real=1 owner_until_exit=1");
            }
        }
    }

    for (i = 0u; i < AVC_PREVIEW_SCANOUT_COUNT; i++) {
        rc = sceGxmColorSurfaceInit(
            &g_video.color[i], SCE_GXM_COLOR_FORMAT_A8B8G8R8,
            SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
            SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, AVC_PROBE_VIDEO_WIDTH,
            AVC_PROBE_VIDEO_HEIGHT, AVC_PROBE_VIDEO_WIDTH,
            g_video.scanout[i].base);
        avc_vlog("PLAY color-surface scanout=%u format=A8B8G8R8 linear "
                 "pitch=960 rc=0x%08X",
                 i, (unsigned int)rc);
        if (rc != 0) {
            return avc_fail("color-surface", rc);
        }
    }
    rc = sceGxmDepthStencilSurfaceInitDisabled(&g_video.depth_disabled);
    avc_vlog("PLAY depth-surface disabled=1 rc=0x%08X", (unsigned int)rc);
    if (rc != 0) {
        return avc_fail("depth-disabled", rc);
    }

    memset(&rt, 0, sizeof rt);
    rt.width = (uint16_t)AVC_PROBE_VIDEO_WIDTH;
    rt.height = (uint16_t)AVC_PROBE_VIDEO_HEIGHT;
    rt.scenesPerFrame = 1u;
    rt.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    rt.driverMemBlock = (SceUID)-1;
    rc = sceGxmCreateRenderTarget(&rt, &g_video.rt);
    avc_vlog("PLAY render-target %ux%u msaa=none rc=0x%08X",
             (unsigned int)rt.width, (unsigned int)rt.height,
             (unsigned int)rc);
    if (rc != 0 || g_video.rt == NULL) {
        return avc_fail("render-target", rc);
    }

    memset(&pp, 0, sizeof pp);
    pp.userData = &g_video.host_alloc;
    pp.hostAllocCallback = avc_host_alloc;
    pp.hostFreeCallback = avc_host_free;
    pp.bufferMem = g_video.ubuf.base;
    pp.bufferMemSize = (SceSize)g_video.ubuf.bytes;
    pp.vertexUsseMem = g_video.vusse.base;
    pp.vertexUsseMemSize = (SceSize)g_video.vusse.bytes;
    pp.vertexUsseOffset = vusse_offset;
    pp.fragmentUsseMem = g_video.fusse.base;
    pp.fragmentUsseMemSize = (SceSize)g_video.fusse.bytes;
    pp.fragmentUsseOffset = fusse_offset;
    rc = sceGxmShaderPatcherCreate(&pp, &g_video.patcher);
    avc_vlog("PLAY patcher-create ubuf=%u vusse=%u fusse=%u host=%u "
             "rc=0x%08X", (unsigned int)g_video.ubuf.bytes,
             (unsigned int)g_video.vusse.bytes,
             (unsigned int)g_video.fusse.bytes,
             (unsigned int)g_video.host.bytes, (unsigned int)rc);
    if (rc != 0 || g_video.patcher == NULL) {
        return avc_fail("patcher-create", rc);
    }

    /* One-time copy into the two 16-aligned slots of the mapped block; start is
     * one-shot (a failed start sets g_video.failed and never re-enters here),
     * so the copy happens once per process, not once per draw. */
    if (!g_prog_backing_ready) {
        memcpy((unsigned char *)g_video.prog_mem.base +
                   (size_t)AVC_PREVIEW_PROG_VS_OFFSET,
               debug_ui_vs_gxp, sizeof(debug_ui_vs_gxp));
        memcpy((unsigned char *)g_video.prog_mem.base +
                   (size_t)AVC_PREVIEW_PROG_FS_OFFSET,
               debug_ui_fs_gxp, sizeof(debug_ui_fs_gxp));
        g_prog_backing_ready = 1;
    }
    vs_prog = (const SceGxmProgram *)(const void *)
        ((const unsigned char *)g_video.prog_mem.base +
         (size_t)AVC_PREVIEW_PROG_VS_OFFSET);
    fs_prog = (const SceGxmProgram *)(const void *)
        ((const unsigned char *)g_video.prog_mem.base +
         (size_t)AVC_PREVIEW_PROG_FS_OFFSET);
    avc_vlog("PLAY program-backing chosen_alignment=16 "
             "storage=uncached_mapped_memblock gpu_map=READ "
             "changed_from_v3_to_v8=1 sdk_public_alignment_constant=none "
             "vs_src=0x%08X vs_base=0x%08X vs_bytes=%u vs_mod16=%u "
             "vs_byte_equal=%d",
             (unsigned int)(uintptr_t)(const void *)debug_ui_vs_gxp,
             (unsigned int)(uintptr_t)(const void *)vs_prog,
             (unsigned int)sizeof(debug_ui_vs_gxp),
             (unsigned int)((uintptr_t)(const void *)vs_prog & 15u),
             (memcmp(vs_prog, debug_ui_vs_gxp, sizeof(debug_ui_vs_gxp)) == 0));
    avc_vlog("PLAY program-backing chosen_alignment=16 "
             "storage=uncached_mapped_memblock gpu_map=READ "
             "changed_from_v3_to_v8=1 sdk_public_alignment_constant=none "
             "fs_src=0x%08X fs_base=0x%08X fs_bytes=%u fs_mod16=%u "
             "fs_byte_equal=%d",
             (unsigned int)(uintptr_t)(const void *)debug_ui_fs_gxp,
             (unsigned int)(uintptr_t)(const void *)fs_prog,
             (unsigned int)sizeof(debug_ui_fs_gxp),
             (unsigned int)((uintptr_t)(const void *)fs_prog & 15u),
             (memcmp(fs_prog, debug_ui_fs_gxp, sizeof(debug_ui_fs_gxp)) == 0));
    if ((((uintptr_t)(const void *)vs_prog & 15u) != 0u) ||
        (((uintptr_t)(const void *)fs_prog & 15u) != 0u) ||
        memcmp(vs_prog, debug_ui_vs_gxp, sizeof(debug_ui_vs_gxp)) != 0 ||
        memcmp(fs_prog, debug_ui_fs_gxp, sizeof(debug_ui_fs_gxp)) != 0) {
        g_video.local_failure = 1;
        return avc_fail("program-backing", 0);
    }
    rc = sceGxmProgramCheck(vs_prog);
    avc_vlog("PLAY program-check vs=debug_ui_vs_gxp rc=0x%08X",
             (unsigned int)rc);
    if (rc != 0) {
        return avc_fail("program-check-vs", rc);
    }
    rc = sceGxmShaderPatcherRegisterProgram(g_video.patcher, vs_prog, &vs_id);
    avc_vlog("PLAY program-register vs rc=0x%08X", (unsigned int)rc);
    if (rc != 0) {
        return avc_fail("program-register-vs", rc);
    }
    rc = sceGxmProgramCheck(fs_prog);
    avc_vlog("PLAY program-check fs=debug_ui_fs_gxp rc=0x%08X",
             (unsigned int)rc);
    if (rc != 0) {
        return avc_fail("program-check-fs", rc);
    }
    rc = sceGxmShaderPatcherRegisterProgram(g_video.patcher, fs_prog, &fs_id);
    avc_vlog("PLAY program-register fs rc=0x%08X", (unsigned int)rc);
    if (rc != 0) {
        return avc_fail("program-register-fs", rc);
    }

    p_pos = sceGxmProgramFindParameterByName(vs_prog, "in_pos");
    p_uv = sceGxmProgramFindParameterByName(vs_prog, "in_uv");
    p_mvp = sceGxmProgramFindParameterByName(vs_prog, "mvp");
    p_tint = sceGxmProgramFindParameterByName(fs_prog, "tint");
    p_tex = sceGxmProgramFindParameterByName(fs_prog, "tex");
    avc_vlog("PLAY params in_pos=%d in_uv=%d mvp=%d tint=%d tex=%d",
             p_pos != NULL, p_uv != NULL, p_mvp != NULL, p_tint != NULL,
             p_tex != NULL);
    if (p_pos == NULL || p_uv == NULL || p_mvp == NULL || p_tint == NULL ||
        p_tex == NULL) {
        return avc_fail("program-param-missing", 0);
    }
    avc_vlog("PLAY uniform-components in_pos=%u in_uv=%u mvp=%u tint=%u "
             "tex_unit=%u",
             sceGxmProgramParameterGetComponentCount(p_pos),
             sceGxmProgramParameterGetComponentCount(p_uv),
             sceGxmProgramParameterGetComponentCount(p_mvp),
             sceGxmProgramParameterGetComponentCount(p_tint),
             sceGxmProgramParameterGetResourceIndex(p_tex));
    avc_vlog("PLAY uniform-size-policy gate=none observed_only=1 "
             "accepted_route=force_16_4");
    g_video.mvp_param = p_mvp;
    g_video.tint_param = p_tint;
    g_video.tex_unit = sceGxmProgramParameterGetResourceIndex(p_tex);

    memset(attrs, 0, sizeof attrs);
    attrs[0].streamIndex = 0u;
    attrs[0].offset = 0u;
    attrs[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    attrs[0].componentCount = 4u;
    attrs[0].regIndex =
        (uint16_t)sceGxmProgramParameterGetResourceIndex(p_pos);
    attrs[1].streamIndex = 0u;
    attrs[1].offset = 16u;
    attrs[1].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    attrs[1].componentCount = 2u;
    attrs[1].regIndex =
        (uint16_t)sceGxmProgramParameterGetResourceIndex(p_uv);
    memset(&stream, 0, sizeof stream);
    stream.stride = (uint16_t)sizeof(AvcPreviewVertex);
    stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    rc = sceGxmShaderPatcherCreateVertexProgram(g_video.patcher, vs_id, attrs,
                                                2u, &stream, 1u,
                                                &g_video.vp);
    avc_vlog("PLAY vertex-program in_pos_reg=%u in_uv_reg=%u stride=24 "
             "index=u16 rc=0x%08X",
             (unsigned int)attrs[0].regIndex,
             (unsigned int)attrs[1].regIndex, (unsigned int)rc);
    if (rc != 0 || g_video.vp == NULL) {
        return avc_fail("vertex-program", rc);
    }

    memset(&blend, 0, sizeof blend);
    blend.colorMask = SCE_GXM_COLOR_MASK_ALL;
    blend.colorFunc = SCE_GXM_BLEND_FUNC_NONE;
    blend.alphaFunc = SCE_GXM_BLEND_FUNC_NONE;
    blend.colorSrc = SCE_GXM_BLEND_FACTOR_ZERO;
    blend.colorDst = SCE_GXM_BLEND_FACTOR_ZERO;
    blend.alphaSrc = SCE_GXM_BLEND_FACTOR_ZERO;
    blend.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;
    rc = sceGxmShaderPatcherCreateFragmentProgram(
        g_video.patcher, fs_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
        SCE_GXM_MULTISAMPLE_NONE, &blend,
        sceGxmVertexProgramGetProgram(g_video.vp), &g_video.fp);
    avc_vlog("PLAY fragment-program uchar4 msaa=none blend=none rc=0x%08X",
             (unsigned int)rc);
    if (rc != 0 || g_video.fp == NULL) {
        return avc_fail("fragment-program", rc);
    }

    {
        const SceGxmProgram *vp_prog_rt =
            sceGxmVertexProgramGetProgram(g_video.vp);
        const SceGxmProgram *fp_prog_rt =
            sceGxmFragmentProgramGetProgram(g_video.fp);
        const SceGxmProgramParameter *p_mvp_rt =
            vp_prog_rt != NULL
                ? sceGxmProgramFindParameterByName(vp_prog_rt, "mvp")
                : NULL;
        const SceGxmProgramParameter *p_tint_rt =
            fp_prog_rt != NULL
                ? sceGxmProgramFindParameterByName(fp_prog_rt, "tint")
                : NULL;

        avc_vlog("PLAY uniform-rebind route=getprogram "
                 "vp_prog=0x%08X vp_prog_nonnull=%d "
                 "fp_prog=0x%08X fp_prog_nonnull=%d "
                 "mvp_found=%d tint_found=%d "
                 "mvp_ptr_same_registered=%d tint_ptr_same_registered=%d",
                 (unsigned int)(uintptr_t)(const void *)vp_prog_rt,
                 vp_prog_rt != NULL,
                 (unsigned int)(uintptr_t)(const void *)fp_prog_rt,
                 fp_prog_rt != NULL, p_mvp_rt != NULL, p_tint_rt != NULL,
                 p_mvp_rt == p_mvp, p_tint_rt == p_tint);
        if (p_mvp_rt == NULL && p_tint_rt == NULL) {
            return avc_fail("program-param-missing", 0);
        }
        if (p_mvp_rt != NULL) {
            g_video.mvp_param = p_mvp_rt;
        }
        if (p_tint_rt != NULL) {
            g_video.tint_param = p_tint_rt;
        }
    }

    memset(&g_video.tex, 0, sizeof g_video.tex);
    rc = sceGxmTextureInitLinearStrided(
        &g_video.tex, g_video.staging.base,
        SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, AVC_PROBE_VIDEO_WIDTH,
        AVC_PROBE_VIDEO_HEIGHT, AVC_PROBE_VIDEO_STRIDE_BYTES);
    avc_vlog("PLAY texture init-linear-strided format=U8U8U8U8_ABGR "
             "coded=960x544 stride_bytes=3840 rc=0x%08X", (unsigned int)rc);
    if (rc != 0) {
        return avc_fail("texture-init", rc);
    }
    avc_vlog("PLAY texture min-filter call=none "
             "reason=linear_strided_minfield_is_stride_low "
             "header=gxm.h:1135,1150");
    rc = sceGxmTextureSetMagFilter(&g_video.tex, SCE_GXM_TEXTURE_FILTER_POINT);
    avc_vlog("PLAY texture mag rc=0x%08X", (unsigned int)rc);
    if (rc != 0) {
        avc_vlog("PLAY texture mag rc=0x%08X fatal=0 continue=1 "
                 "sampler_state=partial", (unsigned int)rc);
    }
    rc = sceGxmTextureSetUAddrMode(&g_video.tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    avc_vlog("PLAY texture uaddr rc=0x%08X", (unsigned int)rc);
    if (rc != 0) {
        avc_vlog("PLAY texture uaddr rc=0x%08X fatal=0 continue=1 "
                 "sampler_state=partial", (unsigned int)rc);
    }
    rc = sceGxmTextureSetVAddrMode(&g_video.tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    avc_vlog("PLAY texture vaddr rc=0x%08X", (unsigned int)rc);
    if (rc != 0) {
        avc_vlog("PLAY texture vaddr rc=0x%08X fatal=0 continue=1 "
                 "sampler_state=partial", (unsigned int)rc);
    }

    verts = (AvcPreviewVertex *)g_video.verts.base;
    indices = (uint16_t *)g_video.indices.base;
    verts[0].x = -1.0f;
    verts[0].y = -540.0f / 544.0f;
    verts[0].z = 0.0f;
    verts[0].w = 1.0f;
    verts[0].u = 0.0f;
    verts[0].v = 0.0f;
    verts[1].x = -1.0f;
    verts[1].y = 540.0f / 544.0f;
    verts[1].z = 0.0f;
    verts[1].w = 1.0f;
    verts[1].u = 0.0f;
    verts[1].v = 540.0f / 544.0f;
    verts[2].x = 1.0f;
    verts[2].y = -540.0f / 544.0f;
    verts[2].z = 0.0f;
    verts[2].w = 1.0f;
    verts[2].u = 1.0f;
    verts[2].v = 0.0f;
    verts[3].x = 1.0f;
    verts[3].y = 540.0f / 544.0f;
    verts[3].z = 0.0f;
    verts[3].w = 1.0f;
    verts[3].u = 1.0f;
    verts[3].v = 540.0f / 544.0f;
    indices[0] = 0u;
    indices[1] = 1u;
    indices[2] = 2u;
    indices[3] = 3u;

    g_video.started = 1;
    avc_vlog("PLAY selectedformat=SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR "
             "bytes=ABGR evidence=public-Moonlight-RGBA0-to-GxmABGR "
             "visually_confirmed=0 not_claimed_proven=1");
    avc_vlog("PLAY staging=USER_RW_UNCACHE gxm_map=READ bytes=%u "
             "decoder_gpu_map=0 cpu_decode=0 cpu_csc=0 cpu_scale=0",
             (unsigned int)AVC_PROBE_VIDEO_FRAME_BYTES);
    avc_vlog("PLAY cache-contract gpu_visible=0x0C208060(="
             "SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,unchanged_from_v7) "
             "host=0x0C20D060(=USER_RW) scanout=CDRAM(0x09408060) "
             "source=psp2common/kernel/sysmem.h:47,48 v7_log_types");
    avc_vlog("PLAY cache-contract-note block_types_unchanged_since_v7=1 "
             "not_a_new_attempt=1");
    avc_vlog("PLAY viewport offset=(480,272) scale=(480,272) z=(0.5,0.5) "
             "top_ndc_y=-540/544 bottom_ndc_y=+540/544 uv_top=0 "
             "uv_bottom=540/544 visible_rows=540 bars=2px");
    avc_vlog("PLAY scanout=CDRAM 2x%u A8B8G8R8 linear pitch=960 "
             "displayqueue=not_used PB=0x100000",
             (unsigned int)AVC_PREVIEW_SCANOUT_BYTES);
    avc_vlog("PLAY start ready=1 context_borrowed=1 audio=not_connected");
    return AVC_PROBE_VIDEO_OK;
}

/* One-shot ladder: same three variants, names and order as v7.  W1 is named
 * "baseline" rather than after a cache type because the program block above is
 * uncached for every variant now, so a cache-type name would misdescribe it;
 * the only thing W1 turns off is the depth surface.  How to read the result:
 *   W1 succeeds           -> the program storage location was the cause (the
 *                            remaining structural delta vs accepted scene);
 *   W1 fails, W2 succeeds -> the depth surface was the cause;
 *   both fail             -> neither program storage nor depth is the cause;
 *                            do not promote another theory without evidence. */
static int avc_ladder_run(unsigned int draw)
{
    static const AvcPreviewVariant variants[3] = {
        {"W1_baseline_disabled_depth", AVC_PREVIEW_TEX_V1_STRIDED,
         AVC_PREVIEW_DEPTH_DISABLED_OBJ, 1, 0},
        {"W2_real_depth", AVC_PREVIEW_TEX_V1_STRIDED,
         AVC_PREVIEW_DEPTH_REAL_S8D24, 1, 0},
        {"W3_no_uniform_write", AVC_PREVIEW_TEX_V1_STRIDED,
         AVC_PREVIEW_DEPTH_DISABLED_OBJ, 0, 1}
    };
    unsigned int i;
    int last_rc = 0;

    avc_vlog("PLAY ladder policy=once video_variants=3 "
             "undocumented_rc=0x805B001F cache_types=unchanged_from_v7");
    for (i = 0u; i < 3u; i++) {
        const AvcPreviewVariant *variant = &variants[i];
        const char *stage = NULL;
        int end_rc = 0;
        int rc;

        if (variant->depth_mode == AVC_PREVIEW_DEPTH_REAL_S8D24 &&
            !g_video.depth_real) {
            avc_vlog("PLAY ladder variant=%s skipped=1 "
                     "reason=depth_unavailable", variant->name);
            continue;
        }
        rc = avc_scene_draw(draw, variant->tex_mode, variant->depth_mode,
                            variant->skip_uniform_write, 1, &stage, &end_rc);

        avc_vlog("PLAY ladder variant=%s draw_rc=0x%08X end_rc=0x%08X",
                 variant->name, (unsigned int)rc, (unsigned int)end_rc);
        if (rc != 0) {
            last_rc = rc;
            if (stage != NULL) {
                avc_vlog("PLAY ladder variant=%s stage=%s first_rc=0x%08X",
                         variant->name, stage, (unsigned int)rc);
            }
            continue;
        }
        if (variant->adoptable) {
            g_video.tex_variant = variant->tex_mode;
            g_video.depth_mode = variant->depth_mode;
            g_video.tex_ready = 1;
            g_video.ladder_done = 1;
            avc_vlog("PLAY ladder-adopted variant=%s video_texture=1 "
                     "depth_mode=%s", variant->name,
                     variant->depth_mode == AVC_PREVIEW_DEPTH_REAL_S8D24
                         ? "REAL_S8D24"
                         : "DISABLED_OBJ");
            return AVC_PROBE_VIDEO_OK;
        }
        avc_vlog("PLAY ladder-diagnostic variant=%s diagnostic_only=1 "
                 "publish=0 picture=not_video", variant->name);
    }
    g_video.ladder_done = 1;
    avc_vlog("PLAY ladder-result adopted=none video_texture=0 variants=3 "
             "display_disabled=1 no_retry=1 owner_retained=1 "
             "last_rc=0x%08X", (unsigned int)last_rc);
    return avc_fail("ladder", last_rc);
}

int avc_probe_video_present(const void *rgba, uint32_t bytes)
{
    unsigned int draw;
    const char *stage = NULL;
    int end_rc = 0;
    int rc;

    if (!g_video.started || g_video.failed) {
        if (g_video.failed) {
            return g_video.last_rc != 0 ? AVC_PROBE_VIDEO_ERR_SDK
                                        : AVC_PROBE_VIDEO_ERR_LOCAL;
        }
        return AVC_PROBE_VIDEO_ERR_INPUT;
    }
    if (rgba == NULL || bytes != AVC_PROBE_VIDEO_FRAME_BYTES) {
        avc_vlog("PLAY present input-refused ptr=%d bytes=%u expected=%u",
                 rgba != NULL, (unsigned int)bytes,
                 (unsigned int)AVC_PROBE_VIDEO_FRAME_BYTES);
        return AVC_PROBE_VIDEO_ERR_INPUT;
    }

    /* Any previous present ended in sceGxmFinish(), so this CPU upload is the
     * first write after the GPU finished reading the previous staging contents.
     * On the first call there is no previous GPU read.  It is a normal memory
     * copy, never a decoder-buffer GPU map. */
    memcpy(g_video.staging.base, rgba, (size_t)bytes);
    avc_vlog("PLAY upload bytes=%u previous_gpu_finish=%d "
             "staging_gpu_read=0",
             (unsigned int)bytes, g_video.finished);

    draw = g_video.front_valid ? (g_video.front ^ 1u) : 0u;
    if (!g_video.ladder_done) {
        rc = avc_ladder_run(draw);
        if (rc != AVC_PROBE_VIDEO_OK) {
            return rc;
        }
    } else {
        if (g_video.tex_variant != AVC_PREVIEW_TEX_V1_STRIDED &&
            g_video.tex_variant != AVC_PREVIEW_TEX_V3_LINEAR) {
            g_video.local_failure = 1;
            return avc_fail("adopted-variant", 0);
        }
        rc = avc_scene_draw(draw, g_video.tex_variant, g_video.depth_mode, 0,
                            0, &stage, &end_rc);
        if (rc != 0) {
            return avc_fail(stage, rc);
        }
    }

    g_video.finished = 1;
    avc_vlog("PLAY gpu-finish scanout=%u before-publish=1", draw);
    rc = avc_publish(draw);
    if (rc != AVC_PROBE_VIDEO_OK) {
        return rc;
    }
    g_video.front = draw;
    g_video.front_valid = 1;
    g_video.frames++;
    avc_vlog("PLAY frame=%u scanout=%u shown=1 next_back=%u",
             (unsigned int)g_video.frames, draw, draw ^ 1u);
    return AVC_PROBE_VIDEO_OK;
}

int avc_probe_video_wait(uint64_t hold_us, AvcProbeVideoCancelPoll cancel_poll,
                         void *cancel_ctx)
{
    int64_t start;
    int64_t now;
    uint64_t elapsed;

    if (cancel_poll != NULL && cancel_poll(cancel_ctx)) {
        return AVC_PROBE_VIDEO_CANCELLED;
    }
    if (hold_us == 0u) {
        return AVC_PROBE_VIDEO_OK;
    }
    start = sceKernelGetSystemTimeWide();
    if (start < 0) {
        avc_vlog("PLAY wait clock-failed rc=0x%08X", (unsigned int)start);
        g_video.failed = 1;
        g_video.last_rc = (int)start;
        return AVC_PROBE_VIDEO_ERR_SDK;
    }
    for (;;) {
        uint64_t remaining;
        SceUInt slice;

        now = sceKernelGetSystemTimeWide();
        if (now < 0) {
            avc_vlog("PLAY wait clock-failed rc=0x%08X", (unsigned int)now);
            g_video.failed = 1;
            g_video.last_rc = (int)now;
            return AVC_PROBE_VIDEO_ERR_SDK;
        }
        elapsed = now > start ? (uint64_t)(now - start) : 0u;
        if (elapsed >= hold_us) {
            break;
        }
        remaining = hold_us - elapsed;
        slice = remaining > (uint64_t)AVC_PREVIEW_WAIT_SLICE_US
                    ? (SceUInt)AVC_PREVIEW_WAIT_SLICE_US
                    : (SceUInt)remaining;
        {
            int delay_rc = sceKernelDelayThread(slice);
            if (delay_rc < 0) {
                avc_vlog("PLAY wait delay-failed slice_us=%u rc=0x%08X",
                         (unsigned int)slice, (unsigned int)delay_rc);
                g_video.failed = 1;
                g_video.last_rc = delay_rc;
                return AVC_PROBE_VIDEO_ERR_SDK;
            }
        }
        if (cancel_poll != NULL && cancel_poll(cancel_ctx)) {
            return AVC_PROBE_VIDEO_CANCELLED;
        }
    }
    return AVC_PROBE_VIDEO_OK;
}

int avc_probe_video_finish(void)
{
    if (!g_video.started && !g_video.failed) {
        return AVC_PROBE_VIDEO_OK;
    }
    if (g_video.ctx == NULL) {
        return AVC_PROBE_VIDEO_ERR_INPUT;
    }
    sceGxmFinish(g_video.ctx);
    g_video.finished = 1;
    avc_vlog("PLAY finish gpu_idle=1 frames=%u", (unsigned int)g_video.frames);
    return AVC_PROBE_VIDEO_OK;
}

void avc_probe_video_shutdown(const char *reason)
{
    if (g_video.shutdown_logged) {
        return;
    }
    g_video.shutdown_logged = 1;
    avc_vlog("PLAY shutdown reason=%s gpu_finished=%d",
             reason != NULL ? reason : "unspecified", g_video.finished);
    avc_vlog("PLAY retained_to_process_exit scanout0_uid=%d scanout1_uid=%d "
             "scanout_mapped=%d/%d context_borrowed=%d ctx=0x%08X "
             "staging_uid=%d staging_mapped=%d verts_uid=%d ubuf_uid=%d "
             "vusse_uid=%d fusse_uid=%d depth_uid=%d depth_mapped=%d "
             "prog_uid=%d prog_mapped=%d "
             "depth_real=%d patcher=0x%08X rt=0x%08X "
             "not_freed=1 no_lcd_withdraw_claim=1",
             (int)g_video.scanout[0].uid, (int)g_video.scanout[1].uid,
             g_video.scanout[0].mapped, g_video.scanout[1].mapped,
             g_video.context_borrowed,
             (unsigned int)(uintptr_t)g_video.ctx, (int)g_video.staging.uid,
             g_video.staging.mapped, (int)g_video.verts.uid,
             (int)g_video.ubuf.uid, (int)g_video.vusse.uid,
             (int)g_video.fusse.uid, (int)g_video.depth_mem.uid,
             g_video.depth_mem.mapped, (int)g_video.prog_mem.uid,
             g_video.prog_mem.mapped, g_video.depth_real,
             (unsigned int)(uintptr_t)g_video.patcher,
             (unsigned int)(uintptr_t)g_video.rt);
    avc_vlog("PLAY retained-owned scanout0=%d scanout1=%d staging=%d "
             "verts=%d indices=%d ubuf=%d vusse=%d fusse=%d host=%d "
             "depth=%d prog=%d",
             g_video.scanout[0].owned, g_video.scanout[1].owned,
             g_video.staging.owned, g_video.verts.owned,
             g_video.indices.owned, g_video.ubuf.owned,
             g_video.vusse.owned, g_video.fusse.owned, g_video.host.owned,
             g_video.depth_mem.owned, g_video.prog_mem.owned);
    g_video.started = 0;
}

uint32_t avc_probe_video_frames(void)
{
    return g_video.frames;
}

int avc_probe_video_last_rc(void)
{
    return g_video.last_rc;
}
