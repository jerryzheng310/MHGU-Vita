/* Probe-only real AAC -> public SceAudioOut clock/pump.
 *
 * See avc_probe_audio.h for the public-SDK basis, ownership rules and the
 * written-sample clock.  This file deliberately contains no video, GXM,
 * display, log-file or production path code.
 */
#include "avc_probe_audio.h"

#include <stdarg.h>
#include <stddef.h>
#include <string.h>

#include <psp2/audioout.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/threadmgr.h>

#include "native_aac.h"

typedef struct AvcProbeAudio {
    MovieStore *store; /* borrowed; caller owns the MovieStore */
    AvcProbeAudioLogFn log_fn; /* borrowed; caller owns the exclusive log */
    int port;
    int port_open;
    int config_ok;
    NativeAac *aac;
    int aac_owned;
    int started;
    int available;
    int failed;
    int cancelled;
    int drained;
    int exhausted_logged;
    uint32_t audio_count;
    uint32_t audio_index;
    uint32_t loop_blocks;
    uint32_t loop_aus;
    uint32_t total_blocks;
    uint32_t total_aus;
    uint64_t written_samples;
    uint64_t written_us;
    uint8_t adts[NATIVE_AAC_MAX_ES_BYTES] __attribute__((aligned(64)));
} AvcProbeAudio;

static AvcProbeAudio g_audio = {.port = -1};

static uint64_t audio_now_us(void)
{
    return (uint64_t)sceKernelGetSystemTimeWide();
}

