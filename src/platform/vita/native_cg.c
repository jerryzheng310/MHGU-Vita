/*
 * MHGU Vita production opening-CG player.
 *
 * This file carries the device-accepted v16 AVC probe playback mechanism into
 * the production Native entry.  The original state machine lives in
 * src/platform/vita/avc_probe_main.c; the functions below are copies of that
 * probe-only code with the probe's ABC cases, measurements, content sampling
 * and log batching removed.  The per-function comments name the source line
 * ranges so a future reader can diff the mechanism instead of trusting prose.
 *
 * What is copied unchanged in semantics:
 *   - SceVideodec hardware AVC decoder setup (InitLibrary/Query/DPB/Create)
 *     with SCE_AVCDEC_PIXELFORMAT_RGBA8888 output                 (main.c:3268-3560)
 *   - four caller-owned PHYCONT_NC 2 MiB output slots, each exactly
 *     4096-byte guard + 960x544x4 RGBA + 4096-byte guard, with the
 *     CANARY guard reset/check and one picture per Decode call   (main.c:1768-1828,
 *                                                                 3305-3560)
 *   - four-slot free list + display-order pending queue; only the next
 *     display rank may be presented                             (main.c:1883-2639)
 *   - returned-tag to display-rank mapping over the sorted source PTS table
 *     (the probe's floor(pts_us*9/100) input tag)                (main.c:1919-1960)
 *   - PTS-paced timed presentation through avc_probe_video_present_timed()
 *     anchored at the audio worker's first committed Output submission
 *                                                                 (main.c:759-799,
 *                                                                  2144-2483, 3514-3560)
 *   - decode -> enqueue -> drain-present loop and the bounded DecodeStop
 *     stop drain                                                  (main.c:2646-3111)
 *   - L+R+Start cancellation, checked while waiting and between AUs
 *                                                                 (main.c:698-730)
 *   - normal end = last display rank presented, queue empty, then the audio
 *     worker reaches source end and drains                        (main.c:3772-3969)
 *
 * The reusable leaves are used as published and are not modified:
 *   avc_probe_video_start/present_timed/finish/shutdown, and
 *   avc_probe_audio_start/begin_loop/finish/cancel/shutdown/snapshot.
 *
 * Integration note: avc_probe_video_shutdown() deliberately retains the
 * decoder's scanouts/GXM blocks for process exit and does not call
 * ngx_borrow_end(); the probe entry never had a second GXM consumer.  In this
 * production entry the title-menu pack is the next consumer, so after the
 * presenter shutdown this file releases the provider borrow with
 * ngx_borrow_end().  The provider itself (ngx_start) stays initialized exactly
 * as gxm_menu_show_ui() expects (it accepts MHGU_AOT_ERR_ALREADY).
 *
 * Failure policy: every failure path logs the real reason and returns
 * NATIVE_CG_UNAVAILABLE (or NATIVE_CG_CANCELLED for the user combo).  Nothing
 * here is fatal and no SDK owner is reported released unless it really was.
 */

#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/videodec.h>

#include "avc_probe_audio.h"
#include "avc_probe_video.h"
#include "gxm_menu.h"
#include "movie_store.h"
#include "native_cg.h"
#include "native_gxm.h"

/* aot_main.c's production log sink (declared the same way gxm_menu.c does):
 * one line to the console and to aot.log. */
extern void mhgu_aot_log_line(const char *line);

/* Same two public stub candidates the probe used: this local VitaSDK
 * videodec.h does not declare them, but the v16 device run exercised both.
 * They are taken from the public signatures (see avc_probe_main.c header). */
extern int sceAvcdecDecodeStop(SceAvcdecCtrl *decoder,
                               SceAvcdecArrayPicture *pictures);
extern int sceAvcdecDecodeAvailableSize(SceAvcdecCtrl *decoder);

#define CG_FRAME_WIDTH 960u
#define CG_FRAME_HEIGHT 544u
#define CG_VISIBLE_WIDTH 960u
#define CG_VISIBLE_HEIGHT 540u
#define CG_PIXEL_BYTES 4u
#define CG_FRAME_BYTES \
    (CG_FRAME_WIDTH * CG_FRAME_HEIGHT * CG_PIXEL_BYTES)
#define CG_GUARD_BYTES 4096u
#define CG_OUT_BLOCK_BYTES (2u * 1024u * 1024u)
#define CG_OUT_POOL_SLOTS 4u
#define CG_PREVIEW_QUEUE_SLOTS CG_OUT_POOL_SLOTS
#define CG_SLOT_NONE 0xFFFFFFFFu
#define CG_DPB_ROUND (1024u * 1024u)
#define CG_STOP_BUDGET 8u
#define CG_ES_PADDING 64u
/* This is a production allocation guard, not an SDK limit: the largest AU in
 * the ten deployed native stores is 379810 bytes, and an index claiming an
 * AU beyond this is treated as a corrupt store instead of a giant malloc. */
#define CG_ES_MAX_AU (8u * 1024u * 1024u)

#define CG_CANARY 0x5Au
#define CG_CANARY_WORD 0x5A5A5A5Au
#define CG_PTS_UNKNOWN 0xFFFFFFFFu
#define CG_DTS_UNKNOWN 0xFFFFFFFFu
#define CG_AU_NONE 0xFFFFFFFFu

#define CG_ANCHOR_WAIT_US 250000u
#define CG_ANCHOR_SLICE_US 2000u

static_assert((CG_GUARD_BYTES * 2u + CG_FRAME_BYTES) == CG_OUT_BLOCK_BYTES,
              "one output block must be exactly two guards plus one RGBA frame");
static_assert((CG_FRAME_BYTES % 4u) == 0u,
              "RGBA frame must be 32-bit word addressable");
static_assert(CG_PREVIEW_QUEUE_SLOTS == CG_OUT_POOL_SLOTS,
              "queue and pool sizes are the verified v16 shape");

typedef struct CgBlock {
    SceUID uid;
    void *base;
    uint32_t bytes; /* real size passed to the successful allocation */
    int owned;
} CgBlock;

typedef struct CgSlot {
    CgBlock block;
    uint8_t *payload;
    SceAvcdecPicture pic;
} CgSlot;

typedef enum CgPicKind {
    CG_PIC_NORMAL = 0,
    CG_PIC_STOP = 1
} CgPicKind;

/* v16 preview display-order queue entry (main.c:231-245).  Only small metadata
 * is copied; the RGBA bytes stay in the owned pool slot until the timed present
 * returned and the slot is freed again. */
typedef struct CgPending {
    SceAvcdecPicture pic;
    uint32_t valid;
    uint32_t slot_index;
    uint32_t au_index;
    uint32_t display_rank;
    uint32_t tag_upper;
    uint32_t tag_lower;
    CgPicKind kind;
    uint64_t source_pts_us;
} CgPending;

/* Source timeline built once from clip.idx (main.c:1336-1432).  tags[] and
 * pts[] stay in decode order because that is the AU feed order; pts_sorted[]
 * is the display-order timeline used for ranks and pacing. */
typedef struct CgTimeline {
    uint32_t count;
    uint64_t *tags;
    uint64_t *pts;
    uint64_t *pts_sorted;
    uint64_t clip_duration_us;
    uint8_t *es_buf;
    uint32_t es_cap;
} CgTimeline;

typedef struct CgPlayer {
    int gxm_attempted;
    int audio_attempted;
    int audio_ok;
    int library_owned;
    int decoder_created;
    CgBlock dpb;
    CgSlot slots[CG_OUT_POOL_SLOTS];
    SceAvcdecCtrl ctrl;
    SceAvcdecPicture *pics[1];
    SceAvcdecArrayPicture array;
    CgPending pending[CG_PREVIEW_QUEUE_SLOTS];
    uint32_t pending_count;
    uint32_t free_mask;
    uint32_t inflight_slot;
    uint32_t next_rank;
    uint32_t decoded_outputs; /* real decoded arrivals enqueued */
    uint32_t presented;       /* real timed presents in display order */
    uint32_t dropped_dupes;   /* v224: frames whose timeline rank was already presented */
    int cancel;
    int error;
    /* Absolute clock: origin is the audio submission-wall anchor when
     * available, else the same monotonic wall clock.  nominal_us accumulates
     * the source interval of the rank just presented. */
    uint64_t origin_us;
    uint64_t nominal_us;
    uint64_t last_interval_us;
    uint64_t audio_anchor_us;
    int origin_anchor;
    int audio_anchor_valid;
    int presented_any;
    CgTimeline tl;
} CgPlayer;

