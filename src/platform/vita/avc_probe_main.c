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
 * immediately, before any ABC case.  v12: each decoded RGBA frame is handed to
 * the presenter as the caller payload; the presenter maps that payload once
 * with GPU READ and builds its LINEAR_STRIDED texture directly on it, falling
 * back to the private USER_RW_UNCACHE staging copy only when the map or texture
 * init fails, and always finishes the GPU before returning.  The frame is
 * presented with the project's own debug_ui_gxp.h program pair.
 * The real SceAudioOut MAIN port and the real AAC-LC decoder pace that clip
 * through blocking public Output calls when both are available; otherwise the
 * original source-PTS wait is used and the log says sync=none
 * reason=audio_unavailable.  A real presenter failure is recorded but never
 * faked or retried, so the ABC measurement can still continue after it.  After
 * that one clip the presenter is finished/shut down (owners retained to process
 * exit) and only then do A/B/C run as pure measurement with display off; a real
 * SDK rejection there is still a measured case result and does not stop the
 * next case.  The clip is not a game menu and not a complete CG; no hardware
 * latency, sync accuracy or fps is claimed, and the display byte order is
 * confirmed only by the later screen run, never claimed proven here.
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
 * Log rules: one versioned new file opened O_CREAT|O_EXCL|O_WRONLY.  O_TRUNC is
 * never used.  One fed AU's already-formatted lines are batched in a 64 KiB RAM
 * buffer and flushed once per AU through the same real sceIoWrite loop (early
 * flush when full, never overflow); all other lines stay direct, and log_close
 * forces a final flush.  A manual PS exit can still lose the RAM tail of the
 * current AU, and that loss is never reported as persisted.  A partial
 * sceIoWrite is completed in a loop; any failure keeps
 * the already-written prefix, stops further writes and never reopens or
 * overwrites another path.  fd 0 is a valid descriptor, so open flags carry the
 * ownership truth.  The resource root is only stat'ed, never created, so an
 * absent tree can never be reported as ready.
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

#define PROBE_LOG_PATH "ux0:/data/mhxx/avc-abi-probe-v12.log"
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
#define PROBE_FRAME_BYTES (PROBE_FRAME_WIDTH * PROBE_FRAME_HEIGHT * PROBE_PIXEL_BYTES)
#define PROBE_GUARD_BYTES 4096u
#define PROBE_OUT_BLOCK_BYTES (2u * 1024u * 1024u)
#define PROBE_OUT_SLOTS 2u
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

typedef struct BlockOwner {
    SceUID uid;
    void *base;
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

typedef struct PixelProof {
    uint32_t changed_words;
    uint32_t first_change;
    uint32_t digest;
} PixelProof;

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
    OutSlot slots[PROBE_OUT_SLOTS];
    SceAvcdecCtrl ctrl;
    SceAvcdecPicture *pics[PROBE_OUT_SLOTS];
    SceAvcdecArrayPicture array;
    Measurement meas;
    uint32_t preview_outputs;
    uint32_t preview_presents;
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

static SceUID g_log_fd = -1;
static int g_log_open;
static int g_log_failed;
/* One AU's lines wait in this RAM batch; the original sceIoWrite loop below is
 * still the only disk writer, flushes early when full and never overflows. */
static char g_log_batch[PROBE_LOG_BATCH_BYTES];
static uint32_t g_log_batch_len;
static int g_log_batch_active;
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
static int g_retained_decoder;
static int g_retained_library;
static int g_retained_dpb;
static int g_retained_out0;
static int g_retained_out1;

/* Preview-only pacing: real source PTS in source order plus a sorted copy.  The
 * sorted copy is only a preview fallback when the returned native tag is
 * unknown; it is never called native-tag proof or audio/video sync. */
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
/* One absolute source-clock deadline per preview loop; reset by case_run. */
static uint64_t g_preview_deadline_us;
static int g_preview_deadline_valid;
static int g_preview_measure_fail;
static int g_preview_gpu_rc;
static int g_preview_started;
static int g_preview_attempted;

/* Per-loop preview stage timing.  These are measured wall-clock sums only;
 * they never feed an fps, latency or sync-accuracy claim. */
typedef struct PreviewPacingStats {
    uint64_t audio_output_us;
    uint64_t video_decode_us;
    uint64_t present_us;
    uint64_t worst_late_us;
    uint64_t max_clock_diff_us;
    uint32_t frames;
    uint32_t late_frames;
    uint32_t clock_diff_frames;
} PreviewPacingStats;
static PreviewPacingStats g_preview_pacing;
static uint64_t g_preview_audio_written_us;
static int g_preview_audio_fallback_logged;

/* v10 phase: one sync-loop clip runs first; ABC is measurement only and must
 * not touch the presenter that the sync loop already finished/shut down. */
static int g_phase_abc;

/* Per-frame stage timing for the first eight sync-loop frames.  These are
 * wall-clock observations only; they never feed an fps or sync claim. */
static uint64_t g_preview_frame_audio_us;
static uint64_t g_preview_frame_decode_us;
static uint64_t g_preview_frame_present_us;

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

    g_log_batch_len = 0u;
    if (len == 0u) {
        return 1;
    }
    return log_write_direct(g_log_batch, len);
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
    }
    memcpy(g_log_batch + g_log_batch_len, data, len);
    g_log_batch_len += len;
    return 1;
}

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
    return g_retained_decoder || g_retained_library || g_retained_dpb ||
           g_retained_out0 || g_retained_out1;
}

