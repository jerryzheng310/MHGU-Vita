#include <assert.h>
#include <math.h>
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

/* v14 timed-present cadence.  sceDisplayGetRefreshRate() is documented as a
 * theoretical value (display.h:48 note); it is only the source-microsecond to
 * nominal-vblank conversion, never a measured fps.  This explicit local range
 * decides whether the value is usable at all; anything else falls back to the
 * logged wall clock instead of guessing a period. */
#define AVC_PREVIEW_RATE_MIN_HZ 30.0
#define AVC_PREVIEW_RATE_MAX_HZ 120.0
/* Finite vblank slices before the timed slot wait gives up and logs the wall
 * fallback.  One slice is one real sceDisplayWaitVblankStartMulti(1) period. */
#define AVC_PREVIEW_SLOT_SLICE_MAX 600u

/* v12 direct-texture path.  A caller frame payload is offered to
 * sceGxmMapMemory only page-aligned and in whole pages: this is this leaf's own
 * map-granularity precondition, not an SDK-published alignment constant.  At
 * most this many distinct process-lifetime payload mappings are ever held; a
 * further distinct payload keeps the copied-staging fallback. */
#define AVC_PREVIEW_MAP_GRANULE 4096u
#define AVC_PREVIEW_DIRECT_MAX 4u

/* Fixed probe geometry: 960*4 == 3840 byte rows, 960*544*4 == 2088960
 * bytes, and one 2 MiB CDRAM scanout holds that coded frame. */
static_assert(AVC_PROBE_VIDEO_STRIDE_BYTES == 3840u,
              "coded 960 RGBA must stay a 3840-byte row");
static_assert(AVC_PROBE_VIDEO_FRAME_BYTES == 2088960u,
              "coded 960x544 RGBA frame size changed");
static_assert(AVC_PREVIEW_SCANOUT_BYTES >= AVC_PROBE_VIDEO_FRAME_BYTES,
              "one CDRAM scanout must hold the coded frame");
static_assert((AVC_PROBE_VIDEO_FRAME_BYTES % AVC_PREVIEW_MAP_GRANULE) == 0u,
              "direct-map length must be a whole number of map granules");

typedef struct AvcPreviewBlock {
    SceUID uid;
    void *base;
    uint32_t bytes;
    int owned;
    int mapped;
    int usse_mapped;
    int map_uncertain;
} AvcPreviewBlock;

/* One GPU-read mapping of a caller frame payload.  It is created once per
 * distinct pointer/length pair and released by
 * avc_probe_video_release_payload() before the owner is freed, or by shutdown
 * when the owner was never freed. */
typedef struct AvcPreviewDirectMap {
    const void *payload;
    uint32_t bytes;
} AvcPreviewDirectMap;

/* v14 present segment timing: real wall-clock spans of the five present
 * stages, accumulated per presenter lifetime.  slot_wait_us is the measured
 * vblank-slot (or fallback) wait that happens after the GPU finish.  These are
 * observations only; they never feed an fps, latency or sync claim.  frames
 * counts presents whose whole measurement had a valid clock. */
typedef struct AvcPreviewSegmentTimes {
    uint64_t copy_us;
    uint64_t draw_us;
    uint64_t finish_us;
    uint64_t slot_wait_us;
    uint64_t latch_us;
    uint64_t total_us;
    uint64_t copy_sum;
    uint64_t draw_sum;
    uint64_t finish_sum;
    uint64_t slot_wait_sum;
    uint64_t latch_sum;
    uint64_t total_sum;
    uint32_t frames;
    int clock_failed_logged;
    int summary_logged;
} AvcPreviewSegmentTimes;

/* v14 per-present spans.  start_us is the internal copy start; clock_ok == 0
 * means at least one monotonic read was invalid, so no duration is invented. */
typedef struct AvcPreviewFrameTiming {
    int64_t start_us;
    uint64_t copy_us;
    uint64_t draw_us;
    uint64_t finish_us;
    uint64_t slot_wait_us;
    uint64_t latch_us;
    uint64_t total_us;
    int clock_ok;
} AvcPreviewFrameTiming;

/* v14 submit-slot decision.  mode 0 = real vblank count, 1 = wall-clock
 * fallback (always logged), 2 = first timed frame with no reference yet. */
typedef struct AvcPreviewSlot {
    int mode;
    int have_count;
    int target_bumped;
    uint32_t target;
    uint32_t slot;
    uint32_t submit;
    uint32_t missed;
    uint64_t wait_us;
} AvcPreviewSlot;

/* v14 cadence reference: the real latch wall clock, the real vblank count and
 * the source presentation time of that same first verified frame.  No audio
 * latency, played position or exact A/V sync is inferred from it. */
typedef struct AvcPreviewCadence {
    int rate_queried;
    int rate_valid;
    int rate_rc;
    float rate_hz;
    int ref_valid;
    uint32_t ref_vcount;
    uint64_t ref_source_us;
    uint64_t ref_latch_wall_us;
    int have_latch;
    uint32_t last_latch_vcount;
    uint64_t last_latch_wall_us;
    uint64_t last_interval_us;
    int have_target;
    uint32_t last_target;
    uint32_t missed_slots;
    uint32_t timed_frames;
    uint32_t vcount_unavailable;
    int fallback_logged;
} AvcPreviewCadence;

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
    SceGxmSyncObject *flip_sync[AVC_PREVIEW_SCANOUT_COUNT]; /* v220: per-scanout flip syncs */
    int queue_mode;                                          /* v220: display-queue flips active */
    void *flip_addr;                                         /* v220: the address handed to the queue callback */
    SceGxmRenderTarget *rt;
    SceGxmShaderPatcher *patcher;
    SceGxmVertexProgram *vp;
    SceGxmFragmentProgram *fp;
    SceGxmTexture tex;
    SceGxmTexture direct_tex;       /* v12: built on the mapped caller payload */
    const void *direct_tex_payload; /* non-NULL when direct_tex is usable */
    int frame_direct;               /* this present uses only the direct path */
    uint64_t scene_finish_us;       /* sceGxmFinish spans inside this present */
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
    int fallback_first_logged; /* first copied-staging fallback is always logged */
    int ladder_done;
    int tex_variant;
    int tex_ready;
    int depth_real;
    int depth_mode;
    AvcPreviewCadence cadence;
} AvcPreviewState;

static AvcPreviewState g_video;

/* Direct-texture mappings live outside g_video so the state reset in
 * avc_probe_video_start() can never forget a mapping still held.  Each entry
 * is valid until avc_probe_video_release_payload() unmaps that exact pointer
 * or shutdown unmaps a still-recorded owner. */
static AvcPreviewDirectMap g_direct_maps[AVC_PREVIEW_DIRECT_MAX];
static unsigned int g_direct_map_count;

/* v12 present segment timing; reset by avc_probe_video_start(). */
static AvcPreviewSegmentTimes g_seg;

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
    /* v220: the display queue's flip callback, the vita2d shape.  The queue is the ONE
     * channel that advances Vita3K's renderer frame (sceGxmDisplayQueueAddEntry ->
     * NewFrame -> frame_timestamp++); a loop that presents through raw SetFrameBuf only
     * piles every scene into one renderer frame and the emulator's scene-count grow
     * path crashes the host (measured: ACCESS_VIOLATION at scene 4).  The data is the
     * scanout address this entry rendered into.  The presenter's own NEXTFRAME ladder in
     * avc_publish stays unchanged: a second set of the same address is benign on both
     * platforms.  Silent: this runs on the display thread. */
    SceDisplayFrameBuf fb;
    void *const *addr_slot;
    if (data == NULL) {
        return;
    }
    /* The queue hands the callback a copy of the publisher's void*; reading that copy
     * back as our own address is the documented dataSize contract. */
    addr_slot = (void *const *)data;
    fb.base = *addr_slot;
    memset(&fb, 0, sizeof fb);
    fb.size = (SceSize)sizeof fb;
    fb.pitch = AVC_PROBE_VIDEO_WIDTH;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = AVC_PROBE_VIDEO_WIDTH;
    fb.height = AVC_PROBE_VIDEO_HEIGHT;
    (void)sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
}