static void cg_log(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    size_t n;

    va_start(ap, fmt);
    (void)sceClibVsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    buf[sizeof buf - 1] = '\0';
    for (n = 0u; n < sizeof buf && buf[n] != '\0'; n++) {
    }
    if (n + 1u < sizeof buf && buf[n] != '\n') {
        buf[n] = '\n';
        buf[n + 1u] = '\0';
    }
    /* The one production log bridge: aot_main.c's mhgu_aot_log_line() prints
     * the line and appends it to aot.log.  Same hook gxm_menu/gxm_scene use. */
    mhgu_aot_log_line(buf);
}

/* The two reusable leaves want complete newline-terminated lines.  Their
 * normal progress lines stay on the console only; a line that names a real
 * failure/cancel is also routed to aot.log so the device record survives a
 * missing console.  This keeps the probe's per-frame statistics out of the
 * production log. */
static int cg_line_is_failure(const char *line)
{
    static const char *const tokens[] = {
        "error", "fail", "refused", "unavailable", "cancel",
        "shutdown", "broken", "mismatch", "overflow", "exhausted"
    };
    uint32_t i;

    for (i = 0u; i < sizeof tokens / sizeof tokens[0]; i++) {
        if (strstr(line, tokens[i]) != NULL) {
            return 1;
        }
    }
    return 0;
}

static void cg_component_log(const char *line)
{
    if (line == NULL) {
        return;
    }
    if (cg_line_is_failure(line)) {
        mhgu_aot_log_line(line);
    } else {
        (void)sceClibPrintf("%s", line);
    }
}

/* One real sceCtrlPeekBufferPositive through gxm_menu.c.  The v16 probe
 * cancelled on START; this production entry uses the requested L+R+Start
 * combination (gxm_menu_combo_held() returns false, never true, on a failed
 * peek). */
static int cg_cancel_poll(void *ctx)
{
    (void)ctx;
    return gxm_menu_combo_held() ? 1 : 0;
}

static uint64_t cg_now_us(void)
{
    return (uint64_t)sceKernelGetSystemTimeWide();
}

static int cg_u64_compare(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a;
    uint64_t y = *(const uint64_t *)b;

    if (x < y) {
        return -1;
    }
    if (x > y) {
        return 1;
    }
    return 0;
}

/* -------------------------------------------------------------------------
 * Memory-block helpers, copied from main.c:1177-1240 (block_release/alloc).
 * The probe logged every alloc/base/free; here only failures are logged.
 * ---------------------------------------------------------------------- */

static int cg_block_release(CgBlock *block, const char *tag)
{
    int rc;

    if (block == NULL || !block->owned) {
        return 0;
    }
    rc = sceKernelFreeMemBlock(block->uid);
    if (rc != 0) {
        cg_log("[native-cg] mem free tag=%s uid=%d rc=0x%08X retained_owner=1\n",
               tag, (int)block->uid, (unsigned int)rc);
        return rc;
    }
    block->owned = 0;
    block->base = NULL;
    return 0;
}

static int cg_block_alloc(CgBlock *block, const char *name,
                          SceKernelMemBlockType type, uint32_t size,
                          const char *tag)
{
    SceUID uid;
    int rc;

    if (block == NULL) {
        return -1;
    }
    block->uid = -1;
    block->base = NULL;
    block->bytes = 0u;
    block->owned = 0;

    uid = sceKernelAllocMemBlock(name, type, (SceSize)size, NULL);
    if (uid >= 0) {
        block->uid = uid;
        block->bytes = size;
        block->owned = 1;
    }
    if (uid < 0) {
        cg_log("[native-cg] mem alloc tag=%s name=%s type=0x%08X size=%u rc=0x%08X\n",
               tag, name, (unsigned int)type, (unsigned int)size,
               (unsigned int)uid);
        return (int)uid;
    }

    rc = sceKernelGetMemBlockBase(uid, &block->base);
    if (rc != 0 || block->base == NULL) {
        cg_log("[native-cg] mem base tag=%s uid=%d rc=0x%08X base_null=%d "
               "owned_retained=1\n",
               tag, (int)uid, (unsigned int)rc,
               block->base == NULL ? 1 : 0);
        if (rc != 0) {
            return rc;
        }
        return -1; /* local null-base failure, not an invented SDK error */
    }
    return 0;
}

/* -------------------------------------------------------------------------
 * Output slot preparation and guard check, copied from main.c:1768-1828.
 * ---------------------------------------------------------------------- */

static int cg_slot_prepare(CgSlot *slot)
{
    if (slot == NULL || slot->block.base == NULL || slot->payload == NULL) {
        return 0;
    }
    memset(slot->block.base, CG_CANARY, CG_GUARD_BYTES);
    memset(slot->payload + CG_FRAME_BYTES, CG_CANARY, CG_GUARD_BYTES);

    memset(&slot->pic, 0, sizeof slot->pic);
    slot->pic.size = (uint32_t)sizeof(SceAvcdecPicture);
    slot->pic.frame.pixelType = (uint32_t)SCE_AVCDEC_PIXELFORMAT_RGBA8888;
    slot->pic.frame.framePitch = CG_FRAME_WIDTH;
    slot->pic.frame.frameWidth = CG_FRAME_WIDTH;
    slot->pic.frame.frameHeight = CG_FRAME_HEIGHT;
    slot->pic.frame.pPicture[0] = slot->payload;
    slot->pic.frame.pPicture[1] = NULL;
    return 1;
}

static int cg_slot_guard_ok(const CgSlot *slot, uint32_t *region,
                            uint32_t *offset)
{
    const volatile uint32_t *pre;
    const volatile uint32_t *post;
    uint32_t i;

    if (slot == NULL || slot->block.base == NULL || slot->payload == NULL) {
        return 0;
    }
    pre = (const volatile uint32_t *)(const void *)slot->block.base;
    post = (const volatile uint32_t *)(const void *)
        (slot->payload + CG_FRAME_BYTES);

    for (i = 0u; i < CG_GUARD_BYTES / 4u; i++) {
        if (pre[i] != CG_CANARY_WORD) {
            if (region != NULL) {
                *region = 0u;
            }
            if (offset != NULL) {
                *offset = i * 4u;
            }
            return 0;
        }
    }
    for (i = 0u; i < CG_GUARD_BYTES / 4u; i++) {
        if (post[i] != CG_CANARY_WORD) {
            if (region != NULL) {
                *region = 1u;
            }
            if (offset != NULL) {
                *offset = i * 4u;
            }
            return 0;
        }
    }
    return 1;
}

/* -------------------------------------------------------------------------
 * Timeline construction, copied from main.c:1336-1432 (expected_build) with
 * the fixed PROBE_AU_MAX table replaced by the store's own video_count.  The
 * explicit input tag floor(pts_us*9/100) and the probe-specific note are kept:
 * the decoder echoed that exact tag on the v16 hardware run.
 * ---------------------------------------------------------------------- */

static void cg_timeline_free(CgTimeline *tl)
{
    if (tl == NULL) {
        return;
    }
    free(tl->tags);
    free(tl->pts);
    free(tl->pts_sorted);
    free(tl->es_buf);
    memset(tl, 0, sizeof *tl);
}

