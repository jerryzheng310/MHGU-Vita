/* title_movie_present -- native presentation of the verified first uMovie quad.
 *
 * The contract, the original anchor and every prerequisite are stated in
 * include/title_movie_present.h.  This unit owns no guest code and changes no
 * original behaviour:
 *   - one hook, on the original present wrapper 0xa6a30c, is installed only
 *     when the reviewed call site 0xdc05cc BL 0xa6a30c, its return address
 *     0xdc05d0 and the containing original scheduler function 0xdc0524 can be
 *     verified; the scheduler 0xdbe66c -> 0xdc0524 itself stays untouched;
 *   - every detour entry calls fnhook_call_original, and a run-time LR that is
 *     not exactly 0xdc05d0 consumes and presents nothing;
 *   - the capture bridge is attached as the only frame source through
 *     title_movie_capture_install; a failed capture install rolls this unit's
 *     own hook back;
 *   - the sink copies at most one verified tight NV12 frame into owned memory;
 *     a present publishes it only for one snapshot, one host thread and one
 *     latched guest renderer context;
 *   - presentation is the real title_frame API on the generated GXP constants,
 *     after the original present returned; no SetFrameBuf, no second writer, no
 *     decoder, no plate, no CPU CSC;
 *   - title_frame/GXM is started once, by the first caller of
 *     title_movie_present_prepare_frame().  In a real boot that caller is
 *     nv::InitializeGraphics in hle/vi.c: the guest reaches it on its main
 *     thread inside its first ctor, before it creates and starts the render
 *     worker, so the worker's first GUI issue only reads an already-ready
 *     backend instead of starting GXM on a non-GPU thread, and no first GUI
 *     frame is sacrificed to get that order.  The same helper stays the GUI
 *     issue sink's frame prepare owner (the readiness guarantee when that early
 *     point did not run) and the movie path inside
 *     tmp_present_after_original() when no GUI issue arrived.  Every caller
 *     goes through the same one-attempt helper under g_tmp_lock; a failed
 *     attempt is never retried, and a boot that reaches none of them never
 *     claims a GPU context;
 *   - the pthread that really ran that one start is recorded once and owns
 *     every later GPU call of this unit (program-pair enable, staging copy,
 *     begin, draw, end).  It is never rebound: a present on another pthread
 *     touches no GPU, follows the existing drop/blocked path with an honest
 *     quiescence claim and retains every acquired owner.  A prepare call from
 *     another thread once the backend is ready is a pure query and still
 *     returns true, which is what lets the render worker ask for readiness;
 *   - the movie staging CDRAM block is decoupled from that frame start: it is
 *     allocated once, on the first frame that really has a verified movie
 *     snapshot, immediately before the first GPU copy, even when the GUI path
 *     already started title_frame.  A GUI-only frame never allocates it.
 *
 * Every acquired owner is retained on a failure.  Nothing is freed, unmapped,
 * re-presented or repaired after the first title_frame failure.
 */
#include "title_movie_present.h"

#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>

#include "../../platform/vita/title_frame.h"
#include "../../platform/vita/title_frame_gxp.h"
#include "../../platform/vita/title_font_atlas.h"
#include "../../platform/vita/title_gui_2d_gxp.h"
#include "../../platform/vita/title_glyph_gxp.h"

#include "aot_memory.h"
#include "rt.h"
#include "title_gui_present.h"
#include "title_movie_capture.h"

/* Reviewed original present anchor (MHGU 1.4.0 main guest addresses).
 * 0xdc05cc BL 0xa6a30c returns to 0xdc05d0 inside scheduler entry 0xdc0524. */
#define TMP_PRESENT_GUEST 0xA6A30Cu
#define TMP_SCHED_ENTRY 0xDC0524u
#define TMP_BL_GUEST 0xDC05CCu
#define TMP_LR_PRESENT 0xDC05D0u

/* Bounded upload memory: at most 960x544 NV12 with a 64-byte row pitch. */
#define TMP_MAX_WIDTH 960u
#define TMP_MAX_HEIGHT 544u
#define TMP_PITCH_ALIGN 64u
#define TMP_MAX_Y_BYTES (TMP_MAX_WIDTH * TMP_MAX_HEIGHT)
#define TMP_MAX_NV12_BYTES (TMP_MAX_Y_BYTES + TMP_MAX_Y_BYTES / 2u)
/* 783360 payload bytes rounded up to one 256 KiB-granular CDRAM block. */
#define TMP_STAGING_BYTES 0xC0000u

static_assert((TMP_LR_PRESENT - TMP_BL_GUEST) == 4u, "BL must return to the reviewed LR");
static_assert((TMP_MAX_WIDTH % TMP_PITCH_ALIGN) == 0u,
              "the widest frame must already have the aligned pitch");
static_assert(TMP_STAGING_BYTES >= TMP_MAX_NV12_BYTES,
              "one staging block must hold 960x544 NV12 with the padded pitch");
static_assert((TMP_STAGING_BYTES & 0x3FFFFu) == 0u,
              "the staging block stays a whole 256 KiB CDRAM granule");

typedef struct TmpPending {
    bool valid;
    bool ambiguous;
    uint32_t callbacks;
    uint32_t width;
    uint32_t height;
    uint32_t y_bytes;
    uint32_t uv_bytes;
    uint32_t slot;
    uint32_t guest_context;
    uint64_t sequence;
    uint64_t generation;
    pthread_t thread;
    float vertex_xyuv[16];
} TmpPending;

static pthread_mutex_t g_tmp_lock = PTHREAD_MUTEX_INITIALIZER;
/* Opaque identity handed to the capture sink: it is the only user pointer this
 * unit ever accepts, so a foreign sink installation is ignored. */
static const int g_tmp_sink_token;
static TmpPending g_tmp_pending;
static bool g_tmp_installed;
static bool g_tmp_present_blocked;
/* One lazy title_frame attempt and one lazy staging attempt, each independent
 * so that the source that arrives first cannot consume the other's one shot.
 * A failed attempt is permanently fail-closed and retains what it acquired.
 * The GUI source shares this title_frame but never the staging CDRAM block:
 * staging is allocated only for a movie frame, and the GUI 2D program pair is
 * enabled once, on the first GUI frame. */