/* Real source-PTS spacing.  A returned tag that exactly matches the probe's
 * measured expected tag uses that source PTS (tag association is the probe's
 * own measurement, not an independent native-unit claim).  An unknown tag
 * falls back to the sorted real source PTS at the output ordinal and logs the
 * preview-only fallback explicitly.  The tail frame is held to
 * g_clip_duration_us. */
static uint64_t preview_hold_us(uint32_t upper, uint32_t lower,
                                uint32_t ordinal, uint64_t *pts_out,
                                int *fallback)
{
    uint64_t tag;
    uint64_t cur = 0u;
    uint64_t next;
    uint32_t i;
    uint32_t lo;
    uint32_t hi;
    uint32_t mid;
    int found = 0;

    *fallback = 0;
    if (!(upper == PROBE_PTS_UNKNOWN && lower == PROBE_PTS_UNKNOWN)) {
        tag = ((uint64_t)upper << 32) | (uint64_t)lower;
        for (i = 0u; i < g_expected_count; i++) {
            if (g_expected_tags[i] == tag) {
                cur = g_source_pts[i];
                found = 1;
                break;
            }
        }
    }
    if (!found) {
        if (g_expected_count == 0u) {
            *pts_out = 0u;
            *fallback = 1;
            return 0u;
        }
        if (ordinal >= g_expected_count) {
            ordinal = g_expected_count - 1u;
        }
        cur = g_source_pts_sorted[ordinal];
        *fallback = 1;
    }
    *pts_out = cur;
    lo = 0u;
    hi = g_expected_count;
    while (lo < hi) {
        mid = (lo + hi) / 2u;
        if (g_source_pts_sorted[mid] <= cur) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    next = lo < g_expected_count ? g_source_pts_sorted[lo]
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

static void preview_pacing_reset(void)
{
    memset(&g_preview_pacing, 0, sizeof g_preview_pacing);
    g_preview_audio_written_us = 0u;
    g_preview_audio_fallback_logged = 0;
}

static void preview_pacing_note(uint64_t late_us, uint64_t clock_diff_us,
                                int clock_valid)
{
    uint64_t avg_audio;
    uint64_t avg_decode;
    uint64_t avg_present;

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
    avg_audio = g_preview_pacing.audio_output_us / g_preview_pacing.frames;
    avg_decode = g_preview_pacing.video_decode_us /
                 g_preview_pacing.frames;
    avg_present = g_preview_pacing.present_us / g_preview_pacing.frames;
    log_printf("PREVIEW timing frames=%u audio_output_us=%llu "
               "video_decode_us=%llu present_us=%llu "
               "avg_audio_output_us=%llu avg_video_decode_us=%llu "
               "avg_present_us=%llu late_frames=%u worst_late_us=%llu "
               "clock_diff_max_us=%llu clock_diff_valid_frames=%u "
               "audio_blocks=%u audio_aus=%u sync_claim=none fps_claim=none\n",
               (unsigned int)g_preview_pacing.frames,
               (unsigned long long)g_preview_pacing.audio_output_us,
               (unsigned long long)g_preview_pacing.video_decode_us,
               (unsigned long long)g_preview_pacing.present_us,
               (unsigned long long)avg_audio,
               (unsigned long long)avg_decode,
               (unsigned long long)avg_present,
               (unsigned int)g_preview_pacing.late_frames,
               (unsigned long long)g_preview_pacing.worst_late_us,
               (unsigned long long)g_preview_pacing.max_clock_diff_us,
               (unsigned int)g_preview_pacing.clock_diff_frames,
               (unsigned int)avc_probe_audio_loop_blocks(),
               (unsigned int)avc_probe_audio_loop_aus());
}

static void preview_pacing_summary(void)
{
    uint64_t avg_audio = 0u;
    uint64_t avg_decode = 0u;
    uint64_t avg_present = 0u;

    if (g_preview_pacing.frames > 0u) {
        avg_audio = g_preview_pacing.audio_output_us /
                    g_preview_pacing.frames;
        avg_decode = g_preview_pacing.video_decode_us /
                     g_preview_pacing.frames;
        avg_present = g_preview_pacing.present_us /
                      g_preview_pacing.frames;
    }
    log_printf("PREVIEW timing-summary frames=%u audio_output_us=%llu "
               "video_decode_us=%llu present_us=%llu "
               "avg_audio_output_us=%llu avg_video_decode_us=%llu "
               "avg_present_us=%llu late_frames=%u worst_late_us=%llu "
               "clock_diff_max_us=%llu clock_diff_valid_frames=%u "
               "audio_blocks=%u audio_aus=%u audio_written_samples=%llu "
               "audio_written_us=%llu audio_available=%d "
               "sync_claim=none fps_claim=none\n",
               (unsigned int)g_preview_pacing.frames,
               (unsigned long long)g_preview_pacing.audio_output_us,
               (unsigned long long)g_preview_pacing.video_decode_us,
               (unsigned long long)g_preview_pacing.present_us,
               (unsigned long long)avg_audio,
               (unsigned long long)avg_decode,
               (unsigned long long)avg_present,
               (unsigned int)g_preview_pacing.late_frames,
               (unsigned long long)g_preview_pacing.worst_late_us,
               (unsigned long long)g_preview_pacing.max_clock_diff_us,
               (unsigned int)g_preview_pacing.clock_diff_frames,
               (unsigned int)avc_probe_audio_loop_blocks(),
               (unsigned int)avc_probe_audio_loop_aus(),
               (unsigned long long)avc_probe_audio_written_samples(),
               (unsigned long long)avc_probe_audio_written_us(),
               avc_probe_audio_available());
}

static int log_open_exclusive(void)
{
    SceUID fd = sceIoOpen(PROBE_LOG_PATH,
                          SCE_O_WRONLY | SCE_O_CREAT | SCE_O_EXCL, 0644);
    if (fd < 0) {
        sceClibPrintf("avc probe: exclusive log open failed path=%s rc=0x%08X\n",
                      PROBE_LOG_PATH, (unsigned int)fd);
        return (int)fd;
    }
    g_log_fd = fd;
    g_log_open = 1;
    g_log_failed = 0;
    log_printf("LOG opened path=%s fd=%d exclusive=1 truncate=0\n",
               PROBE_LOG_PATH, (int)fd);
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
    block->owned = 0;

    uid = sceKernelAllocMemBlock(name, type, (SceSize)size, NULL);
    if (uid >= 0) {
        block->uid = uid;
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
    if (rt == NULL) {
        return;
    }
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
               "audio_sync=planned_audioout_clock latency_claim=none\n",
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

    if (rt == NULL || rt->plan == NULL || slot_index >= rt->plan->cap) {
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

    log_printf("OUT meta case=%s kind=%s au=%u slot=%u size=0x%X pix=0x%X "
               "pitch=%u frame=%ux%u hv=%ux%u crop=%u/%u/%u/%u "
               "pts=%08X:%08X tick=%u/%u ffr=%u\n",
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
               (unsigned int)slot->pic.info.fixedFrameRateFlag);
    if (rt->plan->preview) {
        log_printf("OUT pixel case=%s kind=%s au=%u slot=%u audit=off "
                   "phase=sync_loop changed=unknown\n",
                   rt->plan->name, pic_kind_name(kind),
                   (unsigned int)au_index, (unsigned int)slot_index);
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
        uint64_t frame_pts = 0u;
        uint64_t source_interval_us;
        uint64_t now_us;
        uint64_t requested_wait_us;
        uint64_t wait_us;
        uint64_t late_us;
        uint64_t clock_diff_us = 0u;
        uint64_t audio_written_us;
        int clock_valid;
        int fallback = 0;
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
        source_interval_us = preview_hold_us(pts_upper, pts_lower,
                                             g_preview_ordinal, &frame_pts,
                                             &fallback);
        if (!g_preview_deadline_valid) {
            g_preview_deadline_us = preview_now_us();
            g_preview_deadline_valid = 1;
        }
        if (source_interval_us > UINT64_MAX - g_preview_deadline_us) {
            rt->preview_error = 1;
            rt->preview_error_rc = 0;
            log_printf("PREVIEW timeline-overflow frame=%u deadline_us=%llu "
                       "source_interval_us=%llu local_error=1 no_sdk_rc=1 "
                       "stop=1\n",
                       (unsigned int)g_preview_ordinal,
                       (unsigned long long)g_preview_deadline_us,
                       (unsigned long long)source_interval_us);
            return -1;
        }
        g_preview_deadline_us += source_interval_us;
        {
            uint64_t present_t0 = preview_now_us();
            uint64_t present_us;

            /* Sync loop: the decoder payload is handed directly to the
             * presenter.  v12: the presenter maps it once for GPU READ and
             * builds the texture on it (path=direct_texture); only a map or
             * texture-init failure takes the copied-staging fallback with its
             * real rc logged.  Either way present returns after sceGxmFinish(),
             * before the next AU is decoded into this same payload.  No
             * main-loop frame copy. */
            vrc = avc_probe_video_present(slot->payload, PROBE_FRAME_BYTES);
            present_us = preview_now_us() - present_t0;
            g_preview_frame_present_us = present_us;
            g_preview_pacing.present_us += present_us;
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
        g_preview_ordinal++;
        rt->preview_outputs++;
        rt->preview_presents++;
        g_preview_frames++;
        if (fallback) {
            g_preview_fallback++;
        } else {
            g_preview_tagged++;
        }
        now_us = preview_now_us();
        requested_wait_us = g_preview_deadline_us > now_us
                                ? g_preview_deadline_us - now_us
                                : 0u;
        late_us = now_us > g_preview_deadline_us
                      ? now_us - g_preview_deadline_us
                      : 0u;
        clock_valid = avc_probe_audio_available();
        audio_written_us = avc_probe_audio_written_us();
        if (clock_valid) {
            clock_diff_us = audio_written_us >= frame_pts
                                ? audio_written_us - frame_pts
                                : frame_pts - audio_written_us;
            wait_us = 0u; /* blocking Output already advanced the clock */
        } else {
            wait_us = requested_wait_us; /* original pure-video pacing */
        }
        log_printf("PLAY frame=%u loop=%u kind=%s au=%u pts_us=%llu "
                   "source_interval_us=%llu requested_wait_us=%llu "
                   "wait_us=%llu late_us=%llu shown=1 tag_assoc=%s%s "
                   "audio=%s sync=%s%s written_samples=%llu "
                   "written_us=%llu clock_diff_us=%llu "
                   "clock_diff_valid=%d\n",
                   (unsigned int)g_preview_ordinal,
                   (unsigned int)g_preview_loops, pic_kind_name(kind),
                   (unsigned int)au_index,
                   (unsigned long long)frame_pts,
                   (unsigned long long)source_interval_us,
                   (unsigned long long)requested_wait_us,
                   (unsigned long long)wait_us,
                   (unsigned long long)late_us,
                   fallback ? "sorted_source_pts_preview_only"
                            : "probe_expected_exact",
                   fallback ? " native_tag_unproven=1 no_sync_claim=1" : "",
                   clock_valid ? "active" : "unavailable",
                   clock_valid ? "audio_clock" : "none",
                   clock_valid ? " audio_latency_claim=none"
                              : " reason=audio_unavailable",
                   (unsigned long long)avc_probe_audio_written_samples(),
                   (unsigned long long)audio_written_us,
                   (unsigned long long)clock_diff_us, clock_valid);
        if (g_preview_ordinal <= 8u) {
            log_printf("PREVIEW timing-frame frame=%u au=%u "
                       "audio_output_us=%llu video_decode_us=%llu "
                       "present_us=%llu pts_us=%llu written_us=%llu "
                       "sync_claim=none fps_claim=none\n",
                       (unsigned int)g_preview_ordinal,
                       (unsigned int)au_index,
                       (unsigned long long)g_preview_frame_audio_us,
                       (unsigned long long)g_preview_frame_decode_us,
                       (unsigned long long)g_preview_frame_present_us,
                       (unsigned long long)frame_pts,
                       (unsigned long long)audio_written_us);
        }
        if (!clock_valid && !g_preview_audio_fallback_logged) {
            log_printf("PREVIEW sync=none reason=audio_unavailable "
                       "phase=sync_loop video_pacing=source_pts_original "
                       "owner=process_exit\n");
            g_preview_audio_fallback_logged = 1;
        }
        preview_pacing_note(late_us, clock_diff_us, clock_valid);
        if (g_stop_all || rt->preview_cancel) {
            return 0;
        }
        vrc = avc_probe_video_wait(wait_us, preview_poll_start, NULL);
        if (vrc == AVC_PROBE_VIDEO_CANCELLED) {
            rt->preview_cancel = 1;
            g_preview_cancel = 1;
        } else if (vrc != AVC_PROBE_VIDEO_OK) {
            rt->preview_error = 1;
            rt->preview_error_rc = vrc;
            log_printf("PREVIEW wait-error rc=%d last_sdk_rc=0x%08X "
                       "stop=1\n", vrc,
                       (unsigned int)avc_probe_video_last_rc());
            (void)avc_probe_video_finish();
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
    for (i = 0u; i < rt->plan->cap; i++) {
        if (!slot_prepare(&rt->slots[i], rt->plan->preview ? 0 : 1)) {
            log_printf("DECODE prepare-failed case=%s slot=%u\n",
                       rt->plan->name, (unsigned int)i);
            return DECODE_CALL_UNSAFE;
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
    log_printf("DECODE case=%s kind=%s au=%u rc=0x%08X numOut=%u numElm=%u\n",
               rt->plan->name, pic_kind_name(kind), (unsigned int)au_index,
               (unsigned int)rc, (unsigned int)array->numOfOutput,
               (unsigned int)array->numOfElm);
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

    num_out = array->numOfOutput;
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
    log_printf("AVAIL case=%s au=%u when=%s rc=0x%08X\n",
               rt->plan->name, (unsigned int)au_index, when,
               (unsigned int)rc);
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

    log_printf("FEED case=%s au=%u size=%u in_pts=%08X:%08X "
               "dts=%08X:%08X\n",
               rt->plan->name, (unsigned int)index,
               (unsigned int)packet.size,
               (unsigned int)tag_upper, (unsigned int)tag_lower,
               (unsigned int)PROBE_DTS_UNKNOWN,
               (unsigned int)PROBE_DTS_UNKNOWN);

    /* Requirement order: the frame's real source PTS is known here; put the
     * audio output first, then decode/present this video frame.  This is the
     * only audio pump call in the source loop. */
    if (rt->plan->preview) {
        uint64_t audio_t0;
        uint64_t audio_t1;
        int audio_was_available;
        AvcProbeAudioResult audio_result;

        g_preview_frame_audio_us = 0u;
        g_preview_frame_decode_us = 0u;
        g_preview_frame_present_us = 0u;
        audio_was_available = avc_probe_audio_available();
        audio_t0 = preview_now_us();
        audio_result = avc_probe_audio_pump_until(g_source_pts[index]);
        audio_t1 = preview_now_us();
        g_preview_frame_audio_us = audio_t1 - audio_t0;
        g_preview_pacing.audio_output_us += g_preview_frame_audio_us;
        g_preview_audio_written_us = avc_probe_audio_written_us();
        if (audio_was_available &&
            (audio_result != AVC_PROBE_AUDIO_OK ||
             !avc_probe_audio_available())) {
            if (!g_preview_audio_fallback_logged) {
                log_printf("PREVIEW sync=none reason=audio_unavailable "
                           "phase=sync_loop stage=pump au=%u "
                           "result=%d written_us=%llu "
                           "owner=process_exit\n",
                           (unsigned int)index, (int)audio_result,
                           (unsigned long long)g_preview_audio_written_us);
                g_preview_audio_fallback_logged = 1;
            }
        }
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

    /* Batch exactly one AU's already-formatted lines, then flush them through
     * the original sceIoWrite loop.  Every return path restores direct mode; a
     * real flush failure returns FEED_ABORT so the caller cleans up only after
     * the error lines were offered to the log. */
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
    log_printf("CLEAN begin case=%s why=%s library_owned=%d "
               "decoder_created=%d dpb_owned=%d out0_owned=%d "
               "out1_owned=%d\n",
               rt->plan->name, why,
               rt->library_owned, rt->decoder_created,
               rt->dpb.owned, rt->slots[0].block.owned,
               rt->slots[1].block.owned);

    if (rt->decoder_created) {
        rc = sceAvcdecDeleteDecoder(&rt->ctrl);
        log_printf("CLEAN delete case=%s handle=%u rc=0x%08X\n",
                   rt->plan->name, (unsigned int)rt->ctrl.handle,
                   (unsigned int)rc);
        if (rc != 0) {
            log_printf("CLEAN delete-fail case=%s retain_decoder=1 "
                       "retain_library=%d retain_dpb=%d retain_out0=%d "
                       "retain_out1=%d no_term_no_free=1\n",
                       rt->plan->name, rt->library_owned,
                       rt->dpb.owned, rt->slots[0].block.owned,
                       rt->slots[1].block.owned);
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
                       "no_free=1\n",
                       rt->plan->name, rt->dpb.owned,
                       rt->slots[0].block.owned,
                       rt->slots[1].block.owned);
            retain_flags(rt);
            return 0;
        }
        rt->library_owned = 0;
    }

    for (i = 0u; i < PROBE_OUT_SLOTS; i++) {
        if (rt->slots[i].block.owned) {
            rc = block_release(&rt->slots[i].block,
                               i == 0u ? "out0" : "out1");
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
               "out1_owned=%d\n",
               rt->plan->name, clean, rt->library_owned,
               rt->decoder_created, rt->dpb.owned,
               rt->slots[0].block.owned, rt->slots[1].block.owned);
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
    if (g_stop_all) {
        return CASE_ABORT;
    }

    memset(&rt, 0, sizeof rt);
    rt.plan = plan;
    rt.dpb.uid = -1;
    for (i = 0u; i < PROBE_OUT_SLOTS; i++) {
        rt.slots[i].block.uid = -1;
    }
    if (plan->preview) {
        g_preview_ordinal = 0u;
        g_preview_deadline_us = 0u;
        g_preview_deadline_valid = 0;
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
        preview_pacing_reset();
        {
            AvcProbeAudioResult audio_result =
                avc_probe_audio_begin_loop(g_preview_loops);

            log_printf("PREVIEW pixel_audit=off phase=sync_loop "
                       "reason=measurement_only full_sentinel_reset=0 "
                       "word_scan=0 guard_kept=1 abc_audit_unchanged=1\n");
            if (avc_probe_audio_available()) {
                log_printf("PREVIEW audio=active "
                           "clock=blocking_sceAudioOutOutput "
                           "block_us=%u written_samples=0 "
                           "sync_claim=none latency_claim=none\n",
                           (unsigned int)AVC_PROBE_AUDIO_BLOCK_US);
            } else {
                log_printf("PREVIEW audio=unavailable sync=none "
                           "reason=audio_unavailable "
                           "video_pacing=source_pts_original result=%d\n",
                           (int)audio_result);
                g_preview_audio_fallback_logged = 1;
            }
        }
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

    for (i = 0u; i < plan->cap; i++) {
        const char *name0 = i == 0u ? "mhgu_avc_out0" : "mhgu_avc_out1";
        const char *tag0 = i == 0u ? "out0" : "out1";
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

    rt.array.numOfOutput = 0u;
    rt.array.numOfElm = plan->cap;
    for (i = 0u; i < plan->cap; i++) {
        rt.pics[i] = &rt.slots[i].pic;
    }
    rt.array.pPicture = rt.pics;
    memset(&rt.meas, 0, sizeof rt.meas);

    /* Original Init/Query/Create/out0 allocation order is untouched.  Display
     * is owned only by the sync loop now: main sets g_phase_abc after the one
     * preview clip, so ABC never calls this ensure path and the single
     * matrix_display=off line is logged at that phase transition in main. */
    if (!plan->preview) {
        if (!g_phase_abc) {
            (void)matrix_display_ensure("case-out-ready");
        }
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
        fr = feed_one(&rt, store, g_es_buf, i);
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
            (i % 32u) == 0u) {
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
            AvcProbeAudioResult audio_result = avc_probe_audio_finish();

            if (audio_result != AVC_PROBE_AUDIO_OK) {
                log_printf("PREVIEW audio=unavailable sync=none "
                           "reason=audio_unavailable stage=finish "
                           "result=%d owner=process_exit\n",
                           (int)audio_result);
                avc_probe_audio_cancel("audio-finish-failed");
            }
        } else {
            log_printf("PREVIEW audio clip-end skipped "
                       "reason=stream_incomplete no_fake_completion=1\n");
            avc_probe_audio_cancel("stream-incomplete");
        }
        preview_pacing_summary();
    }

    measured = meas_finish(&rt.meas, plan->name);
    if (plan->preview) {
        int integrity = stream_complete &&
                        rt.meas.out_count == g_expected_count &&
                        rt.preview_outputs == g_expected_count &&
                        rt.preview_presents == g_expected_count &&
                        rt.meas.meta_bad == 0u &&
                        rt.meas.backpressure == 0u &&
                        rt.meas.stop_budget == 0u &&
                        !rt.preview_error && !rt.preview_cancel;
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

static int preview_run(MovieStore *store)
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
            avc_probe_audio_start(store, preview_video_log);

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
               "format_claim=not_visually_confirmed "
               "source=movie05 probe_only=1 latency_claim=none\n",
               avc_probe_audio_available() ? "active" : "unavailable",
               avc_probe_audio_available() ? "audio_clock" : "none",
               avc_probe_audio_available() ? ""
                                          : " reason=audio_unavailable");
    for (;;) {
        CaseResult cr;

        if (g_stop_all || preview_poll_start(NULL)) {
            outcome = 0;
            break;
        }
        cr = case_run(&g_preview_plan, store);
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
    if (outcome != 0 && !g_preview_cancel) {
        avc_probe_audio_cancel("preview-abort");
    }
    log_printf("PREVIEW stop outcome=%d loops=%u frames=%u tagged=%u "
               "fallback=%u cancel=%d cancelled=%d measure_fail=%d "
               "ctrl_rc=0x%08X gpu_rc=0x%08X audio_available=%d "
               "audio_written_samples=%llu audio_written_us=%llu "
               "audio_blocks=%u audio_aus=%u next=abc_measure\n",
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
    log_printf("PROBE mhgu-avc-abi-probe-v12 started\n");
    log_printf("BOUNDARY matrix_display_enabled=1 visual_confirm=none "
               "display_only_in_sync_loop=1 abc_display=off "
               "phase_order=sync_loop_first_abc_after "
               "case_a_evidence=v8_device_pass "
               "gxm_coexist_sync_loop_first=1 "
               "abc_probe_params_kept=1 gxm_owners_until_process_exit=1 "
               "audio=public_SceAudioOut_MAIN_plus_AAC_LC "
               "audio_only_in_sync_loop=1 no_romfs no_mp4 "
               "no_aot no_gid no_interpreter no_guest_call "
               "no_production_ready no_game_menu no_cg_claim "
               "no_fps_claim no_sync_accuracy_claim\n");
    log_printf("LOG exclusive_create=1 truncate=0 path=%s\n",
               PROBE_LOG_PATH);
    log_printf("LOG batch=1 buffer_bytes=%u flush=after_each_fed_au "
               "direct_fallback=1 full_buffer_early_flush=1 "
               "manual_exit_ram_tail_may_be_lost=1\n",
               (unsigned int)PROBE_LOG_BATCH_BYTES);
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
    preview_outcome = preview_run(store);
    g_phase_abc = 1;
    log_printf("PHASE sync_loop_done outcome=%d cancelled=%d "
               "next=abc_measure display=off abc_display=measure_only "
               "cancel_continues_abc=1\n",
               preview_outcome, g_preview_cancel);
    log_printf("MATRIX matrix_display=off phase=abc "
               "reason=display_only_in_sync_loop "
               "presenter=off_no_abc_present no_fake_draw=1 "
               "abc_measure_only=1\n");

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
               "audio_blocks=%u audio_aus=%u\n",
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
    log_printf("RETAINED decoder=%d library=%d dpb=%d out0=%d out1=%d\n",
               g_retained_decoder, g_retained_library, g_retained_dpb,
               g_retained_out0, g_retained_out1);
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