static void audio_log(const char *fmt, ...)
{
    char buf[512];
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

static void audio_update_written_us(void)
{
    g_audio.written_us =
        (g_audio.written_samples * 1000000u) /
        (uint64_t)AVC_PROBE_AUDIO_SAMPLE_RATE;
}

/* Every failure path keeps already-acquired owners.  It never calls Release or
 * Close for a resource that this module does not really own. */
static void audio_unavailable(const char *stage, int rc, int sdk_rc)
{
    g_audio.available = 0;
    g_audio.failed = 1;
    audio_log("AUDIO unavailable stage=%s sdk=%d rc=%d rc_hex=0x%08X "
              "audio_available=0 port_open=%d aac_owned=%d "
              "owners_retained=1 no_rollback=1\n",
              stage, sdk_rc, rc, (unsigned int)rc,
              g_audio.port_open, g_audio.aac_owned);
}

AvcProbeAudioResult avc_probe_audio_start(MovieStore *store,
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
    g_audio.store = store;
    g_audio.log_fn = log_fn;
    g_audio.started = 1;

    audio_log("AUDIO start api=sceAudioOutOpenPort type=MAIN(0) "
              "len=%u freq=%u mode=STEREO(1) header=audioout.h:39,48,89 "
              "pcm=S16_stereo header=audioout.h:34\n",
              (unsigned int)AVC_PROBE_AUDIO_PORT_SAMPLES,
              (unsigned int)AVC_PROBE_AUDIO_SAMPLE_RATE);

    if (store == NULL || log_fn == NULL) {
        audio_log("AUDIO unavailable stage=caller-input sdk=0 rc=0 "
                  "store_null=%d log_null=%d audio_available=0 "
                  "owners=none\n",
                  store == NULL ? 1 : 0, log_fn == NULL ? 1 : 0);
        g_audio.failed = 1;
        return AVC_PROBE_AUDIO_ERR_INPUT;
    }

    memset(&info, 0, sizeof info);
    memset(&store_status, 0, sizeof store_status);
    store_result = movie_store_info(store, &info, &store_status);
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
        audio_log("AUDIO unavailable stage=source-contract sdk=0 rc=0 "
                  "has_audio=%d count=%u rate=%u channels=%u "
                  "audio_available=0 owners=none\n",
                  (info.flags & MOVIE_STORE_HAS_AUDIO) != 0u ? 1 : 0,
                  (unsigned int)info.audio_count,
                  (unsigned int)info.audio_rate,
                  (unsigned int)info.audio_channels);
        g_audio.failed = 1;
        return AVC_PROBE_AUDIO_ERR_INPUT;
    }
    g_audio.audio_count = info.audio_count;

    /* audioout.h:89.  Port >= 0 is the real return token, not a uid. */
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
        audio_log("AUDIO unavailable stage=audio_open sdk=1 rc=%d "
                  "audio_available=0 port_owned=0 owners=none\n", rc);
        g_audio.failed = 1;
        return AVC_PROBE_AUDIO_ERR_SDK;
    }
    g_audio.port = rc;
    g_audio.port_open = 1;

    /* audioout.h:134.  -1 is not used; the exact 1024/48000/stereo request is
     * repeated and its real rc recorded. */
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
        audio_unavailable("audio_setconfig", rc, 1);
        return AVC_PROBE_AUDIO_ERR_SDK;
    }
    g_audio.config_ok = 1;

    /* The installed public header has no Start/Stop/Close export.  Playback
     * starts at the first blocking Output; the end path uses Output(NULL). */
    audio_log("AUDIO start api=none reason=audioout.h_has_no_start_export "
              "playback=first_sceAudioOutOutput port=%d owner=process_exit "
              "start_calls=0 no_invented_export=1\n",
              g_audio.port);

    memset(&aac_status, 0, sizeof aac_status);
    aac_result = native_aac_open(&g_audio.aac, &aac_status);
    audio_log("AUDIO aac-open result=%d stage=%d native=0x%08X "
              "init_error=0x%08X create_error=0x%08X "
              "cleanup_error=0x%08X cleanup_stage=%d "
              "library_owner=%d decoder_created=%d module_state=%d "
              "module_owner=%d object_nonnull=%d header=native_aac.h:151\n",
              (int)aac_result, (int)aac_status.stage,
              (unsigned int)aac_status.native_error,
              (unsigned int)aac_status.init_error,
              (unsigned int)aac_status.create_error,
              (unsigned int)aac_status.cleanup_error,
              (int)aac_status.cleanup_stage,
              aac_status.library_owner, aac_status.decoder_created,
              (int)aac_status.module_state, aac_status.module_owner,
              g_audio.aac != NULL ? 1 : 0);
    /* v12: the provider records the five raw SceAudiodecInfoAac words exactly
     * as they stood after a successful sceAudiodecCreateDecoder.  The provider
     * also prints them on the debug console, but the console is not readable on
     * the device, so the persistent probe log carries the same observation.
     * It is evidence for the create-time versus decode-time distinction only:
     * native_aac no longer gates on it (native_aac.h STATUS, info_at_create). */
    audio_log("AUDIO aac-info valid=%d post_create_size=0x%08X "
              "post_create_isAdts=%u post_create_ch=%u "
              "post_create_samplingRate=%u post_create_isSbr=%u "
              "declared_isAdts=1 declared_ch=%u declared_samplingRate=48000 "
              "declared_isSbr=0 observed_only=1 gate=none "
              "native_aac.h:info_at_create\n",
              aac_status.info_at_create.valid,
              (unsigned int)aac_status.info_at_create.size,
              (unsigned int)aac_status.info_at_create.is_adts,
              (unsigned int)aac_status.info_at_create.channels,
              (unsigned int)aac_status.info_at_create.sampling_rate,
              (unsigned int)aac_status.info_at_create.is_sbr);
    if (aac_result != NATIVE_AAC_OK) {
        if (g_audio.aac != NULL) {
            g_audio.aac_owned = 1;
            audio_log("AUDIO aac-open owner_retained=1 object_nonnull=1 "
                      "pending_close=1 no_force_rollback=1\n");
        } else {
            audio_log("AUDIO aac-open owner_retained=0 object_nonnull=0 "
                      "cleanup_reported_by_provider=1\n");
        }
        audio_unavailable("aac_open", aac_status.native_error,
                          aac_result == NATIVE_AAC_NATIVE_ERROR);
        return aac_result == NATIVE_AAC_NATIVE_ERROR
                   ? AVC_PROBE_AUDIO_ERR_SDK
                   : AVC_PROBE_AUDIO_ERR_LOCAL;
    }
    g_audio.aac_owned = 1;
    g_audio.available = 1;
    audio_log("AUDIO ready port=%d audio_count=%u block_samples=1024 "
              "block_bytes=%u block_us=%u rate=%u channels=%u "
              "source=audio.aac adts_view=complete_frame "
              "clock=written_samples/48000 latency_claim=none "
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

    if (!g_audio.started || !g_audio.available || g_audio.aac == NULL) {
        audio_log("AUDIO loop-begin loop=%u skip reason=audio_unavailable "
                  "started=%d available=%d failed=%d owner=process_exit\n",
                  (unsigned int)loop_index, g_audio.started,
                  g_audio.available, g_audio.failed);
        return AVC_PROBE_AUDIO_UNAVAILABLE;
    }

    if (loop_index > 0u) {
        memset(&status, 0, sizeof status);
        result = native_aac_reset(g_audio.aac, &status);
        audio_log("AUDIO aac-reset loop=%u result=%d stage=%d "
                  "native=0x%08X reset_calls=%u header=native_aac.h:165\n",
                  (unsigned int)loop_index, (int)result, (int)status.stage,
                  (unsigned int)status.native_error,
                  (unsigned int)status.reset_calls);
        if (result != NATIVE_AAC_OK) {
            audio_unavailable("aac_reset", status.native_error,
                              result == NATIVE_AAC_NATIVE_ERROR);
            return result == NATIVE_AAC_NATIVE_ERROR
                       ? AVC_PROBE_AUDIO_ERR_SDK
                       : AVC_PROBE_AUDIO_ERR_LOCAL;
        }
    }

    g_audio.audio_index = 0u;
    g_audio.written_samples = 0u;
    g_audio.written_us = 0u;
    g_audio.loop_blocks = 0u;
    g_audio.loop_aus = 0u;
    g_audio.drained = 0;
    g_audio.exhausted_logged = 0;
    audio_log("AUDIO loop-begin loop=%u audio_count=%u clock_reset=1 "
              "written_samples=0 written_us=0 source_pts_start=0 "
              "aac_reset=%d\n",
              (unsigned int)loop_index, (unsigned int)g_audio.audio_count,
              loop_index > 0u ? 1 : 0);
    return AVC_PROBE_AUDIO_OK;
}

