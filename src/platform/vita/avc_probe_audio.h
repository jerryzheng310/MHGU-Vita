/* MHGU Vita standalone AVC probe: probe-only AAC audio clock/pump.
 *
 * SCOPE
 *   This leaf owns exactly one public SceAudioOut MAIN port and exactly one
 *   existing native_aac AAC-LC decoder for the source-paced preview loop.  It
 *   never decodes video, never renders, never touches GXM, never opens a log,
 *   and never synthesises PCM or silence.  The caller supplies the probe's
 *   exclusive log callback and a borrowed MovieStore; the store remains the
 *   caller's owner and is only read through its public audio APIs.
 *
 * PUBLIC SDK BASIS (installed headers, no invented entry point)
 *   /usr/local/vitasdk/arm-vita-eabi/include/psp2/audioout.h:
 *     - sceAudioOutOpenPort(type, len, freq, mode)          line 89
 *     - sceAudioOutReleasePort(port)                       line 98
 *     - sceAudioOutOutput(port, buf) (blocking)            line 110
 *     - sceAudioOutSetConfig(port, len, freq, mode)        line 134
 *     - sceAudioOutGetRestSample(port)                     line 163
 *     - SCE_AUDIO_OUT_PORT_TYPE_MAIN                        line 39
 *     - SCE_AUDIO_OUT_MODE_STEREO                           line 48
 *     - SCE_AUDIO_MIN_LEN / SCE_AUDIO_MAX_LEN               lines 51-52
 *   That public header has no Start, Stop or Close export.  This module does
 *   not invent one: playback begins with the first blocking
 *   sceAudioOutOutput(port, pcm) and ends with sceAudioOutOutput(port, NULL);
 *   sceAudioOutReleasePort is the only public release call (line 98).
 *   sceAudioOutGetRestSample is never used as a clock; if it is ever called it
 *   is observation only.
 *
 * SOURCE / DECODE BASIS
 *   movie_store.h:141 movie_store_read_audio_frame returns the original
 *   complete ADTS frame (its own header at movie_store.h:14 says the header is
 *   included; the raw-payload view is movie_store_read_packet, not this API).
 *   native_aac.h:158 native_aac_decode_adts consumes exactly that complete
 *   ADTS frame.  The returned NativeAacPcm bytes/frames are the decoder's real
 *   ctrl.outputPcmSize readback; no PTS, resampling, padding or fake silence is
 *   produced here.  A successful decode with 0 PCM is logged and is not EOF.
 *
 * CLOCK
 *   written_samples counts only 1024-frame blocks that the blocking public
 *   sceAudioOutOutput accepted with rc 0.  written_us is
 *   written_samples * 1000000 / 48000, reported next to the source PTS of each
 *   audio AU.  No hardware output latency, drift or sync accuracy is claimed.
 *
 * OWNERSHIP
 *   open/config/open-AAC failure leaves audio_available=0.  Every owner that
 *   was really acquired (port number or non-NULL NativeAac) is retained; no
 *   unowned cleanup call is made.  On success the port and AAC context remain
 *   process owners until the caller's final shutdown at process exit.  A
 *   failed decode/output marks audio unavailable and retains every owner; it
 *   never fakes a close, drain or resynchronisation.
 */
#ifndef MHGU_AVC_PROBE_AUDIO_H
#define MHGU_AVC_PROBE_AUDIO_H

#include <stdint.h>

#include "movie_store.h"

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
    AVC_PROBE_AUDIO_ERR_SDK = 4
} AvcProbeAudioResult;

/* A log callback receives one complete newline-terminated line. */
typedef void (*AvcProbeAudioLogFn)(const char *line);

/* Open/configure the one public MAIN port and open the one real AAC decoder.
 * Must be called once before the preview loop.  store is borrowed.  On any
 * failure the result is non-OK, audio_available() is 0, and every really
 * acquired owner is retained for process exit. */
AvcProbeAudioResult avc_probe_audio_start(MovieStore *store,
                                          AvcProbeAudioLogFn log_fn);

/* Start one source loop: reset the written-sample clock and the audio packet
 * cursor, and clear the existing AAC context when reusing it for a later loop.
 * Returns UNAVAILABLE without any SDK call when start failed or audio was
 * already marked unavailable. */
AvcProbeAudioResult avc_probe_audio_begin_loop(uint32_t loop_index);

/* Output real decoded audio until written_us >= source_pts_us - 21333, unless
 * the written clock is already past that target (the clock is never rewound).
 * Each accepted blocking 1024-frame output is the clock.  A 0-PCM decode is
 * skipped, not treated as EOF and not replaced with silence. */
AvcProbeAudioResult avc_probe_audio_pump_until(uint64_t source_pts_us);

/* After the clip's last presented frame: decode/output every remaining audio
 * AU in the source order, then drain with sceAudioOutOutput(port, NULL) and
 * record the real before/after time and rc.  Never pads or trims a sample. */
AvcProbeAudioResult avc_probe_audio_finish(void);

int avc_probe_audio_available(void);
uint64_t avc_probe_audio_written_samples(void);
uint64_t avc_probe_audio_written_us(void);
uint32_t avc_probe_audio_loop_blocks(void);
uint32_t avc_probe_audio_loop_aus(void);
uint32_t avc_probe_audio_source_count(void);

/* START/abort path: stop feeding new audio, do not claim a completion and keep
 * all acquired owners until process exit. */
void avc_probe_audio_cancel(const char *why);

/* Process-exit close point.  Every acquired owner is held through all case
 * cleanup and is released here with the real rc; a cancelled/failed context is
 * not drained and the skipped drain is logged, never faked.  No early close
 * occurs before this process-exit call. */
void avc_probe_audio_shutdown(const char *reason);

#endif /* MHGU_AVC_PROBE_AUDIO_H */
