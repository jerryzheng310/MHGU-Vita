/* MHGU Vita probe-only GXM RGBA preview presenter.
 *
 * This is the presentation leaf for the standalone AVC log probe.  It is not a
 * game renderer, a menu, a CG player or a production path.  The probe entry
 * keeps its original three measurement cases.  v14 phase order is fixed: one
 * complete sync-loop clip (real timed video presenter plus the real audio
 * worker) runs first, then A/B/C run as pure measurement with the display
 * gated off.  The presenter never waits for the ABC gate; ABC never draws.
 *
 * The decoder's own output buffers stay CPU-owned; no CPU decode, colour
 * conversion or scaling happens in this leaf.  v13: avc_probe_video_present()
 * maps the caller's decoded RGBA payload once with
 * sceGxmMapMemory(SCE_GXM_MEMORY_ATTRIB_READ) and builds the LINEAR_STRIDED
 * texture directly on that pointer, so the per-frame 2088960-byte copy into the
 * private staging block disappears when the map and texture init succeed.  The
 * private USER_RW_UNCACHE staging texture remains as the explicit fallback for
 * a map or texture-init failure (the real rc is logged, never a fake success),
 * and one frame uses exactly one of the two paths.  The mapping is held until
 * avc_probe_video_release_payload() is called for that exact payload, before
 * the caller frees the owner memblock; shutdown only finishes the GPU and
 * clears mappings still recorded as valid.  It never assumes a payload was
 * already freed.  Either path draws with the project's own debug_ui_gxp.h
 * program pair, finishes the GPU, and only then publishes a CDRAM scanout.
 * The direct path requires a page-aligned, whole-page payload and a map or
 * texture rc of 0; anything else copies.  The payload must not be modified or
 * freed while present runs: present returns only after sceGxmFinish() completed
 * all GPU work reading it.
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
 * Ownership: all GPU/display owners are kept for process exit.  Direct payload
 * mappings are unmapped by avc_probe_video_release_payload() after a GPU
 * Finish, before the owner memblock is freed; a failed unmap keeps both the
 * mapping and the real rc (the caller must not free that owner).  Shutdown
 * finishes the GPU first and only clears mappings that are still recorded as
 * valid; it never assumes a payload was freed.  There is no free path for the
 * two scanouts, because they may still be latched by the LCD and this probe
 * cannot prove a safe withdrawal.  Decoder Delete/Term and its per-case block
 * cleanup remain in avc_probe_main.c's original case code.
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

/* Present exactly AVC_PROBE_VIDEO_FRAME_BYTES of the decoder's RGBA bytes,
 * draw/present one frame, and call sceGxmFinish() before returning.  v12 tries
 * the direct GPU-read texture first (the payload is mapped once at page
 * granularity and held until release) and uses the copied-staging texture as
 * the explicit fallback when the map or the texture init fails.  Either way,
 * when this returns the GPU has finished reading the payload, so the caller may
 * rewrite those bytes for the next decode.  That does NOT authorise freeing the
 * owner memblock: avc_probe_video_release_payload() must succeed for this exact
 * payload first.  bytes is the real decoder frame size, never a padded or
 * invented size. */
int avc_probe_video_present(const void *rgba, uint32_t bytes);

/* v14 timed entry used by main's sync-loop preview.  The GPU work happens
 * first: the payload path, Draw, EndScene and sceGxmFinish are exactly the
 * untimed core's.  Only after the GPU is finished is the submit slot chosen,
 * so waiting can no longer delay the draw.  source_presentation_us is the
 * caller's sorted-ordinal source presentation time (never the decoder's
 * returned tag) and nominal_wall_target_us is the same absolute monotonic
 * target main already reports.
 *
 * Slot rule: one verified latch fixes a cadence reference (actual latch wall,
 * real sceDisplayGetVcount value, that frame's source presentation time).  The
 * public sceDisplayGetRefreshRate() value is documented as theoretical and is
 * used only to convert source microseconds into a nominal vblank count; the
 * real slot is always read from sceDisplayGetVcount().  A target that is not
 * after the previous actual latch, or that the GPU finished too late for, is
 * replaced by the first safe slot (never earlier than current+1), counted as a
 * miss and logged; no decoded frame is skipped, duplicated or reordered.  A
 * refresh/vcount anomaly falls back to the logged monotonic wall target and
 * never invents a vblank period.  The wait is finite vblank slices (or short
 * delay slices in the fallback), polling cancel_poll, never a busy spin.
 *
 * AVC_PROBE_VIDEO_CANCELLED is returned when the poll fires after the GPU
 * finish but before sceDisplaySetFrameBuf: nothing was published, the front
 * scanout and the frame counter are unchanged and the caller takes its normal
 * cleanup path.  Success means the latch was verified; it still does not
 * authorise freeing rgba before a successful
 * avc_probe_video_release_payload(). */
int avc_probe_video_present_timed(const void *rgba, uint32_t bytes,
                                  uint64_t source_presentation_us,
                                  uint64_t nominal_wall_target_us,
                                  AvcProbeVideoCancelPoll cancel_poll,
                                  void *cancel_ctx);

/* Unmap the exact direct mapping of rgba after finishing the GPU.  This is the
 * only safe point before the caller frees the payload's memblock.  Returns OK
 * when rgba has no direct mapping (including before presenter start).  On a
 * real sceGxmUnmapMemory failure the mapping record and direct texture stay
 * valid, the real rc is kept in avc_probe_video_last_rc(), and the return is
 * not a success: the caller must retain that owner and stop later cases. */
int avc_probe_video_release_payload(const void *rgba);

/* Wait hold_us of real system time, polling the cancel callback in short
 * slices.  It uses sceKernelGetSystemTimeWide() and sceKernelDelayThread(); it
 * does not busy-wait.  hold_us == 0 is legal and still checks cancellation.
 * v14 keeps this helper for callers that need a plain wall wait; the sync-loop
 * preview no longer waits before the presenter, because that moved to the timed
 * slot wait after the GPU finish. */
int avc_probe_video_wait(uint64_t hold_us, AvcProbeVideoCancelPoll cancel_poll,
                         void *cancel_ctx);

/* Finish all submitted GPU work.  sceGxmFinish is void in the SDK; success here
 * means the call was issued, not that a fabricated rc was returned. */
int avc_probe_video_finish(void);

/* Record the retained GPU/display owners.  This deliberately does not free the
 * scanouts, the borrowed context or any GPU block.  It finishes the GPU first
 * and only then unmaps direct mappings whose owner was never released; each
 * call keeps its real sceGxmUnmapMemory rc (a failure stays logged as a
 * retained mapping).  Normal case cleanup must already have called
 * avc_probe_video_release_payload() before freeing that payload. */
void avc_probe_video_shutdown(const char *reason);

uint32_t avc_probe_video_frames(void);
int avc_probe_video_last_rc(void);

#endif /* MHGU_AVC_PROBE_VIDEO_H */