static int cg_timeline_build(CgTimeline *tl, MovieStore *store,
                             const MovieStoreInfo *info)
{
    uint32_t i;
    uint64_t max_au = 0u;

    if (tl == NULL || store == NULL || info == NULL) {
        return 0;
    }
    if ((info->flags & MOVIE_STORE_HAS_VIDEO) == 0u ||
        (info->flags & MOVIE_STORE_HAS_AUDIO) == 0u ||
        info->video_count == 0u || info->audio_count == 0u) {
        cg_log("[native-cg] source-refused reason=missing_track flags=0x%X "
               "video_count=%u audio_count=%u\n",
               (unsigned int)info->flags,
               (unsigned int)info->video_count,
               (unsigned int)info->audio_count);
        return 0;
    }
    if (info->width != CG_VISIBLE_WIDTH || info->height != CG_VISIBLE_HEIGHT) {
        cg_log("[native-cg] source-refused reason=geometry width=%u height=%u "
               "expected=%ux%u\n",
               (unsigned int)info->width, (unsigned int)info->height,
               (unsigned int)CG_VISIBLE_WIDTH,
               (unsigned int)CG_VISIBLE_HEIGHT);
        return 0;
    }
    if (info->audio_rate != AVC_PROBE_AUDIO_SAMPLE_RATE ||
        info->audio_channels != AVC_PROBE_AUDIO_CHANNELS) {
        cg_log("[native-cg] source-refused reason=audio_params rate=%u "
               "channels=%u expected=%u/%u\n",
               (unsigned int)info->audio_rate,
               (unsigned int)info->audio_channels,
               (unsigned int)AVC_PROBE_AUDIO_SAMPLE_RATE,
               (unsigned int)AVC_PROBE_AUDIO_CHANNELS);
        return 0;
    }
    if (info->clip_duration_us <= 0) {
        cg_log("[native-cg] source-refused reason=clip_duration duration=%lld\n",
               (long long)info->clip_duration_us);
        return 0;
    }

    tl->count = info->video_count;
    tl->clip_duration_us = (uint64_t)info->clip_duration_us;
    tl->tags = (uint64_t *)calloc((size_t)tl->count, sizeof(uint64_t));
    tl->pts = (uint64_t *)calloc((size_t)tl->count, sizeof(uint64_t));
    tl->pts_sorted = (uint64_t *)calloc((size_t)tl->count, sizeof(uint64_t));
    if (tl->tags == NULL || tl->pts == NULL || tl->pts_sorted == NULL) {
        cg_log("[native-cg] timeline-alloc-failed count=%u\n",
               (unsigned int)tl->count);
        return 0;
    }

    for (i = 0u; i < tl->count; i++) {
        MovieStorePacket pkt;
        MovieStoreStatus status;
        MovieStoreResult result;
        uint64_t us;

        memset(&pkt, 0, sizeof pkt);
        memset(&status, 0, sizeof status);
        result = movie_store_get_packet(store, MOVIE_STORE_TRACK_VIDEO, i,
                                        &pkt, &status);
        if (result != MOVIE_STORE_OK) {
            cg_log("[native-cg] timeline get_packet index=%u result=%d "
                   "native=0x%08X\n",
                   (unsigned int)i, (int)result,
                   (unsigned int)status.native_error);
            return 0;
        }
        if (pkt.pts_us < 0) {
            cg_log("[native-cg] timeline negative-pts index=%u\n",
                   (unsigned int)i);
            return 0;
        }
        us = (uint64_t)pkt.pts_us;
        if (us > (uint64_t)INT64_MAX / 9u) {
            cg_log("[native-cg] timeline pts-overflow index=%u\n",
                   (unsigned int)i);
            return 0;
        }
        if (pkt.size == 0u || pkt.size > (uint64_t)CG_ES_MAX_AU) {
            cg_log("[native-cg] timeline au-size-refused index=%u size=%llu "
                   "max=%u\n",
                   (unsigned int)i, (unsigned long long)pkt.size,
                   (unsigned int)CG_ES_MAX_AU);
            return 0;
        }
        if (pkt.size > max_au) {
            max_au = pkt.size;
        }
        tl->tags[i] = (us * 9u) / 100u; /* v16 input tag, echoed by the decoder */
        tl->pts[i] = us;
    }

    for (i = 0u; i < tl->count; i++) {
        tl->pts_sorted[i] = tl->pts[i];
    }
    qsort(tl->pts_sorted, (size_t)tl->count, sizeof(uint64_t),
          cg_u64_compare);

    if (max_au == 0u || max_au > (uint64_t)UINT32_MAX - CG_ES_PADDING) {
        cg_log("[native-cg] timeline es-cap-overflow max_au=%llu\n",
               (unsigned long long)max_au);
        return 0;
    }
    tl->es_cap = (uint32_t)max_au + CG_ES_PADDING;
    tl->es_buf = (uint8_t *)malloc((size_t)tl->es_cap);
    if (tl->es_buf == NULL) {
        cg_log("[native-cg] es-buffer-alloc-failed bytes=%u\n",
               (unsigned int)tl->es_cap);
        return 0;
    }
    return 1;
}

/* -------------------------------------------------------------------------
 * Display-order pool/queue helpers, copied from main.c:1883-1960 and
 * 2484-2639.  The probe's 64-byte content sample is deliberately not copied:
 * it was a v15 observation, not part of the accepted video/audio pipeline.
 * ---------------------------------------------------------------------- */

static int cg_pool_take(CgPlayer *p)
{
    uint32_t i;

    for (i = 0u; i < CG_OUT_POOL_SLOTS; i++) {
        if ((p->free_mask & (1u << i)) != 0u) {
            p->free_mask &= ~(1u << i);
            return (int)i;
        }
    }
    return -1;
}

static void cg_pool_put(CgPlayer *p, uint32_t slot_index)
{
    if (slot_index < CG_OUT_POOL_SLOTS) {
        p->free_mask |= 1u << slot_index;
    }
}

static CgPending *cg_pending_by_rank(CgPlayer *p, uint32_t rank)
{
    uint32_t i;

    for (i = 0u; i < CG_PREVIEW_QUEUE_SLOTS; i++) {
        if (p->pending[i].valid && p->pending[i].display_rank == rank) {
            return &p->pending[i];
        }
    }
    return NULL;
}

/* Map one real returned tag onto exactly one display rank of the sorted source
 * timeline.  Unknown, twice-named, or non-unique-PTS tags are refused; no rank
 * and no PTS is guessed. */
static int cg_tag_display_rank(const CgTimeline *tl, uint32_t upper,
                               uint32_t lower, uint32_t *rank_out,
                               uint64_t *pts_out)
{
    uint64_t tag;
    uint32_t i;
    uint32_t match = tl->count;
    uint32_t rank = 0u;

    if (tl->count == 0u || rank_out == NULL || pts_out == NULL) {
        return 0;
    }
    if (upper == CG_PTS_UNKNOWN && lower == CG_PTS_UNKNOWN) {
        return 0;
    }
    tag = ((uint64_t)upper << 32) | (uint64_t)lower;
    for (i = 0u; i < tl->count; i++) {
        if (tl->tags[i] == tag) {
            if (match != tl->count) {
                return 0; /* the table names this tag twice: ambiguous */
            }
            match = i;
        }
    }
    if (match == tl->count) {
        return 0; /* returned tag is not in the expected source table */
    }
    for (i = 0u; i < tl->count; i++) {
        if (tl->pts[i] < tl->pts[match]) {
            rank++;
        } else if (i != match && tl->pts[i] == tl->pts[match]) {
            return 0; /* equal source PTS: this rank is not unique */
        }
    }
    if (rank >= tl->count || tl->pts_sorted[rank] != tl->pts[match]) {
        return 0;
    }
    *rank_out = rank;
    *pts_out = tl->pts[match];
    return 1;
}

static int cg_enqueue(CgPlayer *p, uint32_t slot_index, CgPicKind kind,
                      uint32_t au_index, uint32_t tag_upper,
                      uint32_t tag_lower);
static int cg_present_entry(CgPlayer *p, uint32_t entry_index);
static int cg_present_ready(CgPlayer *p);

/* Preview branch of main.c:1967-2143: pointer, guard and metadata checks plus
 * enqueue.  The full-frame sentinel scan and all per-frame probe lines are not
 * copied. */