static bool g_tmp_frame_attempted;
static bool g_tmp_frame_ready;
static bool g_tmp_staging_attempted;
static bool g_tmp_gui_enabled;
/* The glyph program pair is enabled once, on the first frame that carries a pending glyph run,
 * by the same thread that draws it.  A refusal is final: the pair is never retried, glyph runs
 * stay skipped at emit time, and neither the 2D quads nor the movie draw of any frame depend on
 * it. */
static bool g_tmp_glyph_attempted;
static bool g_tmp_glyph_enabled;
/* True while a begun frame may still own submitted, not-yet-finished GPU work.
 * Only a successful title_frame_end clears it; it gates every gpu_quiesced=true
 * claim made for a GUI drop. */
static bool g_tmp_gpu_dirty;
/* The pthread that really ran the one title_frame start.  Recorded once and
 * never rebound, and required for every later GPU call of this unit (the guard
 * in tmp_present_after_original).  tmp_prepare_frame_locked() may be called by
 * any thread -- once the backend is ready that call is only a query -- so the
 * role can be taken at the start itself and nowhere else. */
static bool g_tmp_gpu_thread_recorded;
static pthread_t g_tmp_gpu_thread;
static bool g_tmp_context_latched;
static bool g_tmp_gpu_busy;
static uint32_t g_tmp_scene_context;
static float g_tmp_csc[3][4];
static uint8_t *g_tmp_pending_nv12;
static uint8_t *g_tmp_staging;
static SceUID g_tmp_staging_uid = -1;
static uint32_t g_tmp_staging_bytes;
static bool g_tmp_staging_mapped;
static SceGxmTexture g_tmp_y_tex;
static SceGxmTexture g_tmp_uv_tex;
static uint64_t g_tmp_last_sequence;
static uint64_t g_tmp_presented;
static uint32_t g_tmp_sink_refused;
static uint32_t g_tmp_other_lr;
static uint32_t g_tmp_gui_dropped;
static uint32_t g_tmp_gui_movie_frames;
/* Private bounded counter for one refusal class: an original present that runs
 * on a pthread other than the recorded GPU owner.  Guarded by g_tmp_lock like
 * every other counter here and reported on the existing LOG with both pthread
 * identities.  It changes no policy: it neither blocks this unit nor moves the
 * owner, it only makes a refused cross-thread frame visible -- such a frame used
 * to consume its movie snapshot with no log at all when no GUI frame was also
 * pending. */
static uint32_t g_tmp_owner_refused;
static char g_tmp_last_error[192] = "no failure recorded";

static void tmp_lock(void) {
    int rc = pthread_mutex_lock(&g_tmp_lock);
    if (rc != 0) FATAL("title_movie_present: mutex lock failed (%d)\n", rc);
}

static void tmp_unlock(void) {
    int rc = pthread_mutex_unlock(&g_tmp_lock);
    if (rc != 0) FATAL("title_movie_present: mutex unlock failed (%d)\n", rc);
}

/* Install diagnostics.  Written only before a hook exists, never after a
 * successful install; runtime refusals are logged with their real status/rc. */
static bool tmp_failf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_tmp_last_error, sizeof g_tmp_last_error, fmt, ap);
    va_end(ap);
    LOG("[title_movie_present] NOTREADY: %s; nothing of this unit stays hooked\n",
        g_tmp_last_error);
    return false;
}

/* Lazy frame-path failure: the present hook already exists, so this never
 * changes the install diagnostic and never claims the unit is unhooked.  The
 * caller records the single attempt and sets present_blocked. */
static bool tmp_frame_failf(const char *fmt, ...) {
    char detail[192];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(detail, sizeof detail, fmt, ap);
    va_end(ap);
    LOG("[title_movie_present] frame path NOTREADY: %s; lazy attempt 1/1 failed, "
        "presentation is permanently fail-closed and every owner is retained\n",
        detail);
    return false;
}

static bool tmp_pending_drop_locked(void) {
    bool was_valid = g_tmp_pending.valid;
    g_tmp_pending.valid = false;
    g_tmp_pending.ambiguous = false;
    g_tmp_pending.callbacks = 0u;
    return was_valid;
}

/* The exact ARM BL word the reviewed call site must still contain. */
static bool tmp_expected_bl(uint32_t *out) {
    int64_t offset = (int64_t)TMP_PRESENT_GUEST - ((int64_t)TMP_BL_GUEST + 8);
    uint32_t imm24;

    if ((offset & 3) != 0) return false;
    if (offset < -(int64_t)0x02000000 || offset > (int64_t)0x01FFFFFC) return false;
    imm24 = (uint32_t)(((uint64_t)offset >> 2) & 0x00FFFFFFu);
    *out = 0xEB000000u | imm24; /* cond=AL, 1011, imm24 */
    return true;
}

static bool tmp_preflight_anchor(void) {
    uint32_t expected = 0u;
    uint32_t word = 0u;
    uint32_t next = 0u;
    uint32_t container;
    mhgu_aot_result read;

    if (dispatch_lookup(TMP_PRESENT_GUEST) == NULL)
        return tmp_failf("original present wrapper %08x is not a static recompiled function entry",
                         (unsigned)TMP_PRESENT_GUEST);
    if (fnhook_get(TMP_PRESENT_GUEST) != 0u)
        return tmp_failf("original present wrapper %08x already has a hook; refusing to chain",
                         (unsigned)TMP_PRESENT_GUEST);
    if (!tmp_expected_bl(&expected))
        return tmp_failf("the reviewed BL %08x -> %08x has no ARM BL encoding",
                         (unsigned)TMP_BL_GUEST, (unsigned)TMP_PRESENT_GUEST);
    read = mhgu_aot_read(TMP_BL_GUEST, 4u, &word);
    if (read.status != MHGU_AOT_OK || read.bytes_completed != 4u)
        return tmp_failf("guest preimage %08x is unreadable (status %d, %u/4 bytes); "
                         "install only after the original image is mapped R|X",
                         (unsigned)TMP_BL_GUEST, (int)read.status,
                         (unsigned)read.bytes_completed);
    if (word != expected)
        return tmp_failf("guest preimage %08x is %08x, not the reviewed BL to %08x (%08x)",
                         (unsigned)TMP_BL_GUEST, (unsigned)word,
                         (unsigned)TMP_PRESENT_GUEST, (unsigned)expected);
    container = dispatch_function_at(TMP_BL_GUEST, &next);
    if (container != TMP_SCHED_ENTRY || next <= TMP_LR_PRESENT)
        return tmp_failf("call site %08x is inside function %08x (next %08x), not the reviewed "
                         "scheduler %08x before %08x",
                         (unsigned)TMP_BL_GUEST, (unsigned)container, (unsigned)next,
                         (unsigned)TMP_SCHED_ENTRY, (unsigned)TMP_LR_PRESENT);
    return true;
}

