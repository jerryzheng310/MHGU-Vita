/* Probe-only real AAC -> public SceAudioOut continuous worker.
 *
 * See avc_probe_audio.h for the SDK basis, thread ownership, clock and
 * retention rules.  The worker below never calls the caller's log callback and
 * never performs an SceIo write: it records bounded state/errors under the
 * module mutex and the main thread pulls a snapshot when it wants to log.
 */
#include "avc_probe_audio.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <string.h>
#include <time.h>

#include <psp2/audioout.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/threadmgr.h>

#include "movie_store.h" /* real MovieStore type for this leaf's own handle */
#include "native_aac.h"

typedef struct AvcProbeAudio {
    MovieStore *store; /* this module's own handle; never the caller's store */
    AvcProbeAudioLogFn log_fn; /* main thread only; worker never calls it */
    pthread_t worker;
    int worker_created;
    int worker_running;
    int worker_done;
    int stop_requested;
    int finish_requested;
    int started;
    int available;
    int failed;
    int cancelled;
    int source_exhausted;
    int drain_attempted;
    int drained;
    int drain_rc;
    uint64_t drain_elapsed_us;
    int port;
    int port_open;
    int config_ok;
    NativeAac *aac;
    int aac_owned;
    int store_open;
    uint32_t audio_count;
    uint32_t audio_index;
    uint32_t loop_blocks;
    uint32_t loop_aus;
    uint32_t total_blocks;
    uint32_t total_aus;
    uint32_t empty_pcm_aus;
    uint32_t dropped_blocks;
    uint32_t source_pts_backwards;
    uint64_t skip_samples_seen;
    uint64_t discard_padding_seen;
    uint64_t written_samples;
    uint64_t written_us;
    int anchor_valid;
    int64_t anchor_wall_us;
    uint64_t anchor_written_samples;
    int last_source_pts_valid;
    int64_t last_source_pts_us;
    uint64_t output_call_us;
    uint64_t output_call_us_max;
    uint32_t output_calls;
    int last_output_rc;
    uint32_t positive_output_calls;
    uint64_t pcm_nonzero_samples;
    uint32_t pcm_peak_abs;
    /* error_stage is AvcProbeAudioStage.  error_result keeps the original
     * provider/local result (NativeAacResult, MovieStoreResult or module
     * result) and error_native keeps the real negative SDK rc, if any. */
    int error_stage;
    int error_result;
    int error_native;
    int error_errno;
    NativeAacCtrlSnapshot ctrl_at_create;
} AvcProbeAudio;

static AvcProbeAudio g_audio = {.port = -1};
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cond = PTHREAD_COND_INITIALIZER;