static int cg_process_picture(CgPlayer *p, uint32_t slot_index,
                              CgPicKind kind, uint32_t au_index)
{
    CgSlot *slot;
    uint32_t region = 0u;
    uint32_t offset = 0u;

    if (slot_index >= CG_OUT_POOL_SLOTS) {
        return -1;
    }
    slot = &p->slots[slot_index];

    if (slot->pic.frame.pPicture[0] != (void *)slot->payload ||
        slot->pic.frame.pPicture[1] != NULL) {
        p->error = 1;
        cg_log("[native-cg] output pointer-rewrite slot=%u p0=0x%08X "
               "expected=0x%08X\n",
               (unsigned int)slot_index,
               (unsigned int)(uintptr_t)slot->pic.frame.pPicture[0],
               (unsigned int)(uintptr_t)slot->payload);
        return -1;
    }
    if (!cg_slot_guard_ok(slot, &region, &offset)) {
        p->error = 1;
        cg_log("[native-cg] output guard-broken slot=%u region=%u offset=%u\n",
               (unsigned int)slot_index, (unsigned int)region,
               (unsigned int)offset);
        return -1;
    }
    if (slot->pic.size != (uint32_t)sizeof(SceAvcdecPicture) ||
        slot->pic.frame.pixelType !=
            (uint32_t)SCE_AVCDEC_PIXELFORMAT_RGBA8888 ||
        slot->pic.frame.framePitch != CG_FRAME_WIDTH ||
        slot->pic.frame.frameWidth != CG_FRAME_WIDTH ||
        slot->pic.frame.frameHeight != CG_FRAME_HEIGHT) {
        p->error = 1;
        cg_log("[native-cg] output meta-mismatch slot=%u size=%u pix=0x%X "
               "pitch=%u frame=%ux%u\n",
               (unsigned int)slot_index,
               (unsigned int)slot->pic.size,
               (unsigned int)slot->pic.frame.pixelType,
               (unsigned int)slot->pic.frame.framePitch,
               (unsigned int)slot->pic.frame.frameWidth,
               (unsigned int)slot->pic.frame.frameHeight);
        return -1;
    }
    return cg_enqueue(p, slot_index, kind, au_index,
                      slot->pic.info.pts.upper, slot->pic.info.pts.lower);
}

/* Source-PTS interval for one display rank, copied from main.c:759-799.  The
 * returned tag "known" check is a probe diagnostic only and is dropped; the
 * interval is next_sorted_pts - current_sorted_pts, or the clip-duration tail
 * for the last rank. */
static uint64_t cg_frame_interval(const CgTimeline *tl, uint32_t ordinal,
                                  uint64_t *pts_out)
{
    uint64_t cur;
    uint64_t next;

    if (tl->count == 0u) {
        *pts_out = 0u;
        return 0u;
    }
    if (ordinal >= tl->count) {
        ordinal = tl->count - 1u;
    }
    cur = tl->pts_sorted[ordinal];
    *pts_out = cur;
    next = ordinal + 1u < tl->count
               ? tl->pts_sorted[ordinal + 1u]
               : tl->clip_duration_us;
    if (next <= cur) {
        return 0u;
    }
    return next - cur;
}

/* Body of main.c:2144-2483 with the probe's timing/CONTENT/QUEUE log records
 * removed.  The rank order, slot lifetime, GPU-finish-before-slot-return and
 * PTS target computation are unchanged. */
static int cg_present_entry(CgPlayer *p, uint32_t entry_index)
{
    CgPending *entry;
    CgSlot *slot;
    uint64_t frame_pts = 0u;
    uint64_t source_interval_us;
    uint64_t target_us;
    int meta_mismatch;
    int vrc;

    if (entry_index >= CG_PREVIEW_QUEUE_SLOTS) {
        return -1;
    }
    entry = &p->pending[entry_index];
    if (!entry->valid || entry->slot_index >= CG_OUT_POOL_SLOTS) {
        return -1;
    }
    slot = &p->slots[entry->slot_index];

    if (entry->display_rank != p->next_rank) {
        p->error = 1;
        cg_log("[native-cg] queue rank-out-of-step display_rank=%u "
               "next_display_rank=%u no_present=1\n",
               (unsigned int)entry->display_rank,
               (unsigned int)p->next_rank);
        return -1;
    }
    if (slot->pic.frame.pPicture[0] != (void *)slot->payload ||
        slot->pic.frame.pPicture[1] != NULL ||
        entry->pic.frame.pPicture[0] != (void *)slot->payload) {
        p->error = 1;
        cg_log("[native-cg] queue slot-rewrite display_rank=%u pool_slot=%u "
               "no_present=1\n",
               (unsigned int)entry->display_rank,
               (unsigned int)entry->slot_index);
        return -1;
    }
    if (!cg_slot_guard_ok(slot, NULL, NULL)) {
        p->error = 1;
        cg_log("[native-cg] queue slot-guard display_rank=%u pool_slot=%u "
               "no_present=1\n",
               (unsigned int)entry->display_rank,
               (unsigned int)entry->slot_index);
        return -1;
    }
    meta_mismatch = entry->pic.size != (uint32_t)sizeof(SceAvcdecPicture) ||
                    entry->pic.frame.pixelType !=
                        (uint32_t)SCE_AVCDEC_PIXELFORMAT_RGBA8888 ||
                    entry->pic.frame.framePitch != CG_FRAME_WIDTH ||
                    entry->pic.frame.frameWidth != CG_FRAME_WIDTH ||
                    entry->pic.frame.frameHeight != CG_FRAME_HEIGHT;
    if (meta_mismatch) {
        p->error = 1;
        cg_log("[native-cg] queue meta-mismatch display_rank=%u "
               "no_present=1\n",
               (unsigned int)entry->display_rank);
        return -1;
    }
    if (p->cancel) {
        return 0;
    }

    source_interval_us = cg_frame_interval(&p->tl, entry->display_rank,
                                            &frame_pts);
    if (frame_pts != entry->source_pts_us) {
        p->error = 1;
        cg_log("[native-cg] queue rank-pts-mismatch display_rank=%u "
               "rank_pts_us=%llu queued_pts_us=%llu no_present=1\n",
               (unsigned int)entry->display_rank,
               (unsigned long long)frame_pts,
               (unsigned long long)entry->source_pts_us);
        return -1;
    }
    if (p->presented_any &&
        p->nominal_us > UINT64_MAX - p->last_interval_us) {
        p->error = 1;
        cg_log("[native-cg] timeline-overflow frame=%u\n",
               (unsigned int)entry->display_rank);
        return -1;
    }
    if (p->presented_any) {
        p->nominal_us += p->last_interval_us;
    }
    p->last_interval_us = source_interval_us;
    if (p->origin_us > UINT64_MAX - p->nominal_us) {
        p->error = 1;
        cg_log("[native-cg] timeline-overflow origin_us=%llu nominal_us=%llu\n",
               (unsigned long long)p->origin_us,
               (unsigned long long)p->nominal_us);
        return -1;
    }
    target_us = p->origin_us + p->nominal_us;

    vrc = avc_probe_video_present_timed(slot->payload, CG_FRAME_BYTES,
                                        frame_pts, target_us,
                                        cg_cancel_poll, NULL);
    if (vrc == AVC_PROBE_VIDEO_CANCELLED) {
        /* Nothing was published for this frame; the entry and its slot stay
         * owned and cleanup cancels the pending list. */
        p->cancel = 1;
        return 0;
    }
    if (vrc != AVC_PROBE_VIDEO_OK) {
        p->error = 1;
        cg_log("[native-cg] present-error frame=%u rc=%d last_sdk_rc=0x%08X "
               "retained=1\n",
               (unsigned int)entry->display_rank, vrc,
               (unsigned int)avc_probe_video_last_rc());
        (void)avc_probe_video_finish();
        return -1;
    }
    p->presented_any = 1;
    p->next_rank = entry->display_rank + 1u;
    p->presented++;
    /* The timed present returned OK: the GPU already finished reading this
     * exact payload, so only now does the physical slot return to the free
     * list and the queue entry disappear. */
    entry->valid = 0u;
    p->pending_count--;
    cg_pool_put(p, entry->slot_index);
    return 0;
}

