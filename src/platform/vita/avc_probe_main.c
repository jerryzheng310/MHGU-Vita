/*
 * MHGU Vita AVC ABI log probe -- standalone, probe-only entry.
 *
 * The user authorization for this task is a log probe of the video decode
 * buffer / drain ABI.  This file deliberately does not touch the accepted GXM
 * scene, the production Native entry, the generated AOT source, the default
 * runtime or any existing resource tree.  It links only itself, the existing
 * real movie_store.c and movie_catalog.c readers, and the real VitaSDK stubs.
 *
 * It reads the genuine copied movie05 native store through the existing
 * catalog/store modules (no romfs, MP4, AOT, GID, interpreter, guest call or
 * synthetic sample), submits the original Annex B access units unchanged, and
 * logs what the hardware decoder returns into caller-owned memory.  The three
 * original measurement cases keep their names, caps, zero-AU input, expected
 * tags, stop budget and pass gates; their content and verdicts are untouched.
 *
 * v10 phase order: after catalog/store open and the source timeline build, the
 * probe-only GXM presenter starts once and one complete sync-loop clip plays
 * immediately, before any ABC case.  v13: each decoded RGBA frame is handed to
 * the presenter as the caller payload; the presenter maps that payload once
 * with GPU READ and builds its LINEAR_STRIDED texture directly on it, falling
 * back to the private USER_RW_UNCACHE staging copy only when the map or texture
 * init fails, and always finishes the GPU before returning.  case_cleanup calls
 * avc_probe_video_release_payload() before any out memblock Free; a failed
 * unmap keeps the owner and stops following cases.  The frame is presented
 * with the project's own debug_ui_gxp.h program pair.
 * The real SceAudioOut MAIN port and the real AAC-LC decoder run in a dedicated
 * pthread that continuously submits real decoded PCM; the main thread never
 * blocks on audio before draw.  Video pacing uses the monotonic wall clock
 * anchored at the first actual Output submission
 * (sync_basis=submission_wall_anchor playback_latency_unknown=1), or the same
 * monotonic wall clock when no anchor exists; a late anchor switch never lowers
 * the absolute target.  A real presenter/audio failure is recorded but never
 * faked or retried, so pure-video preview and the ABC measurement can still
 * continue.  After that one clip the presenter is finished/shut down (owners
 * retained to process exit) and only then do A/B/C run as pure measurement with
 * display off; a real SDK rejection there is still a measured case result and
 * does not stop the next case.  The clip is not a game menu and not a complete
 * CG; no hardware latency, played position, sync accuracy or fps is claimed,
 * and output tag order is diagnostic only (tag_order=unverified_for_pixels).
 *
 * v15 content observation: each real preview output is sampled once, after the
 * existing guard/meta checks and before the timed present, with 16 separate
 * 4-byte memcpy reads on a fixed 8x2 interior grid:
 * x=(col+1)*960/9 for col 0..7, y=(row+1)*540/3 for row 0..1, and
 * offset=(y*960+x)*4.  The 64 raw bytes are hashed with 64-bit FNV-1a in
 * explicit little-endian word byte order.  A CONTENT record is written only
 * after a real latch, and one CONTENT summary reports seen/shown and equality
 * counters.  Equal samples never claim whole-frame equality, pixel order, POC
 * or the final LCD picture, and sampling never reorders pixels by tag.
 *
 * v16 display-order preview: the sync loop owns four real physical output
 * slots (same 2 MiB PHYCONT_NC memblock, 4096-byte guards, 960x544) as a free
 * list plus a pending queue.  Every sceAvcdecDecode/DecodeStop call still
 * declares numOfElm == cap == 1 and exactly one picture; only that picture
 * pointer rotates onto one free slot.  The returned tag is mapped once onto
 * the verified source time table to a unique display rank
 * (pixel_tag_assoc=opening_samples_supported_not_general_sdk_guarantee, an
 * opening-sample association and not a general SDK guarantee).  A frame is
 * presented only when its rank is the next one, directly from its owned slot
 * with no full-frame copy; the slot returns to the free list only after the
 * timed presenter finished the GPU.  Out-of-order arrivals wait in the queue,
 * and unknown/duplicate/out-of-range output metadata fails closed with the
 * owner kept.  Decoded-arrival counts and presented display ranks are
 * reported separately, and queued-but-unshown frames are never "shown".
 *
 * v9 device facts (manifest): the run stopped inside case A at frame 285
 * because the user exited, about 83 ms/frame, and its log contained no AUDIO,
 * gate, PREVIEW or SUMMARY line because audio was only reachable after ABC.
 * Case A cap=1 already PASSed on device in v8 (expected 1535 = output 1535,
 * normal 1533 + stop 2, no duplicate/missing).  v10 therefore starts the sync
 * loop first and keeps ABC afterwards as measurement only.
 *
 * Public API basis (bounded evidence already saved by the parent):
 *   - Moonlight 701a8e7f: RGBA, framePitch in pixels, one picture, main-memory
 *     PHYCONT_NC decode buffers, ES tail padding 64 bytes.  That is a working
 *     client, not proof for this hardware.
 *   - Vita3K 3fba77e... and wiliwili 2f583df... independently agree on the
 *     public exports sceAvcdecDecodeStop(Ctrl *, ArrayPicture *) and
 *     sceAvcdecDecodeAvailableSize(Ctrl *).  Vita3K's Stop only echoes the last
 *     metadata and does not write pixels, so it cannot prove hardware drain.
 *
 * Those two exports are absent from this local VitaSDK videodec.h.  The two
 * extern declarations below are probe candidates taken only from the public
 * signatures above; they are not an official local-header declaration and no
 * implementation, Internal/UnmapMem/SetDecodeMode call or third-party logic is
 * copied.
 *
 * Log rules: the versioned log path is unlinked once at startup, then one new
 * file is opened O_CREAT|O_EXCL|O_WRONLY; an old same-name file is deleted,
 * not used to refuse the start.  O_TRUNC is never used.  The preview phase
 * keeps one bounded 64 KiB RAM batch and flushes
 * it through the same real sceIoWrite loop on a full batch, a 1-second timer or
 * the phase end; preview no longer flushes per fed AU.  ABC measurement keeps
 * its original per-AU batch/flush behavior.  All other lines stay direct, and
 * log_close forces a final flush.  A manual PS exit can still lose the RAM tail
 * of the current batch, and that loss is never reported as persisted.  A
 * partial sceIoWrite is completed in a loop; any failure keeps the
 * already-written prefix, stops further writes and never reopens or overwrites
 * another path.  fd 0 is a valid descriptor, so open flags carry the ownership
 * truth.  The resource root is only stat'ed, never created, so an absent tree
 * can never be reported as ready.
 *
 * Timing note: the probe's explicit input tag is floor(index.pts_us * 9 / 100)
 * for the positive source timestamp.  Returned upper/lower are logged exactly.
 * This is a probe mapping, not a claim that every hardware time unit is now
 * proven.  DTS is deliberately the all-ones unknown value.
 */

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/videodec.h>

#include "avc_probe_audio.h"
#include "avc_probe_video.h"
#include "movie_catalog.h"
#include "movie_store.h"

/* Public stub candidates, not declared by this local SDK header.  See the
 * evidence comment above; no Internal/UnmapMem/SetDecodeMode use is present. */
extern int sceAvcdecDecodeStop(SceAvcdecCtrl *decoder,
                               SceAvcdecArrayPicture *pictures);
extern int sceAvcdecDecodeAvailableSize(SceAvcdecCtrl *decoder);

/* native_gxm.c's FATAL path needs the exact rt.h declaration (rt.h:21).  The
 * standalone entry supplies the marker below; the provider lock is never
 * re-entered with ngx_query here. */
void rt_fatal_trace(void) __attribute__((noreturn));

#define PROBE_LOG_PATH "ux0:/data/mhxx/avc-abi-probe-v16.log"
#define PROBE_ROOT "ux0:/data/mhxx/data/native/probe-avc-v1"
#define PROBE_KEY "nativeNX/movie/movie05.mp4"

#define PROBE_AU_MAX 1535u
#define PROBE_ES_MAX_AU 379810u /* max AU over all ten real sources */
#define PROBE_ES_PADDING 64u    /* same public-client tail padding */
#define PROBE_ES_CAP (PROBE_ES_MAX_AU + PROBE_ES_PADDING)

#define PROBE_FRAME_WIDTH 960u
#define PROBE_FRAME_HEIGHT 544u
#define PROBE_VISIBLE_WIDTH 960u
#define PROBE_VISIBLE_HEIGHT 540u
#define PROBE_PIXEL_BYTES 4u

/* v15 content observation: 16 fixed interior points, 8 columns x 2 rows.
 * x=(col+1)*960/9 for col 0..7, y=(row+1)*540/3 for row 0..1, and the read
 * offset is (y*960+x)*4.  All points lie inside the 960x540 visible area and
 * the 960-pixel pitch, so no crop edge or guard byte is read.  Each point is a
 * single 4-byte memcpy from the real decoder payload into a local word; there
 * is no full-frame scan, copy, CPU render, CSC, scale or sentinel reset.  The
 * 64 raw bytes are hashed with 64-bit FNV-1a in explicit word-little-endian
 * byte order, so the fingerprint does not depend on host endianness.  Equality
 * of these 16 points never proves whole-frame equality, pixel order, POC or the
 * pixels finally scanned out. */
#define PROBE_CONTENT_POINTS 16u
#define PROBE_CONTENT_COLS 8u
#define PROBE_CONTENT_ROWS 2u
#define PROBE_CONTENT_BYTES (PROBE_CONTENT_POINTS * PROBE_PIXEL_BYTES)
#define PROBE_FNV_OFFSET 0xCBF29CE484222325ULL
#define PROBE_FNV_PRIME 0x00000100000001B3ULL
#define PROBE_FRAME_BYTES (PROBE_FRAME_WIDTH * PROBE_FRAME_HEIGHT * PROBE_PIXEL_BYTES)
#define PROBE_GUARD_BYTES 4096u
#define PROBE_OUT_BLOCK_BYTES (2u * 1024u * 1024u)
#define PROBE_OUT_SLOTS 2u
/* v16: preview keeps four real owned physical output slots.  ABC keeps its
 * original cap <= PROBE_OUT_SLOTS picture-array semantics and only ever
 * allocates/uses slots 0..cap-1; the preview free list + pending queue use all
 * four with numOfElm == 1 on every Decode/Stop call. */
#define PROBE_OUT_POOL_SLOTS 4u
#define PROBE_PREVIEW_QUEUE_SLOTS PROBE_OUT_POOL_SLOTS
#define PROBE_SLOT_NONE 0xFFFFFFFFu
#define PROBE_DPB_ROUND (1024u * 1024u)
#define PROBE_STOP_BUDGET 8u
#define PROBE_LOG_BATCH_BYTES 65536u

#define PROBE_SENTINEL 0xA5u
#define PROBE_SENTINEL_WORD 0xA5A5A5A5u
#define PROBE_CANARY 0x5Au
#define PROBE_CANARY_WORD 0x5A5A5A5Au
#define PROBE_PTS_UNKNOWN 0xFFFFFFFFu
#define PROBE_DTS_UNKNOWN 0xFFFFFFFFu
#define PROBE_AU_NONE 0xFFFFFFFFu

_Static_assert((PROBE_GUARD_BYTES * 2u + PROBE_FRAME_BYTES) ==
                   PROBE_OUT_BLOCK_BYTES,
               "one output block must be exactly two guards plus one RGBA frame");
_Static_assert((PROBE_FRAME_BYTES % 4u) == 0u,
               "RGBA frame must be 32-bit word addressable");
_Static_assert(PROBE_ES_CAP > PROBE_ES_MAX_AU,
               "ES capacity must include the 64-byte tail padding");
_Static_assert(PROBE_AU_MAX > 2u, "last-two EOS accounting needs two AUs");
_Static_assert(PROBE_CONTENT_POINTS == PROBE_CONTENT_COLS * PROBE_CONTENT_ROWS,
               "content grid must be exactly 8x2 points");
_Static_assert(PROBE_CONTENT_BYTES == 64u,
               "content sample must read exactly 64 raw bytes");

typedef struct BlockOwner {
    SceUID uid;
    void *base;
    uint32_t bytes; /* real size passed to the successful allocation */
    int owned;
} BlockOwner;

typedef struct OutSlot {
    BlockOwner block;
    uint8_t *payload;
    SceAvcdecPicture pic;
} OutSlot;

typedef enum PicKind {
    PIC_NORMAL = 0,
    PIC_ZERO = 1,
    PIC_STOP = 2
} PicKind;

/* v16 preview display-order queue entry.  Only small metadata is copied here:
 * the returned picture struct (whose pPicture[0] still names the owned pool
 * slot payload), the returned tag, the mapped source PTS/display rank, the
 * original decode-arrival AU/ordinal/kind and the 16-word CONTENT fingerprint.
 * The RGBA bytes themselves are never copied: they stay in that owned slot
 * until the real timed present returned and the slot is freed again. */
typedef struct PreviewPending {
    SceAvcdecPicture pic;
    uint32_t valid;
    uint32_t slot_index;
    uint32_t au_index;
    uint32_t arrival_ordinal;
    uint32_t display_rank;
    uint32_t tag_upper;
    uint32_t tag_lower;
    PicKind kind;
    uint64_t source_pts_us;
    uint64_t fp;
    uint64_t sample_us;
    uint32_t words[PROBE_CONTENT_POINTS];
} PreviewPending;

typedef struct PixelProof {
    uint32_t changed_words;
    uint32_t first_change;
    uint32_t digest;
} PixelProof;

/* v15 preview-only content history and counters.  words/valid hold the last
 * real sample; compared counts samples with a predecessor; same_samples counts
 * exact memcmp equality of all 16 words (not hash equality); same_run is the
 * current consecutive equal-sample length including the current output and
 * max_same_run its high-water mark; sample_total_us/sample_us_max measure only
 * the 16 memcpy reads plus the FNV-1a walk.  Log formatting and disk flushes
 * are deliberately outside that span and stay in feed_wall_us. */
typedef struct ContentStats {
    uint32_t words[PROBE_CONTENT_POINTS];
    uint32_t valid;
    uint32_t outputs_seen;
    uint32_t shown_records;
    uint32_t compared;
    uint32_t same_samples;
    uint32_t same_run;
    uint32_t max_same_run;
    uint64_t sample_total_us;
    uint64_t sample_us_max;
    uint32_t cancelled_pending;
    uint32_t summary_logged;
} ContentStats;

typedef struct Measurement {
    uint8_t used[PROBE_AU_MAX];
    uint32_t out_count;
    uint32_t normal_outputs;
    uint32_t zero_outputs;
    uint32_t stop_outputs;
    uint32_t unknown;
    uint32_t duplicate;
    uint32_t extra;
    uint32_t missing;
    uint32_t zero_write;
    uint32_t meta_bad;
    uint32_t backpressure;
    uint32_t stop_budget;
    uint32_t stop_calls;
    int last2_before[2];
    int last2_after[2];
    int fail;
} Measurement;

typedef struct CasePlan {
    const char *name;
    uint32_t cap;
    int zero_au;
    int preview;
} CasePlan;

typedef struct CaseRuntime {
    const CasePlan *plan;
    int library_owned;
    int decoder_created;
    BlockOwner dpb;
    OutSlot slots[PROBE_OUT_POOL_SLOTS];
    SceAvcdecCtrl ctrl;
    SceAvcdecPicture *pics[PROBE_OUT_SLOTS];
    SceAvcdecArrayPicture array;
    Measurement meas;
    uint32_t preview_outputs;   /* real decoded arrivals enqueued */
    uint32_t preview_presents;  /* real timed presents in display order */
    uint32_t preview_next_rank; /* next display rank that may be presented */
    uint32_t preview_pending;   /* queued, not yet presented */
    uint32_t preview_free_mask; /* bit set: physical slot is free */
    uint32_t preview_inflight_slot;
    uint32_t preview_enqueued;
    uint32_t preview_cancelled_pending;
    uint32_t preview_overflow;
    uint32_t preview_tag_fail;
    uint32_t preview_rank_conflict;
    uint32_t preview_max_pending;
    PreviewPending pending[PROBE_PREVIEW_QUEUE_SLOTS];
    int preview_cancel;
    int preview_error;
    int preview_error_rc;
} CaseRuntime;

typedef enum FeedResult {
    FEED_OK = 0,
    FEED_MEAS_FAIL = 1,
    FEED_ABORT = 2
} FeedResult;

typedef enum CaseResult {
    CASE_PASS = 0,
    CASE_MEAS_FAIL = 1,
    CASE_ABORT = 2,
    CASE_PREVIEW_CANCEL = 3
} CaseResult;

static const CasePlan g_case_plans[3] = {
    {"A", 1u, 0, 0},
    {"B", 2u, 0, 0},
    {"C", 1u, 1, 0}
};

/* v11 preview configuration: one output buffer, the same measured-working
 * configuration as case A.  v8 case A (cap=1) PASSed on device with expected
 * 1535 = output 1535 (normal 1533 + stop 2); v10 ran this preview plan with
 * cap=2 and the first DECODE returned 0x80620002 with zero outputs and a FAIL
 * verdict, while case A cap=1 in the same run decoded 575 frames normally.
 * Only this cap changes; zero_au and preview stay as they were. */
static const CasePlan g_preview_plan = {"PREVIEW", 1u, 0, 1};

/* v16: four preview physical output slots keep the original per-slot memblock
 * name/tag shape (2 MiB PHYCONT_NC + 4096-byte guards).  ABC only allocates
 * and touches 0..cap-1, so its memblock count/tags are unchanged. */
static const char *const g_out_block_names[PROBE_OUT_POOL_SLOTS] = {
    "mhgu_avc_out0", "mhgu_avc_out1", "mhgu_avc_out2", "mhgu_avc_out3"
};
static const char *const g_out_block_tags[PROBE_OUT_POOL_SLOTS] = {
    "out0", "out1", "out2", "out3"
};

static SceUID g_log_fd = -1;
static int g_log_open;
static int g_log_failed;
/* One bounded RAM batch; the original sceIoWrite loop below is still the only
 * disk writer.  Preview flushes on a full batch, a 1-second timer or phase end;
 * ABC keeps its original per-AU flush. */
static char g_log_batch[PROBE_LOG_BATCH_BYTES];
static uint32_t g_log_batch_len;
static int g_log_batch_active;
static uint64_t g_log_flush_us;
static uint64_t g_log_last_flush_us;
static uint32_t g_log_flushes;
static int g_sysmodule_owned;
static int g_stop_all;
static uint64_t g_expected_tags[PROBE_AU_MAX];
static uint32_t g_expected_count;
static uint32_t g_cases_run;
static uint32_t g_cases_pass;
static uint32_t g_cases_fail;
static uint32_t g_cases_abort;
static uint32_t g_cases_clean;
static int g_case_a_pass;

/* v16 retained-owner snapshot: the first real cleanup failure copies only the
 * still-owned control/ownership metadata out of case_run's stack frame.  The
 * SceAvcdecCtrl value, DPB/out UIDs, bases, real allocation bytes and owned
 * flags live in BSS so later entry gates never read a dead stack frame.  The
 * CaseRuntime pics[]/pending/payload pointers are deliberately not copied and
 * no RGBA bytes or new SDK cleanup are added.  valid is 1 only when at least
 * one owner in this snapshot is really still owned. */
typedef struct RetainedOwnerBlock {
    SceUID uid;
    void *base;
    uint32_t bytes;
    int owned;
} RetainedOwnerBlock;

typedef struct RetainedNativeOwners {
    int valid;
    int decoder_created;
    int library_owned;
    SceAvcdecCtrl ctrl;
    RetainedOwnerBlock dpb;
    RetainedOwnerBlock out[PROBE_OUT_POOL_SLOTS]; /* owner slots 0..3 */
} RetainedNativeOwners;

static RetainedNativeOwners g_retained_owners;
static int g_retained_decoder;
static int g_retained_library;
static int g_retained_dpb;
static int g_retained_out0;
static int g_retained_out1;
static int g_retained_out2;
static int g_retained_out3;

/* Preview-only pacing: the sorted source-PTS timeline is primary and indexed by
 * output ordinal.  The returned native tag is diagnostic only (tag_diag), never
 * image association, pixel order or audio/video sync. */
static uint64_t g_source_pts[PROBE_AU_MAX];
static uint64_t g_source_pts_sorted[PROBE_AU_MAX];
static uint64_t g_clip_duration_us;
static uint32_t g_preview_ordinal;
static int g_preview_cancel;
static int g_preview_ctrl_rc;
static uint32_t g_preview_loops;
static uint32_t g_preview_frames;
static uint32_t g_preview_tagged;
static uint32_t g_preview_fallback;
static int g_preview_measure_fail;
static int g_preview_gpu_rc;
static int g_preview_started;
static int g_preview_attempted;

/* Per-loop preview stage timing.  These are measured wall-clock sums only;
 * they never feed an fps, latency or sync-accuracy claim.  v14 removed the
 * pre-present wait: video_decode_us and present_us are disjoint measured spans
 * of the same feed_wall_us window, and present_us already contains
 * copy+draw+finish+slot_wait+latch.  wait_us is therefore always 0 and is kept
 * only so the field set stays stable; wait_requested_us is the target request
 * the timed presenter received.  Log formatting/flush is not subtracted a
 * second time, so unaccounted_us stays this feed's other overhead, never a
 * nested-component residual. */
typedef struct PreviewPacingStats {
    uint64_t audio_output_us;
    uint64_t video_decode_us;
    uint64_t present_us;
    uint64_t wait_us;           /* measured wait spans, never the request */
    uint64_t wait_requested_us; /* requested holds, diagnostic only */
    uint64_t feed_wall_us;      /* this feed: wait+log+decode+present */
    uint64_t log_flush_base_us;
    uint64_t log_flush_us;
    uint64_t unaccounted_us;
    uint64_t worst_late_us;
    uint64_t max_clock_diff_us;
    uint32_t frames;
    uint32_t late_frames;
    uint32_t clock_diff_frames;
    uint32_t log_flushes_base;
} PreviewPacingStats;
static PreviewPacingStats g_preview_pacing;
/* v15 preview-only content history/counters; reset once in case_run preview
 * initialization and never touched by ABC. */
static ContentStats g_preview_content;
static int g_preview_audio_fallback_logged;
static int g_preview_anchor_ignored_logged;

/* v10 phase: one sync-loop clip runs first; ABC is measurement only and must
 * not touch the presenter that the sync loop already finished/shut down. */
static int g_phase_abc;

/* Per-frame decode timing for the first eight sync-loop frames.  This is a
 * wall-clock observation only; it never feeds an fps or sync claim. */