static void audio_log(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

static void audio_log(const char *fmt, ...)
{
    char buf[768];
    va_list ap;
    int n;

    if (g_audio.log_fn == NULL) {
        return;
    }
    va_start(ap, fmt);
    n = sceClibVsnprintf(buf, (SceSize)sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((unsigned int)n >= (unsigned int)sizeof buf) {
        n = (int)sizeof buf - 1;
    }
    buf[sizeof buf - 1u] = '\0';
    g_audio.log_fn(buf);
}

static uint64_t audio_now_us(void)
{
    return (uint64_t)sceKernelGetSystemTimeWide();
}

static void audio_update_written_us_locked(void)
{
    g_audio.written_us =
        (g_audio.written_samples * 1000000u) /
        (uint64_t)AVC_PROBE_AUDIO_SAMPLE_RATE;
}

/* Bounded, allocation-free diagnostic scan of one real S16 stereo block that is
 * actually handed to Output.  Bytes are read little-endian bytewise, so no
 * alignment is assumed and no unaligned 16-bit load is performed.  The peak is
 * abs(-32768) == 32768, hence uint32.  Nothing here changes the samples: no
 * gain, no mute, no synthetic fill. */
static void audio_pcm_scan(const uint8_t *block, uint32_t bytes,
                           uint32_t *nonzero, uint32_t *peak)
{
    uint32_t i;
    uint32_t nz = 0u;
    uint32_t pk = 0u;

    for (i = 0u; i + 1u < bytes; i += 2u) {
        uint32_t raw = (uint32_t)block[i] |
                       ((uint32_t)block[i + 1u] << 8);
        int32_t value = (raw & 0x8000u) != 0u
                            ? (int32_t)raw - 65536
                            : (int32_t)raw;
        uint32_t magnitude;

        if (value == 0) {
            continue;
        }
        nz++;
        magnitude = value < 0 ? (uint32_t)(-value) : (uint32_t)value;
        if (magnitude > pk) {
            pk = magnitude;
        }
    }
    if (nonzero != NULL) {
        *nonzero = nz;
    }
    if (peak != NULL) {
        *peak = pk;
    }
}

/* Main-thread error recorder.  The worker uses audio_worker_error() below; both
 * only update bounded state under the mutex and never log from the worker. */
static void audio_record_error(int stage, int origin_result, int native_rc,
                               int pthread_errno)
{
    (void)pthread_mutex_lock(&g_lock);
    if (!g_audio.failed) {
        g_audio.failed = 1;
        g_audio.available = 0;
        g_audio.error_stage = stage;
        g_audio.error_result = origin_result;
        g_audio.error_native = native_rc;
        g_audio.error_errno = pthread_errno;
    }
    (void)pthread_mutex_unlock(&g_lock);
}

static void audio_worker_error(int stage, int origin_result, int native_rc,
                               int pthread_errno,
                               const NativeAacStatus *aac_status)
{
    (void)pthread_mutex_lock(&g_lock);
    if (!g_audio.failed) {
        g_audio.failed = 1;
        g_audio.available = 0;
        g_audio.error_stage = stage;
        g_audio.error_result = origin_result;
        g_audio.error_native = native_rc;
        g_audio.error_errno = pthread_errno;
        /* Keep the real post-Create requirement/allocation snapshot.  A Decode
         * or PCM-contract status normally carries no Create snapshot (valid=0,
         * words zero), so only a status that really has one may replace it; the
         * real stage/result/native of this failure are recorded above either way
         * and the main-thread snapshot log still shows the Create capacity. */
        if (aac_status != NULL && aac_status->ctrl_at_create.valid) {
            g_audio.ctrl_at_create = aac_status->ctrl_at_create;
        }
    }
    (void)pthread_cond_broadcast(&g_cond);
    (void)pthread_mutex_unlock(&g_lock);
}

/* Record a real pthread errno (positive value, never disguised as an SDK rc). */
static void audio_record_pthread_error(int stage, int err)
{
    audio_record_error(stage, AVC_PROBE_AUDIO_ERR_LOCAL, 0, err);
}

/* 0 = worker_done, 1 = timeout, >1 = real pthread errno from cond wait, or -1
 * with errno preserved when the clock read failed.  The module mutex is never
 * held across decode/Output because this function only waits. */
static int audio_wait_done_slice(int timeout_ms)
{
    struct timespec ts;
    int rc = 0;
    int done;

    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return -1;
    }
    ts.tv_nsec += (long)timeout_ms * 1000000L;
    while (ts.tv_nsec >= 1000000000L) {
        ts.tv_nsec -= 1000000000L;
        ts.tv_sec += 1;
    }
    (void)pthread_mutex_lock(&g_lock);
    while (!g_audio.worker_done && rc == 0) {
        rc = pthread_cond_timedwait(&g_cond, &g_lock, &ts);
    }
    done = g_audio.worker_done;
    (void)pthread_mutex_unlock(&g_lock);
    if (rc == 0 || rc == ETIMEDOUT) {
        return done ? 0 : 1;
    }
    return rc;
}

/* Join only after worker_done was observed (or after stop was set).  A failed
 * join keeps worker_created and every owner: the thread may still be alive. */
static int audio_join_worker(const char *why)
{
    int rc;

    if (!g_audio.worker_created) {
        return 0;
    }
    rc = pthread_join(g_audio.worker, NULL);
    if (rc != 0) {
        audio_record_pthread_error(AVC_PROBE_AUDIO_STAGE_THREAD_JOIN, rc);
        audio_log("AUDIO join-fail stage=thread_join why=%s errno=%d "
                  "thread_may_live=1 store_retained=1 port_retained=1 "
                  "aac_retained=1 no_fake_join=1\n",
                  why != NULL ? why : "unspecified", rc);
        return rc;
    }
    (void)pthread_mutex_lock(&g_lock);
    g_audio.worker_created = 0;
    g_audio.worker_running = 0;
    g_audio.worker_done = 1;
    (void)pthread_mutex_unlock(&g_lock);
    audio_log("AUDIO join why=%s errno=0 thread_stopped=1\n",
              why != NULL ? why : "unspecified");
    return 0;
}

/* The worker is the only native_aac_decode_adts / sceAudioOutOutput caller
 * once begin_loop returns.  All counters are committed under g_lock after the
 * real call; the lock is never held across decode, Output or source I/O. */
static void *audio_worker_main(void *arg)
{
    uint8_t adts[NATIVE_AAC_MAX_ES_BYTES] __attribute__((aligned(64)));
    int natural_end = 0;

    (void)arg;
    for (;;) {
        MovieStorePacket packet;
        MovieStoreStatus store_status;
        MovieStoreResult store_result;
        NativeAacStatus aac_status;
        NativeAacPcm pcm;
        NativeAacResult aac_result;
        uint32_t adts_bytes = 0u;
        uint32_t au_index;
        uint32_t blocks;
        uint32_t b;
        NativeAac *aac;
        int port;
        int stop;
        int rc;

        (void)pthread_mutex_lock(&g_lock);
        stop = g_audio.stop_requested;
        au_index = g_audio.audio_index;
        aac = g_audio.aac;
        port = g_audio.port;
        if (!stop && au_index >= g_audio.audio_count) {
            g_audio.source_exhausted = 1;
        }
        (void)pthread_mutex_unlock(&g_lock);
        if (stop) {
            break;
        }
        if (au_index >= g_audio.audio_count) {
            natural_end = 1;
            break;
        }
        if (aac == NULL) {
            audio_worker_error(AVC_PROBE_AUDIO_STAGE_AAC_OPEN,
                               NATIVE_AAC_STATE, 0, 0, NULL);
            break;
        }

        memset(&packet, 0, sizeof packet);
        memset(&store_status, 0, sizeof store_status);
        store_result = movie_store_get_packet(g_audio.store,
                                              MOVIE_STORE_TRACK_AUDIO,
                                              au_index, &packet,
                                              &store_status);
        if (store_result != MOVIE_STORE_OK) {
            audio_worker_error(AVC_PROBE_AUDIO_STAGE_GET_PACKET,
                               (int)store_result, store_status.native_error,
                               0, NULL);
            break;
        }
        (void)pthread_mutex_lock(&g_lock);
        if (g_audio.last_source_pts_valid &&
            packet.pts_us < g_audio.last_source_pts_us) {
            g_audio.source_pts_backwards++;
        }
        g_audio.last_source_pts_us = packet.pts_us;
        g_audio.last_source_pts_valid = 1;
        g_audio.skip_samples_seen += (uint64_t)packet.skip_samples;
        g_audio.discard_padding_seen += (uint64_t)packet.discard_padding;
        (void)pthread_mutex_unlock(&g_lock);

        memset(&store_status, 0, sizeof store_status);
        store_result = movie_store_read_audio_frame(g_audio.store, au_index,
                                                    adts,
                                                    (uint32_t)sizeof adts,
                                                    &adts_bytes,
                                                    &store_status);
        if (store_result != MOVIE_STORE_OK) {
            audio_worker_error(AVC_PROBE_AUDIO_STAGE_READ_FRAME,
                               (int)store_result, store_status.native_error,
                               0, NULL);
            break;
        }

        memset(&aac_status, 0, sizeof aac_status);
        memset(&pcm, 0, sizeof pcm);
        aac_result = native_aac_decode_adts(aac, adts, adts_bytes, &pcm,
                                            &aac_status);
        if (aac_result != NATIVE_AAC_OK) {
            audio_worker_error(AVC_PROBE_AUDIO_STAGE_DECODE,
                               (int)aac_result, aac_status.native_error, 0,
                               &aac_status);
            break;
        }

        (void)pthread_mutex_lock(&g_lock);
        g_audio.audio_index = au_index + 1u;
        g_audio.loop_aus++;
        g_audio.total_aus++;
        if (pcm.bytes == 0u) {
            g_audio.empty_pcm_aus++;
            (void)pthread_mutex_unlock(&g_lock);
            continue; /* a real 0-PCM decode is not EOF and gets no silence */
        }
        (void)pthread_mutex_unlock(&g_lock);

        if (pcm.data == NULL || pcm.frames == 0u ||
            pcm.bytes != pcm.frames * AVC_PROBE_AUDIO_BYTES_PER_FRAME ||
            (pcm.frames % AVC_PROBE_AUDIO_PORT_SAMPLES) != 0u) {
            audio_worker_error(AVC_PROBE_AUDIO_STAGE_PCM_CONTRACT,
                               AVC_PROBE_AUDIO_ERR_LOCAL, 0, 0, &aac_status);
            break;
        }

        blocks = pcm.frames / AVC_PROBE_AUDIO_PORT_SAMPLES;
        for (b = 0u; b < blocks; b++) {
            const uint8_t *block =
                (const uint8_t *)pcm.data +
                (size_t)b * (size_t)AVC_PROBE_AUDIO_BLOCK_BYTES;
            uint64_t t0;
            uint64_t t1;
            uint32_t pcm_nonzero = 0u;
            uint32_t pcm_peak = 0u;

            (void)pthread_mutex_lock(&g_lock);
            stop = g_audio.stop_requested;
            (void)pthread_mutex_unlock(&g_lock);
            if (stop) {
                (void)pthread_mutex_lock(&g_lock);
                g_audio.dropped_blocks += blocks - b;
                (void)pthread_mutex_unlock(&g_lock);
                natural_end = 0;
                goto worker_done;
            }

            t0 = audio_now_us();
            rc = sceAudioOutOutput(port, block);
            t1 = audio_now_us();
            /* v14 output-return policy (audioout.h:110): only rc < 0 is an API
             * error.  The block handed over is still the real configured
             * 1024-frame S16 stereo block; a positive rc is kept raw and
             * counted, never used as bytes, samples played or a failure. */
            audio_pcm_scan(block, AVC_PROBE_AUDIO_BLOCK_BYTES, &pcm_nonzero,
                           &pcm_peak);
            (void)pthread_mutex_lock(&g_lock);
            g_audio.output_calls++;
            g_audio.last_output_rc = rc;
            if (t1 >= t0) {
                uint64_t span = t1 - t0;

                g_audio.output_call_us += span;
                if (span > g_audio.output_call_us_max) {
                    g_audio.output_call_us_max = span;
                }
            }
            if (rc >= 0) {
                if (rc > 0) {
                    g_audio.positive_output_calls++;
                }
                if (!g_audio.anchor_valid) {
                    g_audio.anchor_valid = 1;
                    g_audio.anchor_wall_us = (int64_t)t0;
                    g_audio.anchor_written_samples =
                        g_audio.written_samples;
                }
                g_audio.written_samples +=
                    (uint64_t)AVC_PROBE_AUDIO_PORT_SAMPLES;
                audio_update_written_us_locked();
                g_audio.loop_blocks++;
                g_audio.total_blocks++;
                g_audio.pcm_nonzero_samples += (uint64_t)pcm_nonzero;
                if (pcm_peak > g_audio.pcm_peak_abs) {
                    g_audio.pcm_peak_abs = pcm_peak;
                }
            }
            (void)pthread_mutex_unlock(&g_lock);
            if (rc < 0) {
                audio_worker_error(AVC_PROBE_AUDIO_STAGE_OUTPUT,
                                   AVC_PROBE_AUDIO_ERR_SDK, rc, 0, NULL);
                goto worker_done;
            }
        }
    }

    if (natural_end) {
        int drain_stop;
        int wrote_pcm;
        int rc;

        (void)pthread_mutex_lock(&g_lock);
        drain_stop = g_audio.stop_requested;
        wrote_pcm = g_audio.written_samples > 0u;
        (void)pthread_mutex_unlock(&g_lock);
        if (!drain_stop && !wrote_pcm) {
            /* The whole source was read and not one blocking Output submission
             * was committed, so this loop produced no PCM at all.  A real 0-PCM
             * decode is still skipped per AU (never EOF, never silence); the
             * empty result is a local no_pcm_output error at the existing
             * PCM_CONTRACT stage with native=0, not a drained success and not a
             * fabricated SDK rc or synthesised silence. */
            audio_worker_error(AVC_PROBE_AUDIO_STAGE_PCM_CONTRACT,
                               AVC_PROBE_AUDIO_ERR_LOCAL, 0, 0, NULL);
        } else if (!drain_stop) {
            uint64_t t0 = audio_now_us();
            uint64_t t1;

            rc = sceAudioOutOutput(g_audio.port, NULL);
            t1 = audio_now_us();
            (void)pthread_mutex_lock(&g_lock);
            g_audio.drain_attempted = 1;
            g_audio.drain_rc = rc;
            g_audio.drain_elapsed_us = t1 >= t0 ? t1 - t0 : 0u;
            if (rc >= 0) {
                /* Same policy as the buffered calls: only rc < 0 is an error.
                 * A non-negative drain is accepted; its value is never called a
                 * played-sample count. */
                g_audio.drained = 1;
            }
            (void)pthread_mutex_unlock(&g_lock);
            if (rc < 0) {
                audio_worker_error(AVC_PROBE_AUDIO_STAGE_DRAIN,
                                   AVC_PROBE_AUDIO_ERR_SDK, rc, 0, NULL);
            }
        }
    }

worker_done:
    (void)pthread_mutex_lock(&g_lock);
    g_audio.worker_running = 0;
    g_audio.worker_done = 1;
    (void)pthread_cond_broadcast(&g_cond);
    (void)pthread_mutex_unlock(&g_lock);
    return NULL;
}

static void audio_shutdown_movie_store(void)
{
    MovieStoreStatus status;
    MovieStoreResult result;

    if (g_audio.store == NULL) {
        return;
    }
    memset(&status, 0, sizeof status);
    result = movie_store_close(&g_audio.store, &status);
    audio_log("AUDIO store-close result=%d native=0x%08X pointer_retained=%d "
              "after_join=1 header=movie_store.h:145\n",
              (int)result, (unsigned int)status.native_error,
              g_audio.store != NULL ? 1 : 0);
    if (result != MOVIE_STORE_OK || g_audio.store != NULL) {
        audio_log("AUDIO store-close owner_retained=1 no_fake_close=1\n");
        (void)pthread_mutex_lock(&g_lock);
        g_audio.store_open = g_audio.store != NULL ? 1 : 0;
        (void)pthread_mutex_unlock(&g_lock);
    } else {
        (void)pthread_mutex_lock(&g_lock);
        g_audio.store_open = 0;
        (void)pthread_mutex_unlock(&g_lock);
    }
}

AvcProbeAudioResult avc_probe_audio_start(const char *directory,
                                          AvcProbeAudioLogFn log_fn)
{
    MovieStoreInfo info;
    MovieStoreStatus store_status;
    MovieStoreResult store_result;
    NativeAacStatus aac_status;
    NativeAacResult aac_result;
    int rc;

    if (g_audio.started) {
        audio_log("AUDIO start ignored already_started=1 available=%d\n",
                  g_audio.available);
        return g_audio.available ? AVC_PROBE_AUDIO_OK
                                 : AVC_PROBE_AUDIO_UNAVAILABLE;
    }

    memset(&g_audio, 0, sizeof g_audio);
    g_audio.port = -1;
    g_audio.log_fn = log_fn;
    g_audio.started = 1;

    audio_log("AUDIO start api=sceAudioOutOpenPort type=MAIN(0) len=%u "
              "freq=%u mode=STEREO(1) header=audioout.h:39,48,89 "
              "pcm=S16_stereo header=audioout.h:34 worker=dedicated_pthread\n",
              (unsigned int)AVC_PROBE_AUDIO_PORT_SAMPLES,
              (unsigned int)AVC_PROBE_AUDIO_SAMPLE_RATE);

    if (directory == NULL || log_fn == NULL) {
        audio_record_error(AVC_PROBE_AUDIO_STAGE_CALLER_INPUT,
                           AVC_PROBE_AUDIO_ERR_INPUT, 0, 0);
        audio_log("AUDIO unavailable stage=caller-input sdk=0 rc=0 "
                  "directory_null=%d log_null=%d audio_available=0 "
                  "owners=none\n",
                  directory == NULL ? 1 : 0, log_fn == NULL ? 1 : 0);
        return AVC_PROBE_AUDIO_ERR_INPUT;
    }

    memset(&store_status, 0, sizeof store_status);
    store_result = movie_store_open(directory, &g_audio.store, &store_status);
    audio_log("AUDIO store-open dir=%s result=%d native=0x%08X "
              "independent_handle=1 header=movie_store.h:75\n",
              directory, (int)store_result,
              (unsigned int)store_status.native_error);
    if (store_result != MOVIE_STORE_OK) {
        audio_record_error(AVC_PROBE_AUDIO_STAGE_STORE_OPEN,
                           (int)store_result, store_status.native_error, 0);
        audio_log("AUDIO unavailable stage=store_open sdk=%d "
                  "store_nonnull=%d owner_retained=%d audio_available=0 "
                  "no_fake_close=1\n",
                  store_status.native_error, g_audio.store != NULL,
                  g_audio.store != NULL);
        return AVC_PROBE_AUDIO_ERR_SDK;
    }
    (void)pthread_mutex_lock(&g_lock);
    g_audio.store_open = 1;
    (void)pthread_mutex_unlock(&g_lock);

    memset(&info, 0, sizeof info);
    memset(&store_status, 0, sizeof store_status);
    store_result = movie_store_info(g_audio.store, &info, &store_status);
    audio_log("AUDIO source result=%d native=0x%08X flags=0x%X rate=%u "
              "channels=%u count=%u clip_duration_us=%lld "
              "movie_store.h:87,123\n",
              (int)store_result, (unsigned int)store_status.native_error,
              (unsigned int)info.flags,
              (unsigned int)info.audio_rate,
              (unsigned int)info.audio_channels,
              (unsigned int)info.audio_count,
              (long long)info.clip_duration_us);
    if (store_result != MOVIE_STORE_OK ||
        (info.flags & MOVIE_STORE_HAS_AUDIO) == 0u ||
        info.audio_count == 0u ||
        info.audio_rate != AVC_PROBE_AUDIO_SAMPLE_RATE ||
        info.audio_channels != AVC_PROBE_AUDIO_CHANNELS) {
        audio_record_error(AVC_PROBE_AUDIO_STAGE_SOURCE_CONTRACT,
                           (int)store_result, store_status.native_error, 0);
        audio_log("AUDIO unavailable stage=source-contract sdk=0 rc=0 "
                  "has_audio=%d count=%u rate=%u channels=%u "
                  "audio_available=0 owner_retained=1\n",
                  (info.flags & MOVIE_STORE_HAS_AUDIO) != 0u ? 1 : 0,
                  (unsigned int)info.audio_count,
                  (unsigned int)info.audio_rate,
                  (unsigned int)info.audio_channels);
        return AVC_PROBE_AUDIO_ERR_INPUT;
    }
    g_audio.audio_count = info.audio_count;

    rc = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN,
                             (int)AVC_PROBE_AUDIO_PORT_SAMPLES,
                             (int)AVC_PROBE_AUDIO_SAMPLE_RATE,
                             SCE_AUDIO_OUT_MODE_STEREO);
    audio_log("AUDIO open api=sceAudioOutOpenPort type=MAIN len=%u freq=%u "
              "mode=STEREO rc=%d rc_hex=0x%08X header=audioout.h:89\n",
              (unsigned int)AVC_PROBE_AUDIO_PORT_SAMPLES,
              (unsigned int)AVC_PROBE_AUDIO_SAMPLE_RATE,
              rc, (unsigned int)rc);
    if (rc < 0) {
        audio_record_error(AVC_PROBE_AUDIO_STAGE_PORT_OPEN,
                           AVC_PROBE_AUDIO_ERR_SDK, rc, 0);
        audio_log("AUDIO unavailable stage=audio_open sdk=1 rc=%d "
                  "audio_available=0 port_owned=0 owner_retained=1\n", rc);
        return AVC_PROBE_AUDIO_ERR_SDK;
    }
    g_audio.port = rc;
    g_audio.port_open = 1;

    rc = sceAudioOutSetConfig(g_audio.port,
                              (SceSize)AVC_PROBE_AUDIO_PORT_SAMPLES,
                              (int)AVC_PROBE_AUDIO_SAMPLE_RATE,
                              SCE_AUDIO_OUT_MODE_STEREO);
    audio_log("AUDIO setconfig api=sceAudioOutSetConfig port=%d len=%u "
              "freq=%u mode=STEREO rc=%d rc_hex=0x%08X "
              "header=audioout.h:134\n",
              g_audio.port, (unsigned int)AVC_PROBE_AUDIO_PORT_SAMPLES,
              (unsigned int)AVC_PROBE_AUDIO_SAMPLE_RATE,
              rc, (unsigned int)rc);
    if (rc != 0) {
        audio_record_error(AVC_PROBE_AUDIO_STAGE_PORT_CONFIG,
                           AVC_PROBE_AUDIO_ERR_SDK, rc, 0);
        audio_log("AUDIO unavailable stage=audio_setconfig sdk=1 rc=%d "
                  "audio_available=0 port_retained=1 owner_retained=1\n", rc);
        return AVC_PROBE_AUDIO_ERR_SDK;
    }
    g_audio.config_ok = 1;

    memset(&aac_status, 0, sizeof aac_status);
    aac_result = native_aac_open(&g_audio.aac, &aac_status);
    if (aac_status.ctrl_at_create.valid) {
        g_audio.ctrl_at_create = aac_status.ctrl_at_create;
    }
    audio_log("AUDIO aac-open result=%d stage=%d native=0x%08X "
              "init_error=0x%08X create_error=0x%08X "
              "cleanup_error=0x%08X cleanup_stage=%d "
              "library_owner=%d decoder_created=%d module_state=%d "
              "module_owner=%d object_nonnull=%d header=native_aac.h\n",
              (int)aac_result, (int)aac_status.stage,
              (unsigned int)aac_status.native_error,
              (unsigned int)aac_status.init_error,
              (unsigned int)aac_status.create_error,
              (unsigned int)aac_status.cleanup_error,
              (int)aac_status.cleanup_stage,
              aac_status.library_owner, aac_status.decoder_created,
              (int)aac_status.module_state, aac_status.module_owner,
              g_audio.aac != NULL ? 1 : 0);
    audio_log("AUDIO aac-ctrl valid=%d wordLength=%u maxEsSize=%u "
              "maxPcmSize=%u es_alloc=%u pcm_alloc=%u "
              "info_valid=%d create_role=requirement_source\n",
              aac_status.ctrl_at_create.valid,
              (unsigned int)aac_status.ctrl_at_create.word_length,
              (unsigned int)aac_status.ctrl_at_create.max_es_size,
              (unsigned int)aac_status.ctrl_at_create.max_pcm_size,
              (unsigned int)aac_status.ctrl_at_create.es_alloc_bytes,
              (unsigned int)aac_status.ctrl_at_create.pcm_alloc_bytes,
              aac_status.info_at_create.valid);
    if (aac_result != NATIVE_AAC_OK) {
        audio_record_error(AVC_PROBE_AUDIO_STAGE_AAC_OPEN,
                           (int)aac_result, aac_status.native_error, 0);
        if (g_audio.aac != NULL) {
            g_audio.aac_owned = 1;
            audio_log("AUDIO aac-open owner_retained=1 object_nonnull=1 "
                      "pending_close=1 no_force_rollback=1\n");
        } else {
            audio_log("AUDIO aac-open owner_retained=0 object_nonnull=0 "
                      "cleanup_reported_by_provider=1\n");
        }
        audio_log("AUDIO unavailable stage=aac_open sdk=%d "
                  "audio_available=0 port_retained=1 store_retained=1\n",
                  aac_status.native_error);
        return aac_result == NATIVE_AAC_NATIVE_ERROR
                   ? AVC_PROBE_AUDIO_ERR_SDK
                   : AVC_PROBE_AUDIO_ERR_LOCAL;
    }
    g_audio.aac_owned = 1;
    g_audio.available = 1;
    audio_log("AUDIO ready port=%d audio_count=%u block_samples=1024 "
              "block_bytes=%u block_us=%u rate=%u channels=%u "
              "source=audio.aac adts_view=complete_frame "
              "thread=dedicated_pthread clock=committed_submissions "
              "wall_anchor=first_Output_submission latency_claim=none "
              "sync_claim=none\n",
              g_audio.port, (unsigned int)g_audio.audio_count,
              (unsigned int)AVC_PROBE_AUDIO_BLOCK_BYTES,
              (unsigned int)AVC_PROBE_AUDIO_BLOCK_US,
              (unsigned int)AVC_PROBE_AUDIO_SAMPLE_RATE,
              (unsigned int)AVC_PROBE_AUDIO_CHANNELS);
    return AVC_PROBE_AUDIO_OK;
}