/* Arrival side of main.c:2484-2605; the 64-byte content sample is omitted. */
static int cg_enqueue(CgPlayer *p, uint32_t slot_index, CgPicKind kind,
                      uint32_t au_index, uint32_t tag_upper,
                      uint32_t tag_lower)
{
    CgPending *entry = NULL;
    uint32_t i;
    uint32_t display_rank = 0u;
    uint64_t source_pts_us = 0u;

    if (slot_index >= CG_OUT_POOL_SLOTS ||
        slot_index != p->inflight_slot) {
        p->error = 1;
        cg_log("[native-cg] queue slot-unexpected slot=%u inflight=%u\n",
               (unsigned int)slot_index,
               (unsigned int)p->inflight_slot);
        return -1;
    }
    if (!cg_tag_display_rank(&p->tl, tag_upper, tag_lower, &display_rank,
                             &source_pts_us)) {
        p->error = 1;
        cg_log("[native-cg] queue tag-unmapped kind=%s au=%u pool_slot=%u "
               "tag=%08X:%08X no_guess_pts=1\n",
               kind == CG_PIC_STOP ? "stop" : "normal",
               (unsigned int)au_index, (unsigned int)slot_index,
               (unsigned int)tag_upper, (unsigned int)tag_lower);
        return -1;
    }
    /* v224: a rank BELOW next_rank means this AU's timeline tag maps to a display rank
     * that was already presented -- movie00's timeline carries duplicate ranks (two AUs
     * at the same PTS), which v16's movie05 never exercised.  The honest handling is to
     * DROP the duplicate frame and continue, not to fail the whole opening: a duplicate
     * is not a contradiction of the display order, it is the same order twice.  A rank
     * that collides with a PENDING entry is still a real conflict and stays fatal. */
    if (display_rank < p->next_rank) {
        p->dropped_dupes++;
        cg_log("[native-cg] queue duplicate-rank au=%u pool_slot=%u "
               "display_rank=%u next_display_rank=%u dropped=%u\n",
               (unsigned int)au_index, (unsigned int)slot_index,
               (unsigned int)display_rank,
               (unsigned int)p->next_rank,
               (unsigned int)p->dropped_dupes);
        /* Release the physical slot exactly the way the no-picture path does: the
         * frame is dropped before it was ever queued, so nothing else owns it. */
        cg_pool_put(p, slot_index);
        p->inflight_slot = CG_SLOT_NONE;
        return cg_present_ready(p);
    }
    if (cg_pending_by_rank(p, display_rank) != NULL) {
        p->error = 1;
        cg_log("[native-cg] queue rank-conflict au=%u pool_slot=%u "
               "display_rank=%u next_display_rank=%u pending=%u\n",
               (unsigned int)au_index, (unsigned int)slot_index,
               (unsigned int)display_rank,
               (unsigned int)p->next_rank,
               (unsigned int)p->pending_count);
        return -1;
    }
    for (i = 0u; i < CG_PREVIEW_QUEUE_SLOTS; i++) {
        if (!p->pending[i].valid) {
            entry = &p->pending[i];
            break;
        }
    }
    if (entry == NULL) {
        p->error = 1;
        cg_log("[native-cg] queue-full au=%u pool_slot=%u display_rank=%u "
               "pending=%u no_overwrite=1\n",
               (unsigned int)au_index, (unsigned int)slot_index,
               (unsigned int)display_rank,
               (unsigned int)p->pending_count);
        return -1;
    }

    entry->pic = p->slots[slot_index].pic;
    entry->valid = 1u;
    entry->slot_index = slot_index;
    entry->au_index = au_index;
    entry->display_rank = display_rank;
    entry->tag_upper = tag_upper;
    entry->tag_lower = tag_lower;
    entry->source_pts_us = source_pts_us;
    entry->kind = kind;
    p->decoded_outputs++;
    p->pending_count++;
    p->inflight_slot = CG_SLOT_NONE;
    return cg_present_ready(p);
}

/* main.c:2606-2639: drain every queued frame whose display rank is exactly
 * next_rank.  One decode round may present more than one real frame. */
static int cg_present_ready(CgPlayer *p)
{
    while (p->pending_count > 0u && !p->cancel && !p->error) {
        CgPending *entry = cg_pending_by_rank(p, p->next_rank);
        uint32_t index;
        int rc;

        if (entry == NULL) {
            break; /* the next display rank has not been decoded yet */
        }
        index = (uint32_t)(entry - p->pending);
        rc = cg_present_entry(p, index);
        if (rc != 0) {
            return rc;
        }
        if (p->cancel || p->error) {
            break;
        }
        if (p->pending[index].valid &&
            p->pending[index].display_rank == p->next_rank) {
            p->error = 1;
            cg_log("[native-cg] queue no-progress display_rank=%u "
                   "next_display_rank=%u pending=%u\n",
                   (unsigned int)p->pending[index].display_rank,
                   (unsigned int)p->next_rank,
                   (unsigned int)p->pending_count);
            return -1;
        }
    }
    return 0;
}

/* -------------------------------------------------------------------------
 * Decode call, copied from the preview branch of main.c:2646-2853.
 * ---------------------------------------------------------------------- */

static int cg_decode_available(CgPlayer *p)
{
    if (p->cancel || p->error) {
        return -1;
    }
    return sceAvcdecDecodeAvailableSize(&p->ctrl);
}

static int cg_decode_call(CgPlayer *p, const SceAvcdecAu *au, CgPicKind kind,
                          uint32_t au_index)
{
    SceAvcdecArrayPicture *array;
    uint32_t num_out;
    uint32_t region = 0u;
    uint32_t offset = 0u;
    int slot_index;
    int rc;

    if (p->cancel || p->error) {
        return -1;
    }
    slot_index = cg_pool_take(p);
    if (slot_index < 0) {
        p->error = 1;
        cg_log("[native-cg] pool-exhausted kind=%s au=%u free_mask=0x%X "
               "pending=%u next_display_rank=%u\n",
               kind == CG_PIC_STOP ? "stop" : "normal",
               (unsigned int)au_index,
               (unsigned int)p->free_mask,
               (unsigned int)p->pending_count,
               (unsigned int)p->next_rank);
        return -1;
    }
    p->inflight_slot = (uint32_t)slot_index;
    p->pics[0] = &p->slots[slot_index].pic;
    if (!cg_slot_prepare(&p->slots[slot_index])) {
        p->error = 1;
        cg_log("[native-cg] decode prepare-failed slot=%u\n",
               (unsigned int)slot_index);
        return -1;
    }

    array = &p->array;
    array->numOfOutput = 0u;
    array->numOfElm = 1u;
    array->pPicture = p->pics;

    if (kind == CG_PIC_STOP) {
        rc = sceAvcdecDecodeStop(&p->ctrl, array);
    } else {
        rc = sceAvcdecDecode(&p->ctrl, au, array);
    }
    if (rc != 0) {
        p->error = 1;
        cg_log("[native-cg] decode sdk-rejected kind=%s au=%u rc=0x%08X "
               "numOut=%u\n",
               kind == CG_PIC_STOP ? "stop" : "normal",
               (unsigned int)au_index, (unsigned int)rc,
               (unsigned int)array->numOfOutput);
        return -1;
    }
    if (array->numOfElm != 1u || array->pPicture != p->pics ||
        array->pPicture[0] != p->pics[0] || array->numOfOutput > 1u) {
        p->error = 1;
        cg_log("[native-cg] decode array-rewrite kind=%s au=%u numElm=%u "
               "numOut=%u\n",
               kind == CG_PIC_STOP ? "stop" : "normal",
               (unsigned int)au_index,
               (unsigned int)array->numOfElm,
               (unsigned int)array->numOfOutput);
        return -1;
    }
    if (p->inflight_slot >= CG_OUT_POOL_SLOTS ||
        !cg_slot_guard_ok(&p->slots[p->inflight_slot], &region, &offset)) {
        p->error = 1;
        cg_log("[native-cg] decode guard-broken slot=%u region=%u offset=%u\n",
               (unsigned int)p->inflight_slot,
               (unsigned int)region, (unsigned int)offset);
        return -1;
    }

    num_out = array->numOfOutput;
    if (num_out == 1u) {
        if (cg_process_picture(p, p->inflight_slot, kind, au_index) != 0) {
            return -1;
        }
    } else {
        /* No picture was written; this slot never entered the queue. */
        cg_pool_put(p, p->inflight_slot);
        p->inflight_slot = CG_SLOT_NONE;
    }
    return 0;
}

/* One fed video AU, from main.c:2869-3038 with the probe's FEED/HEARTBEAT
 * lines removed.  The DecodeAvailableSize backpressure check is the same as
 * the accepted pipeline: the decoder must have room for the whole AU, and the
 * code never retries or truncates. */