/* Decode exactly one source audio AU and submit every complete 1024-frame
 * block it really produced.  The caller has already checked audio_index. */
static AvcProbeAudioResult audio_decode_next(void)
{
    MovieStorePacket packet;
    MovieStoreStatus store_status;
    MovieStoreResult store_result;
    NativeAacStatus aac_status;
    NativeAacPcm pcm;
    uint32_t adts_bytes = 0u;
    uint32_t blocks;
    uint32_t b;
    uint64_t written_before;
    uint64_t output_us = 0u;
    int64_t source_delta_us;
    uint32_t au_index = g_audio.audio_index;
    int rc;

    memset(&packet, 0, sizeof packet);
    memset(&store_status, 0, sizeof store_status);
    store_result = movie_store_get_packet(g_audio.store,
                                          MOVIE_STORE_TRACK_AUDIO,
                                          au_index, &packet,
                                          &store_status);
    if (store_result != MOVIE_STORE_OK) {
        audio_log("AUDIO get-packet au=%u result=%d native=0x%08X "
                  "movie_store.h:125\n",
                  (unsigned int)au_index, (int)store_result,
                  (unsigned int)store_status.native_error);
        audio_unavailable("get_audio_packet", store_status.native_error, 1);
        return AVC_PROBE_AUDIO_ERR_SDK;
    }
    if (packet.pts_us < 0) {
        audio_log("AUDIO negative-pts au=%u pts_lo=0x%08X pts_hi=0x%08X "
                  "local_error=1\n",
                  (unsigned int)au_index,
                  (unsigned int)((uint64_t)packet.pts_us & 0xFFFFFFFFu),
                  (unsigned int)((uint64_t)packet.pts_us >> 32));
        audio_unavailable("negative_audio_pts", 0, 0);
        return AVC_PROBE_AUDIO_ERR_INPUT;
    }

    /* movie_store.h:141 returns the original complete ADTS frame: the stored
     * 7- or 9-byte header plus the raw payload.  The packet's raw size is
     * logged separately; no header is rebuilt or removed here. */
    memset(&store_status, 0, sizeof store_status);
    store_result = movie_store_read_audio_frame(g_audio.store, au_index,
                                                g_audio.adts,
                                                (uint32_t)sizeof g_audio.adts,
                                                &adts_bytes,
                                                &store_status);
    if (store_result != MOVIE_STORE_OK) {
        audio_log("AUDIO read-frame au=%u result=%d native=0x%08X "
                  "raw_payload_size=%llu capacity=%u "
                  "movie_store.h:141\n",
                  (unsigned int)au_index, (int)store_result,
                  (unsigned int)store_status.native_error,
                  (unsigned long long)packet.size,
                  (unsigned int)sizeof g_audio.adts);
        audio_unavailable("read_audio_frame", store_status.native_error, 1);
        return AVC_PROBE_AUDIO_ERR_SDK;
    }

    memset(&aac_status, 0, sizeof aac_status);
    memset(&pcm, 0, sizeof pcm);
    written_before = g_audio.written_samples;
    {
        NativeAacResult aac_result =
            native_aac_decode_adts(g_audio.aac, g_audio.adts, adts_bytes,
                                   &pcm, &aac_status);
        audio_log("AUDIO au=%u pts_us=%lld raw_payload_size=%llu "
                  "adts_bytes=%u view=complete_adts_frame "
                  "decode_result=%d stage=%d native=0x%08X "
                  "input_es=%u output_pcm=%u pcm_frames=%u "
                  "written_before_samples=%llu written_before_us=%llu "
                  "header=native_aac.h:158\n",
                  (unsigned int)au_index, (long long)packet.pts_us,
                  (unsigned long long)packet.size,
                  (unsigned int)adts_bytes, (int)aac_result,
                  (int)aac_status.stage,
                  (unsigned int)aac_status.native_error,
                  (unsigned int)aac_status.input_es_size,
                  (unsigned int)aac_status.output_pcm_size,
                  (unsigned int)aac_status.pcm_frames,
                  (unsigned long long)written_before,
                  (unsigned long long)g_audio.written_us);
        if (aac_result != NATIVE_AAC_OK) {
            audio_unavailable("aac_decode", aac_status.native_error,
                              aac_result == NATIVE_AAC_NATIVE_ERROR);
            return aac_result == NATIVE_AAC_NATIVE_ERROR
                       ? AVC_PROBE_AUDIO_ERR_SDK
                       : AVC_PROBE_AUDIO_ERR_LOCAL;
        }
    }

    g_audio.audio_index++;
    g_audio.loop_aus++;
    g_audio.total_aus++;

    if (pcm.bytes == 0u) {
        audio_log("AUDIO au-empty au=%u pts_us=%lld output_pcm=0 "
                  "eof=0 no_silence=1 written_samples=%llu written_us=%llu\n",
                  (unsigned int)au_index, (long long)packet.pts_us,
                  (unsigned long long)g_audio.written_samples,
                  (unsigned long long)g_audio.written_us);
        return AVC_PROBE_AUDIO_OK;
    }
    if (pcm.data == NULL || pcm.frames == 0u ||
        pcm.bytes != pcm.frames * AVC_PROBE_AUDIO_BYTES_PER_FRAME) {
        audio_log("AUDIO pcm-contract au=%u pcm_bytes=%u pcm_frames=%u "
                  "bytes_per_frame=%u data_nonnull=%d local_error=1 "
                  "no_fake_pcm=1\n",
                  (unsigned int)au_index, (unsigned int)pcm.bytes,
                  (unsigned int)pcm.frames,
                  (unsigned int)AVC_PROBE_AUDIO_BYTES_PER_FRAME,
                  pcm.data != NULL ? 1 : 0);
        audio_unavailable("pcm_contract", 0, 0);
        return AVC_PROBE_AUDIO_ERR_LOCAL;
    }
    if ((pcm.frames % AVC_PROBE_AUDIO_PORT_SAMPLES) != 0u) {
        /* A port output must be exactly the opened 1024 samples.  The real
         * decoder output is never padded, truncated or guessed into 1024. */
        audio_log("AUDIO pcm-block-refused au=%u pcm_frames=%u "
                  "block_samples=%u reason=no_partial_output_no_silence\n",
                  (unsigned int)au_index, (unsigned int)pcm.frames,
                  (unsigned int)AVC_PROBE_AUDIO_PORT_SAMPLES);
        audio_unavailable("pcm_block_size", 0, 0);
        return AVC_PROBE_AUDIO_ERR_LOCAL;
    }

    blocks = pcm.frames / AVC_PROBE_AUDIO_PORT_SAMPLES;
    for (b = 0u; b < blocks; b++) {
        const uint8_t *block =
            (const uint8_t *)pcm.data +
            (size_t)b * (size_t)AVC_PROBE_AUDIO_BLOCK_BYTES;
        uint64_t t0;
        uint64_t t1;

        t0 = audio_now_us();
        rc = sceAudioOutOutput(g_audio.port, block);
        t1 = audio_now_us();
        output_us += t1 - t0;
        if (rc != 0) {
            audio_log("AUDIO output-fail au=%u block=%u/%u "
                      "rc=%d rc_hex=0x%08X api=sceAudioOutOutput "
                      "header=audioout.h:110\n",
                      (unsigned int)au_index, (unsigned int)b,
                      (unsigned int)blocks, rc, (unsigned int)rc);
            audio_unavailable("audio_output", rc, 1);
            return AVC_PROBE_AUDIO_ERR_SDK;
        }
        g_audio.written_samples += AVC_PROBE_AUDIO_PORT_SAMPLES;
        audio_update_written_us();
        g_audio.loop_blocks++;
        g_audio.total_blocks++;
    }

    source_delta_us = (int64_t)g_audio.written_us - packet.pts_us;
    audio_log("AUDIO au-done au=%u pts_us=%lld pcm_bytes=%u pcm_frames=%u "
              "blocks=%u block_samples=%u block_bytes=%u "
              "written_samples=%llu written_us=%llu "
              "source_delta_us=%lld output_rc=0 output_us=%llu "
              "clock=written_samples/48000 latency_claim=none\n",
              (unsigned int)au_index, (long long)packet.pts_us,
              (unsigned int)pcm.bytes, (unsigned int)pcm.frames,
              (unsigned int)blocks,
              (unsigned int)AVC_PROBE_AUDIO_PORT_SAMPLES,
              (unsigned int)AVC_PROBE_AUDIO_BLOCK_BYTES,
              (unsigned long long)g_audio.written_samples,
              (unsigned long long)g_audio.written_us,
              (long long)source_delta_us,
              (unsigned long long)output_us);
    return AVC_PROBE_AUDIO_OK;
}