static void avc_vlog(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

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

/* v12 present segment timing helpers.  A negative or non-monotonic clock read
 * is reported as clock_ok=0 and never converted into an invented duration. */
static int64_t avc_now_us(void)
{
    return (int64_t)sceKernelGetSystemTimeWide();
}

static uint64_t avc_span_us(int64_t start, int64_t end, int *clock_ok)
{
    if (start < 0 || end < start) {
        if (clock_ok != NULL) {
            *clock_ok = 0;
        }
        return 0u;
    }
    return (uint64_t)(end - start);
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

/* Result of one v12 direct-texture attempt.  Every non-READY value is a real
 * reason the caller logs before it takes the copied-staging fallback. */
typedef enum AvcPreviewDirectReason {
    AVC_PREVIEW_DIRECT_READY = 0,
    AVC_PREVIEW_DIRECT_ALIGN = 1,
    AVC_PREVIEW_DIRECT_TABLE_FULL = 2,
    AVC_PREVIEW_DIRECT_MAP_FAILED = 3,
    AVC_PREVIEW_DIRECT_TEX_INIT_FAILED = 4
} AvcPreviewDirectReason;

static const char *avc_direct_reason_name(int reason)
{
    switch (reason) {
    case AVC_PREVIEW_DIRECT_ALIGN:
        return "payload_not_page_aligned";
    case AVC_PREVIEW_DIRECT_TABLE_FULL:
        return "map_table_full";
    case AVC_PREVIEW_DIRECT_MAP_FAILED:
        return "gxm_map_failed";
    case AVC_PREVIEW_DIRECT_TEX_INIT_FAILED:
        return "texture_init_failed";
    default:
        return "unknown";
    }
}

/* v12 direct texture path.
 *
 * The caller's frame payload is mapped once with SCE_GXM_MEMORY_ATTRIB_READ
 * (GPU read only) and the LINEAR_STRIDED texture is built directly on that
 * pointer, so the per-frame AVC_PROBE_VIDEO_FRAME_BYTES (2088960-byte) memcpy
 * into the private staging block disappears from the present path.  The
 * mapping is recorded in g_direct_maps until avc_probe_video_release_payload()
 * unmaps that exact payload (or shutdown clears a still-retained owner); a
 * later present with the same pointer/bytes reuses it without a second
 * sceGxmMapMemory call.
 *
 * The live sync-loop caller passes one USER_MAIN_PHYCONT_NC_RW output block
 * payload (avc_probe_main.c out0: block base + the 4096-byte leading guard,
 * length 0x1FE000 = 510 pages, followed by the block's 4096-byte trailing
 * guard), which is both page-aligned and a whole number of pages.  That is the
 * local precondition checked below before any range is offered to
 * sceGxmMapMemory; the trailing guard page is deliberately not mapped, and the
 * last texture row ends exactly at the mapped end, just as the exact-size
 * staging block already did.  The retained cached matrix scratch
 * (g_frame_scratch, 64-byte-aligned .bss, and gated off by g_phase_abc anyway)
 * can therefore never be offered here; it keeps the copied-staging path.  Being
 * uncached PHYCONT memory is why the GPU sees the decoder's writes without a
 * cache clean; no cache operation is performed or claimed here.
 *
 * Every failure is a real rc or a local precondition; nothing here reports a
 * mapping or a texture it did not actually obtain. */
static AvcPreviewDirectReason avc_direct_texture(const void *payload,
                                                 uint32_t bytes, int *out_rc)
{
    AvcPreviewDirectMap *entry = NULL;
    unsigned int i;
    int rc;

    if (out_rc != NULL) {
        *out_rc = 0;
    }
    if (payload == NULL ||
        ((uintptr_t)payload & (uintptr_t)(AVC_PREVIEW_MAP_GRANULE - 1u)) != 0u ||
        (bytes & (AVC_PREVIEW_MAP_GRANULE - 1u)) != 0u) {
        return AVC_PREVIEW_DIRECT_ALIGN;
    }
    for (i = 0u; i < g_direct_map_count; i++) {
        if (g_direct_maps[i].payload == payload &&
            g_direct_maps[i].bytes == bytes) {
            entry = &g_direct_maps[i];
            break;
        }
    }
    if (entry == NULL) {
        if (g_direct_map_count >= AVC_PREVIEW_DIRECT_MAX) {
            return AVC_PREVIEW_DIRECT_TABLE_FULL;
        }
        entry = &g_direct_maps[g_direct_map_count];
        rc = sceGxmMapMemory((void *)payload, (SceSize)bytes,
                             SCE_GXM_MEMORY_ATTRIB_READ);
        avc_vlog("PLAY direct-map payload=0x%08X bytes=%u attr=READ "
                 "rc=0x%08X hold=until_release_payload "
                 "unmap=release_or_shutdown",
                 (unsigned int)(uintptr_t)payload, (unsigned int)bytes,
                 (unsigned int)rc);
        if (rc != 0) {
            if (out_rc != NULL) {
                *out_rc = rc;
            }
            return AVC_PREVIEW_DIRECT_MAP_FAILED;
        }
        entry->payload = payload;
        entry->bytes = bytes;
        g_direct_map_count++;
    }
    if (g_video.direct_tex_payload != payload) {
        memset(&g_video.direct_tex, 0, sizeof g_video.direct_tex);
        rc = sceGxmTextureInitLinearStrided(
            &g_video.direct_tex, payload,
            SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, AVC_PROBE_VIDEO_WIDTH,
            AVC_PROBE_VIDEO_HEIGHT, AVC_PROBE_VIDEO_STRIDE_BYTES);
        avc_vlog("PLAY direct-texture-init payload=0x%08X "
                 "format=U8U8U8U8_ABGR coded=960x544 stride_bytes=3840 "
                 "texture_bytes=%u rc=0x%08X",
                 (unsigned int)(uintptr_t)payload,
                 (unsigned int)AVC_PROBE_VIDEO_FRAME_BYTES,
                 (unsigned int)rc);
        if (rc != 0) {
            if (out_rc != NULL) {
                *out_rc = rc;
            }
            return AVC_PREVIEW_DIRECT_TEX_INIT_FAILED;
        }
        g_video.direct_tex_payload = payload;
        /* Same non-fatal sampler parity as the staging texture in start(): a
         * failed mode is logged with its real rc, not turned into a
         * texture-init failure and not claimed as a complete sampler setup. */
        rc = sceGxmTextureSetMagFilter(&g_video.direct_tex,
                                       SCE_GXM_TEXTURE_FILTER_POINT);
        avc_vlog("PLAY direct-texture mag rc=0x%08X fatal=0 continue=1 "
                 "sampler_state=partial", (unsigned int)rc);
        rc = sceGxmTextureSetUAddrMode(&g_video.direct_tex,
                                       SCE_GXM_TEXTURE_ADDR_CLAMP);
        avc_vlog("PLAY direct-texture uaddr rc=0x%08X fatal=0 continue=1 "
                 "sampler_state=partial", (unsigned int)rc);
        rc = sceGxmTextureSetVAddrMode(&g_video.direct_tex,
                                       SCE_GXM_TEXTURE_ADDR_CLAMP);
        avc_vlog("PLAY direct-texture vaddr rc=0x%08X fatal=0 continue=1 "
                 "sampler_state=partial", (unsigned int)rc);
    }
    return AVC_PREVIEW_DIRECT_READY;
}

/* Forward declaration: this per-frame success-line cadence helper is defined
 * below; avc_scene_draw() and avc_publish() consult it before formatting. */
static int avc_frame_idx_logged(uint32_t frame_no);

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
    int prebuilt_direct = 0;
    void *vbuf = NULL;
    void *fbuf = NULL;
    const char *stage = "texture-init";
    int end_rc = 0;
    int rc;
    int64_t finish_t0;
    int64_t finish_t1;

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
        } else if (g_video.frame_direct &&
                   tex_mode == AVC_PREVIEW_TEX_V1_STRIDED) {
            /* v12: avc_direct_texture() already mapped the caller's payload and
             * built this LINEAR_STRIDED object on it for the whole present, so
             * every draw of this frame samples the same direct texture.  The
             * staging copy is not consulted here, and avc_probe_video_present()
             * has already chosen one path for the whole frame.  V3/V4 and the
             * no-texture mode keep their original storage; avc_ladder_run() can
             * only adopt V1_STRIDED, so a direct frame never mixes both. */
            tex = &g_video.direct_tex;
            tex_data = g_video.direct_tex_payload;
            need_init = 0;
            prebuilt_direct = 1;
        }
        if (prebuilt_direct) {
            if (trace) {
                avc_vlog("PLAY ladder texture mode=linear-strided "
                         "data=0x%08X path=direct_texture prebuilt=1 "
                         "texture_bytes=%u stride=%u mip=1",
                         (unsigned int)(uintptr_t)tex_data,
                         (unsigned int)AVC_PROBE_VIDEO_FRAME_BYTES,
                         (unsigned int)AVC_PROBE_VIDEO_STRIDE_BYTES);
            }
        } else if (need_init) {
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
        g_video.ctx, 0u, g_video.rt, NULL, NULL,
        g_video.queue_mode ? g_video.flip_sync[draw] : NULL,
        &g_video.color[draw],
        (depth_mode == AVC_PREVIEW_DEPTH_REAL_S8D24 && g_video.depth_real)
            ? &g_video.depth
            : &g_video.depth_disabled);
    if (trace) {
        avc_vlog("PLAY ladder begin-scene scanout=%u rc=0x%08X", draw,
                 (unsigned int)rc);
    } else if (rc != 0 || avc_frame_idx_logged(g_video.frames + 1u)) {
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
    } else if (rc != 0 || avc_frame_idx_logged(g_video.frames + 1u)) {
        avc_vlog("PLAY end-scene scanout=%u rc=0x%08X", draw,
                 (unsigned int)rc);
    }
    if (rc != 0) {
        return rc;
    }
    /* v12: the finish span of this scene is accumulated so avc_probe_video_present()
     * can report finish_us separately from draw_us.  A failed clock read adds
     * nothing rather than inventing a duration. */
    finish_t0 = avc_now_us();
    sceGxmFinish(g_video.ctx);
    finish_t1 = avc_now_us();
    if (finish_t0 >= 0 && finish_t1 >= finish_t0) {
        g_video.scene_finish_us += (uint64_t)(finish_t1 - finish_t0);
    }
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

    /* v220: flip through the display queue when active.  AddEntry is what advances
     * the renderer frame on Vita3K; its callback sets this scanout as the frame
     * buffer at the flip.  The ladder below (the device-accepted v16 presenter)
     * still runs: setting the same address twice is benign.  An AddEntry failure
     * clears queue mode for the rest of the run, never the present itself. */
    if (g_video.queue_mode) {
        SceGxmSyncObject *const new_sync = g_video.flip_sync[scanout_index];
        SceGxmSyncObject *const old_sync = g_video.flip_sync[scanout_index ^ 1u];
        int add_rc;
        g_video.flip_addr = g_video.scanout[scanout_index].base;
        add_rc = sceGxmDisplayQueueAddEntry(old_sync, new_sync,
                                             &g_video.flip_addr);
        if (add_rc != 0) {
            avc_vlog("PLAY display-queue entry failed rc=0x%08X direct-from-here=1",
                     (unsigned)add_rc);
            g_video.queue_mode = 0;
        } else if (avc_frame_idx_logged(g_video.frames + 1u)) {
            avc_vlog("PLAY display-queue entry scanout=%u rc=0",
                     scanout_index);
        }
    }
    memset(&fb, 0, sizeof fb);
    fb.size = (SceSize)sizeof fb;
    fb.base = g_video.scanout[scanout_index].base;
    fb.pitch = AVC_PROBE_VIDEO_WIDTH;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = AVC_PROBE_VIDEO_WIDTH;
    fb.height = AVC_PROBE_VIDEO_HEIGHT;

    rc = sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    if (rc != 0 || avc_frame_idx_logged(g_video.frames + 1u)) {
        avc_vlog("PLAY display set scanout=%u base=0x%08X pitch=%u rc=0x%08X",
                 scanout_index, (unsigned int)(uintptr_t)fb.base,
                 (unsigned int)fb.pitch, (unsigned int)rc);
    }
    if (rc != 0) {
        return avc_fail("display-set", rc);
    }

    wait_rc = sceDisplayWaitSetFrameBuf();
    if (wait_rc != 0 || avc_frame_idx_logged(g_video.frames + 1u)) {
        avc_vlog("PLAY display wait-set rc=0x%08X", (unsigned int)wait_rc);
    }
    if (wait_rc != 0) {
        return avc_fail("display-wait", wait_rc);
    }

    memset(&cur, 0, sizeof cur);
    cur.size = (SceSize)sizeof cur;
    get_rc = sceDisplayGetFrameBuf(&cur, SCE_DISPLAY_SETBUF_IMMEDIATE);
    if (get_rc != 0 || avc_frame_idx_logged(g_video.frames + 1u)) {
        avc_vlog("PLAY display get requested=0x%08X current=0x%08X rc=0x%08X",
                 (unsigned int)(uintptr_t)fb.base,
                 (unsigned int)(uintptr_t)cur.base, (unsigned int)get_rc);
    }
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
    memset(&g_seg, 0, sizeof g_seg);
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
    if (nr.status != MHGU_AOT_OK && nr.status != MHGU_AOT_ERR_ALREADY) {
        return avc_fail("ngx-start", nr.platform_error);
    }
    /* v220: in the production boot sequence the title-flow/menu screens start the
     * provider first (ngx_start is one-shot), so ALREADY is the normal case here, not
     * a failure: the provider is up and the borrow below hands out the same context.
     * Standalone (v16's shape) this start is still the first and only one. */
    if (nr.status == MHGU_AOT_ERR_ALREADY) {
        avc_vlog("PLAY ngx_start already-initialized provider=shared borrow=next");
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
    /* v220: one flip sync object per scanout, the vita2d pairing.  Their creation is
     * not a failure: without them the presenter keeps the direct ladder the device
     * accepted for v16. */
    for (i = 0u; i < AVC_PREVIEW_SCANOUT_COUNT; i++) {
        rc = sceGxmSyncObjectCreate(&g_video.flip_sync[i]);
        avc_vlog("PLAY flip-sync scanout=%u rc=0x%08X", i, (unsigned int)rc);
        if (rc != 0) {
            unsigned int k;
            for (k = 0u; k < i; k++) {
                (void)sceGxmSyncObjectDestroy(g_video.flip_sync[k]);
                g_video.flip_sync[k] = NULL;
            }
            g_video.queue_mode = 0;
            break;
        }
    }
    if (i == AVC_PREVIEW_SCANOUT_COUNT) {
        g_video.queue_mode = 1;
        avc_vlog("PLAY display-queue mode=1 syncs=%u", (unsigned)i);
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
             "fallback_only=1 direct=caller_payload_gpu_read "
             "cpu_decode=0 cpu_csc=0 cpu_scale=0",
             (unsigned int)AVC_PROBE_VIDEO_FRAME_BYTES);
    avc_vlog("PLAY present-path policy=direct_texture_first "
             "fallback=copied_staging map_attr=READ "
             "map_hold=until_release_payload unmap=release_or_shutdown "
             "direct_texture_bytes=%u staging_fallback_bytes=%u "
             "staging_copy_when_mapped=0 per_frame_gpu_finish=1",
             (unsigned int)AVC_PROBE_VIDEO_FRAME_BYTES,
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

/* One cadence for every per-frame success line: the first eight outputs and
 * every 64th output.  It is checked before formatting, so a successful present
 * does not build lines it will not write; the first copied-staging fallback,
 * error, mapping, texture-init and cleanup lines stay unconditional. */
static int avc_frame_idx_logged(uint32_t frame_no)
{
    return frame_no <= 8u || (frame_no % 64u) == 0u;
}

/* v14: one line per present for the first eight frames and for every 64th
 * frame, plus a running summary at each 64-frame boundary.  Real wall-clock
 * spans of copy/draw/finish/slot_wait/latch only; they never feed an fps,
 * latency or sync claim.  g_seg frames/sums only include presents whose clock
 * was valid. */
static void avc_seg_log(uint32_t frame_no, const char *path, int clock_ok)
{
    if (frame_no <= 8u || (frame_no % 64u) == 0u) {
        avc_vlog("PLAY present-segments frame=%u path=%s copy_us=%llu "
                 "draw_us=%llu finish_us=%llu slot_wait_us=%llu "
                 "latch_us=%llu total_us=%llu clock_valid=%d",
                 (unsigned int)frame_no, path != NULL ? path : "unknown",
                 (unsigned long long)g_seg.copy_us,
                 (unsigned long long)g_seg.draw_us,
                 (unsigned long long)g_seg.finish_us,
                 (unsigned long long)g_seg.slot_wait_us,
                 (unsigned long long)g_seg.latch_us,
                 (unsigned long long)g_seg.total_us, clock_ok);
    }
    if ((frame_no % 64u) != 0u || g_seg.frames == 0u) {
        return;
    }
    avc_vlog("PLAY present-segments-64 frame=%u frames=%u copy_us=%llu "
             "draw_us=%llu finish_us=%llu slot_wait_us=%llu latch_us=%llu "
             "total_us=%llu avg_copy_us=%llu avg_draw_us=%llu "
             "avg_finish_us=%llu avg_slot_wait_us=%llu avg_latch_us=%llu "
             "avg_total_us=%llu clock_valid=%d sync_claim=none "
             "fps_claim=none",
             (unsigned int)frame_no, (unsigned int)g_seg.frames,
             (unsigned long long)g_seg.copy_sum,
             (unsigned long long)g_seg.draw_sum,
             (unsigned long long)g_seg.finish_sum,
             (unsigned long long)g_seg.slot_wait_sum,
             (unsigned long long)g_seg.latch_sum,
             (unsigned long long)g_seg.total_sum,
             (unsigned long long)(g_seg.copy_sum / g_seg.frames),
             (unsigned long long)(g_seg.draw_sum / g_seg.frames),
             (unsigned long long)(g_seg.finish_sum / g_seg.frames),
             (unsigned long long)(g_seg.slot_wait_sum / g_seg.frames),
             (unsigned long long)(g_seg.latch_sum / g_seg.frames),
             (unsigned long long)(g_seg.total_sum / g_seg.frames),
             clock_ok);
}

/* v12 loop-end summary.  finish() is the preview loop's end point; shutdown()
 * calls the same helper so a start-failed path still reports whatever frames
 * were measured.  Logged at most once per presenter lifetime. */
static void avc_seg_summary(const char *why)
{
    if (g_seg.summary_logged || g_seg.frames == 0u) {
        return;
    }
    g_seg.summary_logged = 1;
    avc_vlog("PLAY present-segments-summary why=%s frames=%u presents=%u "
             "copy_us=%llu draw_us=%llu finish_us=%llu slot_wait_us=%llu "
             "latch_us=%llu total_us=%llu avg_copy_us=%llu avg_draw_us=%llu "
             "avg_finish_us=%llu avg_slot_wait_us=%llu avg_latch_us=%llu "
             "avg_total_us=%llu clock_failed=%d sync_claim=none "
             "fps_claim=none",
             why != NULL ? why : "unspecified",
             (unsigned int)g_seg.frames, (unsigned int)g_video.frames,
             (unsigned long long)g_seg.copy_sum,
             (unsigned long long)g_seg.draw_sum,
             (unsigned long long)g_seg.finish_sum,
             (unsigned long long)g_seg.slot_wait_sum,
             (unsigned long long)g_seg.latch_sum,
             (unsigned long long)g_seg.total_sum,
             (unsigned long long)(g_seg.copy_sum / g_seg.frames),
             (unsigned long long)(g_seg.draw_sum / g_seg.frames),
             (unsigned long long)(g_seg.finish_sum / g_seg.frames),
             (unsigned long long)(g_seg.slot_wait_sum / g_seg.frames),
             (unsigned long long)(g_seg.latch_sum / g_seg.frames),
             (unsigned long long)(g_seg.total_sum / g_seg.frames),
             g_seg.clock_failed_logged);
}

/* Shared frame core for both present entries: choose exactly one payload path,
 * copy only when needed, run the unchanged ladder/adopted draw (same geometry,
 * shaders, real depth and ownership), EndScene and sceGxmFinish.  It never
 * publishes: the publish order is the caller's contract (immediate for the
 * untimed entry, real vblank slot for the timed entry). */
static int avc_present_core(const void *rgba, uint32_t bytes, int log_frame,
                            unsigned int *out_draw, const char **out_path,
                            AvcPreviewFrameTiming *timing)
{
    const char *path;
    unsigned int draw;
    const char *stage = NULL;
    int end_rc = 0;
    int rc;
    int want_direct;
    int direct_reason = AVC_PREVIEW_DIRECT_ALIGN;
    int direct_rc = 0;
    int clock_ok = 1;
    int64_t t_copy0;
    int64_t t_copy1;
    int64_t t_draw1;
    uint64_t copy_us;
    uint64_t draw_us;
    uint64_t finish_us;

    memset(timing, 0, sizeof *timing);
    timing->clock_ok = 1;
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

    /* Same first-eight/every-64 gate as avc_seg_log(): one decision for the
     * picture being presented, taken before any per-frame success line is
     * formatted.  Path selection, Draw and Finish stay as they are. */

    /* v12: choose exactly one texture path for this whole frame.  The direct
     * texture is a LINEAR_STRIDED object built on the mapped caller payload;
     * the copied-staging path is the explicit fallback.  Once the ladder has
     * adopted a variant, only V1_STRIDED -- the mode avc_ladder_run() can adopt
     * and the mode the direct texture implements -- is served directly. */
    want_direct = g_video.ladder_done
                      ? (g_video.tex_variant == AVC_PREVIEW_TEX_V1_STRIDED)
                      : 1;
    g_video.frame_direct = 0;
    g_video.scene_finish_us = 0u;
    t_copy0 = avc_now_us();
    if (want_direct) {
        direct_reason = (int)avc_direct_texture(rgba, bytes, &direct_rc);
    }
    if (want_direct && direct_reason == (int)AVC_PREVIEW_DIRECT_READY) {
        g_video.frame_direct = 1;
        path = "direct_texture";
        if (log_frame) {
            avc_vlog("PLAY frame-path frame_next=%u path=direct_texture "
                     "payload=0x%08X bytes=%u gpu_map=READ staging_copy_bytes=0",
                     (unsigned int)(g_video.frames + 1u),
                     (unsigned int)(uintptr_t)rgba, (unsigned int)bytes);
        }
    } else {
        path = "copied_staging";
        if (!want_direct) {
            /* A real, non-failing fallback reason: log its first occurrence
             * and then the same first8/every64 cadence as every success line. */
            if (log_frame || !g_video.fallback_first_logged) {
                avc_vlog("PLAY frame-path frame_next=%u path=copied_staging "
                         "reason=adopted_variant_is_not_v1_strided "
                         "payload=0x%08X bytes=%u",
                         (unsigned int)(g_video.frames + 1u),
                         (unsigned int)(uintptr_t)rgba, (unsigned int)bytes);
            }
        } else {
            /* A real direct map/texture-init failure is never filtered. */
            avc_vlog("PLAY frame-path frame_next=%u path=copied_staging "
                     "reason=%s rc=0x%08X sdk_rc_valid=%d "
                     "payload=0x%08X bytes=%u direct_failed=1",
                     (unsigned int)(g_video.frames + 1u),
                     avc_direct_reason_name(direct_reason),
                     (unsigned int)direct_rc,
                     (direct_reason == (int)AVC_PREVIEW_DIRECT_MAP_FAILED ||
                      direct_reason ==
                          (int)AVC_PREVIEW_DIRECT_TEX_INIT_FAILED)
                         ? 1
                         : 0,
                     (unsigned int)(uintptr_t)rgba, (unsigned int)bytes);
        }
        /* Any previous present ended in sceGxmFinish(), so this CPU upload is
         * the first write after the GPU finished reading the previous staging
         * contents.  On the first call there is no previous GPU read.  It is a
         * normal memory copy into the private staging block; a map/texture
         * failure above never reaches this branch as a success. */
        memcpy(g_video.staging.base, rgba, (size_t)bytes);
        if (log_frame || !g_video.fallback_first_logged) {
            avc_vlog("PLAY upload bytes=%u previous_gpu_finish=%d "
                     "staging_gpu_read=0",
                     (unsigned int)bytes, g_video.finished);
        }
        g_video.fallback_first_logged = 1;
    }
    t_copy1 = avc_now_us();
    copy_us = avc_span_us(t_copy0, t_copy1, &clock_ok);

    draw = g_video.front_valid ? (g_video.front ^ 1u) : 0u;
    if (!g_video.ladder_done) {
        rc = avc_ladder_run(draw);
        if (rc != AVC_PROBE_VIDEO_OK) {
            g_video.frame_direct = 0;
            return rc;
        }
    } else {
        if (g_video.tex_variant != AVC_PREVIEW_TEX_V1_STRIDED &&
            g_video.tex_variant != AVC_PREVIEW_TEX_V3_LINEAR) {
            g_video.local_failure = 1;
            g_video.frame_direct = 0;
            return avc_fail("adopted-variant", 0);
        }
        rc = avc_scene_draw(draw, g_video.tex_variant, g_video.depth_mode, 0,
                            0, &stage, &end_rc);
        if (rc != 0) {
            g_video.frame_direct = 0;
            return avc_fail(stage, rc);
        }
    }
    t_draw1 = avc_now_us();
    finish_us = g_video.scene_finish_us;
    draw_us = avc_span_us(t_copy1, t_draw1, &clock_ok);
    if (draw_us >= finish_us) {
        draw_us -= finish_us;
    } else {
        draw_us = 0u;
        finish_us = 0u;
        clock_ok = 0;
    }

    g_video.finished = 1;
    if (log_frame) {
        avc_vlog("PLAY gpu-finish scanout=%u before-publish=1 path=%s", draw,
                 path);
    }
    timing->start_us = t_copy0;
    timing->copy_us = copy_us;
    timing->draw_us = draw_us;
    timing->finish_us = finish_us;
    timing->clock_ok = clock_ok;
    *out_draw = draw;
    *out_path = path;
    return AVC_PROBE_VIDEO_OK;
}

/* v14: one place for the per-frame segment bookkeeping so the untimed and the
 * timed entry report identical copy/draw/finish/slot_wait/latch spans and the
 * same first8/every64 cadence. */
static void avc_seg_commit(uint32_t frame_no, const char *path,
                           const AvcPreviewFrameTiming *timing)
{
    if (!timing->clock_ok && !g_seg.clock_failed_logged) {
        g_seg.clock_failed_logged = 1;
        avc_vlog("PLAY segment-timing clock-failed clock_valid=0 "
                 "source=sceKernelGetSystemTimeWide no_invented_duration=1");
    }
    g_seg.copy_us = timing->copy_us;
    g_seg.draw_us = timing->draw_us;
    g_seg.finish_us = timing->finish_us;
    g_seg.slot_wait_us = timing->slot_wait_us;
    g_seg.latch_us = timing->latch_us;
    g_seg.total_us = timing->total_us;
    if (timing->clock_ok) {
        g_seg.frames++;
        g_seg.copy_sum += timing->copy_us;
        g_seg.draw_sum += timing->draw_us;
        g_seg.finish_sum += timing->finish_us;
        g_seg.slot_wait_sum += timing->slot_wait_us;
        g_seg.latch_sum += timing->latch_us;
        g_seg.total_sum += timing->total_us;
    }
    avc_seg_log(frame_no, path, timing->clock_ok);
}

/* Signed modular vblank difference a-b.  The real counter is a 32-bit value
 * that may wrap; a distance of half the range or more is ambiguous and is
 * refused (return 0) instead of guessed.  Callers log the fallback then. */
static int avc_vcount_signed_delta(uint32_t a, uint32_t b, int32_t *out)
{
    uint32_t raw;

    if (out == NULL) {
        return 0;
    }
    if (a == b) {
        *out = 0;
        return 1;
    }
    raw = a - b;
    if (raw < 0x80000000u) {
        *out = (int32_t)raw;
        return 1;
    }
    raw = b - a;
    if (raw < 0x80000000u) {
        *out = -(int32_t)raw;
        return 1;
    }
    return 0;
}

/* Theoretical refresh query, called once.  display.h:48 documents the value as
 * theoretical, so it is never called a measured fps; it only converts source
 * microseconds into a nominal vblank count.  A non-finite or out-of-range value
 * is unusable and the caller must use the logged wall clock instead. */
static int avc_cadence_rate(void)
{
    float rate = 0.0f;
    int rc;

    if (g_video.cadence.rate_queried) {
        return g_video.cadence.rate_valid;
    }
    g_video.cadence.rate_queried = 1;
    rc = sceDisplayGetRefreshRate(&rate);
    g_video.cadence.rate_rc = rc;
    if (rc == 0 && isfinite(rate) &&
        (double)rate >= AVC_PREVIEW_RATE_MIN_HZ &&
        (double)rate <= AVC_PREVIEW_RATE_MAX_HZ) {
        g_video.cadence.rate_valid = 1;
        g_video.cadence.rate_hz = rate;
        avc_vlog("PLAY cadence rate rc=0x%08X hz=%.3f "
                 "api=sceDisplayGetRefreshRate theoretical=1 "
                 "measured_fps_claim=0 local_safe_range=[%.1f,%.1f]",
                 (unsigned int)rc, (double)rate,
                 AVC_PREVIEW_RATE_MIN_HZ, AVC_PREVIEW_RATE_MAX_HZ);
    } else {
        avc_vlog("PLAY cadence rate-unusable rc=0x%08X hz=%.3f finite=%d "
                 "local_safe_range=[%.1f,%.1f] fallback=wall_clock "
                 "no_period_guess=1",
                 (unsigned int)rc, (double)rate, isfinite(rate) ? 1 : 0,
                 AVC_PREVIEW_RATE_MIN_HZ, AVC_PREVIEW_RATE_MAX_HZ);
    }
    return g_video.cadence.rate_valid;
}

/* Nominal target vblank for one source presentation time, derived from the first
 * verified latch reference.  Source time comes from the caller's sorted-ordinal
 * presentation table, never from the decoder's returned tag. */
static int avc_cadence_desired(uint64_t source_us, uint32_t *out_desired)
{
    const AvcPreviewCadence *c = &g_video.cadence;
    double steps;
    int64_t delta_us;

    if (out_desired == NULL || !c->rate_valid || !c->ref_valid) {
        return 0;
    }
    if (source_us >= c->ref_source_us) {
        delta_us = (int64_t)(source_us - c->ref_source_us);
    } else {
        delta_us = -(int64_t)(c->ref_source_us - source_us);
    }
    steps = ((double)delta_us * (double)c->rate_hz) / 1000000.0;
    if (!(steps >= -2147483000.0 && steps <= 2147483000.0)) {
        return 0;
    }
    if (steps >= 0.0) {
        *out_desired = c->ref_vcount + (uint32_t)(steps + 0.5);
    } else {
        *out_desired = c->ref_vcount - (uint32_t)(-steps + 0.5);
    }
    return 1;
}

/* One real submit slot, chosen after the GPU has already finished.
 *
 * With a cadence reference, the frame is submitted while the real counter still
 * reads target-1, so the NEXTFRAME latch lands on target.  If the GPU finished
 * at or after that blank, the slot is missed: the first safe slot (current+1,
 * never one already on screen) is used and the miss is counted; no decoded
 * frame is skipped, duplicated or reordered.  If refresh/vcount cannot be
 * used, the same monotonic wall target is waited with finite cancel-polled
 * slices and the fallback is logged.  No busy spin: every iteration either
 * waits one vblank, delays a slice or leaves. */
static int avc_wait_submit_slot(uint64_t source_us, uint64_t target_us,
                                AvcProbeVideoCancelPoll cancel_poll,
                                void *cancel_ctx, AvcPreviewSlot *slot)
{
    int64_t t0;
    int64_t t1;
    uint32_t deadline = 0u;
    uint32_t slices = 0u;
    int anomaly = 0;
    int rc;

    memset(slot, 0, sizeof *slot);
    t0 = avc_now_us();
    if (cancel_poll != NULL && cancel_poll(cancel_ctx)) {
        return AVC_PROBE_VIDEO_CANCELLED;
    }
    if (!g_video.cadence.ref_valid && g_video.cadence.timed_frames == 0u) {
        /* First timed frame: no reference exists yet, so there is no sourced
         * vblank deadline to convert.  Submit now and read the real counter as
         * an observation; this frame's verified latch becomes the reference and
         * the nominal-target offset is recorded, never back-written. */
        int first_cur = sceDisplayGetVcount();

        slot->mode = 2;
        if (first_cur >= 0) {
            slot->have_count = 1;
            slot->submit = (uint32_t)first_cur;
        }
        t1 = avc_now_us();
        slot->wait_us = avc_span_us(t0, t1, NULL);
        return AVC_PROBE_VIDEO_OK;
    }
    if (avc_cadence_rate() && avc_cadence_desired(source_us, &deadline)) {
        slot->target = deadline;
        slot->slot = deadline;
        for (;;) {
            int cur = sceDisplayGetVcount();
            uint32_t current;
            int32_t ahead = 0;
            int32_t since_latch = 0;
            int wait_rc;

            if (cur < 0) {
                anomaly = 1;
                avc_vlog("PLAY cadence vcount-unavailable rc=0x%08X "
                         "fallback=wall_clock no_period_guess=1",
                         (unsigned int)cur);
                break;
            }
            current = (uint32_t)cur;
            if (g_video.cadence.have_latch &&
                avc_vcount_signed_delta(deadline,
                                        g_video.cadence.last_latch_vcount,
                                        &since_latch) &&
                since_latch <= 0) {
                /* A target at or before the frame already on screen is never
                 * submitted: the safe slot is at least current+1 and the miss
                 * is counted. */
                slot->target_bumped = 1;
                slot->missed = (uint32_t)(1 - (int64_t)since_latch);
                deadline = current + 1u;
                slot->slot = deadline;
                slot->submit = current;
                break;
            }
            if (!avc_vcount_signed_delta(deadline, current, &ahead)) {
                anomaly = 1;
                avc_vlog("PLAY cadence vcount-ambiguous deadline=%u "
                         "current=%u fallback=wall_clock no_period_guess=1",
                         (unsigned int)deadline, (unsigned int)current);
                break;
            }
            if (ahead > 1) {
                if (slices >= AVC_PREVIEW_SLOT_SLICE_MAX) {
                    anomaly = 1;
                    avc_vlog("PLAY cadence slot-wait-slices deadline=%u "
                             "current=%u slices=%u max=%u "
                             "fallback=wall_clock no_busy_spin=1",
                             (unsigned int)deadline, (unsigned int)current,
                             (unsigned int)slices,
                             (unsigned int)AVC_PREVIEW_SLOT_SLICE_MAX);
                    break;
                }
                wait_rc = sceDisplayWaitVblankStartMulti(1u);
                slices++;
                if (wait_rc != 0) {
                    anomaly = 1;
                    avc_vlog("PLAY cadence vblank-wait-error rc=0x%08X "
                             "deadline=%u current=%u fallback=wall_clock",
                             (unsigned int)wait_rc, (unsigned int)deadline,
                             (unsigned int)current);
                    break;
                }
                if (cancel_poll != NULL && cancel_poll(cancel_ctx)) {
                    return AVC_PROBE_VIDEO_CANCELLED;
                }
                continue;
            }
            if (ahead == 1) {
                /* Submit one blank before the target so NEXTFRAME latches on
                 * it; the real latch count is verified after the wait. */
                slot->submit = current;
                break;
            }
            /* ahead <= 0: the last safe submit blank has already passed. */
            slot->missed = (uint32_t)(1 - (int64_t)ahead);
            deadline = current + 1u;
            slot->slot = deadline;
            slot->submit = current;
            break;
        }
    } else {
        anomaly = 1;
    }

    if (anomaly) {
        /* Explicit wall-clock fallback.  This is the only path that uses the
         * caller's nominal wall target directly; it never guesses a vblank
         * period and never claims the count path succeeded. */
        slot->mode = 1;
        for (;;) {
            int64_t now = avc_now_us();
            uint64_t remaining;
            SceUInt slice;

            if (now < 0) {
                avc_vlog("PLAY cadence wall-clock-failed rc=0x%08X",
                         (unsigned int)now);
                g_video.failed = 1;
                g_video.last_rc = (int)now;
                return AVC_PROBE_VIDEO_ERR_SDK;
            }
            if ((uint64_t)now >= target_us) {
                break;
            }
            remaining = target_us - (uint64_t)now;
            slice = remaining > (uint64_t)AVC_PREVIEW_WAIT_SLICE_US
                        ? (SceUInt)AVC_PREVIEW_WAIT_SLICE_US
                        : (SceUInt)remaining;
            rc = sceKernelDelayThread(slice);
            if (rc < 0) {
                avc_vlog("PLAY cadence wall-delay-failed slice_us=%u "
                         "rc=0x%08X", (unsigned int)slice,
                         (unsigned int)rc);
                g_video.failed = 1;
                g_video.last_rc = rc;
                return AVC_PROBE_VIDEO_ERR_SDK;
            }
            if (cancel_poll != NULL && cancel_poll(cancel_ctx)) {
                return AVC_PROBE_VIDEO_CANCELLED;
            }
        }
        {
            int cur = sceDisplayGetVcount();

            if (cur >= 0) {
                slot->have_count = 1;
                slot->submit = (uint32_t)cur;
            }
        }
        if (!g_video.cadence.fallback_logged) {
            g_video.cadence.fallback_logged = 1;
            avc_vlog("PLAY cadence fallback mode=wall_clock target_us=%llu "
                     "rate_valid=%d rate_rc=0x%08X no_period_guess=1 "
                     "no_fake_vblank_claim=1",
                     (unsigned long long)target_us,
                     g_video.cadence.rate_valid,
                     (unsigned int)g_video.cadence.rate_rc);
        }
    } else {
        slot->mode = 0;
        slot->have_count = 1;
    }
    t1 = avc_now_us();
    slot->wait_us = avc_span_us(t0, t1, NULL);
    return AVC_PROBE_VIDEO_OK;
}

int avc_probe_video_present(const void *rgba, uint32_t bytes)
{
    AvcPreviewFrameTiming timing;
    const char *path = "unknown";
    unsigned int draw = 0u;
    int log_frame;
    int rc;
    int64_t t_latch0;
    int64_t t_latch1;
    uint32_t frame_no;

    /* Untimed compatibility entry: draw -> finish -> publish exactly as v13,
     * with no slot wait and no cadence state.  main's preview uses the timed
     * entry below. */
    log_frame = avc_frame_idx_logged(g_video.frames + 1u);
    rc = avc_present_core(rgba, bytes, log_frame, &draw, &path, &timing);
    if (rc != AVC_PROBE_VIDEO_OK) {
        return rc;
    }
    t_latch0 = avc_now_us();
    rc = avc_publish(draw);
    if (rc != AVC_PROBE_VIDEO_OK) {
        g_video.frame_direct = 0;
        return rc;
    }
    t_latch1 = avc_now_us();
    timing.latch_us = avc_span_us(t_latch0, t_latch1, &timing.clock_ok);
    timing.total_us = avc_span_us(timing.start_us, t_latch1, &timing.clock_ok);
    g_video.front = draw;
    g_video.front_valid = 1;
    g_video.frames++;
    frame_no = g_video.frames;
    avc_seg_commit(frame_no, path, &timing);
    if (log_frame) {
        avc_vlog("PLAY frame=%u scanout=%u shown=1 next_back=%u timed=0",
                 (unsigned int)g_video.frames, draw, draw ^ 1u);
    }
    g_video.frame_direct = 0;
    return AVC_PROBE_VIDEO_OK;
}

int avc_probe_video_present_timed(const void *rgba, uint32_t bytes,
                                  uint64_t source_presentation_us,
                                  uint64_t nominal_wall_target_us,
                                  AvcProbeVideoCancelPoll cancel_poll,
                                  void *cancel_ctx)
{
    AvcPreviewFrameTiming timing;
    AvcPreviewSlot slot;
    const char *path = "unknown";
    const char *mode_name;
    unsigned int draw = 0u;
    int log_frame;
    int rate_ok;
    int latch_count_ok;
    int64_t t_latch0;
    int64_t t_latch1;
    uint32_t latch_vcount = 0u;
    uint32_t frame_no;
    uint32_t actual_delta = 0u;
    uint32_t target_delta = 0u;
    uint64_t interval_us = 0u;
    int interval_valid = 0;
    int64_t startup_offset_us = 0;
    int rc;

    log_frame = avc_frame_idx_logged(g_video.frames + 1u);
    rc = avc_present_core(rgba, bytes, log_frame, &draw, &path, &timing);
    if (rc != AVC_PROBE_VIDEO_OK) {
        return rc;
    }
    /* The GPU work for this frame is finished here.  Only now is the submit
     * slot chosen, so the wait cannot delay the draw or the finish. */
    rc = avc_wait_submit_slot(source_presentation_us, nominal_wall_target_us,
                              cancel_poll, cancel_ctx, &slot);
    if (rc == AVC_PROBE_VIDEO_CANCELLED) {
        avc_vlog("PLAY timed-present cancelled stage=after-gpu-finish "
                 "publish=0 frames=%u unchanged=1 no_fake_frame=1",
                 (unsigned int)g_video.frames);
        g_video.frame_direct = 0;
        return AVC_PROBE_VIDEO_CANCELLED;
    }
    if (rc != AVC_PROBE_VIDEO_OK) {
        g_video.frame_direct = 0;
        return rc;
    }
    timing.slot_wait_us = slot.wait_us;
    /* Final poll: a START after prepare+finish must never publish. */
    if (cancel_poll != NULL && cancel_poll(cancel_ctx)) {
        avc_vlog("PLAY timed-present cancelled stage=before-setframebuf "
                 "publish=0 frames=%u unchanged=1 no_fake_frame=1",
                 (unsigned int)g_video.frames);
        g_video.frame_direct = 0;
        return AVC_PROBE_VIDEO_CANCELLED;
    }
    t_latch0 = avc_now_us();
    rc = avc_publish(draw);
    if (rc != AVC_PROBE_VIDEO_OK) {
        g_video.frame_direct = 0;
        return rc;
    }
    t_latch1 = avc_now_us();
    timing.latch_us = avc_span_us(t_latch0, t_latch1, &timing.clock_ok);
    timing.total_us = avc_span_us(timing.start_us, t_latch1, &timing.clock_ok);

    latch_count_ok = 0;
    {
        int vc = sceDisplayGetVcount();

        if (vc >= 0) {
            latch_vcount = (uint32_t)vc;
            latch_count_ok = 1;
        }
    }
    rate_ok = avc_cadence_rate();
    if (latch_count_ok && timing.clock_ok) {
        if (g_video.cadence.have_latch) {
            int32_t d = 0;

            if (avc_vcount_signed_delta(latch_vcount,
                                        g_video.cadence.last_latch_vcount,
                                        &d) &&
                d > 0) {
                actual_delta = (uint32_t)d;
            }
            if (t_latch1 >= (int64_t)g_video.cadence.last_latch_wall_us) {
                interval_us = (uint64_t)t_latch1 -
                              g_video.cadence.last_latch_wall_us;
                interval_valid = 1;
            }
        }
        if (g_video.cadence.have_target && slot.mode == 0) {
            int32_t d = 0;

            if (avc_vcount_signed_delta(slot.target,
                                        g_video.cadence.last_target, &d) &&
                d > 0) {
                target_delta = (uint32_t)d;
            }
        }
        if (!g_video.cadence.ref_valid && rate_ok) {
            g_video.cadence.ref_valid = 1;
            g_video.cadence.ref_vcount = latch_vcount;
            g_video.cadence.ref_source_us = source_presentation_us;
            g_video.cadence.ref_latch_wall_us = (uint64_t)t_latch1;
            if (t_latch1 >= (int64_t)nominal_wall_target_us) {
                startup_offset_us =
                    t_latch1 - (int64_t)nominal_wall_target_us;
            } else {
                startup_offset_us =
                    -(int64_t)(nominal_wall_target_us - (uint64_t)t_latch1);
            }
            avc_vlog("PLAY cadence-lock frame=%u rate_hz=%.3f theoretical=1 "
                     "rate_rc=0x%08X ref_vcount=%u ref_latch_wall_us=%llu "
                     "first_source_pts_us=%llu startup_phase_offset_us=%lld "
                     "nominal_target_us=%llu source_pts_rewritten=0 "
                     "audio_latency_claim=none exact_sync_claim=none",
                     (unsigned int)(g_video.frames + 1u),
                     (double)g_video.cadence.rate_hz,
                     (unsigned int)g_video.cadence.rate_rc,
                     (unsigned int)g_video.cadence.ref_vcount,
                     (unsigned long long)g_video.cadence.ref_latch_wall_us,
                     (unsigned long long)g_video.cadence.ref_source_us,
                     (long long)startup_offset_us,
                     (unsigned long long)nominal_wall_target_us);
        }
        g_video.cadence.last_latch_vcount = latch_vcount;
        g_video.cadence.last_latch_wall_us = (uint64_t)t_latch1;
        g_video.cadence.have_latch = 1;
        g_video.cadence.last_interval_us = interval_us;
        if (slot.mode == 0) {
            g_video.cadence.last_target = slot.target;
            g_video.cadence.have_target = 1;
        }
        g_video.cadence.missed_slots += slot.missed;
    } else {
        g_video.cadence.vcount_unavailable++;
        avc_vlog("PLAY cadence latch-count-unavailable frame=%u "
                 "latch_count_ok=%d clock_valid=%d ref_kept=%d "
                 "no_period_guess=1",
                 (unsigned int)(g_video.frames + 1u), latch_count_ok,
                 timing.clock_ok, g_video.cadence.ref_valid);
    }

    g_video.front = draw;
    g_video.front_valid = 1;
    g_video.frames++;
    frame_no = g_video.frames;
    g_video.cadence.timed_frames++;
    avc_seg_commit(frame_no, path, &timing);
    mode_name = slot.mode == 0
                    ? "vblank_count"
                    : (slot.mode == 1 ? "wall_clock_fallback"
                                      : "first_frame_no_reference");
    if (log_frame) {
        avc_vlog("PLAY slot frame=%u mode=%s rate_hz=%.3f theoretical_rate=1 "
                 "target_vcount=%u slot_vcount=%u submit_vcount=%u "
                 "latch_vcount=%u latch_valid=%d target_bumped=%d "
                 "deadline_missed=%d missed_vblanks=%u missed_total=%u "
                 "vcount_actual_delta=%u vcount_target_delta=%u "
                 "interval_us=%llu interval_valid=%d latch_verified_wall_us=%llu "
                 "slot_wait_us=%llu source_pts_us=%llu nominal_target_us=%llu "
                 "fps_claim=none sync_claim=none",
                 (unsigned int)frame_no, mode_name,
                 (double)g_video.cadence.rate_hz,
                 (unsigned int)slot.target, (unsigned int)slot.slot,
                 (unsigned int)slot.submit, (unsigned int)latch_vcount,
                 latch_count_ok, slot.target_bumped,
                 slot.missed > 0u ? 1 : 0, (unsigned int)slot.missed,
                 (unsigned int)g_video.cadence.missed_slots,
                 (unsigned int)actual_delta, (unsigned int)target_delta,
                 (unsigned long long)interval_us, interval_valid,
                 (unsigned long long)t_latch1,
                 (unsigned long long)slot.wait_us,
                 (unsigned long long)source_presentation_us,
                 (unsigned long long)nominal_wall_target_us);
        avc_vlog("PLAY frame=%u scanout=%u shown=1 next_back=%u timed=1",
                 (unsigned int)g_video.frames, draw, draw ^ 1u);
    }
    g_video.frame_direct = 0;
    return AVC_PROBE_VIDEO_OK;
}

/* Unmap one recorded direct mapping after the caller has finished the GPU.
 * Success removes the record and invalidates the direct texture if it was built
 * on this payload.  A real unmap failure keeps the record and the real rc. */
static int avc_direct_release_entry(unsigned int index, const char *why)
{
    const void *payload;
    unsigned int j;
    int rc;

    if (index >= g_direct_map_count) {
        return AVC_PROBE_VIDEO_ERR_INPUT;
    }
    payload = g_direct_maps[index].payload;
    rc = sceGxmUnmapMemory((void *)payload);
    avc_vlog("PLAY direct-unmap why=%s index=%u payload=0x%08X bytes=%u "
             "rc=0x%08X retained=%d",
             why != NULL ? why : "unspecified", index,
             (unsigned int)(uintptr_t)payload,
             (unsigned int)g_direct_maps[index].bytes, (unsigned int)rc,
             rc != 0 ? 1 : 0);
    if (rc != 0) {
        g_video.last_rc = rc;
        return AVC_PROBE_VIDEO_ERR_SDK;
    }
    if (g_video.direct_tex_payload == payload) {
        memset(&g_video.direct_tex, 0, sizeof g_video.direct_tex);
        g_video.direct_tex_payload = NULL;
    }
    for (j = index; j + 1u < g_direct_map_count; j++) {
        g_direct_maps[j] = g_direct_maps[j + 1u];
    }
    g_direct_map_count--;
    g_direct_maps[g_direct_map_count].payload = NULL;
    g_direct_maps[g_direct_map_count].bytes = 0u;
    return AVC_PROBE_VIDEO_OK;
}

int avc_probe_video_release_payload(const void *rgba)
{
    unsigned int i;

    if (rgba == NULL) {
        return AVC_PROBE_VIDEO_ERR_INPUT;
    }
    if (g_video.ctx != NULL) {
        sceGxmFinish(g_video.ctx);
        g_video.finished = 1;
        avc_vlog("PLAY direct-release gpu-finish payload=0x%08X "
                 "finish=void before-unmap=1",
                 (unsigned int)(uintptr_t)rgba);
    }
    for (i = 0u; i < g_direct_map_count; i++) {
        if (g_direct_maps[i].payload == rgba &&
            g_direct_maps[i].bytes == AVC_PROBE_VIDEO_FRAME_BYTES) {
            if (g_video.ctx == NULL) {
                avc_vlog("PLAY direct-release payload=0x%08X found=1 "
                         "finish=unavailable retained=1 no_unmap=1",
                         (unsigned int)(uintptr_t)rgba);
                return AVC_PROBE_VIDEO_ERR_SDK;
            }
            return avc_direct_release_entry(i, "release_payload");
        }
    }
    avc_vlog("PLAY direct-release payload=0x%08X mapped=0 rc=0 "
             "action=none", (unsigned int)(uintptr_t)rgba);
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
    avc_vlog("PLAY cadence-summary timed_frames=%u missed_slots=%u "
             "rate_valid=%d rate_hz=%.3f rate_rc=0x%08X ref_valid=%d "
             "vcount_unavailable=%u theoretical_rate=1 fps_claim=none",
             (unsigned int)g_video.cadence.timed_frames,
             (unsigned int)g_video.cadence.missed_slots,
             g_video.cadence.rate_valid,
             (double)g_video.cadence.rate_hz,
             (unsigned int)g_video.cadence.rate_rc,
             g_video.cadence.ref_valid,
             (unsigned int)g_video.cadence.vcount_unavailable);
    /* v12: the preview loop's end point, so this is where the present segment
     * summary is reported (the call is idempotent within the lifetime). */
    avc_seg_summary("loop-finish");
    return AVC_PROBE_VIDEO_OK;
}

void avc_probe_video_shutdown(const char *reason)
{
    unsigned int i;

    if (g_video.shutdown_logged) {
        return;
    }
    g_video.shutdown_logged = 1;
    avc_vlog("PLAY shutdown reason=%s gpu_finished=%d",
             reason != NULL ? reason : "unspecified", g_video.finished);
    avc_seg_summary("shutdown");
    /* Shutdown may clear only mappings still recorded as valid.  Normal case
     * cleanup already called release_payload before freeing that owner; a
     * mapping that survives here therefore belongs to an owner that was
     * retained (or a start-failed lifetime), never to freed memory.  Finish the
     * GPU before the first unmap and keep every real rc. */
    if (g_video.ctx != NULL) {
        sceGxmFinish(g_video.ctx);
        g_video.finished = 1;
        avc_vlog("PLAY shutdown gpu-finish before-unmap=1 ctx=0x%08X",
                 (unsigned int)(uintptr_t)g_video.ctx);
    }
    /* v220: drain the display queue, then release the flip sync objects.  The scanout
     * blocks are retained to process exit by design (see the retained log below), so
     * this only closes the queue and its kernel objects. */
    if (g_video.queue_mode || g_video.flip_sync[0] != NULL ||
        g_video.flip_sync[1] != NULL) {
        (void)sceGxmDisplayQueueFinish();
        for (i = 0u; i < AVC_PREVIEW_SCANOUT_COUNT; i++) {
            if (g_video.flip_sync[i] != NULL) {
                (void)sceGxmSyncObjectDestroy(g_video.flip_sync[i]);
                g_video.flip_sync[i] = NULL;
            }
        }
        avc_vlog("PLAY shutdown display-queue drained=1 syncs_released=%u",
                 (unsigned int)AVC_PREVIEW_SCANOUT_COUNT);
        g_video.queue_mode = 0;
    }
    {
        unsigned int mapped = g_direct_map_count;

        if (g_video.ctx == NULL) {
            if (mapped > 0u) {
                avc_vlog("PLAY direct-unmap-summary mapped_at_shutdown=%u "
                         "retained=%u finish=unavailable no_unmap=1",
                         mapped, mapped);
            }
        } else {
            i = 0u;
            while (i < g_direct_map_count) {
                if (avc_direct_release_entry(i, "shutdown") ==
                    AVC_PROBE_VIDEO_OK) {
                    continue;
                }
                i++;
            }
            avc_vlog("PLAY direct-unmap-summary mapped_at_shutdown=%u "
                     "retained=%u no_lcd_withdraw_claim=1",
                     mapped, g_direct_map_count);
        }
    }
    avc_vlog("PLAY retained_to_process_exit scanout0_uid=%d scanout1_uid=%d "
             "scanout_mapped=%d/%d context_borrowed=%d ctx=0x%08X "
             "staging_uid=%d staging_mapped=%d verts_uid=%d ubuf_uid=%d "
             "vusse_uid=%d fusse_uid=%d depth_uid=%d depth_mapped=%d "
             "prog_uid=%d prog_mapped=%d direct_maps=%u "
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
             g_video.prog_mem.mapped, g_direct_map_count, g_video.depth_real,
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