static int cg_feed_one(CgPlayer *p, MovieStore *store, uint32_t index)
{
    MovieStorePacket packet;
    MovieStoreStatus status;
    MovieStoreResult result;
    SceAvcdecAu au;
    uint32_t bytes = 0u;
    uint64_t tag;
    int available;

    if (index >= p->tl.count) {
        return -1;
    }
    memset(&packet, 0, sizeof packet);
    memset(&status, 0, sizeof status);
    result = movie_store_get_packet(store, MOVIE_STORE_TRACK_VIDEO, index,
                                    &packet, &status);
    if (result != MOVIE_STORE_OK) {
        p->error = 1;
        cg_log("[native-cg] feed get_packet index=%u result=%d native=0x%08X\n",
               (unsigned int)index, (int)result,
               (unsigned int)status.native_error);
        return -1;
    }
    if (packet.size == 0u ||
        packet.size > (uint64_t)p->tl.es_cap - CG_ES_PADDING) {
        p->error = 1;
        cg_log("[native-cg] feed size-refused index=%u size=%llu cap=%u\n",
               (unsigned int)index, (unsigned long long)packet.size,
               (unsigned int)p->tl.es_cap);
        return -1;
    }
    result = movie_store_read_packet(store, MOVIE_STORE_TRACK_VIDEO, index,
                                     p->tl.es_buf, p->tl.es_cap, &bytes,
                                     &status);
    if (result != MOVIE_STORE_OK || (uint64_t)bytes != packet.size) {
        p->error = 1;
        cg_log("[native-cg] feed read_packet index=%u result=%d "
               "native=0x%08X bytes=%u expected=%u\n",
               (unsigned int)index, (int)result,
               (unsigned int)status.native_error,
               (unsigned int)bytes, (unsigned int)packet.size);
        return -1;
    }
    /* Only the declared 64 bytes after the packet are unused; zero them
     * explicitly rather than trusting previous buffer contents. */
    memset(p->tl.es_buf + (size_t)packet.size, 0, CG_ES_PADDING);

    tag = p->tl.tags[index];
    memset(&au, 0, sizeof au);
    au.pts.upper = (uint32_t)(tag >> 32);
    au.pts.lower = (uint32_t)tag;
    au.dts.upper = CG_DTS_UNKNOWN;
    au.dts.lower = CG_DTS_UNKNOWN;
    au.es.pBuf = p->tl.es_buf;
    au.es.size = (uint32_t)packet.size;

    available = cg_decode_available(p);
    if (available < 0) {
        p->error = 1;
        cg_log("[native-cg] feed available-before failed index=%u rc=%d\n",
               (unsigned int)index, available);
        return -1;
    }
    if ((uint64_t)(uint32_t)available < packet.size) {
        p->error = 1;
        cg_log("[native-cg] feed backpressure index=%u available=%u size=%u "
               "no_retry=1 no_truncation=1\n",
               (unsigned int)index, (unsigned int)available,
               (unsigned int)packet.size);
        return -1;
    }
    if (cg_decode_call(p, &au, CG_PIC_NORMAL, index) != 0) {
        return -1;
    }
    if (p->cancel || p->error) {
        return p->error ? -1 : 0;
    }
    available = cg_decode_available(p);
    if (available < 0) {
        p->error = 1;
        cg_log("[native-cg] feed available-after failed index=%u rc=%d\n",
               (unsigned int)index, available);
        return -1;
    }
    return 0;
}

/* main.c:3066-3111, unchanged apart from logging. */
static int cg_stop_drain(CgPlayer *p)
{
    uint32_t calls = 0u;

    for (;;) {
        int rc;

        if (p->cancel) {
            return 0;
        }
        if (p->error) {
            return -1;
        }
        if (calls >= CG_STOP_BUDGET) {
            p->error = 1;
            cg_log("[native-cg] stop budget-exceeded calls=%u budget=%u\n",
                   (unsigned int)calls, (unsigned int)CG_STOP_BUDGET);
            return -1;
        }
        rc = cg_decode_call(p, NULL, CG_PIC_STOP, CG_AU_NONE);
        if (rc != 0) {
            return -1;
        }
        calls++;
        if (p->array.numOfOutput == 0u) {
            break;
        }
    }
    return 0;
}

/* -------------------------------------------------------------------------
 * Video decoder lifetime, copied from the setup phase of main.c:3268-3560 and
 * the cleanup phase of main.c:3112-3244.
 * ---------------------------------------------------------------------- */

static int cg_video_start(CgPlayer *p)
{
    SceVideodecQueryInitInfoHwAvcdec init;
    SceAvcdecQueryDecoderInfo query;
    SceAvcdecDecoderInfo decoder_info;
    uint64_t rounded;
    uint32_t i;
    int rc;

    memset(&init, 0, sizeof init);
    init.size = (uint32_t)sizeof init;
    init.horizontal = CG_FRAME_WIDTH;
    init.vertical = CG_FRAME_HEIGHT;
    init.numOfRefFrames = 4u;
    init.numOfStreams = 1u;
    rc = sceVideodecInitLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC, &init);
    if (rc != 0) {
        cg_log("[native-cg] videodec init rc=0x%08X\n", (unsigned int)rc);
        return 0;
    }
    p->library_owned = 1;

    memset(&query, 0, sizeof query);
    query.horizontal = CG_FRAME_WIDTH;
    query.vertical = CG_FRAME_HEIGHT;
    query.numOfRefFrames = 4u;
    memset(&decoder_info, 0, sizeof decoder_info);
    rc = sceAvcdecQueryDecoderMemSize(SCE_VIDEODEC_TYPE_HW_AVCDEC, &query,
                                      &decoder_info);
    if (rc != 0 || decoder_info.frameMemSize == 0u) {
        cg_log("[native-cg] decoder query rc=0x%08X frameMemSize=%u\n",
               (unsigned int)rc, (unsigned int)decoder_info.frameMemSize);
        return 0;
    }
    rounded = ((uint64_t)decoder_info.frameMemSize +
               (uint64_t)(CG_DPB_ROUND - 1u)) &
              ~(uint64_t)(CG_DPB_ROUND - 1u);
    if (rounded == 0u || rounded > (uint64_t)UINT32_MAX) {
        cg_log("[native-cg] dpb-round-overflow frameMemSize=%u\n",
               (unsigned int)decoder_info.frameMemSize);
        return 0;
    }
    rc = cg_block_alloc(&p->dpb, "mhgu_cg_dpb",
                        SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW,
                        (uint32_t)rounded, "dpb");
    if (rc != 0) {
        return 0;
    }

    memset(&p->ctrl, 0, sizeof p->ctrl);
    p->ctrl.frameBuf.pBuf = p->dpb.base;
    p->ctrl.frameBuf.size = (uint32_t)rounded;
    rc = sceAvcdecCreateDecoder(SCE_VIDEODEC_TYPE_HW_AVCDEC, &p->ctrl,
                                &query);
    if (rc != 0) {
        cg_log("[native-cg] decoder create rc=0x%08X frameBuf=0x%08X/%u\n",
               (unsigned int)rc,
               (unsigned int)(uintptr_t)p->ctrl.frameBuf.pBuf,
               (unsigned int)p->ctrl.frameBuf.size);
        return 0;
    }
    p->decoder_created = 1;

    for (i = 0u; i < CG_OUT_POOL_SLOTS; i++) {
        const char *name = i == 0u ? "mhgu_cg_out0"
                          : i == 1u ? "mhgu_cg_out1"
                          : i == 2u ? "mhgu_cg_out2"
                                    : "mhgu_cg_out3";
        const char *tag = i == 0u ? "out0"
                         : i == 1u ? "out1"
                         : i == 2u ? "out2"
                                   : "out3";

        rc = cg_block_alloc(&p->slots[i].block, name,
                            SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW,
                            CG_OUT_BLOCK_BYTES, tag);
        if (rc != 0) {
            return 0;
        }
        p->slots[i].payload =
            (uint8_t *)p->slots[i].block.base + CG_GUARD_BYTES;
    }

    p->array.numOfOutput = 0u;
    p->array.numOfElm = 1u;
    p->pics[0] = &p->slots[0].pic;
    p->array.pPicture = p->pics;
    p->free_mask = (1u << CG_OUT_POOL_SLOTS) - 1u;
    p->inflight_slot = CG_SLOT_NONE;
    p->next_rank = 0u;
    p->pending_count = 0u;
    memset(p->pending, 0, sizeof p->pending);
    return 1;
}