static bool tmp_csc_finite(const float csc[3][4]) {
    unsigned int row;
    unsigned int col;

    for (row = 0u; row < 3u; row++)
        for (col = 0u; col < 4u; col++)
            if (!isfinite(csc[row][col])) return false;
    return true;
}

static bool tmp_staging_alloc(void) {
    SceKernelAllocMemBlockOpt opt;
    SceUID uid;
    void *base = NULL;
    int rc;

    if (g_tmp_staging != NULL) return true;
    memset(&opt, 0, sizeof opt);
    opt.size = (SceSize)sizeof opt;
    uid = sceKernelAllocMemBlock("mhgu_title_mv_nv12",
                                 SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                                 (SceSize)TMP_STAGING_BYTES, &opt);
    if (uid < 0)
        return tmp_frame_failf("staging CDRAM alloc (%u bytes) failed rc=0x%08x",
                               (unsigned)TMP_STAGING_BYTES, (unsigned)uid);
    g_tmp_staging_uid = uid;
    g_tmp_staging_bytes = TMP_STAGING_BYTES;
    rc = sceKernelGetMemBlockBase(uid, &base);
    if (rc != 0 || base == NULL)
        return tmp_frame_failf("staging base rc=0x%08x base=%08x; owner uid %d retained for "
                               "process exit",
                               (unsigned)rc, (unsigned)(uintptr_t)base, (int)uid);
    rc = sceGxmMapMemory(base, (SceSize)TMP_STAGING_BYTES,
                         (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                                   SCE_GXM_MEMORY_ATTRIB_WRITE));
    if (rc != 0)
        return tmp_frame_failf("staging sceGxmMapMemory rc=0x%08x; owner uid %d retained for "
                               "process exit",
                               (unsigned)rc, (int)uid);
    g_tmp_staging = (uint8_t *)base;
    g_tmp_staging_mapped = true;
    return true;
}

static bool tmp_title_frame_start(void) {
    TitleFrameConfig config;
    TitleFrameResult result;

    memset(&config, 0, sizeof config);
    config.vertex_program = (const SceGxmProgram *)(const void *)title_frame_v_gxp;
    config.rgba_fragment_program = (const SceGxmProgram *)(const void *)title_frame_f_gxp;
    config.yuv_fragment_program = (const SceGxmProgram *)(const void *)title_frame_yuv_f_gxp;
    /* The original nvn present in this build is the null backend, so the first
     * presented frame is the one-time scanout claim.  After it title_frame
     * refuses any other current front; this unit never becomes a second
     * writer and never calls SetFrameBuf itself. */
    config.claim_scanout = true;
    result = title_frame_init(&config);
    if (result.status != TITLE_FRAME_OK)
        return tmp_frame_failf("title_frame_init status=%d native_error=0x%08x detail=\"%s\"; "
                               "owner retained for process exit",
                               (int)result.status, (unsigned)result.native_error,
                               title_frame_last_error());
    return true;
}

/* One lazy title_frame/GXM start, shared by every caller under g_tmp_lock.
 * It never allocates staging, never begins a frame and never touches scanout:
 * those stay with tmp_present_after_original().  Already-ready is a true no-op;
 * an exhausted attempt or an already blocked unit is false with no retry, so a
 * failed owner is never attempted twice by two different callers.  Running it
 * here is what lets the first GUI issue lease a texture without waiting for a
 * movie present to start GXM.  It is not a native-boot-time start either: the
 * normal first caller is the guest's own nv::InitializeGraphics (hle/vi.c),
 * which runs after this unit's install and before the guest render worker.
 * `source` names the calling path, never a presented frame. */
static bool tmp_prepare_frame_locked(const char *source) {
    if (g_tmp_frame_ready) return true;
    if (g_tmp_frame_attempted || g_tmp_present_blocked) {
        /* One attempt only, never retry title_frame.  Nothing new failed here,
         * so nothing is logged: the real cause was logged once by the failed
         * attempt itself, and the caller owns the rate-limited refusal log (the
         * GUI sink re-asks for every frame it cannot open).  The install-only
         * last_error stays untouched by a runtime path, as documented. */
        g_tmp_present_blocked = true;
        return false;
    }
    g_tmp_frame_attempted = true;
    if (!tmp_title_frame_start()) {
        g_tmp_present_blocked = true;
        return false;
    }
    g_tmp_frame_ready = true;
    if (!g_tmp_gpu_thread_recorded) {
        g_tmp_gpu_thread = pthread_self();
        g_tmp_gpu_thread_recorded = true;
    }
    /* Honest wording: this only claims a started backend.  No frame was begun,
     * drawn or presented here, and no GUI frame has appeared yet. */
    LOG("[title_movie_present] title_frame/GXM started once by the %s caller; every later "
        "GPU call of this unit stays on pthread %lu\n", source,
        (unsigned long)(uintptr_t)g_tmp_gpu_thread);
    return true;
}

bool title_movie_present_prepare_frame(void) {
    bool ready;

    tmp_lock();
    ready = tmp_prepare_frame_locked("prepare_frame (nv::InitializeGraphics or a GUI issue)");
    tmp_unlock();
    return ready;
}

/* Original b5b8f4 submit: the reviewed full-screen quad is written at
 * b5b8a4-b5b8e8 before f_a82760, whose return address is b5b8f4.  Those
 * stores produce four xyuv vertices in exactly this order:
 *   TL (-1,1,0,0), BL (-1,-1,0,1), TR (1,1,1,0), BR (1,-1,1,1).
 * The native compose is gated on this original path; a different quad is
 * refused, never stretched or replaced by a whole-frame/fake screen. */
