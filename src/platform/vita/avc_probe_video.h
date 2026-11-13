/* MHGU Vita probe-only GXM RGBA preview presenter.
 *
 * This is the presentation leaf for the standalone AVC log probe.  It is not a
 * game renderer, a menu, a CG player or a production path.  The probe entry
 * keeps its original three measurement cases.  Matrix display may start after
 * case A's native decoder/output allocation; the paced preview loop still
 * follows the safely completed measurement phase.
 *
 * The decoder's own output buffers stay CPU-owned.  avc_probe_video_present()
 * copies one decoded RGBA frame into one private GXM-mapped USER_RW_UNCACHE
 * staging texture (no CPU decode, colour conversion or scaling), draws it with
 * the project's own debug_ui_gxp.h program pair, finishes the GPU, and only
 * then publishes a CDRAM scanout.  No decoder buffer is ever handed to GXM.
 *
 * The display is the device-proven Vita path: two 2 MiB CDRAM colour blocks,
 * A8B8G8R8 linear 960x544 with pitch 960, sceDisplaySetFrameBuf(NEXTFRAME),
 * sceDisplayWaitSetFrameBuf(), then sceDisplayGetFrameBuf(IMMEDIATE) to verify
 * the latch.  The rejected display queue is not used.  The texture format is
 * SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR because the public Moonlight client
 * maps RGBA0 to GxmABGR; this probe records that choice and lets the user
 * judge the byte order visually.  It is not claimed as already proven by this
 * file.
 *
 * Ownership: all GPU/display owners are kept for process exit.  There is no
 * unmap/free path here, because the two scanouts may still be latched by the
 * LCD and this probe cannot prove a safe withdrawal.  Decoder Delete/Term and
 * its per-case block cleanup remain in avc_probe_main.c's original case code.
 */
#ifndef MHGU_AVC_PROBE_VIDEO_H
#define MHGU_AVC_PROBE_VIDEO_H

#include <stdint.h>

#define AVC_PROBE_VIDEO_WIDTH 960u
#define AVC_PROBE_VIDEO_HEIGHT 544u
#define AVC_PROBE_VIDEO_VISIBLE_HEIGHT 540u
#define AVC_PROBE_VIDEO_PIXEL_BYTES 4u
#define AVC_PROBE_VIDEO_STRIDE_BYTES \
    (AVC_PROBE_VIDEO_WIDTH * AVC_PROBE_VIDEO_PIXEL_BYTES)
#define AVC_PROBE_VIDEO_FRAME_BYTES \
    (AVC_PROBE_VIDEO_WIDTH * AVC_PROBE_VIDEO_HEIGHT * AVC_PROBE_VIDEO_PIXEL_BYTES)

/* A log callback receives one complete newline-terminated line.  The probe
 * entry passes its exclusive-log writer; this module never opens a log. */
typedef void (*AvcProbeVideoLogFn)(const char *line);

/* Return 1 to cancel (START is a normal user cancel, not an SDK error). */
typedef int (*AvcProbeVideoCancelPoll)(void *ctx);

typedef enum AvcProbeVideoResult {
    AVC_PROBE_VIDEO_OK = 0,
    AVC_PROBE_VIDEO_CANCELLED = 1,
    AVC_PROBE_VIDEO_ERR_INPUT = 2,
    AVC_PROBE_VIDEO_ERR_LOCAL = 3,
    AVC_PROBE_VIDEO_ERR_SDK = 4
} AvcProbeVideoResult;

/* Initialise the borrowed real GXM context, GPU blocks, programs, staging and
 * both CDRAM scanouts once for the whole preview.  On failure the real owners
 * that were already acquired remain recorded and retained. */
int avc_probe_video_start(AvcProbeVideoLogFn log_fn);

/* Upload exactly AVC_PROBE_VIDEO_FRAME_BYTES of the decoder's RGBA bytes into
 * the private staging texture, draw/present one frame, and call sceGxmFinish()
 * before returning.  bytes is the real decoder frame size, never a padded or
 * invented size. */
int avc_probe_video_present(const void *rgba, uint32_t bytes);

/* Wait hold_us of real system time, polling the cancel callback in short
 * slices.  It uses sceKernelGetSystemTimeWide() and sceKernelDelayThread(); it
 * does not busy-wait.  hold_us == 0 is legal and still checks cancellation. */
int avc_probe_video_wait(uint64_t hold_us, AvcProbeVideoCancelPoll cancel_poll,
                         void *cancel_ctx);

/* Finish all submitted GPU work.  sceGxmFinish is void in the SDK; success here
 * means the call was issued, not that a fabricated rc was returned. */
int avc_probe_video_finish(void);

/* Record the retained GPU/display owners.  This deliberately does not unmap or
 * free the scanouts, the borrowed context or any GPU block. */
void avc_probe_video_shutdown(const char *reason);

uint32_t avc_probe_video_frames(void);
int avc_probe_video_last_rc(void);

#endif /* MHGU_AVC_PROBE_VIDEO_H */