AvcProbeAudioResult avc_probe_audio_pump_until(uint64_t source_pts_us)
{
    uint64_t target_us;
    uint32_t decoded_this_call = 0u;

    if (!g_audio.started || !g_audio.available) {
        return AVC_PROBE_AUDIO_UNAVAILABLE;
    }
    target_us = source_pts_us > (uint64_t)AVC_PROBE_AUDIO_BLOCK_US
                    ? source_pts_us - (uint64_t)AVC_PROBE_AUDIO_BLOCK_US
                    : 0u;
    while (g_audio.written_us < target_us) {
        AvcProbeAudioResult result;

        if (g_audio.audio_index >= g_audio.audio_count) {
            if (!g_audio.exhausted_logged) {
                g_audio.exhausted_logged = 1;
                audio_log("AUDIO source-exhausted index=%u count=%u "
                          "written_samples=%llu written_us=%llu "
                          "target_us=%llu eof=1 no_silence=1\n",
                          (unsigned int)g_audio.audio_index,
                          (unsigned int)g_audio.audio_count,
                          (unsigned long long)g_audio.written_samples,
                          (unsigned long long)g_audio.written_us,
                          (unsigned long long)target_us);
            }
            break;
        }
        result = audio_decode_next();
        if (result != AVC_PROBE_AUDIO_OK) {
            return result;
        }
        decoded_this_call++;
        if (decoded_this_call > g_audio.audio_count) {
            audio_unavailable("pump_guard", 0, 0);
            return AVC_PROBE_AUDIO_ERR_LOCAL;
        }
    }
    return AVC_PROBE_AUDIO_OK;
}