static const float kTmpReviewedQuad[4][4] = {
    {-1.0f, 1.0f, 0.0f, 0.0f},
    {-1.0f, -1.0f, 0.0f, 1.0f},
    {1.0f, 1.0f, 1.0f, 0.0f},
    {1.0f, -1.0f, 1.0f, 1.0f},
};

static bool tmp_quad_ok(const float xyuv[16]) {
    unsigned int v;
    unsigned int c;

    for (v = 0u; v < 4u; v++)
        for (c = 0u; c < 4u; c++)
            if (fabsf(xyuv[4u * v + c] - kTmpReviewedQuad[v][c]) > 1e-6f) return false;
    return true;
}

static bool tmp_snapshot_ok(const TitleMovieSnapshot *snapshot) {
    uint64_t y_bytes;
    uint64_t uv_bytes;
    unsigned int i;

    if (snapshot == NULL || snapshot->y == NULL || snapshot->uv == NULL) return false;
    if (snapshot->width < 2u || snapshot->height < 2u) return false;
    if (snapshot->width > TMP_MAX_WIDTH || snapshot->height > TMP_MAX_HEIGHT) return false;
    if (((snapshot->width | snapshot->height) & 1u) != 0u) return false;
    if (snapshot->slot > 2u) return false;
    if (snapshot->guest_context == 0u || snapshot->generation == 0u) return false;
    if (snapshot->sequence == 0u) return false;
    y_bytes = (uint64_t)snapshot->width * (uint64_t)snapshot->height;
    uv_bytes = y_bytes / 2u;
    if ((uint64_t)snapshot->y_bytes != y_bytes) return false;
    if ((uint64_t)snapshot->uv_bytes != uv_bytes) return false;
    for (i = 0u; i < 16u; i++)
        if (!isfinite(snapshot->vertex_xyuv[i])) return false;
    if (!tmp_quad_ok(snapshot->vertex_xyuv)) return false;
    return true;
}

/* Runs on the original uMovie draw thread.  The interface only borrows y/uv for
 * this callback, so the verified tight NV12 bytes are copied into the one owned
 * pending buffer.  No guest memory is written and no GPU call is made here. */
static void tmp_sink(void *user, const TitleMovieSnapshot *snapshot) {
    TmpPending *pending = &g_tmp_pending;

    if (user != &g_tmp_sink_token) return;
    tmp_lock();
    if (!g_tmp_installed) {
        tmp_unlock();
        return;
    }
    if (g_tmp_present_blocked) {
        /* Presentation stopped after a title_frame failure: do not keep
         * copying frames that can never be presented. */
        tmp_unlock();
        return;
    }
    if (!tmp_snapshot_ok(snapshot)) {
        g_tmp_sink_refused++;
        if (g_tmp_sink_refused <= 4u || (g_tmp_sink_refused & 255u) == 0u)
            LOG("[title_movie_present] sink refused snapshot #%u (dimensions/slot/lengths/"
                "identity or non-reviewed quad); no pending frame\n",
                (unsigned)g_tmp_sink_refused);
        tmp_unlock();
        return;
    }
    if (snapshot->sequence < g_tmp_last_sequence) {
        /* The capture sequence only moves forward.  An equal sequence is the same
         * original hold frame drawn again: a second draw of it before the next
         * present is still refused by pending->valid below, while after a present
         * consumed the pending frame that same hold frame is what the next present
         * commits. */
        pending->ambiguous = true;
        tmp_unlock();
        return;
    }
    if (g_tmp_context_latched && snapshot->guest_context != g_tmp_scene_context) {
        /* A second guest renderer context would be a second scene writer.  Do
         * not select between them. */
        g_tmp_sink_refused++;
        tmp_unlock();
        LOG("[title_movie_present] sink dropped a snapshot from guest context %08x; the "
            "latched single scene writer is %08x\n",
            (unsigned)snapshot->guest_context, (unsigned)g_tmp_scene_context);
        return;
    }
    if (pending->valid) {
        /* A second verified snapshot before the next original present: which
         * one that present corresponds to is not decidable, so the pending
         * frame is marked ambiguous and will not be published. */
        pending->ambiguous = true;
        tmp_unlock();
        return;
    }
    if (g_tmp_pending_nv12 == NULL) {
        tmp_unlock();
        return;
    }

    memcpy(g_tmp_pending_nv12, snapshot->y, (size_t)snapshot->y_bytes);
    memcpy(g_tmp_pending_nv12 + snapshot->y_bytes, snapshot->uv,
           (size_t)snapshot->uv_bytes);
    pending->valid = true;
    pending->ambiguous = false;
    pending->callbacks = 1u;
    pending->width = snapshot->width;
    pending->height = snapshot->height;
    pending->y_bytes = snapshot->y_bytes;
    pending->uv_bytes = snapshot->uv_bytes;
    pending->slot = snapshot->slot;
    pending->guest_context = snapshot->guest_context;
    pending->sequence = snapshot->sequence;
    pending->generation = snapshot->generation;
    pending->thread = pthread_self();
    memcpy(pending->vertex_xyuv, snapshot->vertex_xyuv, sizeof pending->vertex_xyuv);
    g_tmp_last_sequence = snapshot->sequence;
    tmp_unlock();
}

/* Use bounded inline stores for GPU-mapped memory, including padded rows. */
static inline void tmp_stage_row(uint8_t *dst, const uint8_t *src, uint32_t bytes) {
    while (bytes >= 64u) {
        __builtin_memcpy_inline(dst, src, 64);
        dst += 64; src += 64; bytes -= 64;
    }
    for (uint32_t i=0; i<bytes; ++i) dst[i]=src[i];
}