/* Finish the GPU, delete the decoder, terminate the library, unmap every
 * payload and free every block that was really released.  A failed step stops
 * the teardown exactly like the probe (main.c:3112-3244): remaining owners
 * stay retained for process exit rather than being freed under a possibly
 * live mapping. */
static void cg_video_stop(CgPlayer *p, const char *why)
{
    uint32_t i;
    int can_free = 1;
    int rc;

    if (p->pending_count > 0u) {
        cg_log("[native-cg] queue cancel why=%s pending=%u presented=%u "
               "next_display_rank=%u cancelled_not_in_frames=1\n",
               why, (unsigned int)p->pending_count,
               (unsigned int)p->presented,
               (unsigned int)p->next_rank);
        p->pending_count = 0u;
    }
    (void)avc_probe_video_finish();

    if (p->decoder_created) {
        rc = sceAvcdecDeleteDecoder(&p->ctrl);
        if (rc != 0) {
            cg_log("[native-cg] decoder delete-failed rc=0x%08X "
                   "retain_all=1 no_term_no_free=1\n", (unsigned int)rc);
            can_free = 0;
        } else {
            p->decoder_created = 0;
        }
    }
    if (can_free && p->library_owned) {
        rc = sceVideodecTermLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC);
        if (rc != 0) {
            cg_log("[native-cg] videodec term-failed rc=0x%08X retain_all=1 "
                   "no_free=1\n", (unsigned int)rc);
            can_free = 0;
        } else {
            p->library_owned = 0;
        }
    }
    for (i = 0u; can_free && i < CG_OUT_POOL_SLOTS; i++) {
        if (!p->slots[i].block.owned) {
            continue;
        }
        if (p->slots[i].payload != NULL) {
            int vrc = avc_probe_video_release_payload(p->slots[i].payload);

            if (vrc != AVC_PROBE_VIDEO_OK) {
                cg_log("[native-cg] payload-release failed slot=%u rc=%d "
                       "last_sdk_rc=0x%08X retain_all=1 no_free=1\n",
                       (unsigned int)i, vrc,
                       (unsigned int)avc_probe_video_last_rc());
                can_free = 0;
                break;
            }
        }
        if (cg_block_release(&p->slots[i].block,
                             i == 0u ? "out0"
                             : i == 1u ? "out1"
                             : i == 2u ? "out2" : "out3") != 0) {
            can_free = 0;
            break;
        }
    }
    if (can_free && p->dpb.owned) {
        (void)cg_block_release(&p->dpb, "dpb");
    }
}

/* -------------------------------------------------------------------------
 * Audio anchor wait, copied from main.c:923-959.  The worker is already
 * running; the main thread only waits for its first committed Output
 * submission so the first video target is not one decoder setup span ahead.
 * ---------------------------------------------------------------------- */

static int cg_audio_anchor_wait(CgPlayer *p)
{
    uint64_t start = cg_now_us();
    AvcProbeAudioSnapshot snap;

    memset(&snap, 0, sizeof snap);
    for (;;) {
        uint64_t now;

        (void)avc_probe_audio_snapshot(&snap);
        if (snap.wall_anchor_valid) {
            p->audio_anchor_valid = 1;
            p->audio_anchor_us = (uint64_t)snap.wall_anchor_us;
            return 0;
        }
        if (!snap.available || snap.failed || snap.worker_done ||
            snap.cancelled) {
            return 0;
        }
        if (cg_cancel_poll(NULL)) {
            p->cancel = 1;
            return 1;
        }
        now = cg_now_us();
        if (now >= start && now - start >= CG_ANCHOR_WAIT_US) {
            return 0;
        }
        (void)sceKernelDelayThread(CG_ANCHOR_SLICE_US);
    }
}

/* -------------------------------------------------------------------------
 * Teardown and the public entry.
 * ---------------------------------------------------------------------- */

static void cg_store_close(MovieStore **store)
{
    MovieStoreStatus status;
    MovieStoreResult result;

    if (store == NULL || *store == NULL) {
        return;
    }
    memset(&status, 0, sizeof status);
    result = movie_store_close(store, &status);
    if (result != MOVIE_STORE_OK || *store != NULL) {
        cg_log("[native-cg] store-close result=%d native=0x%08X "
               "pointer_retained=%d\n",
               (int)result, (unsigned int)status.native_error,
               *store != NULL ? 1 : 0);
    }
}

static void cg_player_init(CgPlayer *p)
{
    uint32_t i;

    memset(p, 0, sizeof *p);
    p->dpb.uid = -1;
    for (i = 0u; i < CG_OUT_POOL_SLOTS; i++) {
        p->slots[i].block.uid = -1;
    }
    p->inflight_slot = CG_SLOT_NONE;
}

static void cg_cleanup(CgPlayer *p, const char *why, int cancel_audio)
{
    if (p->audio_attempted) {
        if (cancel_audio) {
            avc_probe_audio_cancel(why);
        }
        avc_probe_audio_shutdown(why);
        p->audio_attempted = 0;
    }
    cg_video_stop(p, why);
    if (p->gxm_attempted) {
        avc_probe_video_shutdown(why);
        /* avc_probe_video_shutdown deliberately leaves the native_gxm borrow
         * pinned for the probe's process-exit lifetime.  This entry has a next
         * GXM consumer (the title-menu pack), so the pin is released here.
         * The provider itself stays initialized; gxm_menu_show_ui accepts
         * MHGU_AOT_ERR_ALREADY from ngx_start(). */
        {
            mhgu_aot_result br = ngx_borrow_end();

            if (br.status != MHGU_AOT_OK &&
                br.status != MHGU_AOT_ERR_NO_BORROW) {
                cg_log("[native-cg] gxm borrow-end status=%d error=%d\n",
                       (int)br.status, br.platform_error);
            }
        }
        p->gxm_attempted = 0;
    }
    cg_timeline_free(&p->tl);
}