AvcProbeAudioResult avc_probe_audio_finish(void)
{
    AvcProbeAudioResult decode_result = AVC_PROBE_AUDIO_OK;
    uint64_t t0;
    uint64_t t1;
    int rc;

    if (!g_audio.started || !g_audio.available) {
        audio_log("AUDIO clip-end skip reason=audio_unavailable "
                  "drained=0 no_fake_completion=1 owner=process_exit\n");
        return AVC_PROBE_AUDIO_UNAVAILABLE;
    }
    if (g_audio.drained) {
        audio_log("AUDIO clip-end ignored already_drained=1 "
                  "written_samples=%llu written_us=%llu\n",
                  (unsigned long long)g_audio.written_samples,
                  (unsigned long long)g_audio.written_us);
        return AVC_PROBE_AUDIO_OK;
    }

    audio_log("AUDIO clip-end begin index=%u count=%u remaining_aus=%u "
              "written_samples=%llu written_us=%llu clip_duration_claim=none\n",
              (unsigned int)g_audio.audio_index,
              (unsigned int)g_audio.audio_count,
              (unsigned int)(g_audio.audio_count - g_audio.audio_index),
              (unsigned long long)g_audio.written_samples,
              (unsigned long long)g_audio.written_us);

    while (g_audio.audio_index < g_audio.audio_count) {
        decode_result = audio_decode_next();
        if (decode_result != AVC_PROBE_AUDIO_OK) {
            audio_log("AUDIO clip-end decode-failed result=%d index=%u "
                      "count=%u draining_submitted=1 stream_complete=0 "
                      "no_fake_completion=1\n",
                      (int)decode_result,
                      (unsigned int)g_audio.audio_index,
                      (unsigned int)g_audio.audio_count);
            break;
        }
    }

    t0 = audio_now_us();
    rc = sceAudioOutOutput(g_audio.port, NULL);
    t1 = audio_now_us();
    audio_log("AUDIO drain api=sceAudioOutOutput buf=NULL "
              "header=audioout.h:110 before_us=%llu after_us=%llu "
              "elapsed_us=%llu rc=%d rc_hex=0x%08X success=%d "
              "written_samples=%llu written_us=%llu\n",
              (unsigned long long)t0, (unsigned long long)t1,
              (unsigned long long)(t1 - t0), rc, (unsigned int)rc,
              rc == 0 ? 1 : 0,
              (unsigned long long)g_audio.written_samples,
              (unsigned long long)g_audio.written_us);
    if (rc != 0) {
        audio_unavailable("audio_drain", rc, 1);
        return AVC_PROBE_AUDIO_ERR_SDK;
    }
    if (decode_result != AVC_PROBE_AUDIO_OK) {
        return decode_result;
    }

    g_audio.drained = 1;
    audio_log("AUDIO clip-end done index=%u count=%u loop_blocks=%u "
              "loop_aus=%u total_blocks=%u total_aus=%u "
              "written_samples=%llu written_us=%llu source_exhausted=1 "
              "drain=complete latency_claim=none sync_claim=none\n",
              (unsigned int)g_audio.audio_index,
              (unsigned int)g_audio.audio_count,
              (unsigned int)g_audio.loop_blocks,
              (unsigned int)g_audio.loop_aus,
              (unsigned int)g_audio.total_blocks,
              (unsigned int)g_audio.total_aus,
              (unsigned long long)g_audio.written_samples,
              (unsigned long long)g_audio.written_us);
    return AVC_PROBE_AUDIO_OK;
}