static uint64_t g_preview_frame_decode_us;

/* Absolute preview clock.  origin is the audio submission-wall anchor when
 * available, else the same monotonic wall clock.  nominal_us accumulates the
 * source interval mapped by output ordinal; a late anchor switch may raise the
 * origin, never lower the absolute target. */
static uint64_t g_preview_origin_us;
static uint64_t g_preview_nominal_us;
static uint64_t g_preview_last_interval_us;
static int g_preview_origin_anchor;
static uint64_t g_preview_audio_anchor_us;
static int g_preview_audio_anchor_valid;
static int g_preview_presented;
/* v14: return wall of the last published timed frame, so the logged interval is
 * the real latch-to-latch wall distance between presents (observation only). */
static uint64_t g_preview_last_latch_return_us;
static int g_preview_last_latch_return_valid;

/* Matrix display is a separate, display-only owner: started once by the sync
 * loop before its first fed AU, never retried after a real failure, and its
 * frame counter never feeds g_preview_frames/cases_pass or any fps/sync
 * claim.  ABC runs with this display gated off. */
static int g_matrix_display_attempted;
static int g_matrix_display_started;
static int g_matrix_display_failed;
static uint32_t g_matrix_display_frames;
static uint32_t g_matrix_display_rawrc;

/* Real host buffer: aligned, not a guest or romfs view.  The decoder sees only
 * the bytes read by movie_store_read_packet plus the explicit 64-byte tail. */
static uint8_t g_es_buf[PROBE_ES_CAP] __attribute__((aligned(64)));
/* Ordinary process-BSS cached copy of one complete real decoder payload.  Its
 * cache attributes are only the normal code/data mapping; no kernel UID and no
 * hardware memtype measurement are claimed. */
static uint8_t g_frame_scratch[PROBE_FRAME_BYTES] __attribute__((aligned(64)));

static void log_fail_stop(const char *stage, int rc)
{
    if (g_log_failed) {
        return;
    }
    g_log_failed = 1;
    g_stop_all = 1;
    sceClibPrintf("avc probe: log failure stage=%s rc=%d stop_all=1 "
                  "prefix_retained=1 no_new_cases=1\n",
                  stage, rc);
}

static int log_write_direct(const char *data, unsigned int len)
{
    unsigned int off = 0u;

    if (!g_log_open || g_log_failed) {
        return 0;
    }
    while (off < len) {
        SceSSize rc = sceIoWrite(g_log_fd, data + off, (SceSize)(len - off));
        if (rc <= 0) {
            log_fail_stop("sceIoWrite", (int)rc);
            return 0;
        }
        if ((unsigned int)rc > (len - off)) {
            log_fail_stop("sceIoWrite-overrun", (int)rc);
            return 0;
        }
        off += (unsigned int)rc;
    }
    return 1;
}

static int log_flush_batch(void)
{
    uint32_t len = g_log_batch_len;
    uint64_t t0;
    uint64_t t1;

    g_log_batch_len = 0u;
    if (len == 0u) {
        return 1;
    }
    t0 = (uint64_t)sceKernelGetSystemTimeWide();
    if (!log_write_direct(g_log_batch, len)) {
        return 0;
    }
    t1 = (uint64_t)sceKernelGetSystemTimeWide();
    if (t1 >= t0) {
        g_log_flush_us += t1 - t0;
    }
    g_log_flushes++;
    g_log_last_flush_us = t1;
    return 1;
}

static int log_write(const char *data, unsigned int len)
{
    if (!g_log_open || g_log_failed) {
        return 0;
    }
    if (!g_log_batch_active) {
        return log_write_direct(data, len);
    }
    if (len > PROBE_LOG_BATCH_BYTES) {
        /* No probe line is this large; keep the real write rule if one is. */
        if (!log_flush_batch()) {
            return 0;
        }
        return log_write_direct(data, len);
    }
    if (g_log_batch_len + len > PROBE_LOG_BATCH_BYTES) {
        if (!log_flush_batch()) {
            return 0;
        }
    } else if (g_log_last_flush_us != 0u) {
        uint64_t now = (uint64_t)sceKernelGetSystemTimeWide();

        if (now >= g_log_last_flush_us &&
            now - g_log_last_flush_us >= 1000000u) {
            if (!log_flush_batch()) {
                return 0;
            }
        }
    }
    memcpy(g_log_batch + g_log_batch_len, data, len);
    g_log_batch_len += len;
    return 1;
}