/* Tight NV12 -> stride rows.  No colour conversion and no scaling. */
static bool tmp_stage_copy_locked(uint32_t width, uint32_t height, uint32_t pitch) {
    uint8_t *y_dst;
    uint8_t *uv_dst;
    const uint8_t *y_src;
    const uint8_t *uv_src;
    uint64_t needed;
    uint32_t row;

    if (g_tmp_pending_nv12 == NULL || g_tmp_staging == NULL || !g_tmp_staging_mapped)
        return false;
    needed = (uint64_t)pitch * height + (uint64_t)pitch * (height / 2u);
    if (needed > (uint64_t)g_tmp_staging_bytes) return false;
    y_src = g_tmp_pending_nv12;
    uv_src = g_tmp_pending_nv12 + (size_t)width * height;
    y_dst = g_tmp_staging;
    uv_dst = g_tmp_staging + (size_t)pitch * height;
    for (row = 0u; row < height; row++)
        tmp_stage_row(y_dst + (size_t)row * pitch, y_src + (size_t)row * width, width);
    for (row = 0u; row < height / 2u; row++)
        tmp_stage_row(uv_dst + (size_t)row * pitch, uv_src + (size_t)row * width, width);
    return true;
}

static bool tmp_sampler(SceGxmTexture *texture, int *out_rc) {
    int rc;

    rc = sceGxmTextureSetMagFilter(texture, SCE_GXM_TEXTURE_FILTER_POINT);
    if (rc != 0) {
        *out_rc = rc;
        return false;
    }
    rc = sceGxmTextureSetUAddrMode(texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
    if (rc != 0) {
        *out_rc = rc;
        return false;
    }
    rc = sceGxmTextureSetVAddrMode(texture, SCE_GXM_TEXTURE_ADDR_CLAMP);
    if (rc != 0) {
        *out_rc = rc;
        return false;
    }
    return true;
}

/* Real LINEAR_STRIDED descriptors on the exact Y and UV bases.  The UV base is
 * base + pitch*height; the UV pitch is the same byte pitch with half width and
 * half height, so its row payload is exactly `width` bytes. */
static bool tmp_textures_locked(uint32_t width, uint32_t height, uint32_t pitch,
                                int *out_rc) {
    const void *y_base = g_tmp_staging;
    const void *uv_base = g_tmp_staging + (size_t)pitch * height;
    int rc;

    *out_rc = 0;
    memset(&g_tmp_y_tex, 0, sizeof g_tmp_y_tex);
    memset(&g_tmp_uv_tex, 0, sizeof g_tmp_uv_tex);
    rc = sceGxmTextureInitLinearStrided(&g_tmp_y_tex, y_base,
                                        SCE_GXM_TEXTURE_FORMAT_U8_R, width, height,
                                        pitch);
    if (rc != 0) {
        *out_rc = rc;
        return false;
    }
    rc = sceGxmTextureInitLinearStrided(&g_tmp_uv_tex, uv_base,
                                        SCE_GXM_TEXTURE_FORMAT_U8U8_GR, width / 2u,
                                        height / 2u, pitch);
    if (rc != 0) {
        *out_rc = rc;
        return false;
    }
    if (!tmp_sampler(&g_tmp_y_tex, out_rc)) return false;
    if (!tmp_sampler(&g_tmp_uv_tex, out_rc)) return false;
    return true;
}

/* The original quad arrives TL, BL, TR, BR with xyuv per vertex.  The backend
 * emits the fixed triangle list 0,1,2, 0,2,3, so emit [0,1,3,2].  Only x/y/u/v
 * were captured: z/w and the per-vertex colour are this adapter's fixed values,
 * and the guest +Y-up positions are negated because GXM's window transform puts
 * clip +y on the panel's bottom row (device-verified, gxm_scene v41). */
static void tmp_build_vertices(const float xyuv[16], TitleFrameVertex out[4]) {
    static const unsigned int order[4] = {0u, 1u, 3u, 2u};
    unsigned int i;

    for (i = 0u; i < 4u; i++) {
        const float *v = xyuv + 4u * order[i];
        out[i].clip[0] = v[0];
        out[i].clip[1] = -v[1];
        out[i].clip[2] = 0.5f;
        out[i].clip[3] = 1.0f;
        out[i].uv[0] = v[2];
        out[i].uv[1] = v[3];
        out[i].color[0] = 1.0f;
        out[i].color[1] = 1.0f;
        out[i].color[2] = 1.0f;
        out[i].color[3] = 1.0f;
    }
}

/* The font-atlas side of this unit's frame-finish contract.  title_font_atlas owns
 * the dynamic atlas generations the original paging blit uploads; a superseded one
 * may only be unmapped/freed after the real sceGxmFinish, which is exactly when
 * title_frame_end returned OK, so this unit passes the same gpu_quiesced it passes
 * to title_gui_present.  It is called outside g_tmp_lock (the atlas has its own
 * lock and the caller must not hold the frame lock over it).  A refusal keeps the
 * block and is reported with the real rc; nothing here retries, evicts or guesses. */
static void tmp_font_atlas_collect(bool gpu_quiesced) {
    TitleFontAtlasResult result = title_font_atlas_collect(gpu_quiesced);

    if (result.status != TITLE_FONT_ATLAS_OK)
        LOG("[title_movie_present] font atlas collect refused status=%d native_error=0x%08x; "
            "the retired generation is retained\n", (int)result.status,
            (unsigned)result.native_error);
}

/* Drop a GUI frame this unit will not draw.  Called outside g_tmp_lock because
 * the GUI module takes the texture-binding mutex itself.  gpu_quiesced is only
 * true when no begun frame's GPU work can still be unfinished. */
static void tmp_gui_drop_after_lock(bool gpu_quiesced, const char *why) {
    g_tmp_gui_dropped++;
    if (g_tmp_gui_dropped <= 4u || (g_tmp_gui_dropped & 63u) == 0u)
        LOG("[title_movie_present] GUI frame not published: %s (drop #%u); "
            "title_gui_present last_error=\"%s\"\n",
            why, (unsigned)g_tmp_gui_dropped, title_gui_present_last_error());
    title_gui_present_drop(gpu_quiesced);
    /* Same finish rule, second table: a superseded font-atlas generation is freed
     * here and nowhere else, and only when this unit can really claim the GPU is
     * quiesced.  With nothing quiesced title_font_atlas_collect frees nothing. */
    tmp_font_atlas_collect(gpu_quiesced);
}

/* Called only after the original present returned, on its thread.  This stays
 * the single display writer: title_frame_begin/end are called here and nowhere
 * else, for both sources.  GUI draws are emitted first, then the optional movie
 * draw, matching the original intra-frame order (0xdbe714 GUI consume before
 * 0xdbe7dc -> 0xdc0524 -> 0xdc05cc present).  The GUI module enforces its own
 * rules: one CPU producer per frame's queue and one bound GPU emitter thread
 * (in the renderer-multi path the queue is produced by the render worker and
 * emitted here, after that worker's own completion event).  The movie frame
 * keeps its existing thread/context rule, and the GPU-owner check below keeps
 * every title_frame call on the pthread that started the backend. */
static void tmp_present_after_original(void) {
    TitleFrameVertex vertices[4];
    float xyuv[16];
    float csc[3][4];
    const char *refusal = NULL;
    bool gui_pending;
    bool movie_pending;
    bool frame_closed = false;
    bool frame_attempt_used = false;
    bool quiesced;
    uint32_t gui_draws = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t pitch = 0u;
    uint32_t context = 0u;
    int rc = 0;
    TitleFrameResult result;

    tmp_lock();
    if (!g_tmp_installed) {
        tmp_unlock();
        return;
    }
    gui_pending = title_gui_present_pending();
    movie_pending = g_tmp_pending.valid;
    if (!movie_pending && !gui_pending) {
        /* A rejected GUI issue can open a CPU frame without queuing a draw.
         * End that frame here so its producer and leases cannot leak into
         * the next queue. Never begin a scene just to close an empty one. */
        quiesced = !g_tmp_gpu_busy && !g_tmp_gpu_dirty;
        tmp_unlock();
        if (quiesced && title_gui_present_retire_empty()) tmp_font_atlas_collect(true);
        return;
    }
    /* GPU owner identity.  The pthread that really started title_frame is the
     * only thread allowed to touch the GPU from here on.  The GUI queue may
     * have been produced on the render worker while this original present runs
     * on the main scheduler thread: that handoff is the intended one and the
     * present thread is the thread that started the backend.  What must never
     * happen is a present on a third pthread, so it draws nothing, claims no
     * fake quiescence and follows the existing drop path: nothing of this frame
     * was begun here, hence !g_tmp_gpu_dirty is the honest claim and every
     * acquired owner stays retained.  The refusal is about THIS frame only: no
     * GPU call happens here, the recorded owner is not moved, the install-time
     * last_error is untouched and no Finish is claimed, so a later present on
     * the owner thread continues exactly as before.  Because that silent movie
     * drop was invisible whenever no GUI frame was pending, this refusal class
     * reports itself below under the already-held g_tmp_lock. */
    if (g_tmp_frame_ready &&
        (!g_tmp_gpu_thread_recorded || !pthread_equal(g_tmp_gpu_thread, pthread_self()))) {
        quiesced = !g_tmp_gpu_dirty;
        g_tmp_owner_refused++;
        if (g_tmp_owner_refused <= 4u || (g_tmp_owner_refused & 63u) == 0u)
            LOG("[title_movie_present] present refused: this thread is not the GPU owner "
                "thread (owner-thread refusal #%u): caller pthread %lu, started-owner pthread "
                "%lu, owner recorded=%u, gpu_dirty=%u; no GPU call, no owner rebinding and no "
                "Finish here, this frame's movie snapshot is consumed and the recorded owner "
                "can still present a later frame\n",
                (unsigned)g_tmp_owner_refused,
                (unsigned long)(uintptr_t)pthread_self(),
                (unsigned long)(uintptr_t)g_tmp_gpu_thread,
                (unsigned)g_tmp_gpu_thread_recorded, (unsigned)g_tmp_gpu_dirty);
        if (movie_pending) tmp_pending_drop_locked();
        tmp_unlock();
        if (gui_pending)
            tmp_gui_drop_after_lock(quiesced, "this present thread is not the GPU owner thread");
        return;
    }
    if (g_tmp_present_blocked || g_tmp_gpu_busy) {
        /* Fail-closed: never begin a frame while blocked or while another
         * frame's GPU work may still be in flight.  Nothing of this frame is
         * drawn; quiescence is only claimed when no begun frame is unfinished. */
        quiesced = !g_tmp_gpu_dirty;
        if (movie_pending) tmp_pending_drop_locked();
        tmp_unlock();
        if (gui_pending) tmp_gui_drop_after_lock(quiesced, "presentation is blocked or busy");
        return;
    }
    if (movie_pending) {
        if (g_tmp_pending.ambiguous || g_tmp_pending.callbacks != 1u)
            refusal = "more than one verified snapshot (or another host thread) since the "
                      "last present";
        else if (!pthread_equal(g_tmp_pending.thread, pthread_self()))
            refusal = "the pending frame was captured on a different host thread than this "
                      "original present";
        else if (g_tmp_context_latched &&
                 g_tmp_pending.guest_context != g_tmp_scene_context)
            refusal = "the pending frame names a different guest renderer context than the "
                      "latched single scene writer";
        if (refusal != NULL) {
            tmp_pending_drop_locked();
            movie_pending = false;
            LOG("[title_movie_present] original present refused the movie frame: %s; "
                "GUI draws, if any, still follow\n", refusal);
            if (!gui_pending) {
                tmp_unlock();
                return;
            }
        }
    }
    /* Lazy owner 1 of 2: title_frame/GXM, needed by either source.  In a real
     * boot nv::InitializeGraphics already started it (hle/vi.c), so this point
     * is the fallback that keeps the promise when that early point did not
     * run; the GUI issue sink asks through the same helper before its first
     * texture lease, and this one carries a movie frame that arrived without
     * any GUI issue.  A boot with neither source never reaches it and never
     * claims GXM. */
    if (!g_tmp_frame_ready) {
        frame_attempt_used = g_tmp_frame_attempted || g_tmp_present_blocked;
        if (!tmp_prepare_frame_locked(movie_pending ? "movie" : "GUI")) {
            if (movie_pending) tmp_pending_drop_locked();
            tmp_unlock();
            if (gui_pending)
                tmp_gui_drop_after_lock(false,
                                        frame_attempt_used ? "lazy title_frame attempt used"
                                                           : "title_frame_init failed");
            return;
        }
    }
    /* Lazy owner 2 of 2: the YUV staging CDRAM block, needed only by a movie
     * frame and therefore decoupled from the frame start above.  It stays a
     * separate one-shot attempt so a GUI frame that initialized title_frame
     * first cannot consume the movie's only allocation, and a GUI-only frame
     * never pays for that CDRAM at all. */
    if (movie_pending && g_tmp_staging == NULL) {
        if (g_tmp_staging_attempted) {
            /* One allocation attempt only: never retry a failed owner. */
            g_tmp_present_blocked = true;
            tmp_pending_drop_locked();
            tmp_unlock();
            if (gui_pending)
                tmp_gui_drop_after_lock(false, "staging allocation attempt used");
            return;
        }
        g_tmp_staging_attempted = true;
        if (!tmp_staging_alloc()) {
            g_tmp_present_blocked = true;
            tmp_pending_drop_locked();
            tmp_unlock();
            LOG("[title_movie_present] movie staging CDRAM allocation refused; neither "
                "movie nor GUI presentation runs\n");
            if (gui_pending) tmp_gui_drop_after_lock(false, "staging allocation failed");
            return;
        }
        LOG("[title_movie_present] movie staging CDRAM owner uid %d, %u bytes (a "
            "GUI-only frame never allocates it)\n",
            (int)g_tmp_staging_uid, (unsigned)g_tmp_staging_bytes);
    }
    if (gui_pending && !g_tmp_gui_enabled) {
        TitleFrameResult enable = title_frame_enable_gui_2d(
            (const SceGxmProgram *)(const void *)title_gui_2d_v_gxp,
            (const SceGxmProgram *)(const void *)title_gui_2d_f_gxp);
        if (enable.status != TITLE_FRAME_OK) {
            /* One attempt only: a refused pair leaves the unit fail-closed and
             * retains whatever title_frame already acquired. */
            g_tmp_present_blocked = true;
            if (movie_pending) tmp_pending_drop_locked();
            tmp_unlock();
            LOG("[title_movie_present] title_frame_enable_gui_2d refused status=%d "
                "native_error=0x%08x detail=\"%s\"; GUI presentation stopped, acquired "
                "owners retained\n",
                (int)enable.status, (unsigned)enable.native_error, title_frame_last_error());
            tmp_gui_drop_after_lock(false, "GUI 2D program pair could not be enabled");
            return;
        }
        g_tmp_gui_enabled = true;
        LOG("[title_movie_present] GUI 2D program pair enabled once on the frame owner "
            "thread\n");
    }
    if (gui_pending && !g_tmp_glyph_enabled && !g_tmp_glyph_attempted) {
        TitleFrameResult enable = title_frame_enable_glyph(
            (const SceGxmProgram *)(const void *)title_glyph_v_gxp,
            (const SceGxmProgram *)(const void *)title_glyph_f_gxp);

        g_tmp_glyph_attempted = true;
        if (enable.status == TITLE_FRAME_OK) {
            g_tmp_glyph_enabled = true;
            title_gui_present_set_glyph_enabled(true);
            LOG("[title_movie_present] glyph program pair enabled once on the frame owner "
                "thread\n");
        } else {
            /* One attempt only, and it stops nothing else: emit skips glyph runs with its own
             * counter, so the 2D queue and the movie draw keep running as before. */
            title_gui_present_set_glyph_enabled(false);
            LOG("[title_movie_present] title_frame_enable_glyph refused status=%d "
                "native_error=0x%08x detail=\"%s\"; glyph runs stay skipped, GUI and movie "
                "drawing unchanged\n", (int)enable.status, (unsigned)enable.native_error,
                title_frame_last_error());
        }
    }

    if (movie_pending) {
        width = g_tmp_pending.width;
        height = g_tmp_pending.height;
        pitch = (width + (TMP_PITCH_ALIGN - 1u)) & ~(TMP_PITCH_ALIGN - 1u);
        context = g_tmp_pending.guest_context;
        memcpy(xyuv, g_tmp_pending.vertex_xyuv, sizeof xyuv);
        memcpy(csc, g_tmp_csc, sizeof csc);
        tmp_pending_drop_locked();
        if (!tmp_stage_copy_locked(width, height, pitch) ||
            !tmp_textures_locked(width, height, pitch, &rc)) {
            /* Only the movie part is lost; an already pending GUI queue may
             * still be drawn in this same frame. */
            movie_pending = false;
            LOG("[title_movie_present] movie frame not published: staging/texture setup "
                "failed (rc=0x%08x, pitch=%u); GUI draws, if any, still follow\n",
                (unsigned)rc, (unsigned)pitch);
        } else if (!g_tmp_context_latched) {
            g_tmp_context_latched = true;
            g_tmp_scene_context = context;
        }
    }
    if (!movie_pending && !gui_pending) {
        tmp_unlock();
        return;
    }
    if (movie_pending && gui_pending) {
        /* Both sources in one original frame is unexpected: record it as
         * evidence, then draw GUI first and the movie frame second. */
        g_tmp_gui_movie_frames++;
        if (g_tmp_gui_movie_frames <= 4u || (g_tmp_gui_movie_frames & 63u) == 0u)
            LOG("[title_movie_present] GUI and a movie snapshot are pending in the same "
                "original frame (#%u, unexpected); drawing GUI first\n",
                (unsigned)g_tmp_gui_movie_frames);
    }
    /* Staging bytes and descriptors stay untouched from here until the backend
     * has finished the GPU (title_frame_end issues Finish before display). */
    g_tmp_gpu_busy = true;
    g_tmp_gpu_dirty = true;
    tmp_unlock();

    result = title_frame_begin();
    if (result.status == TITLE_FRAME_OK && gui_pending) {
        gui_draws = title_gui_present_draw_queued();
        if (title_gui_present_draw_failed()) {
            /* title_frame already closed that scene on the refused GUI draw, so
             * neither the movie draw nor title_frame_end may follow. */
            frame_closed = true;
            LOG("[title_movie_present] GUI draw refused inside the frame: %s; no movie "
                "draw follows\n", title_gui_present_last_error());
        } else if (gui_draws == 0u) {
            LOG("[title_movie_present] GUI queue was pending but issued 0 draws: %s\n",
                title_gui_present_last_error());
        }
    }
    if (!frame_closed && movie_pending && result.status == TITLE_FRAME_OK) {
        tmp_build_vertices(xyuv, vertices);
        result = title_frame_draw_yuv(vertices, &g_tmp_y_tex, &g_tmp_uv_tex, csc,
                                      TITLE_FRAME_BLEND_OPAQUE, NULL);
        if (result.status != TITLE_FRAME_OK) frame_closed = true;
    }
    if (!frame_closed && result.status == TITLE_FRAME_OK) result = title_frame_end();

    tmp_lock();
    g_tmp_gpu_busy = false;
    quiesced = result.status == TITLE_FRAME_OK && !frame_closed;
    if (quiesced) {
        g_tmp_gpu_dirty = false;
        g_tmp_presented++;
        if ((g_tmp_presented & 63u) == 0u)
            LOG("[title_movie_present] %u frame(s) presented through title_frame\n",
                (unsigned)g_tmp_presented);
    } else {
        g_tmp_present_blocked = true;
    }
    tmp_unlock();

    /* Success means the scene really ended and the single present ran; any
     * begin/end/draw refusal keeps the GPU un-quiesced, so the leases are not
     * treated as finished. */
    title_gui_present_frame_done(quiesced);
    tmp_font_atlas_collect(quiesced);
    if (!quiesced) {
        if (frame_closed && result.status == TITLE_FRAME_OK)
            LOG("[title_movie_present] title_frame scene closed by a refused draw; "
                "presentation stopped, staging/descriptors/owner retained\n");
        else
            LOG("[title_movie_present] title_frame refused status=%d native_error=0x%08x "
                "detail=\"%s\"; presentation stopped, staging/descriptors/owner retained\n",
                (int)result.status, (unsigned)result.native_error, title_frame_last_error());
    }
}

static void tmp_present_detour(Cpu *c) {
    uint32_t lr = c->r[14];

    if (lr != TMP_LR_PRESENT) {
        uint32_t seen;
        tmp_lock();
        seen = ++g_tmp_other_lr;
        tmp_unlock();
        if (seen <= 4u || (seen & 1023u) == 0u)
            LOG("[title_movie_present] present wrapper %08x entered with lr=%08x, not the "
                "reviewed %08x; original only, nothing consumed\n",
                (unsigned)TMP_PRESENT_GUEST, (unsigned)lr, (unsigned)TMP_LR_PRESENT);
        fnhook_call_original(c, TMP_PRESENT_GUEST);
        return;
    }
    fnhook_call_original(c, TMP_PRESENT_GUEST);
    tmp_present_after_original();
}

bool title_movie_present_install(const float csc[3][4]) {
    uint32_t detour;

    tmp_lock();
    if (g_tmp_installed) {
        tmp_unlock();
        LOG("[title_movie_present] already installed; csc is a process-lifetime policy and "
            "a second install is refused\n");
        return false;
    }
    tmp_unlock();

    if (csc == NULL) return tmp_failf("csc is NULL; this unit has no default coefficients");
    if (!tmp_csc_finite(csc))
        return tmp_failf("csc contains a non-finite coefficient; the caller policy is "
                         "required as-is");
    if (!tmp_preflight_anchor()) return false;
    if (title_movie_capture_installed())
        return tmp_failf("title_movie_capture is already installed by another consumer; "
                         "refusing to replace its sink");

    if (g_tmp_pending_nv12 == NULL) {
        g_tmp_pending_nv12 = (uint8_t *)malloc((size_t)TMP_MAX_NV12_BYTES);
        if (g_tmp_pending_nv12 == NULL)
            return tmp_failf("pending NV12 host buffer (%u bytes) allocation failed",
                             (unsigned)TMP_MAX_NV12_BYTES);
    }
    /* title_frame/GXM and the staging CDRAM block are deliberately not acquired
     * here: GXM starts once on the first GUI issue (through the frame prepare
     * owner registered below) or on the first verified original present, and the
     * staging block only on a frame that really has a movie snapshot.  A boot
     * with neither therefore never claims GPU context or CDRAM. */
    detour = hle_register("<title_movie_present_present>", tmp_present_detour);
    if (detour == 0u)
        return tmp_failf("hle_register(present detour) failed; no hook installed");
    if (!fnhook_set(TMP_PRESENT_GUEST, detour)) {
        bool clean = fnhook_set(TMP_PRESENT_GUEST, 0u);
        return tmp_failf("fnhook_set(%08x) failed; own hook %s", (unsigned)TMP_PRESENT_GUEST,
                         clean ? "rolled back" : "rollback FAILED and stays set");
    }
    if (!title_movie_capture_install(tmp_sink, (void *)&g_tmp_sink_token)) {
        bool clean = fnhook_set(TMP_PRESENT_GUEST, 0u);
        return tmp_failf("title_movie_capture_install failed; own present hook %s",
                         clean ? "rolled back" : "rollback FAILED and stays set");
    }

    memcpy(g_tmp_csc, csc, sizeof g_tmp_csc);
    tmp_lock();
    g_tmp_installed = true;
    tmp_unlock();
    /* Register this unit as the GUI issue sink's frame prepare owner before any
     * issue can arrive (boot.c installs title_gui_capture after this install),
     * so the first GUI issue starts title_frame/GXM through the same one-shot
     * path instead of being refused at its first texture lease.  It is not a
     * GXM start: nothing runs until an issue does. */
    title_gui_present_set_frame_prepare(title_movie_present_prepare_frame);
    LOG("[title_movie_present] installed: present wrapper %08x with lr %08x, capture sink "
        "attached, GUI frame prepare owner registered; title_frame is lazy on the first "
        "GUI issue or verified movie frame, movie staging only for a movie frame "
        "(<=%ux%u, pitch<=%u)\n",
        (unsigned)TMP_PRESENT_GUEST, (unsigned)TMP_LR_PRESENT, (unsigned)TMP_MAX_WIDTH,
        (unsigned)TMP_MAX_HEIGHT,
        (unsigned)((TMP_MAX_WIDTH + (TMP_PITCH_ALIGN - 1u)) & ~(TMP_PITCH_ALIGN - 1u)));
    return true;
}

bool title_movie_present_installed(void) {
    bool installed;

    tmp_lock();
    installed = g_tmp_installed;
    tmp_unlock();
    return installed;
}

const char *title_movie_present_last_error(void) {
    return g_tmp_last_error;
}