int avc_probe_audio_available(void)
{
    return g_audio.started && g_audio.available ? 1 : 0;
}

uint64_t avc_probe_audio_written_samples(void)
{
    return g_audio.written_samples;
}

uint64_t avc_probe_audio_written_us(void)
{
    return g_audio.written_us;
}

uint32_t avc_probe_audio_loop_blocks(void)
{
    return g_audio.loop_blocks;
}

uint32_t avc_probe_audio_loop_aus(void)
{
    return g_audio.loop_aus;
}

uint32_t avc_probe_audio_source_count(void)
{
    return g_audio.audio_count;
}

void avc_probe_audio_cancel(const char *why)
{
    if (!g_audio.started) {
        return;
    }
    g_audio.cancelled = 1;
    audio_log("AUDIO cancel why=%s stop_new=1 drain=skipped "
              "owner=process_exit port_open=%d aac_owned=%d "
              "written_samples=%llu written_us=%llu "
              "no_fake_completion=1 no_early_close=1\n",
              why != NULL ? why : "unspecified", g_audio.port_open,
              g_audio.aac_owned,
              (unsigned long long)g_audio.written_samples,
              (unsigned long long)g_audio.written_us);
}

void avc_probe_audio_shutdown(const char *reason)
{
    NativeAacStatus status;
    NativeAacResult result;
    int rc;

    if (!g_audio.started) {
        return;
    }
    audio_log("AUDIO shutdown begin reason=%s cancelled=%d failed=%d "
              "drained=%d port_open=%d aac_owned=%d "
              "written_samples=%llu written_us=%llu "
              "early_close=0 owner_held_until_process_exit=1\n",
              reason != NULL ? reason : "unspecified",
              g_audio.cancelled, g_audio.failed, g_audio.drained,
              g_audio.port_open, g_audio.aac_owned,
              (unsigned long long)g_audio.written_samples,
              (unsigned long long)g_audio.written_us);
    if (!g_audio.drained) {
        audio_log("AUDIO shutdown drain=skipped reason=not_clip_end "
                  "no_fake_drain=1 no_fake_completion=1\n");
    }

    if (g_audio.port_open) {
        rc = sceAudioOutReleasePort(g_audio.port);
        audio_log("AUDIO close api=sceAudioOutReleasePort port=%d "
                  "rc=%d rc_hex=0x%08X header=audioout.h:98\n",
                  g_audio.port, rc, (unsigned int)rc);
        if (rc == 0) {
            g_audio.port_open = 0;
            g_audio.port = -1;
        } else {
            audio_log("AUDIO close port_retained=1 no_fake_close=1\n");
        }
    }
    if (g_audio.aac != NULL) {
        memset(&status, 0, sizeof status);
        result = native_aac_close(&g_audio.aac, &status);
        audio_log("AUDIO aac-close result=%d stage=%d native=0x%08X "
                  "cleanup_error=0x%08X cleanup_stage=%d "
                  "object_null=%d header=native_aac.h:170\n",
                  (int)result, (int)status.stage,
                  (unsigned int)status.native_error,
                  (unsigned int)status.cleanup_error,
                  (int)status.cleanup_stage,
                  g_audio.aac == NULL ? 1 : 0);
        if (result == NATIVE_AAC_OK) {
            g_audio.aac_owned = 0;
        } else {
            audio_log("AUDIO aac-close owner_retained=1 no_fake_close=1\n");
        }
    }
    g_audio.available = 0;
    audio_log("AUDIO shutdown done reason=%s port_open=%d aac_owned=%d "
              "owners_retained=%d\n",
              reason != NULL ? reason : "unspecified",
              g_audio.port_open, g_audio.aac_owned,
              (g_audio.port_open || g_audio.aac_owned) ? 1 : 0);
}