AvcProbeAudioResult avc_probe_audio_begin_loop(uint32_t loop_index)
{
    NativeAacStatus status;
    NativeAacResult result;
    NativeAac *aac;
    int started;
    int available;
    int failed;
    int worker_created;
    int rc;

    /* Read one locked copy: a worker left alive by a failed join still owns
     * these fields, and the log below must not run with the mutex held. */
    (void)pthread_mutex_lock(&g_lock);
    started = g_audio.started;
    available = g_audio.available;
    aac = g_audio.aac;
    failed = g_audio.failed;
    worker_created = g_audio.worker_created;
    (void)pthread_mutex_unlock(&g_lock);

    if (!started || !available || aac == NULL) {
        audio_log("AUDIO loop-begin loop=%u skip reason=audio_unavailable "
                  "started=%d available=%d failed=%d owner=shutdown\n",
                  (unsigned int)loop_index, started, available, failed);
        return AVC_PROBE_AUDIO_UNAVAILABLE;
    }
    if (worker_created) {
        audio_log("AUDIO loop-begin loop=%u refused worker_alive=1 "
                  "no_parallel_worker=1\n", (unsigned int)loop_index);
        return AVC_PROBE_AUDIO_UNAVAILABLE;
    }

    if (loop_index > 0u) {
        memset(&status, 0, sizeof status);
        result = native_aac_reset(g_audio.aac, &status);
        audio_log("AUDIO aac-reset loop=%u result=%d stage=%d "
                  "native=0x%08X reset_calls=%u worker_absent=1\n",
                  (unsigned int)loop_index, (int)result, (int)status.stage,
                  (unsigned int)status.native_error,
                  (unsigned int)status.reset_calls);
        if (result != NATIVE_AAC_OK) {
            audio_record_error(AVC_PROBE_AUDIO_STAGE_DECODE,
                               (int)result, status.native_error, 0);
            return result == NATIVE_AAC_NATIVE_ERROR
                       ? AVC_PROBE_AUDIO_ERR_SDK
                       : AVC_PROBE_AUDIO_ERR_LOCAL;
        }
    }

    (void)pthread_mutex_lock(&g_lock);
    g_audio.audio_index = 0u;
    g_audio.written_samples = 0u;
    g_audio.written_us = 0u;
    g_audio.loop_blocks = 0u;
    g_audio.loop_aus = 0u;
    g_audio.empty_pcm_aus = 0u;
    g_audio.dropped_blocks = 0u;
    g_audio.source_pts_backwards = 0u;
    g_audio.skip_samples_seen = 0u;
    g_audio.discard_padding_seen = 0u;
    g_audio.last_source_pts_valid = 0;
    g_audio.anchor_valid = 0;
    g_audio.anchor_wall_us = 0;
    g_audio.anchor_written_samples = 0u;
    g_audio.output_call_us = 0u;
    g_audio.output_call_us_max = 0u;
    g_audio.output_calls = 0u;
    g_audio.last_output_rc = 0;
    g_audio.positive_output_calls = 0u;
    g_audio.pcm_nonzero_samples = 0u;
    g_audio.pcm_peak_abs = 0u;
    g_audio.drain_attempted = 0;
    g_audio.drained = 0;
    g_audio.drain_rc = 0;
    g_audio.drain_elapsed_us = 0u;
    g_audio.source_exhausted = 0;
    g_audio.stop_requested = 0;
    g_audio.finish_requested = 0;
    g_audio.cancelled = 0;
    g_audio.worker_done = 0;
    g_audio.worker_running = 1;
    (void)pthread_mutex_unlock(&g_lock);

    rc = pthread_create(&g_audio.worker, NULL, audio_worker_main, NULL);
    if (rc != 0) {
        (void)pthread_mutex_lock(&g_lock);
        g_audio.worker_running = 0;
        g_audio.worker_done = 1;
        (void)pthread_mutex_unlock(&g_lock);
        audio_record_pthread_error(AVC_PROBE_AUDIO_STAGE_THREAD_CREATE, rc);
        audio_log("AUDIO thread-create-fail errno=%d worker_started=0 "
                  "audio_available=0 owners_retained=1 no_fake_worker=1\n",
                  rc);
        return AVC_PROBE_AUDIO_ERR_LOCAL;
    }
    (void)pthread_mutex_lock(&g_lock);
    g_audio.worker_created = 1;
    (void)pthread_mutex_unlock(&g_lock);

    audio_log("AUDIO loop-begin loop=%u audio_count=%u clock_reset=1 "
              "written_samples=0 written_us=0 worker=started "
              "decode_owner=worker output_owner=worker "
              "aac_reset=%d no_synthetic_silence=1\n",
              (unsigned int)loop_index, (unsigned int)g_audio.audio_count,
              loop_index > 0u ? 1 : 0);
    return AVC_PROBE_AUDIO_OK;
}