NativeCgStatus native_cg_play(const char *store_directory, const char *label)
{
    CgPlayer player;
    MovieStore *store = NULL;
    MovieStoreInfo info;
    MovieStoreStatus status;
    MovieStoreResult result;
    AvcProbeVideoResult vrc;
    AvcProbeAudioResult arc;
    uint64_t started_us;
    uint32_t i;

    cg_player_init(&player);
    if (store_directory == NULL || store_directory[0] == '\0' ||
        label == NULL) {
        cg_log("[native-cg] invalid argument dir=%s label=%s\n",
               store_directory != NULL ? store_directory : "(null)",
               label != NULL ? label : "(null)");
        return NATIVE_CG_UNAVAILABLE;
    }
    started_us = cg_now_us();
    cg_log("[native-cg] %s begin dir=%s\n", label, store_directory);

    memset(&info, 0, sizeof info);
    memset(&status, 0, sizeof status);
    result = movie_store_open(store_directory, &store, &status);
    if (result != MOVIE_STORE_OK) {
        cg_log("[native-cg] %s unavailable stage=store-open result=%d "
               "native=0x%08X\n",
               label, (int)result, (unsigned int)status.native_error);
        cg_store_close(&store);
        return NATIVE_CG_UNAVAILABLE;
    }
    result = movie_store_info(store, &info, &status);
    if (result != MOVIE_STORE_OK) {
        cg_log("[native-cg] %s unavailable stage=store-info result=%d "
               "native=0x%08X\n",
               label, (int)result, (unsigned int)status.native_error);
        cg_store_close(&store);
        return NATIVE_CG_UNAVAILABLE;
    }
    if (!cg_timeline_build(&player.tl, store, &info)) {
        cg_log("[native-cg] %s unavailable stage=timeline\n", label);
        cg_timeline_free(&player.tl);
        cg_store_close(&store);
        return NATIVE_CG_UNAVAILABLE;
    }
    cg_log("[native-cg] %s source video_aus=%u max_au_bytes=%u "
           "audio_frames=%u rate=%u channels=%u clip_duration_us=%llu\n",
           label, (unsigned int)player.tl.count,
           (unsigned int)(player.tl.es_cap - CG_ES_PADDING),
           (unsigned int)info.audio_count,
           (unsigned int)info.audio_rate,
           (unsigned int)info.audio_channels,
           (unsigned long long)player.tl.clip_duration_us);

    /* This entry has exactly one GXM consumer at a time.  If the provider is
     * somehow already borrowed, refuse instead of stealing (or later ending)
     * another consumer's borrow. */
    {
        NgxInfo info_now;

        memset(&info_now, 0, sizeof info_now);
        if (ngx_query(&info_now).status == MHGU_AOT_OK &&
            info_now.snapshot_valid && info_now.borrowed) {
            cg_log("[native-cg] %s unavailable stage=gxm-borrowed "
                   "provider_already_borrowed=1\n", label);
            cg_timeline_free(&player.tl);
            cg_store_close(&store);
            return NATIVE_CG_UNAVAILABLE;
        }
    }

    player.gxm_attempted = 1;
    vrc = avc_probe_video_start(cg_component_log);
    if (vrc != AVC_PROBE_VIDEO_OK) {
        cg_log("[native-cg] %s unavailable stage=presenter rc=%d "
               "last_sdk_rc=0x%08X no_fake_draw=1\n",
               label, (int)vrc, (unsigned int)avc_probe_video_last_rc());
        cg_cleanup(&player, "presenter-start-failed", 0);
        cg_store_close(&store);
        return NATIVE_CG_UNAVAILABLE;
    }

    player.audio_attempted = 1;
    arc = avc_probe_audio_start(store_directory, cg_component_log);
    if (arc == AVC_PROBE_AUDIO_OK && avc_probe_audio_available()) {
        player.audio_ok = 1;
    } else {
        /* The v16 pipeline's real-audio failure policy: video still plays
         * silently; the final status stays UNAVAILABLE because the requested
         * video+audio clip was not fully delivered. */
        cg_log("[native-cg] %s audio-unavailable result=%d available=%d "
               "video_continues=1 no_fake_audio=1\n",
               label, (int)arc, avc_probe_audio_available());
        player.audio_ok = 0;
    }

    if (!cg_video_start(&player)) {
        cg_log("[native-cg] %s unavailable stage=decoder-setup\n", label);
        cg_cleanup(&player, "decoder-setup-failed", 1);
        cg_store_close(&store);
        return NATIVE_CG_UNAVAILABLE;
    }

    if (player.audio_ok) {
        arc = avc_probe_audio_begin_loop(0u);
        if (arc != AVC_PROBE_AUDIO_OK || !avc_probe_audio_available()) {
            cg_log("[native-cg] %s audio-unavailable stage=begin result=%d "
                   "available=%d video_continues=1\n",
                   label, (int)arc, avc_probe_audio_available());
            player.audio_ok = 0;
        }
    }
    if (player.audio_ok && cg_audio_anchor_wait(&player) != 0) {
        cg_log("[native-cg] %s cancelled stage=audio-anchor\n", label);
        cg_cleanup(&player, "combo-cancel-anchor", 1);
        cg_store_close(&store);
        return NATIVE_CG_CANCELLED;
    }
    player.origin_us = player.audio_anchor_valid
                           ? player.audio_anchor_us
                           : cg_now_us();
    player.origin_anchor = player.audio_anchor_valid ? 1 : 0;

    for (i = 0u; i < player.tl.count; i++) {
        if (cg_cancel_poll(NULL)) {
            player.cancel = 1;
            break;
        }
        if (player.error) {
            break;
        }
        if (cg_feed_one(&player, store, i) != 0) {
            break;
        }
    }
    if (!player.error && !player.cancel) {
        (void)cg_stop_drain(&player);
    }

    if (player.error) {
        cg_log("[native-cg] %s unavailable stage=decode-or-present "
               "decoded_outputs=%u presented=%u next_display_rank=%u "
               "pending=%u\n",
               label, (unsigned int)player.decoded_outputs,
               (unsigned int)player.presented,
               (unsigned int)player.next_rank,
               (unsigned int)player.pending_count);
        cg_cleanup(&player, "decode-error", 1);
        cg_store_close(&store);
        return NATIVE_CG_UNAVAILABLE;
    }
    if (player.cancel) {
        cg_log("[native-cg] %s cancelled presented=%u total=%u "
               "normal_cancel=1 sdk_error=0\n",
               label, (unsigned int)player.presented,
               (unsigned int)player.tl.count);
        cg_cleanup(&player, "combo-cancel", 1);
        cg_store_close(&store);
        return NATIVE_CG_CANCELLED;
    }
    if (player.pending_count != 0u ||
        player.next_rank != player.tl.count ||
        player.presented != player.tl.count) {
        cg_log("[native-cg] %s unavailable stage=incomplete-drain "
               "decoded_outputs=%u presented=%u expected=%u "
               "next_display_rank=%u pending=%u\n",
               label, (unsigned int)player.decoded_outputs,
               (unsigned int)player.presented,
               (unsigned int)player.tl.count,
               (unsigned int)player.next_rank,
               (unsigned int)player.pending_count);
        cg_cleanup(&player, "incomplete-drain", 1);
        cg_store_close(&store);
        return NATIVE_CG_UNAVAILABLE;
    }

    /* The last display rank was presented and the queue is empty.  The end
     * condition is not complete until the dedicated audio worker reaches its
     * own source end and its Output(NULL) drain. */
    if (player.audio_ok) {
        arc = avc_probe_audio_finish(cg_cancel_poll, NULL);
        if (arc == AVC_PROBE_AUDIO_CANCELLED) {
            cg_log("[native-cg] %s cancelled stage=audio-finish presented=%u "
                   "normal_cancel=1\n",
                   label, (unsigned int)player.presented);
            cg_cleanup(&player, "combo-cancel-audio", 0);
            cg_store_close(&store);
            return NATIVE_CG_CANCELLED;
        }
        if (arc != AVC_PROBE_AUDIO_OK) {
            cg_log("[native-cg] %s unavailable stage=audio-finish result=%d "
                   "written_us=%llu video_complete=1 no_fake_audio_end=1\n",
                   label, (int)arc,
                   (unsigned long long)avc_probe_audio_written_us());
            cg_log("[native-cg] %s end status=UNAVAILABLE presented=%u "
                   "elapsed_us=%llu audio_written_us=%llu\n",
                   label, (unsigned int)player.presented,
                   (unsigned long long)(cg_now_us() - started_us),
                   (unsigned long long)avc_probe_audio_written_us());
            cg_cleanup(&player, "audio-finish-failed", 1);
            cg_store_close(&store);
            return NATIVE_CG_UNAVAILABLE;
        }
    } else {
        cg_log("[native-cg] %s unavailable stage=audio-unavailable "
               "video_complete=1 no_audio_claim=1\n", label);
        cg_log("[native-cg] %s end status=UNAVAILABLE presented=%u "
               "elapsed_us=%llu audio_written_us=0\n",
               label, (unsigned int)player.presented,
               (unsigned long long)(cg_now_us() - started_us));
        cg_cleanup(&player, "audio-unavailable", 1);
        cg_store_close(&store);
        return NATIVE_CG_UNAVAILABLE;
    }

    cg_log("[native-cg] %s end status=OK presented=%u total=%u "
           "decoded_outputs=%u elapsed_us=%llu audio_blocks=%u audio_aus=%u "
           "audio_written_us=%llu clock_origin=%s\n",
           label, (unsigned int)player.presented,
           (unsigned int)player.tl.count,
           (unsigned int)player.decoded_outputs,
           (unsigned long long)(cg_now_us() - started_us),
           (unsigned int)avc_probe_audio_loop_blocks(),
           (unsigned int)avc_probe_audio_loop_aus(),
           (unsigned long long)avc_probe_audio_written_us(),
           player.origin_anchor ? "submission_wall_anchor"
                                : "monotonic_wall_fallback");
    cg_cleanup(&player, "clip-complete", 0);
    cg_store_close(&store);
    return NATIVE_CG_OK;
}
