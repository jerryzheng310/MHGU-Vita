/* MHGU Vita standalone AVC probe: probe-only AAC -> SceAudioOut worker.
 *
 * SCOPE
 *   This leaf owns exactly one public SceAudioOut MAIN port, exactly one
 *   existing native_aac AAC-LC decoder, one independent MovieStore handle and
 *   one worker pthread for the source-paced preview loop.  It never decodes
 *   video, never renders, never touches GXM and never opens a log file.  The
 *   caller's exclusive log callback is used only by main-thread start/begin/
 *   finish/cancel/shutdown/snapshot paths; the worker never calls it and never
 *   performs SceIo log writes.
 *
 * PUBLIC SDK BASIS (installed headers, no invented entry point)
 *   /usr/local/vitasdk/arm-vita-eabi/include/psp2/audioout.h:
 *     - sceAudioOutOpenPort(type, len, freq, mode)          line 89
 *     - sceAudioOutReleasePort(port)                       line 98
 *     - sceAudioOutOutput(port, buf) (blocking)            line 110
 *     - sceAudioOutSetConfig(port, len, freq, mode)        line 134
 *     - SCE_AUDIO_OUT_PORT_TYPE_MAIN                        line 39
 *     - SCE_AUDIO_OUT_MODE_STEREO                           line 48
 *   audioout.h:110 documents sceAudioOutOutput as "0 on success, < 0 on
 *   error" and documents no positive return.  v14 therefore treats only a
 *   negative rc as an API error; see CLOCK / OUTPUT RETURN POLICY below.
 *   That public header has no Start, Stop or Close export.  Playback begins
 *   with the first blocking sceAudioOutOutput(port, pcm) in the worker and the
 *   normal end path uses sceAudioOutOutput(port, NULL); ReleasePort is the only
 *   public release call.  GetRestSample is not used as a clock at all.
 *
 * SOURCE / DECODE BASIS
 *   The worker opens its own MovieStore from the directory supplied to
 *   avc_probe_audio_start(); the caller's store is never touched by this leaf
 *   and the same store handle is never used from two threads.  The worker reads
 *   the original complete ADTS frame with movie_store_read_audio_frame and
 *   passes it unchanged to native_aac_decode_adts.  A successful decode that
 *   yields 0 PCM is counted and skipped, never treated as EOF or replaced with
 *   silence.  Returned PCM must be real, whole 1024-frame blocks; nothing is
 *   resampled, padded, truncated or synthesised.  skip_samples/discard_padding
 *   and the original source PTS are recorded as diagnostics only: gapless
 *   trimming is not implemented and is not claimed.
 *
 * THREAD OWNERSHIP / SEMANTICS
 *   start:  main thread opens the independent store, port, config and decoder
 *           (SDK init may run on the main thread) and records every owner.
 *   begin_loop: main thread resets loop counters/clock (and ClearContext for
 *           loop>0 while no worker exists) and creates the worker.  Exactly one
 *           worker exists at a time.
 *   worker: after begin_loop it is the only caller of native_aac_decode_adts
 *           and sceAudioOutOutput.  It supplies PCM continuously in source
 *           order and records counters/errors into bounded state under a
 *           mutex.  It never holds the mutex across decode/Output or logging.
 *   pump_until: non-blocking state read only; it never decodes or blocks.  The
 *           worker is paced by the blocking public Output, not by this call.
 *   finish: requests normal source completion, polls START/cancel through the
 *           supplied callback, then joins.  It never reports a completion that
 *           the worker did not reach.
 *   cancel: stops new samples, joins (or records a real join error), skips the
 *           drain and never claims the clip completed.
 *   shutdown: process-exit close point.  It stops/joins the worker first, then
 *           closes the independent store; only a normal successful drain
 *           authorises ReleasePort.  Failed owners stay retained with their
 *           real rc.
 *
 * CLOCK / OUTPUT RETURN POLICY
 *   v13 device fact: the first real blocking Output returned +1024, and the
 *   module wrongly treated it as a failure.  Only an rc < 0 is an API error
 *   now; every non-negative rc keeps the worker feeding the real configured
 *   1024-sample block.  The raw value stays in last_output_rc and
 *   positive_output_calls counts the undocumented positives with
 *   semantics=undocumented_positive no_playback_claim=1.  A positive value is
 *   never interpreted as a byte count, a sample count or a played position,
 *   and written_samples advances only by the configured 1024 frames per
 *   accepted Output.  It is a committed-submission count, not a played count.
 *   On the first non-negative Output submission the worker records a
 *   sceKernelGetSystemTimeWide anchor.  The main video loop schedules against
 *   that same monotonic wall clock and reports
 *   sync_basis=submission_wall_anchor playback_latency_unknown=1; no hardware
 *   latency, played position or exact A/V sync is claimed.  The real S16
 *   samples of each accepted block are scanned without allocation into
 *   pcm_nonzero_samples/pcm_peak_abs so silent PCM can be told apart from a
 *   level problem; no gain, mute or synthesised sample is produced.
 */