AvcProbeAudioResult avc_probe_audio_pump_until(uint64_t source_pts_us)
{
    int ok;

    (void)source_pts_us; /* video demand is not used as an audio clock */
    (void)pthread_mutex_lock(&g_lock);
    ok = g_audio.started && g_audio.available && !g_audio.failed;
    (void)pthread_mutex_unlock(&g_lock);
    return ok ? AVC_PROBE_AUDIO_OK : AVC_PROBE_AUDIO_UNAVAILABLE;
}

AvcProbeAudioResult avc_probe_audio_finish(AvcProbeAudioCancelPoll cancel_poll,
                                           void *cancel_ctx)
{
    int slice;
    int failed;
    int drained;
    int drain_rc;
    int error_stage;
    int error_result;
    int error_native;
    int error_errno;
    int no_pcm_output;
    uint32_t index_now;
    uint32_t count_now;
    uint64_t written_now;

    if (!g_audio.started) {
        return AVC_PROBE_AUDIO_UNAVAILABLE;
    }
    (void)pthread_mutex_lock(&g_lock);
    if (!g_audio.worker_created) {
        drained = g_audio.drained;
        failed = g_audio.failed;
        error_stage = g_audio.error_stage;
        error_result = g_audio.error_result;
        error_native = g_audio.error_native;
        error_errno = g_audio.error_errno;
        (void)pthread_mutex_unlock(&g_lock);
        audio_log("AUDIO clip-end skip reason=no_worker drained=%d "
                  "failed=%d no_fake_completion=1\n", drained, failed);
        if (failed) {
            audio_log("AUDIO clip-end error stage=%d result_origin=%d "
                      "native=0x%08X errno=%d\n",
                      error_stage, error_result,
                      (unsigned int)error_native, error_errno);
            return error_native < 0 ? AVC_PROBE_AUDIO_ERR_SDK
                                    : AVC_PROBE_AUDIO_ERR_LOCAL;
        }
        return drained ? AVC_PROBE_AUDIO_OK : AVC_PROBE_AUDIO_UNAVAILABLE;
    }
    g_audio.finish_requested = 1;
    index_now = g_audio.audio_index;
    count_now = g_audio.audio_count;
    (void)pthread_cond_broadcast(&g_cond);
    (void)pthread_mutex_unlock(&g_lock);

    /* The begin line logs the locked copy taken above, never a field the still
     * live worker is writing, and the module mutex is already released. */
    audio_log("AUDIO clip-end begin index=%u count=%u worker=alive "
              "cancel_poll=1 no_fake_completion=1\n",
              (unsigned int)index_now, (unsigned int)count_now);
    for (;;) {
        slice = audio_wait_done_slice(2);
        if (slice == 0) {
            break;
        }
        if (slice != 1) {
            audio_record_pthread_error(AVC_PROBE_AUDIO_STAGE_THREAD_JOIN,
                                       slice < 0 ? errno : slice);
            audio_log("AUDIO clip-end wait-fail errno=%d worker_retained=1 "
                      "no_fake_completion=1\n", slice < 0 ? errno : slice);
            return AVC_PROBE_AUDIO_ERR_LOCAL;
        }
        if (cancel_poll != NULL && cancel_poll(cancel_ctx)) {
            audio_log("AUDIO clip-end cancel-during-finish stop=1 "
                      "cancel_drain=skipped no_fake_completion=1\n");
            avc_probe_audio_cancel("finish-START-cancel");
            return AVC_PROBE_AUDIO_CANCELLED;
        }
    }
    if (audio_join_worker("finish") != 0) {
        return AVC_PROBE_AUDIO_ERR_LOCAL;
    }

    (void)pthread_mutex_lock(&g_lock);
    failed = g_audio.failed;
    drained = g_audio.drained;
    drain_rc = g_audio.drain_rc;
    error_stage = g_audio.error_stage;
    error_result = g_audio.error_result;
    error_native = g_audio.error_native;
    error_errno = g_audio.error_errno;
    index_now = g_audio.audio_index;
    count_now = g_audio.audio_count;
    written_now = g_audio.written_samples;
    (void)pthread_mutex_unlock(&g_lock);
    /* A failed clip that committed no Output submission is reported with the
     * explicit no_pcm_output token; the normal drain result is unchanged. */
    no_pcm_output = (failed && written_now == 0u &&
                     error_stage == (int)AVC_PROBE_AUDIO_STAGE_PCM_CONTRACT &&
                     error_result == (int)AVC_PROBE_AUDIO_ERR_LOCAL)
                        ? 1
                        : 0;
    audio_log("AUDIO clip-end done failed=%d no_pcm_output=%d "
              "error_stage=%d result_origin=%d native=0x%08X errno=%d "
              "drained=%d drain_rc=%d index=%u count=%u loop_blocks=%u "
              "loop_aus=%u empty_pcm_aus=%u source_pts_backwards=%u "
              "skip_samples_seen=%llu discard_padding_seen=%llu "
              "written_samples=%llu written_us=%llu "
              "gapless_implemented=0 played_claim=none\n",
              failed, no_pcm_output, error_stage, error_result,
              (unsigned int)error_native, error_errno, drained, drain_rc,
              (unsigned int)index_now, (unsigned int)count_now,
              (unsigned int)g_audio.loop_blocks,
              (unsigned int)g_audio.loop_aus,
              (unsigned int)g_audio.empty_pcm_aus,
              (unsigned int)g_audio.source_pts_backwards,
              (unsigned long long)g_audio.skip_samples_seen,
              (unsigned long long)g_audio.discard_padding_seen,
              (unsigned long long)written_now,
              (unsigned long long)g_audio.written_us);
    {
        uint32_t out_calls;
        uint32_t pos_calls;
        int last_rc;
        uint64_t out_us;
        uint64_t out_max_us;
        uint64_t nz_samples;
        uint32_t peak_abs;

        (void)pthread_mutex_lock(&g_lock);
        out_calls = g_audio.output_calls;
        pos_calls = g_audio.positive_output_calls;
        last_rc = g_audio.last_output_rc;
        out_us = g_audio.output_call_us;
        out_max_us = g_audio.output_call_us_max;
        nz_samples = g_audio.pcm_nonzero_samples;
        peak_abs = g_audio.pcm_peak_abs;
        (void)pthread_mutex_unlock(&g_lock);
        audio_log("AUDIO output-v14 calls=%u positive=%u last_rc=%d "
                  "output_us=%llu output_max_us=%llu pcm_nonzero_samples=%llu "
                  "pcm_peak_abs=%u output_rc_policy=negative_is_error "
                  "positive_semantics=undocumented_positive "
                  "positive_is_playback=0 no_playback_claim=1 pcm_synth=0\n",
                  (unsigned int)out_calls, (unsigned int)pos_calls, last_rc,
                  (unsigned long long)out_us,
                  (unsigned long long)out_max_us,
                  (unsigned long long)nz_samples, (unsigned int)peak_abs);
    }
    if (failed) {
        return error_native < 0 ? AVC_PROBE_AUDIO_ERR_SDK
                                : AVC_PROBE_AUDIO_ERR_LOCAL;
    }
    return drained ? AVC_PROBE_AUDIO_OK : AVC_PROBE_AUDIO_UNAVAILABLE;
}