static void log_printf(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

static void log_printf(const char *fmt, ...)
{
    char buf[768];
    va_list ap;
    int n;

    if (!g_log_open || g_log_failed) {
        return;
    }
    va_start(ap, fmt);
    n = sceClibVsnprintf(buf, (SceSize)sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) {
        log_fail_stop("sceClibVsnprintf", n);
        return;
    }
    if ((unsigned int)n >= (unsigned int)sizeof buf) {
        log_fail_stop("sceClibVsnprintf-local-format-overflow", n);
        return;
    }
    buf[sizeof buf - 1u] = '\0';
    (void)log_write(buf, (unsigned int)n);
}

void rt_fatal_trace(void)
{
    g_stop_all = 1;
    sceClibPrintf("avc probe: FATAL provider marker stop_all=1 no_ngx_query=1 "
                  "exit=2\n");
    log_printf("FATAL provider marker stop_all=1 no_ngx_query=1 exit=2\n");
    sceKernelExitProcess(2);
    for (;;) {
        /* The process is already exiting; this keeps the declared noreturn. */
    }
}

static void preview_video_log(const char *line)
{
    if (line != NULL) {
        log_printf("%s", line);
    }
}

/* Start the probe-only presenter once.  In v10 the only caller is the sync
 * loop, before its first fed AU; ABC never calls this path and runs with the
 * display off.  A real failure is logged with its SDK rc, its owners stay
 * retained, it is never retried, and no fake frame is drawn; the ABC
 * measurement still runs with its original parameters/counts. */
static int matrix_display_ensure(const char *why)
{
    int rc;

    if (g_stop_all) {
        return AVC_PROBE_VIDEO_ERR_LOCAL;
    }
    if (g_matrix_display_started) {
        return AVC_PROBE_VIDEO_OK;
    }
    if (g_matrix_display_attempted) {
        return AVC_PROBE_VIDEO_ERR_LOCAL;
    }
    g_matrix_display_attempted = 1;
    log_printf("MATRIX display-attempt why=%s gxm_coexist=1 "
               "abc_params_unchanged=1\n", why);
    if (g_stop_all) {
        g_matrix_display_failed = 1;
        return AVC_PROBE_VIDEO_ERR_LOCAL;
    }
    rc = avc_probe_video_start(preview_video_log);
    if (rc != AVC_PROBE_VIDEO_OK) {
        g_matrix_display_failed = 1;
        g_matrix_display_rawrc = avc_probe_video_last_rc();
        log_printf("MATRIX display-error why=%s rc=%d last_sdk_rc=0x%08X "
                   "started=0 failed=1 disabled=1 no_fake_draw=1 "
                   "abc_measure_continue=1 owner=process_exit\n",
                   why, rc, (unsigned int)g_matrix_display_rawrc);
        return rc;
    }
    g_matrix_display_started = 1;
    log_printf("MATRIX display-started why=%s gxm_owner=process_exit "
               "present_source=decoder_payload "
               "present_path=direct_texture_or_copied_fallback "
               "sync_claim=none fps_claim=none\n", why);
    if (g_stop_all) {
        return AVC_PROBE_VIDEO_ERR_LOCAL;
    }
    return AVC_PROBE_VIDEO_OK;
}

static int preview_poll_start(void *ctx)
{
    SceCtrlData pad;
    int rc;

    (void)ctx;
    if (g_stop_all) {
        return 1;
    }
    if (g_preview_cancel) {
        return 1;
    }
    memset(&pad, 0, sizeof pad);
    rc = sceCtrlPeekBufferPositive(0, &pad, 1);
    if (rc < 0) {
        if (g_preview_ctrl_rc == 0) {
            g_preview_ctrl_rc = rc;
            log_printf("PREVIEW ctrl-error rc=0x%08X stop=1 real_native_error=1\n",
                       (unsigned int)rc);
        }
        g_preview_cancel = 1;
        (void)avc_probe_video_finish();
        return 1;
    }
    if (rc > 0 && (pad.buttons & (unsigned int)SCE_CTRL_START) != 0u) {
        g_preview_cancel = 1;
        log_printf("PREVIEW START normal_cancel=1 sdk_error=0 stop=1\n");
        (void)avc_probe_video_finish();
        return 1;
    }
    return 0;
}

static int any_retained(void)
{
    uint32_t i;

    /* Owned truth lives in the BSS snapshot; the original seven bools stay as
     * a compatibility fallback and are still set on every failure path. */
    if (g_retained_owners.valid) {
        if (g_retained_owners.decoder_created ||
            g_retained_owners.library_owned ||
            g_retained_owners.dpb.owned) {
            return 1;
        }
        for (i = 0u; i < PROBE_OUT_POOL_SLOTS; i++) {
            if (g_retained_owners.out[i].owned) {
                return 1;
            }
        }
    }
    return g_retained_decoder || g_retained_library || g_retained_dpb ||
           g_retained_out0 || g_retained_out1 ||
           g_retained_out2 || g_retained_out3;
}

/* Preview pacing uses the sorted source-PTS timeline indexed by output ordinal:
 * frame N targets g_source_pts_sorted[N] and the interval to N+1 (or the clip
 * duration tail).  The returned tag is diagnostic only (tag_diag): it neither
 * selects the pacing PTS nor associates pixels, and RGBA is never reordered by
 * tag (tag_order=unverified_for_pixels). */
static uint64_t preview_hold_us(uint32_t upper, uint32_t lower,
                                uint32_t ordinal, uint64_t *pts_out,
                                int *fallback)
{
    uint64_t tag;
    uint64_t cur;
    uint64_t next;
    uint32_t i;
    int tag_known = 0;

    *fallback = 1;
    if (!(upper == PROBE_PTS_UNKNOWN && lower == PROBE_PTS_UNKNOWN)) {
        tag = ((uint64_t)upper << 32) | (uint64_t)lower;
        for (i = 0u; i < g_expected_count; i++) {
            if (g_expected_tags[i] == tag) {
                tag_known = 1;
                break;
            }
        }
    }
    if (tag_known) {
        *fallback = 0;
    }
    if (g_expected_count == 0u) {
        *pts_out = 0u;
        return 0u;
    }
    if (ordinal >= g_expected_count) {
        ordinal = g_expected_count - 1u;
    }
    cur = g_source_pts_sorted[ordinal];
    *pts_out = cur;
    next = ordinal + 1u < g_expected_count
               ? g_source_pts_sorted[ordinal + 1u]
               : g_clip_duration_us;
    if (next <= cur) {
        return 0u;
    }
    return next - cur;
}

static uint64_t preview_now_us(void)
{
    return (uint64_t)sceKernelGetSystemTimeWide();
}

/* First eight outputs and every 64th output keep their detailed line; the rest
 * of the preview relies on the 64-frame summaries and error lines. */
static int preview_idx_logged(uint32_t index)
{
    return index < 8u || (index % 64u) == 0u;
}

/* Bounded worker snapshot pulled only on the logged frames.  It carries the
 * three post-Create ctrl words and the first-submission wall anchor.  The anchor
 * is adopted only when it does not move the absolute target backwards; an
 * earlier late anchor is logged once and the monotonic origin/type is kept. */
static void preview_audio_snapshot_log(uint32_t frame_no)
{
    AvcProbeAudioSnapshot snap;
    uint64_t candidate;
    uint64_t current;

    if (!preview_idx_logged(frame_no)) {
        return;
    }
    memset(&snap, 0, sizeof snap);
    (void)avc_probe_audio_snapshot(&snap);
    if (snap.wall_anchor_valid) {
        g_preview_audio_anchor_valid = 1;
        g_preview_audio_anchor_us = (uint64_t)snap.wall_anchor_us;
        if (!g_preview_origin_anchor) {
            current = g_preview_origin_us + g_preview_nominal_us;
            candidate = g_preview_audio_anchor_us + g_preview_nominal_us;
            if (candidate >= current) {
                /* Real adoption: this anchor does not move the absolute target
                 * backwards, so the origin and its type switch to it. */
                g_preview_origin_us = g_preview_audio_anchor_us;
                g_preview_origin_anchor = 1;
                log_printf("PREVIEW clock-switch from=monotonic_wall "
                           "to=submission_wall_anchor anchor_wall_us=%llu "
                           "target_before_us=%llu target_after_us=%llu "
                           "backwards=0 playback_latency_unknown=1\n",
                           (unsigned long long)g_preview_audio_anchor_us,
                           (unsigned long long)current,
                           (unsigned long long)candidate);
            } else if (!g_preview_anchor_ignored_logged) {
                /* An earlier late anchor would move the target backwards, so
                 * the current origin and its type are kept and no audio-anchor
                 * adoption is claimed; logged once, not on every frame. */
                g_preview_anchor_ignored_logged = 1;
                log_printf("PREVIEW late_anchor_ignored "
                           "anchor_wall_us=%llu target_current_us=%llu "
                           "target_anchor_us=%llu origin_kept=monotonic_wall "
                           "adopted=0 backwards=0 "
                           "playback_latency_unknown=1\n",
                           (unsigned long long)g_preview_audio_anchor_us,
                           (unsigned long long)current,
                           (unsigned long long)candidate);
            }
        }
    }
    log_printf("AUDIO snapshot frame=%u ordinal=%u avail=%d failed=%d "
               "cancelled=%d worker_running=%d done=%d "
               "source_exhausted=%d drained=%d index=%u count=%u "
               "loop_blocks=%u loop_aus=%u empty=%u dropped=%u "
               "pts_back=%u skip=%llu discard=%llu written_samples=%llu "
               "written_us=%llu anchor_valid=%d anchor_wall_us=%lld "
               "anchor_written_samples=%llu err_stage=%d err_result=%d "
               "err_native=0x%08X err_errno=%d ctrl_valid=%d "
               "ctrl_wordLength=%u ctrl_maxEsSize=%u ctrl_maxPcmSize=%u "
               "ctrl_es_alloc=%u ctrl_pcm_alloc=%u "
               "sync_basis=submission_wall_anchor "
               "playback_latency_unknown=1\n",
               (unsigned int)frame_no,
               (unsigned int)snap.audio_index,
               snap.available, snap.failed, snap.cancelled,
               snap.worker_running, snap.worker_done,
               snap.source_exhausted, snap.drained,
               (unsigned int)snap.audio_index,
               (unsigned int)snap.audio_count,
               (unsigned int)snap.loop_blocks,
               (unsigned int)snap.loop_aus,
               (unsigned int)snap.empty_pcm_aus,
               (unsigned int)snap.dropped_blocks,
               (unsigned int)snap.source_pts_backwards,
               (unsigned long long)snap.skip_samples_seen,
               (unsigned long long)snap.discard_padding_seen,
               (unsigned long long)snap.written_samples,
               (unsigned long long)snap.written_us,
               snap.wall_anchor_valid,
               (long long)snap.wall_anchor_us,
               (unsigned long long)snap.wall_anchor_written_samples,
               snap.error_stage, snap.error_result,
               (unsigned int)snap.error_native, snap.error_errno,
               snap.ctrl_at_create.valid,
               (unsigned int)snap.ctrl_at_create.word_length,
               (unsigned int)snap.ctrl_at_create.max_es_size,
               (unsigned int)snap.ctrl_at_create.max_pcm_size,
               (unsigned int)snap.ctrl_at_create.es_alloc_bytes,
               (unsigned int)snap.ctrl_at_create.pcm_alloc_bytes);
    /* v14 audit of the Output return policy and the real S16 content.  A
     * positive rc is counted here and never called played samples; the PCM
     * counters only tell real non-zero samples apart from a silent block, with
     * no gain or synthesised fill. */
    log_printf("AUDIO snapshot-v14 frame=%u output_calls=%u positive=%u "
               "last_output_rc=%d output_call_us=%llu output_call_us_max=%llu "
               "pcm_nonzero_samples=%llu pcm_peak_abs=%u "
               "output_rc_policy=negative_is_error "
               "positive_semantics=undocumented_positive "
               "positive_is_playback=0 no_playback_claim=1 pcm_synth=0\n",
               (unsigned int)frame_no,
               (unsigned int)snap.output_calls,
               (unsigned int)snap.positive_output_calls,
               snap.last_output_rc,
               (unsigned long long)snap.output_call_us,
               (unsigned long long)snap.output_call_us_max,
               (unsigned long long)snap.pcm_nonzero_samples,
               (unsigned int)snap.pcm_peak_abs);
}

/* Short initial wait for the first real Output submission while START is still
 * polled.  It never blocks on a dead worker and falls back to the same
 * monotonic wall clock when no anchor becomes available. */
static void preview_audio_anchor_wait(void)
{
    uint64_t start = preview_now_us();
    AvcProbeAudioSnapshot snap;

    memset(&snap, 0, sizeof snap);
    for (;;) {
        uint64_t now;

        (void)avc_probe_audio_snapshot(&snap);
        if (snap.wall_anchor_valid) {
            g_preview_audio_anchor_valid = 1;
            g_preview_audio_anchor_us = (uint64_t)snap.wall_anchor_us;
            break;
        }
        if (!snap.available || snap.failed || snap.worker_done ||
            snap.cancelled) {
            break;
        }
        if (preview_poll_start(NULL)) {
            break;
        }
        now = preview_now_us();
        if (now >= start && now - start >= 250000u) {
            break;
        }
        (void)sceKernelDelayThread(2000);
    }
    log_printf("PREVIEW clock-wait anchor_valid=%d anchor_wall_us=%lld "
               "available=%d failed=%d waited_us=%llu start_polled=1 "
               "playback_latency_unknown=1\n",
               snap.wall_anchor_valid,
               (long long)snap.wall_anchor_us,
               snap.available, snap.failed,
               (unsigned long long)(preview_now_us() - start));
}

static void preview_pacing_reset(void)
{
    memset(&g_preview_pacing, 0, sizeof g_preview_pacing);
    g_preview_audio_fallback_logged = 0;
    g_preview_anchor_ignored_logged = 0;
    g_preview_pacing.log_flush_base_us = g_log_flush_us;
    g_preview_pacing.log_flushes_base = g_log_flushes;
    g_preview_origin_us = 0u;
    g_preview_nominal_us = 0u;
    g_preview_last_interval_us = 0u;
    g_preview_origin_anchor = 0;
    g_preview_audio_anchor_valid = 0;
    g_preview_audio_anchor_us = 0u;
    g_preview_presented = 0;
    g_preview_last_latch_return_us = 0u;
    g_preview_last_latch_return_valid = 0;
}

static void preview_pacing_note(uint64_t late_us, uint64_t clock_diff_us,
                                int clock_valid)
{
    uint64_t avg_decode;
    uint64_t avg_present;
    uint64_t avg_wait;
    uint64_t log_flush_us;
    uint64_t unaccounted;
    uint64_t accounted;
    uint32_t log_flushes;

    g_preview_pacing.frames++;
    if (late_us > 0u) {
        g_preview_pacing.late_frames++;
        if (late_us > g_preview_pacing.worst_late_us) {
            g_preview_pacing.worst_late_us = late_us;
        }
    }
    if (clock_valid) {
        g_preview_pacing.clock_diff_frames++;
        if (clock_diff_us > g_preview_pacing.max_clock_diff_us) {
            g_preview_pacing.max_clock_diff_us = clock_diff_us;
        }
    }
    if ((g_preview_pacing.frames & 63u) != 0u) {
        return;
    }
    avg_decode = g_preview_pacing.video_decode_us / g_preview_pacing.frames;
    avg_present = g_preview_pacing.present_us / g_preview_pacing.frames;
    avg_wait = g_preview_pacing.wait_us / g_preview_pacing.frames;
    log_flush_us = g_log_flush_us - g_preview_pacing.log_flush_base_us;
    log_flushes = g_log_flushes - g_preview_pacing.log_flushes_base;
    accounted = g_preview_pacing.video_decode_us +
                g_preview_pacing.present_us + g_preview_pacing.wait_us;
    unaccounted = g_preview_pacing.feed_wall_us > accounted
                      ? g_preview_pacing.feed_wall_us - accounted
                      : 0u;
    g_preview_pacing.log_flush_us = log_flush_us;
    g_preview_pacing.unaccounted_us = unaccounted;
    log_printf("PREVIEW timing frames=%u video_decode_us=%llu "
               "present_us=%llu wait_us=%llu requested_us=%llu "
               "feed_wall_us=%llu "
               "log_flush_us=%llu log_flushes=%u unaccounted_us=%llu "
               "avg_decode_us=%llu avg_present_us=%llu avg_wait_us=%llu "
               "late_frames=%u worst_late_us=%llu "
               "anchor_pts_diff_max_us=%llu anchor_diff_valid_frames=%u "
               "audio_blocks=%u audio_aus=%u main_wait_removed=1 "
               "components=decode_present slot_wait_inside_present=1 "
               "log_flush_not_subtracted=1 "
               "feed_wall_scope=this_feed_log_decode_present "
               "unaccounted_scope=this_feed_other_overhead "
               "sync_basis=submission_wall_anchor "
               "playback_latency_unknown=1 fps_claim=none\n",
               (unsigned int)g_preview_pacing.frames,
               (unsigned long long)g_preview_pacing.video_decode_us,
               (unsigned long long)g_preview_pacing.present_us,
               (unsigned long long)g_preview_pacing.wait_us,
               (unsigned long long)g_preview_pacing.wait_requested_us,
               (unsigned long long)g_preview_pacing.feed_wall_us,
               (unsigned long long)log_flush_us,
               (unsigned int)log_flushes,
               (unsigned long long)unaccounted,
               (unsigned long long)avg_decode,
               (unsigned long long)avg_present,
               (unsigned long long)avg_wait,
               (unsigned int)g_preview_pacing.late_frames,
               (unsigned long long)g_preview_pacing.worst_late_us,
               (unsigned long long)g_preview_pacing.max_clock_diff_us,
               (unsigned int)g_preview_pacing.clock_diff_frames,
               (unsigned int)avc_probe_audio_loop_blocks(),
               (unsigned int)avc_probe_audio_loop_aus());
}

static void preview_pacing_summary(void)
{
    uint64_t avg_decode = 0u;
    uint64_t avg_present = 0u;
    uint64_t avg_wait = 0u;
    uint64_t log_flush_us;
    uint64_t unaccounted;
    uint64_t accounted;
    uint32_t log_flushes;

    if (g_preview_pacing.frames > 0u) {
        avg_decode = g_preview_pacing.video_decode_us /
                     g_preview_pacing.frames;
        avg_present = g_preview_pacing.present_us /
                      g_preview_pacing.frames;
        avg_wait = g_preview_pacing.wait_us / g_preview_pacing.frames;
    }
    log_flush_us = g_log_flush_us - g_preview_pacing.log_flush_base_us;
    log_flushes = g_log_flushes - g_preview_pacing.log_flushes_base;
    accounted = g_preview_pacing.video_decode_us +
                g_preview_pacing.present_us + g_preview_pacing.wait_us;
    unaccounted = g_preview_pacing.feed_wall_us > accounted
                      ? g_preview_pacing.feed_wall_us - accounted
                      : 0u;
    g_preview_pacing.log_flush_us = log_flush_us;
    g_preview_pacing.unaccounted_us = unaccounted;
    log_printf("PREVIEW timing-summary frames=%u video_decode_us=%llu "
               "present_us=%llu wait_us=%llu requested_us=%llu "
               "feed_wall_us=%llu unaccounted_us=%llu "
               "avg_decode_us=%llu avg_present_us=%llu avg_wait_us=%llu "
               "late_frames=%u worst_late_us=%llu "
               "anchor_pts_diff_max_us=%llu anchor_diff_valid_frames=%u "
               "audio_blocks=%u audio_aus=%u audio_written_samples=%llu "
               "audio_written_us=%llu audio_available=%d\n",
               (unsigned int)g_preview_pacing.frames,
               (unsigned long long)g_preview_pacing.video_decode_us,
               (unsigned long long)g_preview_pacing.present_us,
               (unsigned long long)g_preview_pacing.wait_us,
               (unsigned long long)g_preview_pacing.wait_requested_us,
               (unsigned long long)g_preview_pacing.feed_wall_us,
               (unsigned long long)unaccounted,
               (unsigned long long)avg_decode,
               (unsigned long long)avg_present,
               (unsigned long long)avg_wait,
               (unsigned int)g_preview_pacing.late_frames,
               (unsigned long long)g_preview_pacing.worst_late_us,
               (unsigned long long)g_preview_pacing.max_clock_diff_us,
               (unsigned int)g_preview_pacing.clock_diff_frames,
               (unsigned int)avc_probe_audio_loop_blocks(),
               (unsigned int)avc_probe_audio_loop_aus(),
               (unsigned long long)avc_probe_audio_written_samples(),
               (unsigned long long)avc_probe_audio_written_us(),
               avc_probe_audio_available());
    /* v14 second line: the fixed claim/scope tokens are split out so this
     * summary always fits the 768-byte log buffer; a local format overflow
     * would be reported as a log failure and stop the probe. */
    log_printf("PREVIEW timing-summary-flags frames=%u main_wait_removed=1 "
               "components=decode_present slot_wait_inside_present=1 "
               "log_flush_us=%llu log_flushes=%u "
               "log_flush_not_subtracted=1 "
               "feed_wall_scope=this_feed_log_decode_present "
               "unaccounted_scope=this_feed_other_overhead "
               "submitted_clock_only=1 played_claim=none "
               "sync_basis=submission_wall_anchor "
               "playback_latency_unknown=1 "
               "tag_order=unverified_for_pixels "
               "sync_claim=none fps_claim=none\n",
               (unsigned int)g_preview_pacing.frames,
               (unsigned long long)log_flush_us,
               (unsigned int)log_flushes);
}

static int log_open_exclusive(void)
{
    SceUID fd;
    int remove_rc;

    /* One reset per process start: delete the old fixed-name log first, then require a
     * brand-new exclusive file.  A negative remove rc is legal when nothing was there;
     * only an EXCL create that really succeeded may be written to later. */
    remove_rc = sceIoRemove(PROBE_LOG_PATH);
    fd = sceIoOpen(PROBE_LOG_PATH,
                   SCE_O_WRONLY | SCE_O_CREAT | SCE_O_EXCL, 0644);
    if (fd < 0) {
        sceClibPrintf("avc probe: exclusive log create failed path=%s rc=0x%08X "
                      "remove_rc=%d reset_on_start=1 delete_previous=1 "
                      "console_only=1 no_retry=1\n",
                      PROBE_LOG_PATH, (unsigned int)fd, remove_rc);
        return (int)fd;
    }
    g_log_fd = fd;
    g_log_open = 1;
    g_log_failed = 0;
    sceClibPrintf("avc probe: log reset path=%s remove_rc=%d create_fd=%d "
                  "reset_on_start=1 delete_previous=1\n",
                  PROBE_LOG_PATH, remove_rc, (int)fd);
    log_printf("LOG opened reset_on_start=1 delete_previous=1 remove_rc=%d "
               "path=%s create_fd=%d exclusive=1 truncate=0\n",
               remove_rc, PROBE_LOG_PATH, (int)fd);
    return 0;
}

static int log_close(void)
{
    int rc;

    if (!g_log_open) {
        return 0;
    }
    /* Force any batched line out before the fd is closed.  A flush failure
     * keeps g_log_failed/g_stop_all and its already-written prefix; a manual
     * PS exit can still lose the RAM tail of the current AU. */
    g_log_batch_active = 0;
    (void)log_flush_batch();
    rc = sceIoClose(g_log_fd);
    if (rc != 0) {
        sceClibPrintf("avc probe: log close failed fd=%d rc=0x%08X; "
                      "fd_retained=1 console_only=1 no_retry=1 "
                      "already-written bytes retained\n",
                      (int)g_log_fd, (unsigned int)rc);
        return rc;
    }
    g_log_open = 0;
    return 0;
}

static int block_release(BlockOwner *block, const char *tag)
{
    int rc;

    if (block == NULL || !block->owned) {
        return 0;
    }
    rc = sceKernelFreeMemBlock(block->uid);
    log_printf("MEM free tag=%s uid=%d owned_before=1 rc=0x%08X\n",
               tag, (int)block->uid, (unsigned int)rc);
    if (rc != 0) {
        log_printf("MEM free tag=%s uid=%d retained_owner=1 no_fake_success=1\n",
                   tag, (int)block->uid);
        return rc;
    }
    block->owned = 0;
    block->base = NULL;
    return 0;
}

static int block_alloc(BlockOwner *block, const char *name,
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
    log_printf("MEM alloc tag=%s name=%s type=0x%08X size=%u uid=%d rc=0x%08X\n",
               tag, name, (unsigned int)type, (unsigned int)size,
               (int)uid, (unsigned int)uid);
    if (uid < 0) {
        return (int)uid;
    }

    rc = sceKernelGetMemBlockBase(uid, &block->base);
    log_printf("MEM base tag=%s uid=%d rc=0x%08X base=0x%08X\n",
               tag, (int)uid, (unsigned int)rc,
               (unsigned int)(uintptr_t)block->base);
    if (rc != 0 || block->base == NULL) {
        log_printf("MEM base-fail tag=%s owned_retained=%d local_null=%d "
                   "no_free_here=1\n",
                   tag, block->owned, block->base == NULL ? 1 : 0);
        if (rc != 0) {
            return rc;
        }
        return -1; /* local null-base failure, not an invented SDK error code */
    }
    return 0;
}

static void retain_flags(CaseRuntime *rt)
{
    uint32_t i;
    int any_owned;

    if (rt == NULL) {
        return;
    }
    /* Original seven bools and their meaning are kept unchanged. */
    if (rt->decoder_created) {
        g_retained_decoder = 1;
    }
    if (rt->library_owned) {
        g_retained_library = 1;
    }
    if (rt->dpb.owned) {
        g_retained_dpb = 1;
    }
    if (rt->slots[0].block.owned) {
        g_retained_out0 = 1;
    }
    if (rt->slots[1].block.owned) {
        g_retained_out1 = 1;
    }
    if (rt->slots[2].block.owned) {
        g_retained_out2 = 1;
    }
    if (rt->slots[3].block.owned) {
        g_retained_out3 = 1;
    }
    if (g_retained_owners.valid) {
        /* A repeated same-case call is already blocked at case_run entry; a
         * later empty or partial cleanup must never overwrite the first real
         * retained snapshot. */
        return;
    }
    any_owned = rt->decoder_created || rt->library_owned || rt->dpb.owned;
    for (i = 0u; i < PROBE_OUT_POOL_SLOTS; i++) {
        if (rt->slots[i].block.owned) {
            any_owned = 1;
        }
    }
    if (!any_owned) {
        /* Successful cleanup: no real owner remains, so claim none. */
        return;
    }
    g_retained_owners.decoder_created = rt->decoder_created;
    g_retained_owners.library_owned = rt->library_owned;
    g_retained_owners.ctrl = rt->ctrl;
    g_retained_owners.dpb.uid = rt->dpb.uid;
    g_retained_owners.dpb.base = rt->dpb.base;
    g_retained_owners.dpb.bytes = rt->dpb.bytes;
    g_retained_owners.dpb.owned = rt->dpb.owned;
    for (i = 0u; i < PROBE_OUT_POOL_SLOTS; i++) {
        g_retained_owners.out[i].uid = rt->slots[i].block.uid;
        g_retained_owners.out[i].base = rt->slots[i].block.base;
        g_retained_owners.out[i].bytes = rt->slots[i].block.bytes;
        g_retained_owners.out[i].owned = rt->slots[i].block.owned;
    }
    g_retained_owners.valid = 1;
    /* Failure-only persistent evidence.  Every fixed format below expands far
     * below the 768-byte log buffer.  UID 0 is a legal real descriptor here.
     * No SDK cleanup, retry or forced free is performed, and nothing is
     * reported as released. */
    log_printf("RETAINED snapshot valid=1 decoder_created=%d "
               "library_owned=%d handle=%u ctrl_saved=1 dpb_owned=%d "
               "ctrl_frameBuf=0x%08X/%u owner_slots=0..3\n",
               g_retained_owners.decoder_created,
               g_retained_owners.library_owned,
               (unsigned int)g_retained_owners.ctrl.handle,
               g_retained_owners.dpb.owned,
               (unsigned int)(uintptr_t)g_retained_owners.ctrl.frameBuf.pBuf,
               (unsigned int)g_retained_owners.ctrl.frameBuf.size);
    if (g_retained_owners.dpb.owned) {
        log_printf("RETAINED owner kind=dpb uid=%d base=0x%08X bytes=%u "
                   "owned=1 valid=1 uid_zero_is_real=1 no_sdk_cleanup=1 "
                   "no_retry=1 no_fake_release=1\n",
                   (int)g_retained_owners.dpb.uid,
                   (unsigned int)(uintptr_t)g_retained_owners.dpb.base,
                   (unsigned int)g_retained_owners.dpb.bytes);
    }
    for (i = 0u; i < PROBE_OUT_POOL_SLOTS; i++) {
        if (!g_retained_owners.out[i].owned) {
            continue;
        }
        log_printf("RETAINED owner kind=out slot=%u uid=%d base=0x%08X "
                   "bytes=%u owned=1 valid=1 uid_zero_is_real=1 "
                   "no_sdk_cleanup=1 no_retry=1 no_fake_release=1\n",
                   (unsigned int)i,
                   (int)g_retained_owners.out[i].uid,
                   (unsigned int)(uintptr_t)g_retained_owners.out[i].base,
                   (unsigned int)g_retained_owners.out[i].bytes);
    }
}

static int expected_build(MovieStore *store)
{
    uint32_t i;
    uint32_t j;
    uint32_t duplicate_source = 0u;

    g_expected_count = 0u;
    for (i = 0u; i < PROBE_AU_MAX; i++) {
        MovieStorePacket pkt;
        MovieStoreStatus status;
        MovieStoreResult result;
        uint64_t us;
        uint64_t tag;

        memset(&pkt, 0, sizeof pkt);
        memset(&status, 0, sizeof status);
        result = movie_store_get_packet(store, MOVIE_STORE_TRACK_VIDEO, i,
                                        &pkt, &status);
        if (result != MOVIE_STORE_OK) {
            log_printf("EXPECT get_packet index=%u result=%d native=0x%08X\n",
                       (unsigned int)i, (int)result,
                       (unsigned int)status.native_error);
            return 0;
        }
        if (pkt.pts_us < 0) {
            log_printf("EXPECT negative_pts index=%u pts_lo=0x%08X pts_hi=0x%08X\n",
                       (unsigned int)i,
                       (unsigned int)((uint64_t)pkt.pts_us & 0xFFFFFFFFu),
                       (unsigned int)((uint64_t)pkt.pts_us >> 32));
            return 0;
        }
        us = (uint64_t)pkt.pts_us;
        if (us > (uint64_t)INT64_MAX / 9u) {
            log_printf("EXPECT pts_overflow index=%u pts_lo=0x%08X pts_hi=0x%08X\n",
                       (unsigned int)i,
                       (unsigned int)(us & 0xFFFFFFFFu),
                       (unsigned int)(us >> 32));
            return 0;
        }
        tag = (us * 9u) / 100u; /* explicit probe mapping, not a unit claim */
        if (pkt.size == 0u || pkt.size > (uint64_t)PROBE_ES_MAX_AU) {
            log_printf("EXPECT au_size_refused index=%u size_lo=0x%08X "
                       "size_hi=0x%08X max=%u\n",
                       (unsigned int)i,
                       (unsigned int)(pkt.size & 0xFFFFFFFFu),
                       (unsigned int)(pkt.size >> 32),
                       (unsigned int)PROBE_ES_MAX_AU);
            return 0;
        }
        g_expected_tags[i] = tag;
        g_source_pts[i] = us;
        g_expected_count++;
    }

    /* The comparison is a multiset comparison.  Counting duplicates in the
     * source only documents the expected multiplicity; it never relaxes the
     * exact output check. */
    for (i = 0u; i < PROBE_AU_MAX; i++) {
        for (j = i + 1u; j < PROBE_AU_MAX; j++) {
            if (g_expected_tags[i] == g_expected_tags[j]) {
                duplicate_source++;
            }
        }
    }
    log_printf("EXPECT count=%u duplicate_source_tags=%u "
               "mapping=floor(pts_us*9/100) probe_specific=1\n",
               (unsigned int)g_expected_count,
               (unsigned int)duplicate_source);
    if (g_expected_count != PROBE_AU_MAX) {
        log_printf("EXPECT count_mismatch got=%u expected=%u\n",
                   (unsigned int)g_expected_count,
                   (unsigned int)PROBE_AU_MAX);
        return 0;
    }

    for (i = 0u; i < g_expected_count; i++) {
        g_source_pts_sorted[i] = g_source_pts[i];
    }
    for (i = 1u; i < g_expected_count; i++) {
        uint64_t key = g_source_pts_sorted[i];
        j = i;
        while (j > 0u && g_source_pts_sorted[j - 1u] > key) {
            g_source_pts_sorted[j] = g_source_pts_sorted[j - 1u];
            j--;
        }
        g_source_pts_sorted[j] = key;
    }
    log_printf("PREVIEW timing source_pts=%u clip_duration_us=%llu "
               "order=sorted_source_pts native90k_claim=probe_only "
               "audio_sync=submission_wall_anchor "
               "playback_latency_unknown=1 "
               "tag_order=unverified_for_pixels latency_claim=none\n",
               (unsigned int)g_expected_count,
               (unsigned long long)g_clip_duration_us);
    return 1;
}

static const char *pic_kind_name(PicKind kind)
{
    switch (kind) {
    case PIC_NORMAL:
        return "normal";
    case PIC_ZERO:
        return "zero";
    case PIC_STOP:
        return "stop";
    default:
        return "unknown";
    }
}

/* v15: hash exactly the 64 sampled raw bytes.  Each 32-bit word is consumed as
 * four explicit little-endian bytes, so the fingerprint is independent of the
 * host endianness and of the word rendering below. */
static uint64_t content_hash_words(const uint32_t *words)
{
    uint64_t hash = PROBE_FNV_OFFSET;
    uint32_t i;
    uint32_t b;

    for (i = 0u; i < PROBE_CONTENT_POINTS; i++) {
        uint32_t word = words[i];

        for (b = 0u; b < 4u; b++) {
            hash ^= (uint64_t)((word >> (8u * b)) & 0xFFu);
            hash *= PROBE_FNV_PRIME;
        }
    }
    return hash;
}

/* Read the fixed 8x2 interior grid with one 4-byte memcpy per point.  No
 * allocation, no full-frame scan/copy, no CPU render/CSC/scale, no cache
 * maintenance guess and no reordering by tag: the real payload is read in
 * place at the documented offsets. */
static uint64_t content_sample_slot(const uint8_t *payload, uint32_t *words,
                                    uint64_t *sample_us)
{
    uint64_t t0 = preview_now_us();
    uint64_t t1;
    uint64_t hash;
    uint32_t i = 0u;
    uint32_t row;

    for (row = 0u; row < PROBE_CONTENT_ROWS; row++) {
        uint32_t y = ((row + 1u) * PROBE_VISIBLE_HEIGHT) / 3u;
        uint32_t col;

        for (col = 0u; col < PROBE_CONTENT_COLS; col++) {
            uint32_t x = ((col + 1u) * PROBE_FRAME_WIDTH) / 9u;
            uint32_t offset =
                (y * PROBE_FRAME_WIDTH + x) * PROBE_PIXEL_BYTES;

            memcpy(&words[i], payload + offset, sizeof words[i]);
            i++;
        }
    }
    hash = content_hash_words(words);
    t1 = preview_now_us();
    if (t1 >= t0) {
        uint64_t elapsed = t1 - t0;

        if (sample_us != NULL) {
            *sample_us = elapsed;
        }
        g_preview_content.sample_total_us += elapsed;
        if (elapsed > g_preview_content.sample_us_max) {
            g_preview_content.sample_us_max = elapsed;
        }
    } else if (sample_us != NULL) {
        *sample_us = 0u;
    }
    return hash;
}

/* Compare against the previous real sample with an exact 16-word memcmp; hash
 * equality alone never counts as same.  v16 calls this once per real present,
 * in display-rank order, so the comparison order is display_rank and never
 * decode_arrival: the run is the number of consecutive displayed samples with
 * identical words including the current one, and an unchanging sample history
 * ends with run == shown_records.  outputs_seen is counted at decode arrival,
 * so a queued-but-unshown frame is never counted as shown. */
static uint32_t content_note_sample(const uint32_t *words)
{
    uint32_t same = 0u;
    uint32_t run;

    if (!g_preview_content.valid) {
        run = 1u;
    } else {
        g_preview_content.compared++;
        if (memcmp(words, g_preview_content.words,
                   sizeof g_preview_content.words) == 0) {
            same = 1u;
            g_preview_content.same_samples++;
            run = g_preview_content.same_run + 1u;
        } else {
            run = 1u;
        }
    }
    g_preview_content.same_run = run;
    if (run > g_preview_content.max_same_run) {
        g_preview_content.max_same_run = run;
    }
    memcpy(g_preview_content.words, words,
           sizeof g_preview_content.words);
    g_preview_content.valid = 1u;
    return same;
}

/* One short CONTENT record per real preview output, emitted only after the
 * timed presenter returned a real latch.  It is split into two physical lines
 * so each stays well below the 768-byte local log buffer; both carry the
 * identity fields and the 20-digit uint64 fields.  sample_us covers only the
 * 16 reads plus the FNV walk, never log formatting/flush. */
static void content_log_record(uint32_t ordinal, uint32_t au, PicKind kind,
                               uint64_t source_pts_us, uint32_t tag_upper,
                               uint32_t tag_lower, uint64_t fp,
                               const uint32_t *words, uint32_t same_samples,
                               uint32_t run, uint64_t sample_us,
                               uint32_t arrival_ordinal, uint32_t pool_slot)
{
    log_printf("CONTENT sample ordinal=%u au=%u kind=%s "
               "ordinal_source_pts_us=%llu tag_upper=%08X tag_lower=%08X "
               "tag_diag=1 fp=0x%llX same_samples=%u run=%u "
               "sample_us=%llu "
               "words0-7=%08X,%08X,%08X,%08X,%08X,%08X,%08X,%08X\n",
               (unsigned int)ordinal, (unsigned int)au,
               pic_kind_name(kind),
               (unsigned long long)source_pts_us,
               (unsigned int)tag_upper, (unsigned int)tag_lower,
               (unsigned long long)fp,
               (unsigned int)same_samples, (unsigned int)run,
               (unsigned long long)sample_us,
               (unsigned int)words[0], (unsigned int)words[1],
               (unsigned int)words[2], (unsigned int)words[3],
               (unsigned int)words[4], (unsigned int)words[5],
               (unsigned int)words[6], (unsigned int)words[7]);
    log_printf("CONTENT sample-words ordinal=%u au=%u kind=%s part=2/2 "
               "words8-15=%08X,%08X,%08X,%08X,%08X,%08X,%08X,%08X "
               "same_samples=%u sample_equal_not_fullframe=1 "
               "fullframe_equal=not_claimed pixel_order=not_claimed\n",
               (unsigned int)ordinal, (unsigned int)au,
               pic_kind_name(kind),
               (unsigned int)words[8], (unsigned int)words[9],
               (unsigned int)words[10], (unsigned int)words[11],
               (unsigned int)words[12], (unsigned int)words[13],
               (unsigned int)words[14], (unsigned int)words[15],
               (unsigned int)same_samples);
    log_printf("CONTENT order ordinal=%u display_rank=%u arrival_ordinal=%u "
               "pool_slot=%u au=%u tag_upper=%08X tag_lower=%08X "
               "origin=returned_tag_pixel_link "
               "pixel_tag_assoc=opening_samples_supported_not_general_sdk_guarantee\n",
               (unsigned int)ordinal, (unsigned int)(ordinal - 1u),
               (unsigned int)arrival_ordinal, (unsigned int)pool_slot,
               (unsigned int)au, (unsigned int)tag_upper,
               (unsigned int)tag_lower);
    g_preview_content.shown_records++;
}

/* Exactly one preview-phase CONTENT summary, called once from main after the
 * preview phase returns; normal end, START cancel and error paths all pass
 * through that point.  outputs_seen counts sampled real outputs;
 * shown_records counts CONTENT records emitted after a real latch.  It never
 * claims whole-frame equality, pixel order, POC or an LCD picture. */
static void content_summary_log(void)
{
    uint32_t not_shown;

    if (g_preview_content.summary_logged) {
        return;
    }
    g_preview_content.summary_logged = 1u;
    not_shown =
        g_preview_content.outputs_seen >= g_preview_content.shown_records
            ? g_preview_content.outputs_seen -
                  g_preview_content.shown_records
            : 0u;
    log_printf("CONTENT summary once=1 outputs_seen=%u shown_records=%u "
               "sampled_not_shown=%u compared=%u same_samples_count=%u "
               "same_sample_run=%u max_same_run=%u sample_total_us=%llu "
               "max_us=%llu algorithm=fnv1a64_over_64_raw_bytes "
               "hash_byte_order=little_endian_word_bytes "
               "sample_us_scope=read_plus_hash_only "
               "log_overhead_excluded=1 new_log_overhead_in_feed_wall=1 "
               "sample_equal_not_fullframe=1 fullframe_equal=not_claimed "
               "pixel_order=not_claimed lcd_picture=not_claimed "
               "poc_not_claimed=1 tag_order=unverified_for_pixels\n",
               (unsigned int)g_preview_content.outputs_seen,
               (unsigned int)g_preview_content.shown_records,
               (unsigned int)not_shown,
               (unsigned int)g_preview_content.compared,
               (unsigned int)g_preview_content.same_samples,
               (unsigned int)g_preview_content.same_run,
               (unsigned int)g_preview_content.max_same_run,
               (unsigned long long)g_preview_content.sample_total_us,
               (unsigned long long)g_preview_content.sample_us_max);
    log_printf("CONTENT summary-v16 once=1 comparison_order=display_rank "
               "arrival_order=decode_arrival outputs_seen_at_arrival=1 "
               "shown_only_after_present=1 cancelled_pending=%u "
               "sampled_not_shown=%u shown_records=%u "
               "pixel_tag_assoc=opening_samples_supported_not_general_sdk_guarantee "
               "enqueue_not_shown=1\n",
               (unsigned int)g_preview_content.cancelled_pending,
               (unsigned int)not_shown,
               (unsigned int)g_preview_content.shown_records);
}

static void meas_add(Measurement *m, PicKind kind, uint32_t upper,
                     uint32_t lower)
{
    uint64_t tag;
    uint32_t i;
    int found = 0;

    m->out_count++;
    if (kind == PIC_STOP) {
        m->stop_outputs++;
    } else if (kind == PIC_ZERO) {
        m->zero_outputs++;
    } else {
        m->normal_outputs++;
    }

    if (upper == PROBE_PTS_UNKNOWN && lower == PROBE_PTS_UNKNOWN) {
        m->unknown++;
        m->fail = 1;
        log_printf("PTS unknown kind=%s out_index=%u upper=0x%08X "
                   "lower=0x%08X\n",
                   pic_kind_name(kind), (unsigned int)(m->out_count - 1u),
                   (unsigned int)upper, (unsigned int)lower);
        return;
    }

    tag = ((uint64_t)upper << 32) | (uint64_t)lower;
    for (i = 0u; i < g_expected_count; i++) {
        if (!m->used[i] && g_expected_tags[i] == tag) {
            m->used[i] = 1u;
            found = 1;
            break;
        }
    }
    if (!found) {
        for (i = 0u; i < g_expected_count; i++) {
            if (g_expected_tags[i] == tag) {
                m->duplicate++;
                m->fail = 1;
                log_printf("PTS duplicate kind=%s tag=%08X:%08X "
                           "out_index=%u\n",
                           pic_kind_name(kind),
                           (unsigned int)(tag >> 32),
                           (unsigned int)tag,
                           (unsigned int)(m->out_count - 1u));
                return;
            }
        }
        m->extra++;
        m->fail = 1;
        log_printf("PTS extra kind=%s tag=%08X:%08X out_index=%u\n",
                   pic_kind_name(kind),
                   (unsigned int)(tag >> 32),
                   (unsigned int)tag,
                   (unsigned int)(m->out_count - 1u));
        return;
    }

    if (tag == g_expected_tags[PROBE_AU_MAX - 2u]) {
        if (kind == PIC_STOP) {
            m->last2_after[0] = 1;
        } else {
            m->last2_before[0] = 1;
        }
    }
    if (tag == g_expected_tags[PROBE_AU_MAX - 1u]) {
        if (kind == PIC_STOP) {
            m->last2_after[1] = 1;
        } else {
            m->last2_before[1] = 1;
        }
    }
}

static int meas_finish(Measurement *m, const char *case_name)
{
    uint32_t i;
    uint32_t missing = 0u;

    for (i = 0u; i < g_expected_count; i++) {
        if (!m->used[i]) {
            missing++;
        }
    }
    m->missing = missing;
    if (m->out_count != g_expected_count) {
        m->fail = 1;
    }
    if (missing != 0u) {
        m->fail = 1;
    }
    if (m->unknown != 0u || m->duplicate != 0u || m->extra != 0u ||
        m->zero_write != 0u || m->meta_bad != 0u ||
        m->backpressure != 0u || m->stop_budget != 0u) {
        m->fail = 1;
    }

    log_printf("MEASURE counts case=%s expected=%u out=%u normal=%u zero=%u "
               "stop=%u unknown=%u duplicate=%u extra=%u missing=%u\n",
               case_name,
               (unsigned int)g_expected_count,
               (unsigned int)m->out_count,
               (unsigned int)m->normal_outputs,
               (unsigned int)m->zero_outputs,
               (unsigned int)m->stop_outputs,
               (unsigned int)m->unknown,
               (unsigned int)m->duplicate,
               (unsigned int)m->extra,
               (unsigned int)m->missing);
    log_printf("MEASURE flags case=%s zero_write=%u meta_bad=%u "
               "backpressure=%u stop_calls=%u stop_budget=%u "
               "last2_before=%d/%d last2_after=%d/%d verdict=%s\n",
               case_name,
               (unsigned int)m->zero_write,
               (unsigned int)m->meta_bad,
               (unsigned int)m->backpressure,
               (unsigned int)m->stop_calls,
               (unsigned int)m->stop_budget,
               m->last2_before[0], m->last2_before[1],
               m->last2_after[0], m->last2_after[1],
               m->fail ? "FAIL" : "PASS");
    return m->fail ? 0 : 1;
}

static int slot_prepare(OutSlot *slot, int full_sentinel)
{
    if (slot == NULL || slot->block.base == NULL || slot->payload == NULL) {
        return 0;
    }
    memset(slot->block.base, PROBE_CANARY, PROBE_GUARD_BYTES);
    if (full_sentinel) {
        memset(slot->payload, PROBE_SENTINEL, PROBE_FRAME_BYTES);
    }
    memset(slot->payload + PROBE_FRAME_BYTES, PROBE_CANARY, PROBE_GUARD_BYTES);

    memset(&slot->pic, 0, sizeof slot->pic);
    slot->pic.size = (uint32_t)sizeof(SceAvcdecPicture);
    slot->pic.frame.pixelType = (uint32_t)SCE_AVCDEC_PIXELFORMAT_RGBA8888;
    slot->pic.frame.framePitch = PROBE_FRAME_WIDTH;
    slot->pic.frame.frameWidth = PROBE_FRAME_WIDTH;
    slot->pic.frame.frameHeight = PROBE_FRAME_HEIGHT;
    slot->pic.frame.pPicture[0] = slot->payload;
    slot->pic.frame.pPicture[1] = NULL;
    return 1;
}

static int slot_guard_ok(const OutSlot *slot, uint32_t *region,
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
        (slot->payload + PROBE_FRAME_BYTES);

    for (i = 0u; i < PROBE_GUARD_BYTES / 4u; i++) {
        if (pre[i] != PROBE_CANARY_WORD) {
            if (region != NULL) {
                *region = 0u;
            }
            if (offset != NULL) {
                *offset = i * 4u;
            }
            return 0;
        }
    }
    for (i = 0u; i < PROBE_GUARD_BYTES / 4u; i++) {
        if (post[i] != PROBE_CANARY_WORD) {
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

static void slot_scan(const OutSlot *slot, PixelProof *proof)
{
    const uint32_t *words;
    uint32_t count = PROBE_FRAME_BYTES / 4u;
    uint32_t changed = 0u;
    uint32_t first = 0xFFFFFFFFu;
    uint32_t digest = 2166136261u;
    uint32_t i;

    /* One complete byte copy out of the real UNCACHED decoder payload, then the
     * same full 522240-word walk on this ordinary process-BSS copy: no
     * sampling, no guard/expected/zero-write change and no byte conversion or
     * rewrite.  The copy is also the exact RGBA source for presentation, so
     * drawing never re-reads the payload word by word from UNCACHED memory. */
    memcpy(g_frame_scratch, slot->payload, PROBE_FRAME_BYTES);
    words = (const uint32_t *)(const void *)g_frame_scratch;
    for (i = 0u; i < count; i++) {
        uint32_t value = words[i];
        if (value != PROBE_SENTINEL_WORD) {
            if (changed == 0u) {
                first = i * 4u;
            }
            changed++;
        }
        if ((i & 127u) == 0u) {
            digest ^= value;
            digest *= 16777619u;
        }
    }
    proof->changed_words = changed;
    proof->first_change = first;
    proof->digest = digest;
}

/* -------------------------------------------------------------------------
 * v16 preview display-order pool helpers.
 *
 * Preview owns PROBE_OUT_POOL_SLOTS real physical output slots (same 2 MiB
 * PHYCONT_NC memblock, 4096-byte guards, pitch 960x544 as out0).  Each
 * sceAvcdecDecode/DecodeStop call still declares numOfElm == cap == 1 and
 * exactly one picture; only that picture pointer is rotated onto one free
 * slot.  A decoded picture keeps its slot until the real timed present has
 * returned and the GPU has finished, so presentation reads the real decoder
 * RGBA bytes in place: no full-frame copy, no cached duplicate, no reordering
 * by copying.
 *
 * The returned tag is the only image association used and it must map onto
 * exactly one display rank of the verified source time table
 * (pixel_tag_assoc=opening_samples_supported_not_general_sdk_guarantee; an
 * opening-sample association, not a general SDK guarantee).  Only
 * display_rank == next_display_rank is presented; anything unknown, duplicate
 * or out of range fails closed with the owner kept and no PTS guessed.
 * ---------------------------------------------------------------------- */

static int preview_pool_take(CaseRuntime *rt)
{
    uint32_t i;

    for (i = 0u; i < PROBE_OUT_POOL_SLOTS; i++) {
        if ((rt->preview_free_mask & (1u << i)) != 0u) {
            rt->preview_free_mask &= ~(1u << i);
            return (int)i;
        }
    }
    return -1;
}

static void preview_pool_put(CaseRuntime *rt, uint32_t slot_index)
{
    if (slot_index < PROBE_OUT_POOL_SLOTS) {
        rt->preview_free_mask |= 1u << slot_index;
    }
}

static PreviewPending *preview_pending_by_rank(CaseRuntime *rt, uint32_t rank)
{
    uint32_t i;

    for (i = 0u; i < PROBE_PREVIEW_QUEUE_SLOTS; i++) {
        if (rt->pending[i].valid && rt->pending[i].display_rank == rank) {
            return &rt->pending[i];
        }
    }
    return NULL;
}

/* Map one real returned tag onto exactly one display rank of the verified
 * source time table.  A tag that is unknown, present twice in the table, or
 * whose source PTS has no unique sorted position is refused: no rank and no
 * PTS is guessed. */
static int preview_tag_display_rank(uint32_t upper, uint32_t lower,
                                    uint32_t *rank_out, uint64_t *pts_out)
{
    uint64_t tag;
    uint32_t i;
    uint32_t match = g_expected_count;
    uint32_t rank = 0u;

    if (g_expected_count == 0u || rank_out == NULL || pts_out == NULL) {
        return 0;
    }
    if (upper == PROBE_PTS_UNKNOWN && lower == PROBE_PTS_UNKNOWN) {
        return 0;
    }
    tag = ((uint64_t)upper << 32) | (uint64_t)lower;
    for (i = 0u; i < g_expected_count; i++) {
        if (g_expected_tags[i] == tag) {
            if (match != g_expected_count) {
                return 0; /* the table names this tag twice: ambiguous */
            }
            match = i;
        }
    }
    if (match == g_expected_count) {
        return 0; /* returned tag is not in the expected source table */
    }
    for (i = 0u; i < g_expected_count; i++) {
        if (g_source_pts[i] < g_source_pts[match]) {
            rank++;
        } else if (i != match && g_source_pts[i] == g_source_pts[match]) {
            return 0; /* equal source PTS: this rank is not unique */
        }
    }
    if (rank >= g_expected_count ||
        g_source_pts_sorted[rank] != g_source_pts[match]) {
        return 0;
    }
    *rank_out = rank;
    *pts_out = g_source_pts[match];
    return 1;
}

static int preview_enqueue(CaseRuntime *rt, uint32_t slot_index, PicKind kind,
                           uint32_t au_index, uint32_t pts_upper,
                           uint32_t pts_lower);
static int preview_present_entry(CaseRuntime *rt, uint32_t entry_index);
static int preview_present_ready(CaseRuntime *rt);

static int process_picture(CaseRuntime *rt, uint32_t slot_index, PicKind kind,
                           uint32_t au_index)
{
    OutSlot *slot;
    PixelProof proof;
    uint32_t region = 0u;
    uint32_t offset = 0u;
    uint32_t pts_upper;
    uint32_t pts_lower;
    int meta_mismatch = 0;

    if (rt == NULL || rt->plan == NULL) {
        return -1;
    }
    if (slot_index >= (rt->plan->preview ? PROBE_OUT_POOL_SLOTS
                                        : rt->plan->cap)) {
        return -1;
    }
    slot = &rt->slots[slot_index];

    if (slot->pic.frame.pPicture[0] != (void *)slot->payload ||
        slot->pic.frame.pPicture[1] != NULL) {
        log_printf("OUT pointer-rewrite case=%s slot=%u p0=0x%08X "
                   "p1=0x%08X expected=0x%08X\n",
                   rt->plan->name, (unsigned int)slot_index,
                   (unsigned int)(uintptr_t)slot->pic.frame.pPicture[0],
                   (unsigned int)(uintptr_t)slot->pic.frame.pPicture[1],
                   (unsigned int)(uintptr_t)slot->payload);
        return -1;
    }
    if (!slot_guard_ok(slot, &region, &offset)) {
        log_printf("OUT guard-broken case=%s slot=%u region=%u offset=%u\n",
                   rt->plan->name, (unsigned int)slot_index,
                   (unsigned int)region, (unsigned int)offset);
        return -1;
    }

    if (rt->plan->preview) {
        /* Sync loop: the full-frame sentinel reset and the 522240-word scan are
         * deliberately off.  The guard canaries and the metadata checks remain;
         * no changed-word/zero-write proof is claimed in this phase. */
        memset(&proof, 0, sizeof proof);
    } else {
        slot_scan(slot, &proof);
    }
    pts_upper = slot->pic.info.pts.upper;
    pts_lower = slot->pic.info.pts.lower;

    if (!rt->plan->preview || preview_idx_logged(au_index)) {
        log_printf("OUT meta case=%s kind=%s au=%u slot=%u size=0x%X "
                   "pix=0x%X pitch=%u frame=%ux%u hv=%ux%u "
                   "crop=%u/%u/%u/%u pts=%08X:%08X tick=%u/%u ffr=%u%s\n",
                   rt->plan->name, pic_kind_name(kind),
                   (unsigned int)au_index, (unsigned int)slot_index,
                   (unsigned int)slot->pic.size,
                   (unsigned int)slot->pic.frame.pixelType,
                   (unsigned int)slot->pic.frame.framePitch,
                   (unsigned int)slot->pic.frame.frameWidth,
                   (unsigned int)slot->pic.frame.frameHeight,
                   (unsigned int)slot->pic.frame.horizontalSize,
                   (unsigned int)slot->pic.frame.verticalSize,
                   (unsigned int)slot->pic.frame.frameCropLeftOffset,
                   (unsigned int)slot->pic.frame.frameCropRightOffset,
                   (unsigned int)slot->pic.frame.frameCropTopOffset,
                   (unsigned int)slot->pic.frame.frameCropBottomOffset,
                   (unsigned int)pts_upper, (unsigned int)pts_lower,
                   (unsigned int)slot->pic.info.numUnitsInTick,
                   (unsigned int)slot->pic.info.timeScale,
                   (unsigned int)slot->pic.info.fixedFrameRateFlag,
                   rt->plan->preview
                       ? " tag_order=unverified_for_pixels"
                       : "");
    }
    if (rt->plan->preview) {
        if (preview_idx_logged(au_index)) {
            log_printf("OUT pixel case=%s kind=%s au=%u slot=%u audit=off "
                       "phase=sync_loop changed=unknown\n",
                       rt->plan->name, pic_kind_name(kind),
                       (unsigned int)au_index, (unsigned int)slot_index);
        }
    } else {
        log_printf("OUT pixel case=%s kind=%s au=%u slot=%u changed=%u "
                   "first=%u digest=0x%08X\n",
                   rt->plan->name, pic_kind_name(kind),
                   (unsigned int)au_index, (unsigned int)slot_index,
                   (unsigned int)proof.changed_words,
                   (unsigned int)proof.first_change,
                   (unsigned int)proof.digest);
    }

    if (slot->pic.size != (uint32_t)sizeof(SceAvcdecPicture) ||
        slot->pic.frame.pixelType !=
            (uint32_t)SCE_AVCDEC_PIXELFORMAT_RGBA8888 ||
        slot->pic.frame.framePitch != PROBE_FRAME_WIDTH ||
        slot->pic.frame.frameWidth != PROBE_FRAME_WIDTH ||
        slot->pic.frame.frameHeight != PROBE_FRAME_HEIGHT) {
        rt->meas.meta_bad++;
        rt->meas.fail = 1;
        meta_mismatch = 1;
        log_printf("OUT meta-mismatch case=%s slot=%u size=%u pix=%u "
                   "pitch=%u frame=%ux%u\n",
                   rt->plan->name, (unsigned int)slot_index,
                   (unsigned int)slot->pic.size,
                   (unsigned int)slot->pic.frame.pixelType,
                   (unsigned int)slot->pic.frame.framePitch,
                   (unsigned int)slot->pic.frame.frameWidth,
                   (unsigned int)slot->pic.frame.frameHeight);
    }
    if (!rt->plan->preview && proof.changed_words == 0u) {
        rt->meas.zero_write++;
        rt->meas.fail = 1;
        log_printf("OUT zero-pixel-write case=%s kind=%s slot=%u "
                   "pts=%08X:%08X\n",
                   rt->plan->name, pic_kind_name(kind),
                   (unsigned int)slot_index,
                   (unsigned int)pts_upper, (unsigned int)pts_lower);
    }

    meas_add(&rt->meas, kind, pts_upper, pts_lower);

    /* v10: ABC is pure measurement, so this display-only path is gated off by
     * g_phase_abc.  The code is retained unchanged for the non-ABC path; when
     * it does run, the bytes are the cached copy made by slot_scan, the
     * provider copies them again into private staging and calls sceGxmFinish
     * before returning, so the decoder slot reset/free in case_cleanup stays
     * safe.  v12: g_frame_scratch is only 64-byte aligned, so it never takes
     * the presenter's page-aligned direct-map path and keeps this copy
     * fallback.  It never changes case counts, expected tags, pacing or any
     * fps/sync claim. */
    if (!rt->plan->preview && !g_phase_abc && g_matrix_display_started &&
        !g_matrix_display_failed && !g_stop_all &&
        proof.changed_words > 0u && !meta_mismatch) {
        int vrc = avc_probe_video_present(g_frame_scratch, PROBE_FRAME_BYTES);
        if (vrc == AVC_PROBE_VIDEO_OK) {
            g_matrix_display_frames++;
            log_printf("MATRIX show case=%s kind=%s au=%u slot=%u "
                       "changed=%u frame=%u source=normal_process_scratch "
                       "display_only=1 fps_claim=none sync_claim=none\n",
                       rt->plan->name, pic_kind_name(kind),
                       (unsigned int)au_index, (unsigned int)slot_index,
                       (unsigned int)proof.changed_words,
                       (unsigned int)g_matrix_display_frames);
        } else {
            g_matrix_display_rawrc = avc_probe_video_last_rc();
            log_printf("MATRIX present-error case=%s kind=%s au=%u slot=%u "
                       "rc=%d last_sdk_rc=0x%08X no_fake_draw=1 no_retry=1 "
                       "abc_measure_continue=1 disabled=1 "
                       "owner=process_exit\n",
                       rt->plan->name, pic_kind_name(kind),
                       (unsigned int)au_index, (unsigned int)slot_index,
                       vrc, (unsigned int)g_matrix_display_rawrc);
            g_matrix_display_failed = 1;
        }
    }

    if (rt->plan->preview) {
        if (rt->preview_cancel || g_stop_all) {
            return 0;
        }
        if (meta_mismatch) {
            rt->preview_error = 1;
            log_printf("PREVIEW frame-refused case=%s reason=meta-mismatch "
                       "pixel_audit=off no_fake_frame=1\n",
                       rt->plan->name);
            return -1;
        }
        return preview_enqueue(rt, slot_index, kind, au_index, pts_upper,
                               pts_lower);
    }
    return 0;
}

/* v16: present exactly one queued entry.  The body below is the v15 sync-loop
 * present/pacing code with unchanged structure; slot/kind/au/tag now come from
 * the real returned output that was enqueued at arrival, and the ordinal is
 * the source display rank (g_preview_ordinal == display_rank here), never the
 * decode-arrival order. */
static int preview_present_entry(CaseRuntime *rt, uint32_t entry_index)
{
    PreviewPending *entry;
    OutSlot *slot;
    PicKind kind;
    uint32_t au_index;
    uint32_t pts_upper;
    uint32_t pts_lower;
    uint32_t display_rank;
    uint32_t content_words[PROBE_CONTENT_POINTS] = {0};
    uint64_t content_fp = 0u;
    uint64_t content_sample_us = 0u;
    uint32_t content_same = 0u;
    uint32_t content_run = 0u;
    uint64_t frame_pts = 0u;
    uint64_t source_interval_us;
    int meta_mismatch = 0;

    if (rt == NULL || rt->plan == NULL ||
        entry_index >= PROBE_PREVIEW_QUEUE_SLOTS) {
        return -1;
    }
    entry = &rt->pending[entry_index];
    if (!entry->valid || entry->slot_index >= PROBE_OUT_POOL_SLOTS) {
        return -1;
    }
    slot = &rt->slots[entry->slot_index];
    kind = entry->kind;
    au_index = entry->au_index;
    pts_upper = entry->tag_upper;
    pts_lower = entry->tag_lower;
    display_rank = entry->display_rank;
    if (display_rank != g_preview_ordinal ||
        display_rank != rt->preview_next_rank) {
        rt->preview_error = 1;
        rt->preview_error_rc = 0;
        log_printf("QUEUE rank-out-of-step case=%s display_rank=%u "
                   "ordinal=%u next_display_rank=%u owner_kept=1 "
                   "no_present=1\n",
                   rt->plan->name, (unsigned int)display_rank,
                   (unsigned int)g_preview_ordinal,
                   (unsigned int)rt->preview_next_rank);
        return -1;
    }
    if (slot->pic.frame.pPicture[0] != (void *)slot->payload ||
        slot->pic.frame.pPicture[1] != NULL ||
        entry->pic.frame.pPicture[0] != (void *)slot->payload) {
        rt->preview_error = 1;
        rt->preview_error_rc = 0;
        log_printf("QUEUE slot-rewrite case=%s display_rank=%u pool_slot=%u "
                   "owner_kept=1 no_present=1\n",
                   rt->plan->name, (unsigned int)display_rank,
                   (unsigned int)entry->slot_index);
        return -1;
    }
    if (!slot_guard_ok(slot, NULL, NULL)) {
        rt->preview_error = 1;
        rt->preview_error_rc = 0;
        log_printf("QUEUE slot-guard case=%s display_rank=%u pool_slot=%u "
                   "owner_kept=1 no_present=1\n",
                   rt->plan->name, (unsigned int)display_rank,
                   (unsigned int)entry->slot_index);
        return -1;
    }
    meta_mismatch = entry->pic.size != (uint32_t)sizeof(SceAvcdecPicture) ||
                    entry->pic.frame.pixelType !=
                        (uint32_t)SCE_AVCDEC_PIXELFORMAT_RGBA8888 ||
                    entry->pic.frame.framePitch != PROBE_FRAME_WIDTH ||
                    entry->pic.frame.frameWidth != PROBE_FRAME_WIDTH ||
                    entry->pic.frame.frameHeight != PROBE_FRAME_HEIGHT;
    if (rt->plan->preview) {
        uint64_t target_us;
        uint64_t now_before_us;
        uint64_t wait_requested_us;
        uint64_t present_t0;
        uint64_t present_us;
        uint64_t now_after_us;
        uint64_t late_us;
        uint64_t latch_return_interval_us;
        uint64_t audio_vs_latch_us;
        int latch_interval_valid;
        uint64_t anchor_diff_us = 0u;
        const char *clock_origin;
        int fallback = 0;
        int anchor_valid;
        int log_this;
        int vrc;

        if (rt->preview_cancel || g_stop_all) {
            return 0;
        }
        if (meta_mismatch) {
            rt->preview_error = 1;
            log_printf("PREVIEW frame-refused case=%s reason=meta-mismatch "
                       "pixel_audit=off no_fake_frame=1\n",
                       rt->plan->name);
            return -1;
        }
        /* v16: the 16-point, 64-byte sample was taken once at decode arrival;
         * only its words/fp/sample_us were queued.  The real RGBA bytes stay in
         * this owned slot and are read in place by the timed presenter.
         * Comparison and the CONTENT record happen here, after a real latch, in
         * display-rank order. */
        content_fp = entry->fp;
        content_sample_us = entry->sample_us;
        memcpy(content_words, entry->words, sizeof content_words);
        content_same = content_note_sample(content_words);
        content_run = g_preview_content.same_run;
        log_this = preview_idx_logged(g_preview_ordinal);
        source_interval_us = preview_hold_us(pts_upper, pts_lower,
                                             g_preview_ordinal, &frame_pts,
                                             &fallback);
        if (frame_pts != entry->source_pts_us) {
            rt->preview_error = 1;
            rt->preview_error_rc = 0;
            log_printf("QUEUE rank-pts-mismatch case=%s display_rank=%u "
                       "rank_pts_us=%llu queued_pts_us=%llu hard_fail=1 "
                       "no_present=1\n",
                       rt->plan->name, (unsigned int)display_rank,
                       (unsigned long long)frame_pts,
                       (unsigned long long)entry->source_pts_us);
            return -1;
        }
        preview_audio_snapshot_log(g_preview_ordinal);
        if (g_preview_presented &&
            g_preview_nominal_us >
                UINT64_MAX - g_preview_last_interval_us) {
            rt->preview_error = 1;
            rt->preview_error_rc = 0;
            log_printf("PREVIEW timeline-overflow frame=%u nominal_us=%llu "
                       "interval_us=%llu local_error=1 no_sdk_rc=1 "
                       "stop=1\n",
                       (unsigned int)g_preview_ordinal,
                       (unsigned long long)g_preview_nominal_us,
                       (unsigned long long)g_preview_last_interval_us);
            return -1;
        }
        if (g_preview_presented) {
            g_preview_nominal_us += g_preview_last_interval_us;
        }
        g_preview_last_interval_us = source_interval_us;
        if (g_preview_origin_us > UINT64_MAX - g_preview_nominal_us) {
            rt->preview_error = 1;
            rt->preview_error_rc = 0;
            log_printf("PREVIEW timeline-overflow frame=%u origin_us=%llu "
                       "nominal_us=%llu local_error=1 no_sdk_rc=1 "
                       "stop=1\n",
                       (unsigned int)g_preview_ordinal,
                       (unsigned long long)g_preview_origin_us,
                       (unsigned long long)g_preview_nominal_us);
            return -1;
        }
        target_us = g_preview_origin_us + g_preview_nominal_us;
        now_before_us = preview_now_us();
        wait_requested_us = target_us > now_before_us
                                ? target_us - now_before_us
                                : 0u;
        g_preview_pacing.wait_requested_us += wait_requested_us;
        clock_origin = g_preview_origin_anchor
                           ? "submission_wall_anchor"
                           : "monotonic_wall_fallback";
        if (log_this) {
            log_printf("PREVIEW present-target ordinal=%u kind=%s au=%u "
                       "source_pts_us=%llu source_interval_us=%llu "
                       "target_us=%llu wall_before_us=%llu requested_us=%llu "
                       "timed_present=1 pre_present_wait=0 "
                       "tag_diag=%s%s tag_order=unverified_for_pixels "
                       "clock_origin=%s playback_latency_unknown=1\n",
                       (unsigned int)(g_preview_ordinal + 1u),
                       pic_kind_name(kind), (unsigned int)au_index,
                       (unsigned long long)frame_pts,
                       (unsigned long long)source_interval_us,
                       (unsigned long long)target_us,
                       (unsigned long long)now_before_us,
                       (unsigned long long)wait_requested_us,
                       fallback ? "returned_tag_unknown_or_unmatched"
                                : "returned_tag_matched_expected",
                       fallback ? " native_tag_unproven=1 no_sync_claim=1"
                                : "",
                       clock_origin);
        }
        /* v14: no pre-present sleep.  Waiting to the target here would push
         * the NEXTFRAME submission past its own vblank slot, which is the phase
         * error v13 measured.  The timed presenter draws, ends the scene and
         * finishes the GPU first and only then waits for the real slot, so
         * main's own wait component is zero; present_us below already contains
         * copy+draw+finish+slot_wait+latch and nothing is subtracted twice. */
        present_t0 = preview_now_us();
        /* Sync loop: the decoder payload is handed to the timed presenter.  It
         * maps the payload once for GPU READ and builds the texture on it
         * (path=direct_texture); only a map/texture-init failure takes the
         * copied-staging fallback with its real rc logged.  A return means the
         * GPU no longer reads the payload; the owner memblock is released only
         * after avc_probe_video_release_payload() succeeds in case_cleanup. */
        vrc = avc_probe_video_present_timed(slot->payload, PROBE_FRAME_BYTES,
                                            frame_pts, target_us,
                                            preview_poll_start, NULL);
        now_after_us = preview_now_us();
        present_us = now_after_us >= present_t0
                         ? now_after_us - present_t0
                         : 0u;
        g_preview_pacing.present_us += present_us;
        if (vrc == AVC_PROBE_VIDEO_CANCELLED) {
            /* START during the timed slot wait is a normal cancel: nothing was
             * published for this frame and no frame counter moved. */
            rt->preview_cancel = 1;
            g_preview_cancel = 1;
            log_printf("PREVIEW timed-present cancel frame=%u "
                       "normal_cancel=1 sdk_error=0 publish=0 "
                       "framecount_unchanged=1 present_us=%llu "
                       "cleanup=normal\n",
                       (unsigned int)g_preview_ordinal,
                       (unsigned long long)present_us);
            return 0;
        }
        if (vrc != AVC_PROBE_VIDEO_OK) {
            rt->preview_error = 1;
            rt->preview_error_rc = vrc;
            log_printf("PREVIEW present-error frame=%u rc=%d "
                       "last_sdk_rc=0x%08X stop=1 retained=1\n",
                       (unsigned int)g_preview_ordinal, vrc,
                       (unsigned int)avc_probe_video_last_rc());
            (void)avc_probe_video_finish();
            return -1;
        }
        late_us = now_after_us > target_us ? now_after_us - target_us : 0u;
        /* Real latch-to-latch wall interval and the audio submission-anchor
         * offset are observations only: the anchor is the first committed
         * Output submission wall clock, so this offset is neither a playback
         * latency nor an A/V sync measurement. */
        latch_return_interval_us = 0u;
        latch_interval_valid = 0;
        if (g_preview_last_latch_return_valid &&
            now_after_us >= g_preview_last_latch_return_us) {
            latch_return_interval_us =
                now_after_us - g_preview_last_latch_return_us;
            latch_interval_valid = 1;
        }
        g_preview_last_latch_return_us = now_after_us;
        g_preview_last_latch_return_valid = 1;
        audio_vs_latch_us = 0u;
        if (g_preview_origin_anchor && g_preview_audio_anchor_valid &&
            now_after_us >= g_preview_audio_anchor_us) {
            audio_vs_latch_us = now_after_us - g_preview_audio_anchor_us;
        }
        g_preview_presented = 1;
        g_preview_ordinal = display_rank + 1u;
        rt->preview_next_rank = display_rank + 1u;
        rt->preview_presents++;
        g_preview_frames++;
        /* Real latch happened: this is the only place a CONTENT sample record
         * is emitted.  Cancel and present-error paths returned above, so a
         * sampled-but-not-shown output never gets a CONTENT record; the
         * summary reports that difference separately. */
        content_log_record(g_preview_ordinal, au_index, kind, frame_pts,
                           pts_upper, pts_lower, content_fp, content_words,
                           content_same, content_run, content_sample_us,
                           entry->arrival_ordinal, entry->slot_index);
        if (fallback) {
            g_preview_fallback++;
        } else {
            g_preview_tagged++;
        }
        anchor_valid = g_preview_origin_anchor &&
                       g_preview_audio_anchor_valid;
        if (anchor_valid) {
            uint64_t wall_since_anchor =
                now_after_us >= g_preview_audio_anchor_us
                    ? now_after_us - g_preview_audio_anchor_us
                    : 0u;

            anchor_diff_us = wall_since_anchor >= frame_pts
                                 ? wall_since_anchor - frame_pts
                                 : frame_pts - wall_since_anchor;
        }
        if (log_this) {
            log_printf("PLAY frame-post frame=%u loop=%u kind=%s au=%u "
                       "target_us=%llu wall_after_us=%llu late_us=%llu "
                       "deadline_missed=%d requested_us=%llu present_us=%llu "
                       "latch_return_interval_us=%llu "
                       "latch_interval_valid=%d "
                       "audio_submission_vs_latch_return_us=%llu "
                       "latch_offset_observation_only=1 "
                       "tag_order=unverified_for_pixels clock_origin=%s "
                       "pre_present_wait=0 slot_wait_inside_present=1 "
                       "late_is_deadline_miss_not_fps=1 "
                       "submitted_clock_only=1 played_claim=none\n",
                       (unsigned int)g_preview_ordinal,
                       (unsigned int)g_preview_loops, pic_kind_name(kind),
                       (unsigned int)au_index,
                       (unsigned long long)target_us,
                       (unsigned long long)now_after_us,
                       (unsigned long long)late_us,
                       late_us > 0u ? 1 : 0,
                       (unsigned long long)wait_requested_us,
                       (unsigned long long)present_us,
                       (unsigned long long)latch_return_interval_us,
                       latch_interval_valid,
                       (unsigned long long)audio_vs_latch_us,
                       clock_origin);
        }
        if (!anchor_valid && !g_preview_audio_fallback_logged) {
            log_printf("PREVIEW sync=none reason=%s "
                       "video_pacing=monotonic_wall_targets "
                       "owner=shutdown tag_order=unverified_for_pixels\n",
                       g_preview_audio_anchor_valid
                           ? "audio_anchor_late_ignored"
                           : "audio_anchor_unavailable");
            g_preview_audio_fallback_logged = 1;
        }
        preview_pacing_note(late_us, anchor_diff_us, anchor_valid);
        if (g_stop_all || rt->preview_cancel) {
            return 0;
        }
        /* v16: the real timed present returned OK, so the GPU already finished
         * reading this exact payload.  Only now does the physical slot return
         * to the free list and the queue entry disappear. */
        entry->valid = 0u;
        rt->preview_pending--;
        preview_pool_put(rt, entry->slot_index);
        if (preview_idx_logged(entry->display_rank)) {
            log_printf("QUEUE dequeue display_rank=%u arrival_ordinal=%u "
                       "au=%u pool_slot=%u pending=%u free_mask=0x%X "
                       "next_display_rank=%u shown=1\n",
                       (unsigned int)entry->display_rank,
                       (unsigned int)entry->arrival_ordinal,
                       (unsigned int)entry->au_index,
                       (unsigned int)entry->slot_index,
                       (unsigned int)rt->preview_pending,
                       (unsigned int)rt->preview_free_mask,
                       (unsigned int)rt->preview_next_rank);
        }
    }
    return 0;
}

/* v16 arrival side: one real decoder output is sampled once (64 bytes), its
 * small metadata is queued together with the owned slot, and the display-rank
 * drain runs immediately afterwards.  Nothing here presents out of order,
 * copies RGBA or guesses a PTS. */
static int preview_enqueue(CaseRuntime *rt, uint32_t slot_index, PicKind kind,
                           uint32_t au_index, uint32_t pts_upper,
                           uint32_t pts_lower)
{
    PreviewPending *p = NULL;
    uint32_t i;
    uint32_t display_rank = 0u;
    uint64_t source_pts_us = 0u;
    uint64_t sample_us = 0u;
    uint64_t fp;
    uint32_t words[PROBE_CONTENT_POINTS];

    memset(words, 0, sizeof words);
    if (rt == NULL || rt->plan == NULL) {
        return -1;
    }
    if (slot_index >= PROBE_OUT_POOL_SLOTS ||
        slot_index != rt->preview_inflight_slot) {
        rt->preview_error = 1;
        rt->preview_error_rc = 0;
        log_printf("QUEUE slot-unexpected case=%s slot=%u inflight=%u "
                   "hard_fail=1 owner_kept=1 no_present=1\n",
                   rt->plan->name, (unsigned int)slot_index,
                   (unsigned int)rt->preview_inflight_slot);
        return -1;
    }
    if (!preview_tag_display_rank(pts_upper, pts_lower, &display_rank,
                                  &source_pts_us)) {
        rt->preview_tag_fail++;
        rt->preview_error = 1;
        rt->preview_error_rc = 0;
        log_printf("QUEUE tag-unmapped case=%s kind=%s au=%u pool_slot=%u "
                   "tag=%08X:%08X display_rank=unknown "
                   "pixel_tag_assoc=opening_samples_supported_not_general_sdk_guarantee "
                   "no_guess_pts=1 owner_kept=1 hard_fail=1\n",
                   rt->plan->name, pic_kind_name(kind),
                   (unsigned int)au_index, (unsigned int)slot_index,
                   (unsigned int)pts_upper, (unsigned int)pts_lower);
        return -1;
    }
    if (display_rank < rt->preview_next_rank ||
        preview_pending_by_rank(rt, display_rank) != NULL) {
        rt->preview_rank_conflict++;
        rt->preview_error = 1;
        rt->preview_error_rc = 0;
        log_printf("QUEUE rank-conflict case=%s kind=%s au=%u pool_slot=%u "
                   "display_rank=%u next_display_rank=%u pending=%u "
                   "duplicate_or_already_presented=1 owner_kept=1 "
                   "hard_fail=1\n",
                   rt->plan->name, pic_kind_name(kind),
                   (unsigned int)au_index, (unsigned int)slot_index,
                   (unsigned int)display_rank,
                   (unsigned int)rt->preview_next_rank,
                   (unsigned int)rt->preview_pending);
        return -1;
    }
    for (i = 0u; i < PROBE_PREVIEW_QUEUE_SLOTS; i++) {
        if (!rt->pending[i].valid) {
            p = &rt->pending[i];
            break;
        }
    }
    if (p == NULL) {
        rt->preview_overflow++;
        rt->preview_error = 1;
        rt->preview_error_rc = 0;
        log_printf("QUEUE queue-full case=%s kind=%s au=%u pool_slot=%u "
                   "display_rank=%u pending=%u pool_slots=%u no_overwrite=1 "
                   "owner_kept=1 hard_fail=1\n",
                   rt->plan->name, pic_kind_name(kind),
                   (unsigned int)au_index, (unsigned int)slot_index,
                   (unsigned int)display_rank,
                   (unsigned int)rt->preview_pending,
                   (unsigned int)PROBE_OUT_POOL_SLOTS);
        return -1;
    }
    /* The only preview payload read: the fixed 16-point, 64-byte sample.  The
     * RGBA frame itself stays in this owned pool slot. */
    fp = content_sample_slot(rt->slots[slot_index].payload, words, &sample_us);
    g_preview_content.outputs_seen++;
    p->pic = rt->slots[slot_index].pic;
    p->valid = 1u;
    p->slot_index = slot_index;
    p->au_index = au_index;
    p->display_rank = display_rank;
    p->tag_upper = pts_upper;
    p->tag_lower = pts_lower;
    p->source_pts_us = source_pts_us;
    p->kind = kind;
    p->fp = fp;
    p->sample_us = sample_us;
    memcpy(p->words, words, sizeof p->words);
    p->arrival_ordinal = rt->preview_outputs + 1u;
    rt->preview_outputs = p->arrival_ordinal;
    rt->preview_enqueued++;
    rt->preview_pending++;
    if (rt->preview_pending > rt->preview_max_pending) {
        rt->preview_max_pending = rt->preview_pending;
    }
    rt->preview_inflight_slot = PROBE_SLOT_NONE;
    if (preview_idx_logged(p->arrival_ordinal) ||
        preview_idx_logged(display_rank)) {
        log_printf("QUEUE enqueue arrival_ordinal=%u display_rank=%u au=%u "
                   "kind=%s pool_slot=%u tag=%08X:%08X source_pts_us=%llu "
                   "fp=0x%llX pending=%u free_mask=0x%X "
                   "next_display_rank=%u sampled_at_arrival=1 rgba_copy=0\n",
                   (unsigned int)p->arrival_ordinal,
                   (unsigned int)display_rank, (unsigned int)au_index,
                   pic_kind_name(kind), (unsigned int)slot_index,
                   (unsigned int)pts_upper, (unsigned int)pts_lower,
                   (unsigned long long)source_pts_us,
                   (unsigned long long)fp,
                   (unsigned int)rt->preview_pending,
                   (unsigned int)rt->preview_free_mask,
                   (unsigned int)rt->preview_next_rank);
    }
    return preview_present_ready(rt);
}

/* Drain every queued frame whose display rank is exactly next_display_rank.
 * One decode round may therefore present more than one real frame; nothing is
 * presented early, skipped or invented. */
static int preview_present_ready(CaseRuntime *rt)
{
    while (rt->preview_pending > 0u && !rt->preview_cancel && !g_stop_all) {
        PreviewPending *p = preview_pending_by_rank(rt, rt->preview_next_rank);
        uint32_t index;
        int rc;

        if (p == NULL) {
            break; /* the next display rank has not been decoded yet */
        }
        index = (uint32_t)(p - rt->pending);
        rc = preview_present_entry(rt, index);
        if (rc != 0) {
            return rc;
        }
        if (rt->preview_cancel || g_stop_all) {
            break;
        }
        if (rt->pending[index].valid &&
            rt->pending[index].display_rank == rt->preview_next_rank) {
            rt->preview_error = 1;
            rt->preview_error_rc = 0;
            log_printf("QUEUE no-progress case=%s display_rank=%u "
                       "next_display_rank=%u pending=%u hard_fail=1\n",
                       rt->plan->name,
                       (unsigned int)rt->pending[index].display_rank,
                       (unsigned int)rt->preview_next_rank,
                       (unsigned int)rt->preview_pending);
            return -1;
        }
    }
    return 0;
}

typedef enum DecodeCallResult {
    DECODE_CALL_OK = 0,
    DECODE_CALL_SDK_REJECT = 1,
    DECODE_CALL_UNSAFE = 2
} DecodeCallResult;

static int decode_call(CaseRuntime *rt, const SceAvcdecAu *au, PicKind kind,
                       uint32_t au_index)
{
    SceAvcdecArrayPicture *array;
    uint32_t i;
    uint32_t num_out;
    uint32_t region = 0u;
    uint32_t offset = 0u;
    uint64_t decode_t0;
    uint64_t decode_t1;
    int rc;

    if (rt == NULL || rt->plan == NULL) {
        return DECODE_CALL_UNSAFE;
    }
    if (g_stop_all) {
        return DECODE_CALL_UNSAFE;
    }
    if (rt->plan->cap == 0u || rt->plan->cap > PROBE_OUT_SLOTS) {
        return DECODE_CALL_UNSAFE;
    }
    if (rt->plan->preview) {
        /* v16: every Decode/Stop call still declares numOfElm == cap == 1 and
         * exactly one output picture.  Only that single picture pointer is
         * rotated onto one free physical pool slot; the decoder still writes
         * into caller-owned PHYCONT_NC memory with both guards intact. */
        int slot_index = preview_pool_take(rt);

        if (slot_index < 0) {
            rt->preview_overflow++;
            rt->preview_error = 1;
            rt->preview_error_rc = 0;
            log_printf("QUEUE pool-exhausted case=%s kind=%s au=%u "
                       "free_mask=0x%X pending=%u next_display_rank=%u "
                       "hard_fail=1 no_overwrite=1 no_drop=1\n",
                       rt->plan->name, pic_kind_name(kind),
                       (unsigned int)au_index,
                       (unsigned int)rt->preview_free_mask,
                       (unsigned int)rt->preview_pending,
                       (unsigned int)rt->preview_next_rank);
            return DECODE_CALL_UNSAFE;
        }
        rt->preview_inflight_slot = (uint32_t)slot_index;
        rt->pics[0] = &rt->slots[slot_index].pic;
        if (!slot_prepare(&rt->slots[slot_index], 0)) {
            log_printf("DECODE prepare-failed case=%s slot=%u\n",
                       rt->plan->name, (unsigned int)slot_index);
            return DECODE_CALL_UNSAFE;
        }
    } else {
        for (i = 0u; i < rt->plan->cap; i++) {
            if (!slot_prepare(&rt->slots[i], 1)) {
                log_printf("DECODE prepare-failed case=%s slot=%u\n",
                           rt->plan->name, (unsigned int)i);
                return DECODE_CALL_UNSAFE;
            }
        }
    }

    array = &rt->array;
    array->numOfOutput = 0u;
    array->numOfElm = rt->plan->cap;
    array->pPicture = rt->pics;

    if (g_stop_all) {
        return DECODE_CALL_UNSAFE;
    }
    decode_t0 = preview_now_us();
    if (kind == PIC_STOP) {
        rc = sceAvcdecDecodeStop(&rt->ctrl, array);
    } else {
        rc = sceAvcdecDecode(&rt->ctrl, au, array);
    }
    decode_t1 = preview_now_us();
    if (rt->plan->preview && kind == PIC_NORMAL) {
        g_preview_frame_decode_us = decode_t1 - decode_t0;
        g_preview_pacing.video_decode_us += g_preview_frame_decode_us;
    }
    if (!rt->plan->preview || kind == PIC_STOP ||
        preview_idx_logged(au_index)) {
        log_printf("DECODE case=%s kind=%s au=%u rc=0x%08X numOut=%u "
                   "numElm=%u\n",
                   rt->plan->name, pic_kind_name(kind),
                   (unsigned int)au_index, (unsigned int)rc,
                   (unsigned int)array->numOfOutput,
                   (unsigned int)array->numOfElm);
    }
    if (g_stop_all) {
        return DECODE_CALL_UNSAFE;
    }
    if (rc != 0) {
        /* A real SDK rejection is a measured result for this case, not a
         * local/ownership/unsafe failure.  The case cell stops feeding and
         * cleans up; the matrix continues with the next case. */
        log_printf("DECODE sdk-rejected case=%s kind=%s rc_nonzero=1 "
                   "rc=0x%08X numOut=%u local_unsafe=0 "
                   "measure_result=1 continue_next=1\n",
                   rt->plan->name, pic_kind_name(kind), (unsigned int)rc,
                   (unsigned int)array->numOfOutput);
        return DECODE_CALL_SDK_REJECT;
    }
    if (array->numOfElm != rt->plan->cap ||
        array->pPicture != rt->pics) {
        log_printf("DECODE array-rewrite case=%s numElm=%u "
                   "pPicture=0x%08X expected=0x%08X\n",
                   rt->plan->name, (unsigned int)array->numOfElm,
                   (unsigned int)(uintptr_t)array->pPicture,
                   (unsigned int)(uintptr_t)rt->pics);
        return DECODE_CALL_UNSAFE;
    }
    if (array->numOfOutput > rt->plan->cap) {
        log_printf("DECODE numOut-over-cap case=%s numOut=%u cap=%u\n",
                   rt->plan->name, (unsigned int)array->numOfOutput,
                   (unsigned int)rt->plan->cap);
        return DECODE_CALL_UNSAFE;
    }
    for (i = 0u; i < rt->plan->cap; i++) {
        if (array->pPicture[i] != rt->pics[i]) {
            log_printf("DECODE picture-pointer-rewrite case=%s index=%u "
                       "actual=0x%08X expected=0x%08X\n",
                       rt->plan->name, (unsigned int)i,
                       (unsigned int)(uintptr_t)array->pPicture[i],
                       (unsigned int)(uintptr_t)rt->pics[i]);
            return DECODE_CALL_UNSAFE;
        }
    }

    /* Check every active guard before any payload read, including a call that
     * reports numOut == 0.  This keeps an undeclared overflow from surviving
     * until the next reset. */
    if (rt->plan->preview) {
        if (rt->preview_inflight_slot >= PROBE_OUT_POOL_SLOTS ||
            !slot_guard_ok(&rt->slots[rt->preview_inflight_slot], &region,
                           &offset)) {
            log_printf("DECODE guard-broken case=%s kind=%s slot=%u "
                       "region=%u offset=%u\n",
                       rt->plan->name, pic_kind_name(kind),
                       (unsigned int)rt->preview_inflight_slot,
                       (unsigned int)region, (unsigned int)offset);
            return DECODE_CALL_UNSAFE;
        }
    } else {
        for (i = 0u; i < rt->plan->cap; i++) {
            if (!slot_guard_ok(&rt->slots[i], &region, &offset)) {
                log_printf("DECODE guard-broken case=%s kind=%s slot=%u "
                           "region=%u offset=%u\n",
                           rt->plan->name, pic_kind_name(kind),
                           (unsigned int)i, (unsigned int)region,
                           (unsigned int)offset);
                return DECODE_CALL_UNSAFE;
            }
        }
    }

    num_out = array->numOfOutput;
    if (rt->plan->preview) {
        /* The only output picture is the one already pointed at the in-flight
         * pool slot; the returned array/picture pointers are checked above, so
         * no other slot can be the source of this output. */
        if (num_out == 1u) {
            if (process_picture(rt, rt->preview_inflight_slot, kind,
                                au_index) != 0) {
                return DECODE_CALL_UNSAFE;
            }
        } else {
            /* No picture was written; this slot never entered the queue. */
            preview_pool_put(rt, rt->preview_inflight_slot);
            rt->preview_inflight_slot = PROBE_SLOT_NONE;
        }
        return DECODE_CALL_OK;
    }
    for (i = 0u; i < num_out; i++) {
        if (process_picture(rt, i, kind, au_index) != 0) {
            return DECODE_CALL_UNSAFE;
        }
        if (rt->preview_cancel) {
            return DECODE_CALL_OK;
        }
        if (g_stop_all) {
            return DECODE_CALL_UNSAFE;
        }
    }
    return DECODE_CALL_OK;
}

static int decode_available(CaseRuntime *rt, const char *when,
                            uint32_t au_index)
{
    int rc;

    if (rt == NULL || rt->plan == NULL || when == NULL) {
        return -1;
    }
    if (g_stop_all) {
        return -1;
    }
    rc = sceAvcdecDecodeAvailableSize(&rt->ctrl);
    if (!rt->plan->preview || preview_idx_logged(au_index)) {
        log_printf("AVAIL case=%s au=%u when=%s rc=0x%08X\n",
                   rt->plan->name, (unsigned int)au_index, when,
                   (unsigned int)rc);
    }
    if (g_stop_all) {
        return -1;
    }
    return rc;
}

static FeedResult feed_sdk_reject(CaseRuntime *rt, const char *stage,
                                  int rc, uint32_t index)
{
    if (rt == NULL || rt->plan == NULL) {
        return FEED_ABORT;
    }
    rt->meas.fail = 1;
    log_printf("CASE sdk-reject case=%s stage=%s au=%u rc=%d "
               "rc_hex=0x%08X measure_result=1 local_unsafe=0 "
               "cleanup_continue=1\n",
               rt->plan->name, stage, (unsigned int)index, rc,
               (unsigned int)rc);
    return FEED_MEAS_FAIL;
}

static FeedResult feed_one_body(CaseRuntime *rt, MovieStore *store,
                                uint8_t *es_buf, uint32_t index)
{
    MovieStorePacket packet;
    MovieStoreStatus status;
    MovieStoreResult result;
    SceAvcdecAu au;
    uint32_t bytes = 0u;
    uint64_t tag;
    uint32_t tag_upper;
    uint32_t tag_lower;
    int available;

    if (rt == NULL || rt->plan == NULL || store == NULL || es_buf == NULL ||
        index >= g_expected_count) {
        return FEED_ABORT;
    }
    if (g_stop_all) {
        return FEED_ABORT;
    }

    memset(&packet, 0, sizeof packet);
    memset(&status, 0, sizeof status);
    result = movie_store_get_packet(store, MOVIE_STORE_TRACK_VIDEO, index,
                                    &packet, &status);
    if (result != MOVIE_STORE_OK) {
        log_printf("FEED get_packet index=%u result=%d native=0x%08X\n",
                   (unsigned int)index, (int)result,
                   (unsigned int)status.native_error);
        return FEED_ABORT;
    }
    if (packet.size == 0u ||
        packet.size > (uint64_t)PROBE_ES_MAX_AU) {
        log_printf("FEED size-refused index=%u size_lo=0x%08X "
                   "size_hi=0x%08X max=%u\n",
                   (unsigned int)index,
                   (unsigned int)(packet.size & 0xFFFFFFFFu),
                   (unsigned int)(packet.size >> 32),
                   (unsigned int)PROBE_ES_MAX_AU);
        return FEED_ABORT;
    }

    result = movie_store_read_packet(store, MOVIE_STORE_TRACK_VIDEO, index,
                                     es_buf, PROBE_ES_CAP, &bytes, &status);
    if (result != MOVIE_STORE_OK || (uint64_t)bytes != packet.size) {
        log_printf("FEED read_packet index=%u result=%d native=0x%08X "
                   "bytes=%u expected=%u\n",
                   (unsigned int)index, (int)result,
                   (unsigned int)status.native_error,
                   (unsigned int)bytes, (unsigned int)packet.size);
        return FEED_ABORT;
    }
    /* Only the declared 64 bytes after the packet are unused; zero them
     * explicitly rather than trusting previous buffer contents. */
    memset(es_buf + (size_t)packet.size, 0, PROBE_ES_PADDING);

    tag = g_expected_tags[index];
    tag_upper = (uint32_t)(tag >> 32);
    tag_lower = (uint32_t)tag;

    memset(&au, 0, sizeof au);
    au.pts.upper = tag_upper;
    au.pts.lower = tag_lower;
    au.dts.upper = PROBE_DTS_UNKNOWN;
    au.dts.lower = PROBE_DTS_UNKNOWN;
    au.es.pBuf = es_buf;
    au.es.size = (uint32_t)packet.size;

    if (!rt->plan->preview || preview_idx_logged(index)) {
        log_printf("FEED case=%s au=%u size=%u in_pts=%08X:%08X "
                   "dts=%08X:%08X\n",
                   rt->plan->name, (unsigned int)index,
                   (unsigned int)packet.size,
                   (unsigned int)tag_upper, (unsigned int)tag_lower,
                   (unsigned int)PROBE_DTS_UNKNOWN,
                   (unsigned int)PROBE_DTS_UNKNOWN);
    }

    /* v13: audio is supplied by its dedicated worker; the main thread never
     * blocks on Output/decode here, so this video frame can be decoded and
     * presented independently.  Audio failure leaves pure-video playback. */
    if (rt->plan->preview) {
        g_preview_frame_decode_us = 0u;
    }

    if (g_stop_all) {
        return FEED_ABORT;
    }
    available = decode_available(rt, "before", index);
    if (available < 0) {
        if (g_stop_all) {
            return FEED_ABORT;
        }
        return feed_sdk_reject(rt, "available_before", available, index);
    }
    if ((uint64_t)(uint32_t)available < packet.size) {
        rt->meas.backpressure = 1u;
        rt->meas.fail = 1;
        log_printf("FEED backpressure_unclosed case=%s au=%u available=%u "
                   "size=%u no_retry=1 no_truncation=1\n",
                   rt->plan->name, (unsigned int)index,
                   (unsigned int)available, (unsigned int)packet.size);
        return FEED_MEAS_FAIL;
    }

    {
        int decode_result = decode_call(rt, &au, PIC_NORMAL, index);

        if (decode_result == DECODE_CALL_SDK_REJECT) {
            return feed_sdk_reject(rt, "decode", 0, index);
        }
        if (decode_result != DECODE_CALL_OK) {
            return FEED_ABORT;
        }
    }
    if (rt->preview_cancel) {
        return FEED_OK;
    }
    available = decode_available(rt, "after", index);
    if (available < 0) {
        if (g_stop_all) {
            return FEED_ABORT;
        }
        return feed_sdk_reject(rt, "available_after", available, index);
    }

    if (rt->plan->zero_au) {
        SceAvcdecAu zero_au;
        memset(&zero_au, 0, sizeof zero_au);
        zero_au.pts.upper = PROBE_PTS_UNKNOWN;
        zero_au.pts.lower = PROBE_PTS_UNKNOWN;
        zero_au.dts.upper = PROBE_DTS_UNKNOWN;
        zero_au.dts.lower = PROBE_DTS_UNKNOWN;
        /* Zero-size AU only pulls decoded pictures: no new sample, so no
         * invented PTS/DTS and no change to the expected source tag multiset. */
        /* The pointer stays the still-valid host ES address; only size is 0. */
        zero_au.es.pBuf = es_buf;
        zero_au.es.size = 0u;

        available = decode_available(rt, "zero_before", index);
        if (available < 0) {
            if (g_stop_all) {
                return FEED_ABORT;
            }
            return feed_sdk_reject(rt, "available_zero_before", available,
                                   index);
        }
        {
            int zero_result = decode_call(rt, &zero_au, PIC_ZERO, index);

            if (zero_result == DECODE_CALL_SDK_REJECT) {
                return feed_sdk_reject(rt, "zero_decode", 0, index);
            }
            if (zero_result != DECODE_CALL_OK) {
                return FEED_ABORT;
            }
        }
        available = decode_available(rt, "zero_after", index);
        if (available < 0) {
            if (g_stop_all) {
                return FEED_ABORT;
            }
            return feed_sdk_reject(rt, "available_zero_after", available,
                                   index);
        }
    }

    return FEED_OK;
}

static FeedResult feed_one(CaseRuntime *rt, MovieStore *store,
                           uint8_t *es_buf, uint32_t index)
{
    FeedResult fr;

    if (rt != NULL && rt->plan != NULL && rt->plan->preview) {
        /* Preview keeps one bounded 64 KiB batch across AUs.  Full batches and
         * the 1-second timer flush inside log_write; phase end, error and
         * cancel flush the tail.  A pending batch is never reset here. */
        if (!g_log_batch_active) {
            g_log_batch_len = 0u;
            g_log_batch_active = 1;
            g_log_last_flush_us = (uint64_t)sceKernelGetSystemTimeWide();
        }
        return feed_one_body(rt, store, es_buf, index);
    }
    /* ABC measurement keeps its original per-AU batch/flush behavior. */
    g_log_batch_len = 0u;
    g_log_batch_active = 1;
    fr = feed_one_body(rt, store, es_buf, index);
    g_log_batch_active = 0;
    if (!log_flush_batch()) {
        return FEED_ABORT;
    }
    return fr;
}

static int stop_drain(CaseRuntime *rt)
{
    uint32_t calls = 0u;

    for (;;) {
        int rc;

        if (g_stop_all) {
            return 2;
        }
        if (calls >= PROBE_STOP_BUDGET) {
            rt->meas.stop_budget = 1u;
            rt->meas.fail = 1;
            rt->meas.stop_calls = calls;
            log_printf("STOP budget-exceeded case=%s calls=%u budget=%u "
                       "hard_fail=1\n",
                       rt->plan->name, (unsigned int)calls,
                       (unsigned int)PROBE_STOP_BUDGET);
            return 1; /* measurement fail, not an unsafe native call */
        }
        rc = decode_call(rt, NULL, PIC_STOP, PROBE_AU_NONE);
        if (rc == DECODE_CALL_SDK_REJECT) {
            rt->meas.fail = 1;
            log_printf("STOP sdk-rejected case=%s rc_nonzero=1 "
                       "measure_result=1 local_unsafe=0 "
                       "cleanup_continue=1\n", rt->plan->name);
            return 1;
        }
        if (rc != DECODE_CALL_OK) {
            return 2; /* unsafe native/pointer/guard failure */
        }
        if (rt->preview_cancel) {
            return 3;
        }
        calls++;
        if (rt->array.numOfOutput == 0u) {
            break;
        }
    }
    rt->meas.stop_calls = calls;
    log_printf("STOP done case=%s calls=%u remaining=%u\n",
               rt->plan->name, (unsigned int)calls,
               (unsigned int)rt->array.numOfOutput);
    return 0;
}

static int case_cleanup(CaseRuntime *rt, const char *why)
{
    uint32_t i;
    int clean = 1;
    int rc;

    if (rt == NULL) {
        return 0;
    }
    if (rt->plan != NULL && rt->plan->preview) {
        AvcProbeAudioSnapshot snap;

        /* v16: queued-but-unpresented real pictures are cancelled here, never
         * added to the preview frame count and never presented later.  Their
         * pool slots stay owned until the payload release/Free below. */
        if (rt->preview_pending > 0u) {
            rt->preview_cancelled_pending += rt->preview_pending;
            g_preview_content.cancelled_pending += rt->preview_pending;
            log_printf("QUEUE cancel case=%s pending=%u presented=%u "
                       "next_display_rank=%u cancelled_not_in_frames=1 "
                       "owner_released_in_cleanup=1\n",
                       rt->plan->name,
                       (unsigned int)rt->preview_pending,
                       (unsigned int)rt->preview_presents,
                       (unsigned int)rt->preview_next_rank);
            rt->preview_pending = 0u;
        }
        /* Every preview teardown -- pass, integrity fail, cancel or abort --
         * must leave no live audio worker behind.  The state is read under the
         * audio module mutex; an already drained/joined worker reports
         * worker_running=0 and is left untouched. */
        memset(&snap, 0, sizeof snap);
        (void)avc_probe_audio_snapshot(&snap);
        if (snap.worker_running) {
            avc_probe_audio_cancel(why);
        }
    }
    log_printf("CLEAN begin case=%s why=%s library_owned=%d "
               "decoder_created=%d dpb_owned=%d out0_owned=%d "
               "out1_owned=%d out2_owned=%d out3_owned=%d\n",
               rt->plan->name, why,
               rt->library_owned, rt->decoder_created,
               rt->dpb.owned, rt->slots[0].block.owned,
               rt->slots[1].block.owned, rt->slots[2].block.owned,
               rt->slots[3].block.owned);

    if (rt->decoder_created) {
        rc = sceAvcdecDeleteDecoder(&rt->ctrl);
        log_printf("CLEAN delete case=%s handle=%u rc=0x%08X\n",
                   rt->plan->name, (unsigned int)rt->ctrl.handle,
                   (unsigned int)rc);
        if (rc != 0) {
            log_printf("CLEAN delete-fail case=%s retain_decoder=1 "
                       "retain_library=%d retain_dpb=%d retain_out0=%d "
                       "retain_out1=%d retain_out2=%d retain_out3=%d "
                       "no_term_no_free=1\n",
                       rt->plan->name, rt->library_owned,
                       rt->dpb.owned, rt->slots[0].block.owned,
                       rt->slots[1].block.owned,
                       rt->slots[2].block.owned, rt->slots[3].block.owned);
            retain_flags(rt);
            return 0;
        }
        rt->decoder_created = 0;
    }

    if (rt->library_owned) {
        rc = sceVideodecTermLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC);
        log_printf("CLEAN term case=%s rc=0x%08X\n",
                   rt->plan->name, (unsigned int)rc);
        if (rc != 0) {
            log_printf("CLEAN term-fail case=%s retain_library=1 "
                       "retain_dpb=%d retain_out0=%d retain_out1=%d "
                       "retain_out2=%d retain_out3=%d no_free=1\n",
                       rt->plan->name, rt->dpb.owned,
                       rt->slots[0].block.owned,
                       rt->slots[1].block.owned,
                       rt->slots[2].block.owned, rt->slots[3].block.owned);
            retain_flags(rt);
            return 0;
        }
        rt->library_owned = 0;
    }

    /* Contract B: finish the GPU and unmap each exact payload before this
     * owner memblock is freed, on normal/cancel/error cleanup alike.  A failed
     * unmap keeps the mapping and its real rc: free nothing here, retain all
     * owners and let the caller stop following cases. */
    for (i = 0u; i < PROBE_OUT_POOL_SLOTS; i++) {
        if (rt->slots[i].block.owned) {
            int vrc = avc_probe_video_release_payload(rt->slots[i].payload);

            log_printf("MEM payload-release case=%s slot=%u payload=0x%08X "
                       "rc=%d last_sdk_rc=0x%08X before_free=1\n",
                       rt->plan->name, (unsigned int)i,
                       (unsigned int)(uintptr_t)rt->slots[i].payload, vrc,
                       (unsigned int)avc_probe_video_last_rc());
            if (vrc != AVC_PROBE_VIDEO_OK) {
                log_printf("MEM payload-release-fail case=%s slot=%u "
                           "rc=%d last_sdk_rc=0x%08X retain_all=1 "
                           "no_free=1 stop_following_cases=1\n",
                           rt->plan->name, (unsigned int)i, vrc,
                           (unsigned int)avc_probe_video_last_rc());
                retain_flags(rt);
                return 0;
            }
        }
    }
    for (i = 0u; i < PROBE_OUT_POOL_SLOTS; i++) {
        if (rt->slots[i].block.owned) {
            rc = block_release(&rt->slots[i].block, g_out_block_tags[i]);
            if (rc != 0) {
                clean = 0;
            }
        }
    }
    if (rt->dpb.owned) {
        rc = block_release(&rt->dpb, "dpb");
        if (rc != 0) {
            clean = 0;
        }
    }
    retain_flags(rt);
    log_printf("CLEAN end case=%s clean=%d library_owned=%d "
               "decoder_created=%d dpb_owned=%d out0_owned=%d "
               "out1_owned=%d out2_owned=%d out3_owned=%d\n",
               rt->plan->name, clean, rt->library_owned,
               rt->decoder_created, rt->dpb.owned,
               rt->slots[0].block.owned, rt->slots[1].block.owned,
               rt->slots[2].block.owned, rt->slots[3].block.owned);
    return clean;
}

static CaseResult case_sdk_reject(CaseRuntime *rt, const char *stage, int rc)
{
    int clean;

    if (rt == NULL || rt->plan == NULL) {
        return CASE_ABORT;
    }
    rt->meas.fail = 1;
    log_printf("CASE sdk-reject case=%s stage=%s rc=%d rc_hex=0x%08X "
               "measure_result=1 local_unsafe=0 continue_next=1\n",
               rt->plan->name, stage, rc, (unsigned int)rc);
    (void)meas_finish(&rt->meas, rt->plan->name);
    clean = case_cleanup(rt, "sdk-reject-cleanup");
    if (!clean || g_stop_all) {
        g_stop_all = 1;
        return CASE_ABORT;
    }
    if (!rt->plan->preview) {
        g_cases_clean++;
    }
    return CASE_MEAS_FAIL;
}

static CaseResult case_run(const CasePlan *plan, MovieStore *store)
{
    CaseRuntime rt;
    SceVideodecQueryInitInfoHwAvcdec init;
    SceAvcdecQueryDecoderInfo query;
    SceAvcdecDecoderInfo decoder_info;
    uint64_t rounded;
    uint64_t feed_t0;
    uint32_t i;
    int rc;
    int stream_complete = 1;
    int measured;
    int clean;

    if (plan == NULL || store == NULL || plan->cap == 0u ||
        plan->cap > PROBE_OUT_SLOTS) {
        return CASE_ABORT;
    }
    if (any_retained()) {
        g_stop_all = 1;
        log_printf("RETAINED gate phase=case_run case=%s entry_block=1 "
                   "stop_all=1 no_new_case=1 no_sdk_retry=1 "
                   "existing_owners_preserved=1\n", plan->name);
        return CASE_ABORT;
    }
    if (g_stop_all) {
        return CASE_ABORT;
    }

    memset(&rt, 0, sizeof rt);
    rt.plan = plan;
    rt.dpb.uid = -1;
    for (i = 0u; i < PROBE_OUT_POOL_SLOTS; i++) {
        rt.slots[i].block.uid = -1;
    }
    if (plan->preview) {
        g_preview_ordinal = 0u;
        /* v15 content history belongs to this one preview loop; ABC never
         * samples and never touches these counters. */
        memset(&g_preview_content, 0, sizeof g_preview_content);
        if (g_stop_all) {
            return CASE_ABORT;
        }
        if (preview_poll_start(NULL)) {
            if (g_stop_all) {
                return CASE_ABORT;
            }
            log_printf("PREVIEW cancel-before-case normal_cancel=1 "
                       "sdk_error=0\n");
            return CASE_PREVIEW_CANCEL;
        }
        /* The worker is not started here: it starts after every video/out slot
         * of this case is ready and just before feed_t0 below, so its
         * first-submission anchor is not one Init/Query/Create/allocation span
         * before the first fed AU. */
        preview_pacing_reset();
        log_printf("PREVIEW pixel_audit=off phase=sync_loop "
                   "reason=measurement_only full_sentinel_reset=0 "
                   "word_scan=0 guard_kept=1 abc_audit_unchanged=1 "
                   "audio_worker=dedicated_pthread no_main_audio_block=1\n");
    }

    log_printf("CASE begin case=%s cap=%u zero_au=%d\n",
               plan->name, (unsigned int)plan->cap, plan->zero_au);
    if (g_stop_all) {
        (void)case_cleanup(&rt, "log-abort-begin");
        g_stop_all = 1;
        return CASE_ABORT;
    }

    memset(&init, 0, sizeof init);
    init.size = (uint32_t)sizeof init;
    init.horizontal = PROBE_FRAME_WIDTH;
    init.vertical = PROBE_FRAME_HEIGHT;
    init.numOfRefFrames = 4u;
    init.numOfStreams = 1u;
    rc = sceVideodecInitLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC, &init);
    log_printf("CASE init case=%s rc=0x%08X size=%u h=%u v=%u refs=%u "
               "streams=%u\n",
               plan->name, (unsigned int)rc,
               (unsigned int)init.size,
               (unsigned int)init.horizontal,
               (unsigned int)init.vertical,
               (unsigned int)init.numOfRefFrames,
               (unsigned int)init.numOfStreams);
    if (rc == 0) {
        rt.library_owned = 1;
    }
    if (rc != 0) {
        return case_sdk_reject(&rt, "init", rc);
    }
    if (g_stop_all) {
        (void)case_cleanup(&rt, "log-abort-init");
        g_stop_all = 1;
        return CASE_ABORT;
    }

    memset(&query, 0, sizeof query);
    query.horizontal = PROBE_FRAME_WIDTH;
    query.vertical = PROBE_FRAME_HEIGHT;
    query.numOfRefFrames = 4u;
    memset(&decoder_info, 0, sizeof decoder_info);
    rc = sceAvcdecQueryDecoderMemSize(SCE_VIDEODEC_TYPE_HW_AVCDEC,
                                      &query, &decoder_info);
    log_printf("CASE query case=%s rc=0x%08X frameMemSize=%u\n",
               plan->name, (unsigned int)rc,
               (unsigned int)decoder_info.frameMemSize);
    if (rc != 0) {
        return case_sdk_reject(&rt, "query", rc);
    }
    if (decoder_info.frameMemSize == 0u) {
        (void)case_cleanup(&rt, "query-failed");
        g_stop_all = 1;
        return CASE_ABORT;
    }
    if (g_stop_all) {
        (void)case_cleanup(&rt, "log-abort-query");
        g_stop_all = 1;
        return CASE_ABORT;
    }

    rounded = ((uint64_t)decoder_info.frameMemSize +
               (uint64_t)(PROBE_DPB_ROUND - 1u)) &
              ~(uint64_t)(PROBE_DPB_ROUND - 1u);
    if (rounded == 0u || rounded > (uint64_t)UINT32_MAX) {
        log_printf("CASE dpb-round-overflow case=%s frameMemSize=%u "
                   "rounded_lo=0x%08X rounded_hi=0x%08X\n",
                   plan->name, (unsigned int)decoder_info.frameMemSize,
                   (unsigned int)(rounded & 0xFFFFFFFFu),
                   (unsigned int)(rounded >> 32));
        (void)case_cleanup(&rt, "dpb-round-overflow");
        g_stop_all = 1;
        return CASE_ABORT;
    }
    if (g_stop_all) {
        (void)case_cleanup(&rt, "log-abort-dpb-pre");
        g_stop_all = 1;
        return CASE_ABORT;
    }

    rc = block_alloc(&rt.dpb, "mhgu_avc_dpb",
                     SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW,
                     (uint32_t)rounded, "dpb");
    if (rc != 0) {
        log_printf("CASE dpb-alloc-failed case=%s rc=0x%08X\n",
                   plan->name, (unsigned int)rc);
        (void)case_cleanup(&rt, "dpb-alloc-failed");
        g_stop_all = 1;
        return CASE_ABORT;
    }
    if (g_stop_all) {
        (void)case_cleanup(&rt, "log-abort-dpb");
        g_stop_all = 1;
        return CASE_ABORT;
    }

    memset(&rt.ctrl, 0, sizeof rt.ctrl);
    rt.ctrl.frameBuf.pBuf = rt.dpb.base;
    rt.ctrl.frameBuf.size = (uint32_t)rounded;
    rc = sceAvcdecCreateDecoder(SCE_VIDEODEC_TYPE_HW_AVCDEC, &rt.ctrl,
                                &query);
    log_printf("CASE create case=%s rc=0x%08X handle=%u frameBuf=0x%08X/%u\n",
               plan->name, (unsigned int)rc,
               (unsigned int)rt.ctrl.handle,
               (unsigned int)(uintptr_t)rt.ctrl.frameBuf.pBuf,
               (unsigned int)rt.ctrl.frameBuf.size);
    if (rc == 0) {
        rt.decoder_created = 1;
    }
    if (rc != 0) {
        return case_sdk_reject(&rt, "create", rc);
    }
    if (g_stop_all) {
        (void)case_cleanup(&rt, "log-abort-create");
        g_stop_all = 1;
        return CASE_ABORT;
    }

    {
        /* Preview allocates all four owned physical slots; ABC keeps exactly
         * its original cap-sized allocation (out0, or out0+out1 for case B). */
        uint32_t slot_count = plan->preview ? PROBE_OUT_POOL_SLOTS : plan->cap;

        for (i = 0u; i < slot_count; i++) {
            const char *name0 = g_out_block_names[i];
            const char *tag0 = g_out_block_tags[i];
            rc = block_alloc(&rt.slots[i].block, name0,
                             SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW,
                             PROBE_OUT_BLOCK_BYTES, tag0);
            if (rc != 0) {
                log_printf("CASE out-alloc-failed case=%s slot=%u rc=0x%08X\n",
                           plan->name, (unsigned int)i, (unsigned int)rc);
                (void)case_cleanup(&rt, "out-alloc-failed");
                g_stop_all = 1;
                return CASE_ABORT;
            }
            rt.slots[i].payload =
                (uint8_t *)rt.slots[i].block.base + PROBE_GUARD_BYTES;
            if (g_stop_all) {
                (void)case_cleanup(&rt, "log-abort-out");
                g_stop_all = 1;
                return CASE_ABORT;
            }
        }
    }

    rt.array.numOfOutput = 0u;
    rt.array.numOfElm = plan->cap;
    for (i = 0u; i < plan->cap; i++) {
        rt.pics[i] = &rt.slots[i].pic;
    }
    rt.array.pPicture = rt.pics;
    memset(&rt.meas, 0, sizeof rt.meas);
    if (plan->preview) {
        /* Four owned physical slots as a free list; numOfElm stays 1 so each
         * Decode/Stop call offers exactly one picture from this list. */
        rt.preview_free_mask = (1u << PROBE_OUT_POOL_SLOTS) - 1u;
        rt.preview_inflight_slot = PROBE_SLOT_NONE;
        rt.preview_next_rank = 0u;
        rt.preview_pending = 0u;
        memset(rt.pending, 0, sizeof rt.pending);
        log_printf("QUEUE pool case=%s slots=%u bytes_per_slot=%u "
                   "free_mask=0x%X numOfElm=%u pictures=1 cap=1 "
                   "queue=free_list_plus_pending zero_copy=1 "
                   "pixel_tag_assoc=opening_samples_supported_not_general_sdk_guarantee\n",
                   plan->name, (unsigned int)PROBE_OUT_POOL_SLOTS,
                   (unsigned int)PROBE_OUT_BLOCK_BYTES,
                   (unsigned int)rt.preview_free_mask,
                   (unsigned int)rt.array.numOfElm);
    }

    /* Original Init/Query/Create/out0 allocation order is untouched.  Display
     * is owned only by the sync loop now: main sets g_phase_abc after the one
     * preview clip, so ABC never calls this ensure path and the single
     * matrix_display=off line is logged at that phase transition in main. */
    if (!plan->preview) {
        if (!g_phase_abc) {
            (void)matrix_display_ensure("case-out-ready");
        }
    } else {
        AvcProbeAudioResult audio_result;

        /* v13 review fix: audio and its first-submission wall anchor start only
         * here, after every video/out slot of this case exists and immediately
         * before feed_t0, so the first absolute target is not one decoder
         * Init/Query/Create/allocation span ahead of the first fed AU. */
        audio_result = avc_probe_audio_begin_loop(g_preview_loops);
        if (avc_probe_audio_available()) {
            log_printf("PREVIEW audio=active "
                       "clock=committed_Output_submissions "
                       "block_us=%u written_samples=0 "
                       "sync_basis=submission_wall_anchor "
                       "playback_latency_unknown=1 "
                       "sync_claim=none latency_claim=none\n",
                       (unsigned int)AVC_PROBE_AUDIO_BLOCK_US);
        } else {
            log_printf("PREVIEW audio=unavailable sync=none "
                       "reason=audio_unavailable "
                       "video_pacing=monotonic_wall_targets result=%d\n",
                       (int)audio_result);
            g_preview_audio_fallback_logged = 1;
        }
        preview_audio_anchor_wait();
        if (preview_poll_start(NULL) || g_stop_all) {
            /* A cancel or hard stop here must never leave the worker alive;
             * case_cleanup() stops and joins it before this case returns. */
            (void)case_cleanup(&rt, "preview-cancel-anchor-wait");
            return g_stop_all ? CASE_ABORT : CASE_PREVIEW_CANCEL;
        }
        g_preview_origin_us = g_preview_audio_anchor_valid
                                  ? g_preview_audio_anchor_us
                                  : preview_now_us();
        g_preview_origin_anchor = g_preview_audio_anchor_valid ? 1 : 0;
        g_preview_nominal_us = 0u;
        g_preview_last_interval_us = 0u;
        g_preview_presented = 0;
        log_printf("PREVIEW clock-basis basis=%s origin_us=%llu "
                   "anchor_valid=%d tag_order=unverified_for_pixels "
                   "playback_latency_unknown=1\n",
                   g_preview_origin_anchor ? "submission_wall_anchor"
                                           : "monotonic_wall_fallback",
                   (unsigned long long)g_preview_origin_us,
                   g_preview_origin_anchor);
    }
    feed_t0 = (uint64_t)sceKernelGetSystemTimeWide();

    for (i = 0u; i < g_expected_count; i++) {
        FeedResult fr;

        if (g_stop_all) {
            (void)case_cleanup(&rt, "log-abort-feed");
            g_stop_all = 1;
            return CASE_ABORT;
        }
        if (rt.plan->preview && rt.preview_cancel) {
            int preview_clean = case_cleanup(&rt, "preview-cancel");
            if (!preview_clean) {
                g_stop_all = 1;
                return CASE_ABORT;
            }
            return CASE_PREVIEW_CANCEL;
        }
        {
            uint64_t feed_call_t0 =
                plan->preview ? preview_now_us() : 0u;

            fr = feed_one(&rt, store, g_es_buf, i);
            if (plan->preview) {
                uint64_t feed_call_t1 = preview_now_us();

                if (feed_call_t1 >= feed_call_t0) {
                    g_preview_pacing.feed_wall_us +=
                        feed_call_t1 - feed_call_t0;
                }
            }
        }
        if (fr == FEED_ABORT) {
            (void)case_cleanup(&rt, "feed-abort");
            g_stop_all = 1;
            return CASE_ABORT;
        }
        if (rt.plan->preview && rt.preview_cancel) {
            int preview_clean = case_cleanup(&rt, "preview-cancel");
            if (!preview_clean) {
                g_stop_all = 1;
                return CASE_ABORT;
            }
            return CASE_PREVIEW_CANCEL;
        }
        if (fr == FEED_MEAS_FAIL) {
            stream_complete = 0;
            break;
        }
        if (i == 0u || i + 1u == g_expected_count ||
            (plan->preview ? (i % 64u) == 0u : (i % 32u) == 0u)) {
            log_printf("HEARTBEAT case=%s au=%u out=%u normal=%u zero=%u "
                       "stop=%u stream_complete=%d elapsed_us=%llu\n",
                       plan->name, (unsigned int)i,
                       (unsigned int)rt.meas.out_count,
                       (unsigned int)rt.meas.normal_outputs,
                       (unsigned int)rt.meas.zero_outputs,
                       (unsigned int)rt.meas.stop_outputs,
                       stream_complete,
                       (unsigned long long)((uint64_t)sceKernelGetSystemTimeWide() -
                                            feed_t0));
        }
    }

    if (stream_complete) {
        int sr;

        if (g_stop_all) {
            (void)case_cleanup(&rt, "log-abort-stop");
            g_stop_all = 1;
            return CASE_ABORT;
        }
        sr = stop_drain(&rt);
        if (sr == 3) {
            int preview_clean = case_cleanup(&rt, "preview-cancel");
            if (!preview_clean) {
                g_stop_all = 1;
                return CASE_ABORT;
            }
            return CASE_PREVIEW_CANCEL;
        }
        if (sr == 2) {
            (void)case_cleanup(&rt, "stop-abort");
            g_stop_all = 1;
            return CASE_ABORT;
        }
        if (g_stop_all) {
            (void)case_cleanup(&rt, "log-abort-stop");
            g_stop_all = 1;
            return CASE_ABORT;
        }
        if (rt.plan->preview && rt.preview_cancel) {
            int preview_clean = case_cleanup(&rt, "preview-cancel");
            if (!preview_clean) {
                g_stop_all = 1;
                return CASE_ABORT;
            }
            return CASE_PREVIEW_CANCEL;
        }
    } else {
        log_printf("CASE eos-skipped-measurement-fail case=%s "
                   "no_stop_after_backpressure=1\n", plan->name);
    }

    if (plan->preview) {
        if (stream_complete) {
            AvcProbeAudioResult audio_result =
                avc_probe_audio_finish(preview_poll_start, NULL);

            if (audio_result == AVC_PROBE_AUDIO_CANCELLED) {
                rt.preview_cancel = 1;
                g_preview_cancel = 1;
            } else if (audio_result != AVC_PROBE_AUDIO_OK) {
                log_printf("PREVIEW audio=unavailable sync=none "
                           "reason=audio_unavailable stage=finish "
                           "result=%d owner=shutdown\n",
                           (int)audio_result);
                avc_probe_audio_cancel("audio-finish-failed");
            }
        } else {
            log_printf("PREVIEW audio clip-end skipped "
                       "reason=stream_incomplete no_fake_completion=1\n");
            avc_probe_audio_cancel("stream-incomplete");
        }
        preview_pacing_summary();
        if (rt.preview_cancel) {
            int preview_clean = case_cleanup(&rt, "preview-cancel");

            if (!preview_clean) {
                g_stop_all = 1;
                return CASE_ABORT;
            }
            return CASE_PREVIEW_CANCEL;
        }
    }

    measured = meas_finish(&rt.meas, plan->name);
    if (plan->preview) {
        int queue_empty = rt.preview_pending == 0u;
        int integrity = stream_complete &&
                        rt.meas.out_count == g_expected_count &&
                        rt.preview_outputs == g_expected_count &&
                        rt.preview_presents == g_expected_count &&
                        rt.preview_next_rank == g_expected_count &&
                        queue_empty &&
                        rt.preview_cancelled_pending == 0u &&
                        rt.preview_overflow == 0u &&
                        rt.preview_tag_fail == 0u &&
                        rt.preview_rank_conflict == 0u &&
                        rt.meas.meta_bad == 0u &&
                        rt.meas.backpressure == 0u &&
                        rt.meas.stop_budget == 0u &&
                        !rt.preview_error && !rt.preview_cancel;

        log_printf("QUEUE summary case=%s pool_slots=%u enqueued=%u "
                   "decoded_arrivals=%u presented=%u next_display_rank=%u "
                   "expected=%u pending=%u free_mask=0x%X "
                   "cancelled_pending=%u overflow=%u tag_unmapped=%u "
                   "rank_conflict=%u max_pending=%u stop_outputs=%u "
                   "queue_empty=%d drain_complete=%d "
                   "pixel_tag_assoc=opening_samples_supported_not_general_sdk_guarantee "
                   "enqueue_not_shown=1\n",
                   plan->name, (unsigned int)PROBE_OUT_POOL_SLOTS,
                   (unsigned int)rt.preview_enqueued,
                   (unsigned int)rt.preview_outputs,
                   (unsigned int)rt.preview_presents,
                   (unsigned int)rt.preview_next_rank,
                   (unsigned int)g_expected_count,
                   (unsigned int)rt.preview_pending,
                   (unsigned int)rt.preview_free_mask,
                   (unsigned int)rt.preview_cancelled_pending,
                   (unsigned int)rt.preview_overflow,
                   (unsigned int)rt.preview_tag_fail,
                   (unsigned int)rt.preview_rank_conflict,
                   (unsigned int)rt.preview_max_pending,
                   (unsigned int)rt.meas.stop_outputs,
                   queue_empty,
                   rt.preview_next_rank == g_expected_count ? 1 : 0);
        log_printf("PREVIEW integrity case=%s outputs=%u presents=%u "
                   "expected=%u missing=%u extra=%u unknown=%u "
                   "duplicate=%u zero_write=%u pixel_audit=off "
                   "zero_write_measured=0 meta_bad=%u backpressure=%u "
                   "stop_budget=%u raw_measure_fail=%d error_rc=%d "
                   "verdict=%s\n",
                   plan->name, (unsigned int)rt.meas.out_count,
                   (unsigned int)rt.preview_presents,
                   (unsigned int)g_expected_count,
                   (unsigned int)rt.meas.missing,
                   (unsigned int)rt.meas.extra,
                   (unsigned int)rt.meas.unknown,
                   (unsigned int)rt.meas.duplicate,
                   (unsigned int)rt.meas.zero_write,
                   (unsigned int)rt.meas.meta_bad,
                   (unsigned int)rt.meas.backpressure,
                   (unsigned int)rt.meas.stop_budget, rt.meas.fail,
                   rt.preview_error_rc, integrity ? "PASS" : "FAIL");
        measured = integrity;
    }
    if (g_stop_all) {
        (void)case_cleanup(&rt, "log-abort-measure");
        g_stop_all = 1;
        return CASE_ABORT;
    }
    clean = case_cleanup(&rt, plan->preview
                                  ? (measured ? "preview-pass"
                                              : "preview-integrity-fail")
                                  : (measured ? "pass" : "measure-fail"));
    if (!clean || g_stop_all) {
        g_stop_all = 1;
        return CASE_ABORT;
    }
    if (!plan->preview) {
        g_cases_clean++;
        if (measured && plan == &g_case_plans[0]) {
            g_case_a_pass = 1;
        }
    }
    return measured ? CASE_PASS : CASE_MEAS_FAIL;
}

static int preview_run(MovieStore *store, const char *directory)
{
    int rc;
    int outcome = 0;

    if (store == NULL || g_clip_duration_us == 0u) {
        log_printf("PREVIEW unavailable reason=%s clip_duration_us=%llu\n",
                   store == NULL ? "store-null" : "clip-duration-invalid",
                   (unsigned long long)g_clip_duration_us);
        return 2;
    }
    /* v10 phase order: the sync loop no longer waits for the current run's
     * ABC gate.  Case A cap=1 already passed on device in v8 (expected 1535 =
     * output 1535, normal 1533 + stop 2, no duplicate/missing), so the gate
     * evidence is historical and the current-run ABC counters are logged only
     * as information.  ABC content, gates and verdicts remain untouched. */
    log_printf("PREVIEW gate phase_order=sync_loop_first_abc_after "
               "case_a_evidence=v8_device_pass "
               "gate_inputs=attempted=%u clean=%u current_case_a_pass=%d "
               "stop_all=%d retained=%d pass=%u measure_fail=%u abort=%u "
               "required_before_sync_loop=none "
               "abc_measure_fail_preserved=%d\n",
               (unsigned int)g_cases_run, (unsigned int)g_cases_clean,
               g_case_a_pass, g_stop_all, any_retained(),
               (unsigned int)g_cases_pass, (unsigned int)g_cases_fail,
               (unsigned int)g_cases_abort,
               g_cases_fail != 0u ? 1 : 0);
    if (any_retained()) {
        g_stop_all = 1;
        log_printf("RETAINED gate phase=preview_run entry_block=1 "
                   "stop_all=1 no_presenter_start=1 no_new_case=1 "
                   "existing_owners_preserved=1\n");
        return 2;
    }
    if (g_stop_all) {
        return 2;
    }
    if (g_matrix_display_failed) {
        /* The one presenter attempt already failed; never retry it. */
        log_printf("PREVIEW unavailable reason=matrix-presenter-failed "
                   "no_retry=1 last_sdk_rc=0x%08X owner=process_exit\n",
                   (unsigned int)g_matrix_display_rawrc);
        return 2;
    }
    g_preview_attempted = 1;
    rc = matrix_display_ensure("preview-loop");
    if (rc != AVC_PROBE_VIDEO_OK) {
        g_preview_gpu_rc = avc_probe_video_last_rc();
        log_printf("PREVIEW start-failed rc=%d last_sdk_rc=0x%08X "
                   "owner_retained=1 stop=1\n", rc,
                   (unsigned int)g_preview_gpu_rc);
        avc_probe_video_shutdown("start-failed");
        return 2;
    }
    g_preview_started = 1;
    if (g_stop_all) {
        (void)avc_probe_video_finish();
        avc_probe_video_shutdown("log-failed-after-start");
        return 2;
    }
    {
        AvcProbeAudioResult audio_start_result =
            avc_probe_audio_start(directory, preview_video_log);

        log_printf("PREVIEW audio-start result=%d available=%d "
                   "owner=process_exit no_early_close=1\n",
                   (int)audio_start_result, avc_probe_audio_available());
    }
    if (g_stop_all) {
        avc_probe_audio_cancel("log-failed-audio-start");
        (void)avc_probe_video_finish();
        avc_probe_video_shutdown("log-failed-after-audio-start");
        return 2;
    }
    rc = sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    log_printf("PREVIEW ctrl sampling rc=0x%08X mode=analog\n",
               (unsigned int)rc);
    if (rc < 0) {
        g_preview_ctrl_rc = rc;
        log_printf("PREVIEW ctrl-init-failed rc=0x%08X stop=1\n",
                   (unsigned int)rc);
        avc_probe_audio_cancel("ctrl-init-failed");
        (void)avc_probe_video_finish();
        avc_probe_video_shutdown("ctrl-init-failed");
        return 2;
    }
    log_printf("PREVIEW start mode=sync_loop_first_one_clip audio=%s sync=%s%s "
               "sync_basis=submission_wall_anchor "
               "playback_latency_unknown=1 "
               "tag_order=unverified_for_pixels "
               "display_order=sorted_source_pts queue=pool4_cap1 "
               "pixel_tag_assoc=opening_samples_supported_not_general_sdk_guarantee "
               "format_claim=not_visually_confirmed "
               "source=movie05 probe_only=1 latency_claim=none\n",
               avc_probe_audio_available() ? "active" : "unavailable",
               avc_probe_audio_available() ? "submission_wall_anchor" : "none",
               avc_probe_audio_available() ? ""
                                          : " reason=audio_unavailable");
    for (;;) {
        CaseResult cr;

        if (g_stop_all || preview_poll_start(NULL)) {
            outcome = 0;
            break;
        }
        cr = case_run(&g_preview_plan, store);
        (void)log_flush_batch();
        if (cr == CASE_PREVIEW_CANCEL) {
            outcome = 0;
            break;
        }
        if (cr == CASE_ABORT) {
            outcome = 2;
            break;
        }
        if (cr == CASE_MEAS_FAIL) {
            g_preview_measure_fail = 1;
            log_printf("PREVIEW loop-integrity-fail loops=%u frames=%u "
                       "stop=1 no_fake_completion=1\n",
                       (unsigned int)g_preview_loops,
                       (unsigned int)g_preview_frames);
            outcome = 1;
            break;
        }
        g_preview_loops++;
        log_printf("PREVIEW loop-complete loops=%u frames=%u tagged=%u "
                   "fallback=%u next=abc_measure_one_clip_only\n",
                   (unsigned int)g_preview_loops,
                   (unsigned int)g_preview_frames,
                   (unsigned int)g_preview_tagged,
                   (unsigned int)g_preview_fallback);
        /* Exactly one complete clip: the loop's audio finish already drained
         * through sceAudioOutOutput(port, NULL) and all owners stay retained;
         * ABC measurement follows in main after this function shuts the
         * presenter down. */
        log_printf("PREVIEW clip-complete loops=%u frames=%u expected=%u "
                   "tagged=%u fallback=%u clip_duration_us=%llu "
                   "audio_written_us=%llu owner_retained=1 "
                   "next=abc_measure display=off\n",
                   (unsigned int)g_preview_loops,
                   (unsigned int)g_preview_frames,
                   (unsigned int)g_expected_count,
                   (unsigned int)g_preview_tagged,
                   (unsigned int)g_preview_fallback,
                   (unsigned long long)g_clip_duration_us,
                   (unsigned long long)avc_probe_audio_written_us());
        break;
    }
    rc = avc_probe_video_finish();
    if (rc != AVC_PROBE_VIDEO_OK) {
        g_preview_gpu_rc = avc_probe_video_last_rc();
        log_printf("PREVIEW finish-failed rc=%d last_sdk_rc=0x%08X\n", rc,
                   (unsigned int)g_preview_gpu_rc);
        outcome = 2;
    }
    avc_probe_video_shutdown(g_preview_ctrl_rc < 0
                                  ? "ctrl-error"
                                  : (g_preview_cancel
                                         ? "START-normal-cancel"
                                         : "preview-stop"));
    if (g_preview_ctrl_rc < 0) {
        outcome = 2;
        log_printf("PREVIEW ctrl-error-stop rc=0x%08X outcome=2\n",
                   (unsigned int)g_preview_ctrl_rc);
    }
    if (g_stop_all) {
        outcome = 2;
    }
    if (g_preview_cancel || outcome != 0) {
        avc_probe_audio_cancel(g_preview_cancel ? "preview-START-cancel"
                                                : "preview-abort");
    }
    /* The preview batch ends here: flush the tail before ABC switches back to
     * its original per-AU direct/batch behavior. */
    g_log_batch_active = 0;
    (void)log_flush_batch();
    log_printf("PREVIEW stop outcome=%d loops=%u frames=%u tagged=%u "
               "fallback=%u cancel=%d cancelled=%d measure_fail=%d "
               "ctrl_rc=0x%08X gpu_rc=0x%08X audio_available=%d "
               "audio_written_samples=%llu audio_written_us=%llu "
               "audio_blocks=%u audio_aus=%u "
               "tag_order=unverified_for_pixels "
               "sync_basis=submission_wall_anchor "
               "playback_latency_unknown=1 next=abc_measure\n",
               outcome, (unsigned int)g_preview_loops,
               (unsigned int)g_preview_frames,
               (unsigned int)g_preview_tagged,
               (unsigned int)g_preview_fallback, g_preview_cancel,
               g_preview_cancel,
               g_preview_measure_fail, (unsigned int)g_preview_ctrl_rc,
               (unsigned int)g_preview_gpu_rc,
               avc_probe_audio_available(),
               (unsigned long long)avc_probe_audio_written_samples(),
               (unsigned long long)avc_probe_audio_written_us(),
               (unsigned int)avc_probe_audio_loop_blocks(),
               (unsigned int)avc_probe_audio_loop_aus());
    return outcome;
}

static int check_root(void)
{
    SceIoStat st;
    int rc;

    memset(&st, 0, sizeof st);
    rc = sceIoGetstat(PROBE_ROOT, &st);
    log_printf("ROOT stat path=%s rc=0x%08X mode=0x%08X size=%d\n",
               PROBE_ROOT, (unsigned int)rc,
               (unsigned int)st.st_mode, (int)st.st_size);
    if (rc != 0) {
        log_printf("ROOT exists=0 no_mkdir_no_fake_ready=1\n");
        return 0;
    }
    if (!SCE_S_ISDIR(st.st_mode)) {
        log_printf("ROOT exists=1 directory=0 no_fake_ready=1\n");
        return 0;
    }
    log_printf("ROOT exists=1 directory=1\n");
    return 1;
}

int main(void)
{
    MovieCatalog *catalog = NULL;
    MovieStore *store = NULL;
    MovieCatalogStatus catalog_status;
    MovieStoreStatus store_status;
    MovieStoreInfo info;
    char directory[MOVIE_CATALOG_PATH_MAX];
    uint32_t i;
    int overall = 0;
    int rc;
    int store_close_result = 0;
    int store_close_ptr = 0;
    int catalog_close_result = 0;
    int catalog_close_ptr = 0;
    int close_fail;
    int preview_outcome = 0;

    if (log_open_exclusive() != 0) {
        return 1;
    }
    log_printf("PROBE mhgu-avc-abi-probe-v16 started "
               "preview_pool=4_cap1 display_order=sorted_source_pts "
               "audio_output_rc_policy=negative_is_error "
               "positive_output_semantics=undocumented_positive "
               "no_playback_claim=1 video_present=timed_vblank_slot "
               "wait_after_gpu_finish=1 "
               "timed_api=avc_probe_video_present_timed\n");
    log_printf("BOUNDARY matrix_display_enabled=1 visual_confirm=none "
               "display_only_in_sync_loop=1 abc_display=off "
               "phase_order=sync_loop_first_abc_after "
               "case_a_evidence=v8_device_pass "
               "gxm_coexist_sync_loop_first=1 "
               "abc_probe_params_kept=1 gxm_owners_until_process_exit=1 "
               "audio=public_SceAudioOut_MAIN_plus_AAC_LC "
               "audio_worker=dedicated_pthread "
               "sync_basis=submission_wall_anchor "
               "playback_latency_unknown=1 "
               "tag_order=unverified_for_pixels "
               "audio_only_in_sync_loop=1 no_romfs no_mp4 "
               "no_aot no_gid no_interpreter no_guest_call "
               "no_production_ready no_game_menu no_cg_claim "
               "no_fps_claim no_sync_accuracy_claim\n");
    log_printf("LOG exclusive_create=1 truncate=0 path=%s\n",
               PROBE_LOG_PATH);
    log_printf("LOG batch=1 buffer_bytes=%u "
               "flush=full_batch_or_1s_or_phase_end "
               "preview_no_per_au_flush=1 abc_per_au_unchanged=1 "
               "direct_fallback=1 full_buffer_early_flush=1 "
               "manual_exit_ram_tail_may_be_lost=1\n",
               (unsigned int)PROBE_LOG_BATCH_BYTES);
    log_printf("CONTENT plan algorithm=fnv1a64 points=16 bytes=64 "
               "hash_byte_order=little_endian_word_bytes grid=8x2 "
               "x=(col+1)*960/9 y=(row+1)*540/3 offset=(y*960+x)*4 "
               "read=memcpy4_in_place no_alloc=1 no_full_frame_scan=1 "
               "no_copy=1 no_render=1 no_csc=1 no_scale=1 "
               "no_sentinel_reset=1 no_tag_sort=1 cache_guess=0 "
               "same_run_scope=consecutive_equal_sampled_outputs "
               "sample_equal_not_fullframe=1 fullframe_equal=not_claimed "
               "pixel_order=not_claimed lcd_picture=not_claimed "
               "sample_us_scope=read_plus_hash_only "
               "log_overhead_excluded=1 content_lines_batched=1\n");
    if (g_stop_all) {
        overall = 2;
        goto out;
    }

    memset(&catalog_status, 0, sizeof catalog_status);
    memset(&store_status, 0, sizeof store_status);
    memset(&info, 0, sizeof info);
    memset(directory, 0, sizeof directory);

    if (!check_root()) {
        overall = 2;
        goto out;
    }

    rc = movie_catalog_open(PROBE_ROOT, &catalog, &catalog_status);
    log_printf("CATALOG open root=%s result=%d native=0x%08X bytes=%u\n",
               PROBE_ROOT, (int)rc,
               (unsigned int)catalog_status.native_error,
               (unsigned int)catalog_status.bytes_read);
    if (rc != MOVIE_CATALOG_OK) {
        overall = 2;
        goto out;
    }

    rc = movie_catalog_lookup(catalog, PROBE_KEY, directory,
                              (uint32_t)sizeof directory,
                              &catalog_status);
    log_printf("CATALOG lookup key=%s result=%d native=0x%08X bytes=%u "
               "directory=%s\n",
               PROBE_KEY, (int)rc,
               (unsigned int)catalog_status.native_error,
               (unsigned int)catalog_status.bytes_read, directory);
    if (rc != MOVIE_CATALOG_OK) {
        overall = 2;
        goto out;
    }

    rc = movie_store_open(directory, &store, &store_status);
    log_printf("STORE open dir=%s result=%d native=0x%08X\n",
               directory, (int)rc,
               (unsigned int)store_status.native_error);
    if (rc != MOVIE_STORE_OK) {
        overall = 2;
        goto out;
    }

    rc = movie_store_info(store, &info, &store_status);
    log_printf("STORE info result=%d native=0x%08X flags=0x%X video=%u "
               "audio=%u wh=%ux%u\n",
               (int)rc, (unsigned int)store_status.native_error,
               (unsigned int)info.flags,
               (unsigned int)info.video_count,
               (unsigned int)info.audio_count,
               (unsigned int)info.width, (unsigned int)info.height);
    if (rc != MOVIE_STORE_OK) {
        overall = 2;
        goto out;
    }
    if ((info.flags & MOVIE_STORE_HAS_VIDEO) == 0u ||
        info.video_count != PROBE_AU_MAX ||
        info.width != PROBE_VISIBLE_WIDTH ||
        info.height != PROBE_VISIBLE_HEIGHT) {
        log_printf("STORE resource-mismatch video=%u width=%u height=%u "
                   "expected_video=%u visible=%ux%u\n",
                   (unsigned int)info.video_count,
                   (unsigned int)info.width,
                   (unsigned int)info.height,
                   (unsigned int)PROBE_AU_MAX,
                   (unsigned int)PROBE_VISIBLE_WIDTH,
                   (unsigned int)PROBE_VISIBLE_HEIGHT);
        overall = 2;
        goto out;
    }
    if (info.clip_duration_us > 0) {
        g_clip_duration_us = (uint64_t)info.clip_duration_us;
    } else {
        log_printf("STORE clip-duration-invalid %lld preview_unavailable=1\n",
                   (long long)info.clip_duration_us);
    }

    if (!expected_build(store)) {
        overall = 2;
        goto out;
    }

    log_printf("SYS bootstrap=linked_import library=SceVideodecUser "
               "sysmodule_query=none sysmodule_load=none "
               "init_result_authoritative=1 no_ready_claim=1\n");
    log_printf("SCAN proof_scratch=normal_process_scratch bytes=%u aligned=64 "
               "words=%u copy=memcpy_from_uncached_payload sampling=0 "
               "memtype_hw_measured=0 render=0 csc=0\n",
               (unsigned int)PROBE_FRAME_BYTES,
               (unsigned int)(PROBE_FRAME_BYTES / 4u));
    if (g_stop_all) {
        overall = 2;
        goto out;
    }

    /* v10: show and hear the clip first.  expected_build() above is a required
     * prerequisite (g_expected_count/g_expected_tags/g_source_pts feed the
     * sync loop), and catalog/store/clip duration are already validated. */
    log_printf("PHASE phase_order=sync_loop_first_abc_after "
               "case_a_evidence=v8_device_pass display=sync_loop_only "
               "abc=measure_only v9_device_stop=case_a_frame_285_user_exited "
               "v9_case_a_approx_ms_per_frame=83 "
               "v9_log_missing=AUDIO_gate_PREVIEW_SUMMARY "
               "v8_case_a_cap1_device=PASS expected1535=output1535 "
               "normal1533 stop2 no_duplicate_missing=1\n");
    preview_outcome = preview_run(store, directory);
    /* One CONTENT summary for every preview outcome.  preview_run already
     * flushed its 64 KiB batch at phase end; this direct line never discards
     * an unflushed byte. */
    content_summary_log();
    g_phase_abc = 1;
    log_printf("PHASE sync_loop_done outcome=%d cancelled=%d "
               "next=abc_measure display=off abc_display=measure_only "
               "cancel_continues_abc=1\n",
               preview_outcome, g_preview_cancel);
    log_printf("MATRIX matrix_display=off phase=abc "
               "reason=display_only_in_sync_loop "
               "presenter=off_no_abc_present no_fake_draw=1 "
               "abc_measure_only=1\n");

    if (any_retained()) {
        g_stop_all = 1;
        log_printf("RETAINED gate phase=abc_loop entry_block=1 stop_all=1 "
                   "no_new_case=1 existing_owners_preserved=1\n");
    }
    for (i = 0u; i < 3u; i++) {
        CaseResult cr;

        if (g_stop_all) {
            break;
        }
        g_cases_run++;
        cr = case_run(&g_case_plans[i], store);
        if (cr == CASE_PASS) {
            g_cases_pass++;
        } else if (cr == CASE_MEAS_FAIL) {
            g_cases_fail++;
        } else {
            g_cases_abort++;
        }
        if (g_stop_all) {
            break;
        }
    }

    if (g_cases_run == 3u && g_cases_pass == 3u && !g_stop_all) {
        overall = 0;
    } else if (g_cases_abort != 0u || g_stop_all) {
        overall = 2;
    } else {
        overall = 1;
    }
    /* The sync-loop outcome never changes ABC's own counts or verdicts.  It is
     * folded only after ABC has run, so a pure presenter failure cannot skip
     * the measurement; the same outcome mapping as the old post-ABC gate is
     * kept (2 -> stop_all + overall 2, 1 -> overall 1 unless already worse). */
    if (preview_outcome == 2) {
        g_stop_all = 1;
        overall = 2;
    } else if (preview_outcome == 1 && overall == 0) {
        overall = 1;
    }

out:
    if (g_stop_all || g_log_failed) {
        overall = 2;
    }
    /* A started (or partially started) presenter is finished/shut down exactly
     * once here when the preview loop did not already own that close; its
     * owners stay latched until process exit and are never freed. */
    if (g_matrix_display_attempted && !g_preview_attempted) {
        int frc = AVC_PROBE_VIDEO_OK;

        if (g_matrix_display_started) {
            frc = avc_probe_video_finish();
        }
        if (frc != AVC_PROBE_VIDEO_OK) {
            g_matrix_display_rawrc = avc_probe_video_last_rc();
        }
        log_printf("MATRIX shutdown why=owner_to_process_exit started=%d "
                   "failed=%d frames=%u finish_rc=%d last_sdk_rc=0x%08X "
                   "finish_skipped_not_started=%d no_unmap_no_free=1\n",
                   g_matrix_display_started, g_matrix_display_failed,
                   (unsigned int)g_matrix_display_frames, frc,
                   (unsigned int)g_matrix_display_rawrc,
                   g_matrix_display_started ? 0 : 1);
        avc_probe_video_shutdown("matrix-owner-process-exit");
    }

    if (store != NULL) {
        MovieStoreStatus cs;
        MovieStoreResult cr;

        memset(&cs, 0, sizeof cs);
        cr = movie_store_close(&store, &cs);
        store_close_result = (int)cr;
        store_close_ptr = store != NULL ? 1 : 0;
        if (cr != MOVIE_STORE_OK || store != NULL) {
            overall = 2;
        }
        log_printf("STORE close result=%d native=0x%08X "
                   "pointer_retained=%d not_forced_free=1\n",
                   (int)cr, (unsigned int)cs.native_error,
                   store != NULL ? 1 : 0);
    }
    if (catalog != NULL) {
        MovieCatalogStatus cc;
        MovieCatalogResult cr;

        memset(&cc, 0, sizeof cc);
        cr = movie_catalog_close(&catalog, &cc);
        catalog_close_result = (int)cr;
        catalog_close_ptr = catalog != NULL ? 1 : 0;
        if (cr != MOVIE_CATALOG_OK || catalog != NULL) {
            overall = 2;
        }
        log_printf("CATALOG close result=%d native=0x%08X bytes=%u "
                   "pointer_retained=%d not_forced_free=1\n",
                   (int)cr, (unsigned int)cc.native_error,
                   (unsigned int)cc.bytes_read,
                   catalog != NULL ? 1 : 0);
    }

    close_fail = (store_close_result != MOVIE_STORE_OK ||
                  store_close_ptr != 0 ||
                  catalog_close_result != MOVIE_CATALOG_OK ||
                  catalog_close_ptr != 0) ? 1 : 0;
    if (g_log_failed) {
        overall = 2;
    }
    log_printf("SUMMARY cases_run=%u pass=%u measure_fail=%u abort=%u "
               "clean=%u case_a_pass=%d "
               "stop_all=%d sysmodule_owned=%d log_fd=%d log_failed=%d "
               "close_fail=%d store_close=%d store_ptr=%d "
               "catalog_close=%d catalog_ptr=%d\n",
               (unsigned int)g_cases_run,
               (unsigned int)g_cases_pass,
               (unsigned int)g_cases_fail,
               (unsigned int)g_cases_abort,
               (unsigned int)g_cases_clean, g_case_a_pass,
               g_stop_all, g_sysmodule_owned, (int)g_log_fd,
               g_log_failed, close_fail, store_close_result,
               store_close_ptr, catalog_close_result, catalog_close_ptr);
    log_printf("PREVIEW summary started=%d attempted=%d loops=%u frames=%u "
               "tagged=%u fallback=%u cancel=%d measure_fail=%d "
               "ctrl_rc=0x%08X gpu_rc=0x%08X audio_available=%d "
               "audio_written_samples=%llu audio_written_us=%llu "
               "audio_blocks=%u audio_aus=%u "
               "tag_order=unverified_for_pixels "
               "sync_basis=submission_wall_anchor "
               "playback_latency_unknown=1\n",
               g_preview_started, g_preview_attempted,
               (unsigned int)g_preview_loops,
               (unsigned int)g_preview_frames,
               (unsigned int)g_preview_tagged,
               (unsigned int)g_preview_fallback, g_preview_cancel,
               g_preview_measure_fail, (unsigned int)g_preview_ctrl_rc,
               (unsigned int)g_preview_gpu_rc,
               avc_probe_audio_available(),
               (unsigned long long)avc_probe_audio_written_samples(),
               (unsigned long long)avc_probe_audio_written_us(),
               (unsigned int)avc_probe_audio_loop_blocks(),
               (unsigned int)avc_probe_audio_loop_aus());
    log_printf("MATRIX summary attempted=%d started=%d failed=%d frames=%u "
               "raw_sdk_rc=0x%08X visible_claim=none visual_confirm=none "
               "display_only=1 no_fps_claim=1 no_sync_claim=1\n",
               g_matrix_display_attempted, g_matrix_display_started,
               g_matrix_display_failed,
               (unsigned int)g_matrix_display_frames,
               (unsigned int)g_matrix_display_rawrc);
    log_printf("PREVIEW retained attempted=%d owner_detail=PLAY_lines "
               "audio_owner=see_AUDIO_lines to_process_exit=%d "
               "no_lcd_withdraw_claim=1\n",
               g_preview_attempted, g_preview_attempted);
    log_printf("RETAINED decoder=%d library=%d dpb=%d out0=%d out1=%d "
               "out2=%d out3=%d\n",
               g_retained_decoder, g_retained_library, g_retained_dpb,
               g_retained_out0, g_retained_out1,
               g_retained_out2, g_retained_out3);
    log_printf("OWNERS_AT_EXIT sysmodule_owned=%d "
               "videodec_counter_only=1 "
               "audio_module_owner=see_AUDIO_aac-open "
               "no_forced_unload=1\n",
               g_sysmodule_owned);
    if (g_log_failed) {
        overall = 2;
    }

    avc_probe_audio_shutdown("process-exit");
    log_printf("PROBE done overall=%d\n", overall);
    rc = log_close();
    if (rc != 0 || g_log_failed) {
        overall = 2;
    }
    sceKernelExitProcess(overall);
    return overall;
}