#ifndef MHGU_AVC_PROBE_AUDIO_H
#define MHGU_AVC_PROBE_AUDIO_H

#include <stdint.h>

/* The independent MovieStore handle is this leaf's private implementation
 * detail: avc_probe_audio.c includes movie_store.h for the real MovieStore
 * type, and no MovieStore type or call is part of this header's contract. */
#include "native_aac.h"

#define AVC_PROBE_AUDIO_PORT_SAMPLES 1024u
#define AVC_PROBE_AUDIO_SAMPLE_RATE 48000u
#define AVC_PROBE_AUDIO_CHANNELS 2u
#define AVC_PROBE_AUDIO_BYTES_PER_FRAME 4u /* S16 stereo, audioout.h:34 */
#define AVC_PROBE_AUDIO_BLOCK_BYTES \
    (AVC_PROBE_AUDIO_PORT_SAMPLES * AVC_PROBE_AUDIO_BYTES_PER_FRAME)
#define AVC_PROBE_AUDIO_BLOCK_US 21333u /* 1024 * 1000000 / 48000, floor */

typedef enum AvcProbeAudioResult {
    AVC_PROBE_AUDIO_OK = 0,
    AVC_PROBE_AUDIO_UNAVAILABLE = 1,
    AVC_PROBE_AUDIO_ERR_INPUT = 2,
    AVC_PROBE_AUDIO_ERR_LOCAL = 3,
    AVC_PROBE_AUDIO_ERR_SDK = 4,
    AVC_PROBE_AUDIO_CANCELLED = 5
} AvcProbeAudioResult;

/* Real stage that produced the recorded error.  NONE means no error. */
typedef enum AvcProbeAudioStage {
    AVC_PROBE_AUDIO_STAGE_NONE = 0,
    AVC_PROBE_AUDIO_STAGE_CALLER_INPUT = 1,
    AVC_PROBE_AUDIO_STAGE_STORE_OPEN = 2,
    AVC_PROBE_AUDIO_STAGE_STORE_INFO = 3,
    AVC_PROBE_AUDIO_STAGE_SOURCE_CONTRACT = 4,
    AVC_PROBE_AUDIO_STAGE_PORT_OPEN = 5,
    AVC_PROBE_AUDIO_STAGE_PORT_CONFIG = 6,
    AVC_PROBE_AUDIO_STAGE_AAC_OPEN = 7,
    AVC_PROBE_AUDIO_STAGE_THREAD_CREATE = 8,
    AVC_PROBE_AUDIO_STAGE_GET_PACKET = 9,
    AVC_PROBE_AUDIO_STAGE_READ_FRAME = 10,
    AVC_PROBE_AUDIO_STAGE_DECODE = 11,
    AVC_PROBE_AUDIO_STAGE_PCM_CONTRACT = 12,
    AVC_PROBE_AUDIO_STAGE_OUTPUT = 13,
    AVC_PROBE_AUDIO_STAGE_DRAIN = 14,
    AVC_PROBE_AUDIO_STAGE_THREAD_JOIN = 15,
    AVC_PROBE_AUDIO_STAGE_PORT_RELEASE = 16,
    AVC_PROBE_AUDIO_STAGE_STORE_CLOSE = 17,
    AVC_PROBE_AUDIO_STAGE_AAC_CLOSE = 18
} AvcProbeAudioStage;

/* A log callback receives one complete newline-terminated line.  It is called
 * only from main-thread functions in this module, never from the worker. */
typedef void (*AvcProbeAudioLogFn)(const char *line);

/* Return 1 to cancel (START is a normal user cancel, not an SDK error). */
typedef int (*AvcProbeAudioCancelPoll)(void *ctx);

/* Bounded status copied under the module mutex.  Counters are updated by the
 * worker; logging and decisions happen on the main thread.  ctrl_at_create is
 * the native_aac post-Create requirement/allocation snapshot. */