AvcProbeAudioResult avc_probe_audio_snapshot(AvcProbeAudioSnapshot *out)
{
    int ok;

    if (out == NULL) {
        return AVC_PROBE_AUDIO_ERR_INPUT;
    }
    memset(out, 0, sizeof *out);
    (void)pthread_mutex_lock(&g_lock);
    out->started = g_audio.started;
    out->available = g_audio.available;
    out->failed = g_audio.failed;
    out->cancelled = g_audio.cancelled;
    out->worker_running = g_audio.worker_running;
    out->worker_done = g_audio.worker_done;
    out->stop_requested = g_audio.stop_requested;
    out->source_exhausted = g_audio.source_exhausted;
    out->drain_attempted = g_audio.drain_attempted;
    out->drained = g_audio.drained;
    out->port_open = g_audio.port_open;
    out->aac_owned = g_audio.aac_owned;
    out->store_open = g_audio.store_open;
    out->error_stage = g_audio.error_stage;
    out->error_result = g_audio.error_result;
    out->error_native = g_audio.error_native;
    out->error_errno = g_audio.error_errno;
    out->audio_count = g_audio.audio_count;
    out->audio_index = g_audio.audio_index;
    out->loop_blocks = g_audio.loop_blocks;
    out->loop_aus = g_audio.loop_aus;
    out->total_blocks = g_audio.total_blocks;
    out->total_aus = g_audio.total_aus;
    out->empty_pcm_aus = g_audio.empty_pcm_aus;
    out->dropped_blocks = g_audio.dropped_blocks;
    out->source_pts_backwards = g_audio.source_pts_backwards;
    out->skip_samples_seen = g_audio.skip_samples_seen;
    out->discard_padding_seen = g_audio.discard_padding_seen;
    out->written_samples = g_audio.written_samples;
    out->written_us = g_audio.written_us;
    out->wall_anchor_valid = g_audio.anchor_valid;
    out->wall_anchor_us = g_audio.anchor_wall_us;
    out->wall_anchor_written_samples = g_audio.anchor_written_samples;
    out->last_source_pts_valid = g_audio.last_source_pts_valid;
    out->last_source_pts_us = g_audio.last_source_pts_us;
    out->output_call_us = g_audio.output_call_us;
    out->output_call_us_max = g_audio.output_call_us_max;
    out->output_calls = g_audio.output_calls;
    out->last_output_rc = g_audio.last_output_rc;
    out->positive_output_calls = g_audio.positive_output_calls;
    out->pcm_nonzero_samples = g_audio.pcm_nonzero_samples;
    out->pcm_peak_abs = g_audio.pcm_peak_abs;
    out->drain_rc = g_audio.drain_rc;
    out->drain_elapsed_us = g_audio.drain_elapsed_us;
    out->ctrl_at_create = g_audio.ctrl_at_create;
    ok = g_audio.started && g_audio.available && !g_audio.failed;
    (void)pthread_mutex_unlock(&g_lock);
    return ok ? AVC_PROBE_AUDIO_OK : AVC_PROBE_AUDIO_UNAVAILABLE;
}

int avc_probe_audio_available(void)
{
    int ok;

    (void)pthread_mutex_lock(&g_lock);
    ok = g_audio.started && g_audio.available && !g_audio.failed;
    (void)pthread_mutex_unlock(&g_lock);
    return ok;
}

uint64_t avc_probe_audio_written_samples(void)
{
    uint64_t value;

    (void)pthread_mutex_lock(&g_lock);
    value = g_audio.written_samples;
    (void)pthread_mutex_unlock(&g_lock);
    return value;
}

uint64_t avc_probe_audio_written_us(void)
{
    uint64_t value;

    (void)pthread_mutex_lock(&g_lock);
    value = g_audio.written_us;
    (void)pthread_mutex_unlock(&g_lock);
    return value;
}

uint32_t avc_probe_audio_loop_blocks(void)
{
    uint32_t value;

    (void)pthread_mutex_lock(&g_lock);
    value = g_audio.loop_blocks;
    (void)pthread_mutex_unlock(&g_lock);
    return value;
}

uint32_t avc_probe_audio_loop_aus(void)
{
    uint32_t value;

    (void)pthread_mutex_lock(&g_lock);
    value = g_audio.loop_aus;
    (void)pthread_mutex_unlock(&g_lock);
    return value;
}

uint32_t avc_probe_audio_source_count(void)
{
    uint32_t value;

    (void)pthread_mutex_lock(&g_lock);
    value = g_audio.audio_count;
    (void)pthread_mutex_unlock(&g_lock);
    return value;
}