typedef struct AvcProbeAudioSnapshot {
    int started;
    int available;       /* PCM path can currently make progress */
    int failed;          /* a recorded real error stopped the path */
    int cancelled;       /* cancel/START asked the worker to stop */
    int worker_running;
    int worker_done;
    int stop_requested;
    int source_exhausted;
    int drain_attempted;
    int drained;         /* Output(NULL) returned 0 */
    int port_open;
    int aac_owned;
    int store_open;
    int error_stage;     /* AvcProbeAudioStage */
    int error_result;    /* AvcProbeAudioResult */
    int error_native;    /* only a real negative SDK rc; a positive Output rc
                          * is never recorded as a failure here */
    int error_errno;     /* real positive pthread errno, else 0 */
    uint32_t audio_count;
    uint32_t audio_index;
    uint32_t loop_blocks;
    uint32_t loop_aus;
    uint32_t total_blocks;
    uint32_t total_aus;
    uint32_t empty_pcm_aus;
    uint32_t dropped_blocks;     /* only on an explicit cancel */
    uint32_t source_pts_backwards;
    uint64_t skip_samples_seen;
    uint64_t discard_padding_seen;
    uint64_t written_samples;    /* 1024-frame blocks per rc >= 0 Output */
    uint64_t written_us;         /* written_samples * 1e6 / 48000 */
    int wall_anchor_valid;
    int64_t wall_anchor_us;      /* sceKernelGetSystemTimeWide at first submit */
    uint64_t wall_anchor_written_samples;
    int last_source_pts_valid;
    int64_t last_source_pts_us;
    uint64_t output_call_us;     /* accumulated blocking-Output spans */
    uint64_t output_call_us_max; /* longest single blocking-Output span */
    uint32_t output_calls;
    int last_output_rc;          /* raw rc of the last buffered Output call */
    uint32_t positive_output_calls; /* rc > 0; semantics undocumented */
    uint64_t pcm_nonzero_samples;   /* accepted S16 samples that were != 0 */
    uint32_t pcm_peak_abs;          /* max |sample| over accepted blocks */
    int drain_rc;                /* real sceAudioOutOutput(NULL) rc */
    uint64_t drain_elapsed_us;
    NativeAacCtrlSnapshot ctrl_at_create;
} AvcProbeAudioSnapshot;

/* Open the one public MAIN port and the one real AAC decoder, and open this
 * module's own MovieStore from directory.  Must be called once before the
 * preview loop.  On any failure the result is non-OK, audio is unavailable and
 * every really acquired owner is retained for process exit/shutdown. */
AvcProbeAudioResult avc_probe_audio_start(const char *directory,
                                          AvcProbeAudioLogFn log_fn);

/* Reset the loop clock/counters and start the single worker.  Requires a
 * successful start and no live worker.  loop_index>0 clears the existing AAC
 * context on the main thread while no worker is running. */
AvcProbeAudioResult avc_probe_audio_begin_loop(uint32_t loop_index);

/* Non-blocking state read only.  It does not decode, output or sleep.  Returns
 * OK when the worker/PCM path is available, UNAVAILABLE otherwise. */
AvcProbeAudioResult avc_probe_audio_pump_until(uint64_t source_pts_us);

/* Request normal source completion, poll cancel_poll every few milliseconds and
 * join the worker.  Returns OK only when the worker reached source end and its
 * Output(NULL) drain succeeded; CANCELLED when cancel_poll fired; UNAVAILABLE
 * when audio was never available.  Never blocks without polling cancel. */
AvcProbeAudioResult avc_probe_audio_finish(AvcProbeAudioCancelPoll cancel_poll,
                                           void *cancel_ctx);

/* Copy the bounded worker counters/error/anchor/ctrl snapshot under the module
 * mutex.  out must be non-NULL.  Returns OK when the module is usable. */
AvcProbeAudioResult avc_probe_audio_snapshot(AvcProbeAudioSnapshot *out);

int avc_probe_audio_available(void);
uint64_t avc_probe_audio_written_samples(void);
uint64_t avc_probe_audio_written_us(void);
uint32_t avc_probe_audio_loop_blocks(void);
uint32_t avc_probe_audio_loop_aus(void);
uint32_t avc_probe_audio_source_count(void);

/* STOP/abort path: stop feeding new samples, join (real pthread rc recorded),
 * skip the drain and keep all acquired owners.  On an already drained session
 * this only records that cancellation was not needed. */
void avc_probe_audio_cancel(const char *why);

/* Process-exit close point.  Stops/joins any live worker, then closes the
 * independent store, the decoder and, only after a successful normal drain,
 * the port.  Every failed owner is retained with its real rc; no close is
 * faked. */
void avc_probe_audio_shutdown(const char *reason);

#endif /* MHGU_AVC_PROBE_AUDIO_H */