void avc_probe_audio_cancel(const char *why)
{
    int worker;
    int drained;
    uint64_t written_samples;
    uint64_t written_us;
    uint32_t dropped_blocks;

    if (!g_audio.started) {
        return;
    }
    (void)pthread_mutex_lock(&g_lock);
    if (g_audio.drained && g_audio.worker_done && !g_audio.worker_created) {
        (void)pthread_mutex_unlock(&g_lock);
        audio_log("AUDIO cancel ignored already_drained=1 "
                  "why=%s no_fake_cancel=1\n",
                  why != NULL ? why : "unspecified");
        return;
    }
    g_audio.cancelled = 1;
    g_audio.stop_requested = 1;
    g_audio.available = 0;
    (void)pthread_cond_broadcast(&g_cond);
    worker = g_audio.worker_created;
    (void)pthread_mutex_unlock(&g_lock);

    audio_log("AUDIO cancel why=%s stop_new=1 drain=skipped "
              "cancel_drain=0 no_fake_completion=1 owner_retained=1\n",
              why != NULL ? why : "unspecified");
    if (worker) {
        if (audio_join_worker("cancel") != 0) {
            return;
        }
    }
    (void)pthread_mutex_lock(&g_lock);
    drained = g_audio.drained;
    written_samples = g_audio.written_samples;
    written_us = g_audio.written_us;
    dropped_blocks = g_audio.dropped_blocks;
    (void)pthread_mutex_unlock(&g_lock);
    audio_log("AUDIO cancel done why=%s drained=%d written_samples=%llu "
              "written_us=%llu dropped_blocks=%u store_retained=1 "
              "port_retained=1 aac_retained=1\n",
              why != NULL ? why : "unspecified", drained,
              (unsigned long long)written_samples,
              (unsigned long long)written_us,
              (unsigned int)dropped_blocks);
}

void avc_probe_audio_shutdown(const char *reason)
{
    NativeAacStatus status;
    NativeAacResult result;
    int port;
    int port_open;
    int drained;
    int drain_rc;
    int cancelled;
    int failed;
    int worker_created;
    uint64_t written_samples;
    uint64_t written_us;
    int rc;

    if (!g_audio.started) {
        return;
    }
    /* A live worker still writes cancelled/failed/drained/written_samples/
     * written_us, so one locked copy feeds the start log and the join decision;
     * the mutex is released before any log callback and is never held across
     * pthread_join or an Output call. */
    (void)pthread_mutex_lock(&g_lock);
    cancelled = g_audio.cancelled;
    failed = g_audio.failed;
    drained = g_audio.drained;
    port_open = g_audio.port_open;
    written_samples = g_audio.written_samples;
    written_us = g_audio.written_us;
    worker_created = g_audio.worker_created;
    g_audio.stop_requested = 1;
    g_audio.available = 0;
    (void)pthread_cond_broadcast(&g_cond);
    (void)pthread_mutex_unlock(&g_lock);

    audio_log("AUDIO shutdown begin reason=%s cancelled=%d failed=%d "
              "drained=%d port_open=%d aac_owned=%d store_open=%d "
              "written_samples=%llu written_us=%llu worker=%d\n",
              reason != NULL ? reason : "unspecified",
              cancelled, failed, drained, port_open,
              g_audio.aac_owned, g_audio.store_open,
              (unsigned long long)written_samples,
              (unsigned long long)written_us, worker_created);

    if (worker_created) {
        if (audio_join_worker("shutdown") != 0) {
            audio_log("AUDIO shutdown retained reason=thread_join_failed "
                      "store_not_closed=1 port_not_released=1 "
                      "aac_not_deleted=1\n");
            return;
        }
    }

    (void)pthread_mutex_lock(&g_lock);
    port = g_audio.port;
    port_open = g_audio.port_open;
    drained = g_audio.drained;
    drain_rc = g_audio.drain_rc;
    (void)pthread_mutex_unlock(&g_lock);

    /* ReleasePort only after a real successful drain, as the public header has
     * no Stop; portRelease keeps its real rc and a failure retains the port. */
    if (port_open) {
        if (!drained || drain_rc != 0) {
            audio_log("AUDIO port-release skipped port=%d drained=%d "
                      "drain_rc=%d cancellation=%d no_fake_release=1 "
                      "owner_retained=1\n",
                      port, drained, drain_rc, g_audio.cancelled);
        } else {
            rc = sceAudioOutReleasePort(port);
            audio_log("AUDIO close api=sceAudioOutReleasePort port=%d "
                      "rc=%d rc_hex=0x%08X header=audioout.h:98 "
                      "after_drain=%d\n",
                      port, rc, (unsigned int)rc, drained);
            if (rc == 0) {
                (void)pthread_mutex_lock(&g_lock);
                g_audio.port_open = 0;
                g_audio.port = -1;
                (void)pthread_mutex_unlock(&g_lock);
            } else {
                audio_record_error(AVC_PROBE_AUDIO_STAGE_PORT_RELEASE,
                                   AVC_PROBE_AUDIO_ERR_SDK, rc, 0);
                audio_log("AUDIO close port_retained=1 no_fake_close=1\n");
            }
        }
    }

    if (g_audio.aac != NULL) {
        memset(&status, 0, sizeof status);
        result = native_aac_close(&g_audio.aac, &status);
        audio_log("AUDIO aac-close result=%d stage=%d native=0x%08X "
                  "cleanup_error=0x%08X cleanup_stage=%d "
                  "object_null=%d after_join=1\n",
                  (int)result, (int)status.stage,
                  (unsigned int)status.native_error,
                  (unsigned int)status.cleanup_error,
                  (int)status.cleanup_stage,
                  g_audio.aac == NULL ? 1 : 0);
        if (result == NATIVE_AAC_OK) {
            g_audio.aac_owned = 0;
        } else {
            audio_record_error(AVC_PROBE_AUDIO_STAGE_AAC_CLOSE,
                               (int)result, status.native_error, 0);
            audio_log("AUDIO aac-close owner_retained=1 no_fake_close=1\n");
        }
    }

    audio_shutdown_movie_store();

    audio_log("AUDIO shutdown done reason=%s port_open=%d aac_owned=%d "
              "store_open=%d drained=%d owners_retained=%d "
              "no_early_close=1\n",
              reason != NULL ? reason : "unspecified",
              g_audio.port_open, g_audio.aac_owned, g_audio.store_open,
              g_audio.drained,
              (g_audio.port_open || g_audio.aac_owned ||
               g_audio.store_open)
                  ? 1
                  : 0);
    if (!g_audio.port_open && !g_audio.aac_owned && !g_audio.store_open) {
        (void)pthread_mutex_lock(&g_lock);
        g_audio.available = 0;
        (void)pthread_mutex_unlock(&g_lock);
    }
}
