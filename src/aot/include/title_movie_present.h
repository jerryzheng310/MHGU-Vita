/* Native presentation consumer for the verified first original uMovie quad.
 *
 * SCOPE
 *   This is the scoped CG presentation glue API and its one-shot install.  It
 *   is not a decoder, a menu, a plate, a second player or a replacement of the
 *   original player.  The only frame source is the existing capture bridge
 *   (title_movie_capture_install): one snapshot that the capture itself
 *   verified against the original uMovie object/player/slot/dimensions and the
 *   reviewed original YUV draw.  No frame is created from a decoder queue, and
 *   no "latest decoded frame" is assumed.
 *
 * ANCHOR (MHGU 1.4.0 main, raw guest addresses)
 *   The present detour is installed on the original present wrapper
 *   f_a6a30c only.  The reviewed call site is
 *     0xdc05cc  BL 0xa6a30c   (return address 0xdc05d0)
 *   inside the original scheduler entry 0xdc0524 (reached from 0xdbe66c), and
 *   the wrapper 0xa6a30c calls nvnQueuePresentTexture through the guest GOT and
 *   returns.  The scheduler at 0xdbe66c -> 0xdc0524 is not hooked and not
 *   changed.  Install preflights all of the following before any hook is set:
 *   the wrapper is a static recompiled function entry, it has no live hook, a
 *   guest read of 0xdc05cc returns exactly the ARM BL encoding of 0xa6a30c, the
 *   call site lies inside recompiled function 0xdc0524, and 0xdc05d0 is still
 *   inside that function.  At run time the detour acts only when
 *   c->r[14] == 0xdc05d0; every other entry, and every refusal, still runs the
 *   untouched original through fnhook_call_original.
 *
 * POLICY INPUT
 *   csc is the caller's 3x4 row-major YUV-to-RGB matrix: out.rgb =
 *   dot(row0,[Y,U,V,1]), dot(row1,...), dot(row2,...).  It is the real
 *   documented original/or media policy supplied by the startup integrator; it
 *   is uploaded unchanged to the title_frame YUV draw.  This unit supplies no
 *   default, no clamp, no repair and no boot install: a NULL or non-finite
 *   coefficient fails the install before any hook exists.
 *
 * ONE PENDING FRAME, ONE THREAD, ONE CONTEXT
 *   The sink only copies a snapshot whose dimensions are <= 960x544, both even,
 *   whose y_bytes/uv_bytes are exactly the tight NV12 lengths, whose slot is
 *   0..2, whose sequence is strictly newer than the last accepted one and whose
 *   16 original quad floats are finite.  At most one pending frame is owned:
 *   its tight NV12 bytes are copied out of the callback because the interface
 *   only borrows y/uv for the callback duration.  If a second verified snapshot
 *   arrives before the next original present, if snapshots come from more than
 *   one host thread, or if a snapshot's guest renderer context differs from the
 *   context latched by the first accepted present, the pending frame becomes
 *   ambiguous and is dropped without publishing.  A present publishes only
 *   when exactly one verified snapshot is pending, it was captured on the
 *   pthread that runs this original present, and its guest_context equals the
 *   latched single scene-writer context.  Nothing is guessed from ordering.
 *
 * UPLOAD (no CPU colour conversion)
 *   A sink snapshot is tight host NV12.  At presentation it is copied row by
 *   row into one owned CDRAM staging block: pitch = round-up-to-64(width),
 *   Y rows height, UV rows height/2 with the same pitch and width bytes per
 *   row; the UV base is the block base + pitch*height (64-byte aligned), and
 *   the whole payload fits one 256 KiB-granular CDRAM block of 0xC0000 bytes.
 *   Real SCE_GXM_TEXTURE_FORMAT_U8_R (width x height) and
 *   SCE_GXM_TEXTURE_FORMAT_U8U8_GR (width/2 x height/2) LINEAR_STRIDED
 *   descriptors are created on those bases with that byte pitch.  No CPU CSC,
 *   scale or reinterpretation is done here.
 *
 * PRESENTATION AND COORDINATES
 *   The original present is always called first.  After it returns, this unit
 *   uses the initialized real title_frame backend through its public API only
 *   (title_frame_init / begin / draw_yuv / end).  Its GXP programs are the
 *   generated title_frame_v_gxp / title_frame_f_gxp / title_frame_yuv_f_gxp
 *   constants, and the adapter claims scanout once (claim_scanout = true)
 *   because the original nvn present in this build is a null backend that
 *   displays nothing; afterwards title_frame refuses any other front writer.
 *   This file never calls SetFrameBuf, creates no second display queue, no
 *   sync object and no plate.  Every title_frame call of this unit -- a program
 *   pair enable, the staging copy, begin, draw and end -- stays on the single
 *   pthread that really ran that one init; that thread is recorded once and is
 *   never rebound, so a present running on another pthread touches no GPU, drops
 *   its frame on the ordinary path with an honest quiescence claim, and retains
 *   every acquired owner.
 *
 *   The snapshot's vertex_xyuv is the original quad, in the original order
 *   TL, BL, TR, BR.  The backend emits the fixed triangle-list indices
 *   0,1,2, 0,2,3, so the adapter emits that quad reordered as [0,1,3,2].
 *   Only x, y, u, v were captured: clip z/w are fixed to 0.5/1.0 and the
 *   per-vertex colour to opaque white (the YUV draw uses OPAQUE blend, so no
 *   invented alpha or UI is drawn).  The guest positions are +Y up; this
 *   project's device-verified GXM window transform maps clip +y to the panel's
 *   bottom row (see gxm_scene v41), so the adapter negates y explicitly to keep
 *   the panel handedness.  The x/y are used as final clip-space coordinates,
 *   which is the only space title_frame accepts and is a scoped assumption, not
 *   a visual acceptance claim.
 *
 * FAILURE AND OWNERSHIP
 *   Originals always run, even when this adapter refuses.  A refusal before any
 *   GPU submission only drops the pending frame and can be retried by the next
 *   present.  After a title_frame begin/draw/end failure this adapter stops
 *   presenting for the rest of the process and keeps the staging block,
 *   descriptors and title_frame owner unchanged (no free, no unmap, no second
 *   attempt); process-lifetime retention is the documented outcome.  A failed
 *   capture install rolls back this unit's own present hook; the staging block,
 *   the title_frame owner and a capture install that failed after its own
 *   partial work are retained, never freed.  Install is one-shot: a second call
 *   is refused because csc is a process-lifetime policy.
 *
 * PREREQUISITES EXPOSED, NOT WORKED AROUND
 *   - the guest image must already be mapped R|X (the 0xdc05cc BL preimage is
 *     read), the original nvn present HLE must be the live null backend, and no
 *     other consumer may own the capture sink or the one native_gxm borrow;
 *   - the display must be handed to the title_frame backend once (this adapter
 *     claims it on the first presented frame), and no other scanout writer may
 *     run afterwards;
 *   - the title_frame YUV draw must accept the generated vertex program's
 *     attributes; a backend refusal is reported with its real status/native rc
 *     and stops presentation.  This adapter does not patch the backend.
 *
 *   This source is not compiled or run by its author.  It makes no claim that
 *   every original branch is covered, that the capture always has a frame, or
 *   that the result is visually accepted.
 */
#ifndef MHGU_VITA_TITLE_MOVIE_PRESENT_H
#define MHGU_VITA_TITLE_MOVIE_PRESENT_H

#include <stdbool.h>

/* One-shot install.  csc is the caller's real 3x4 YUV-to-RGB policy (finite,
 * row-major, uploaded unchanged).  Returns true only after the anchor
 * preflight, the title_frame init, this unit's present hook and the capture
 * sink install all succeeded.  On false nothing of this unit stays hooked and
 * every owner it acquired is retained for process exit.  A second call is
 * refused (the policy is process-lifetime). */
bool title_movie_present_install(const float csc[3][4]);

/* True only after title_movie_present_install returned true. */
bool title_movie_present_installed(void);

/* Frame prepare owner for the GUI issue sink (see
 * title_gui_present_set_frame_prepare) and, in a real boot, the early graphics
 * seam: hle/vi.c calls exactly this public helper from the nv::InitializeGraphics
 * HLE, which the guest reaches on its main thread inside its first ctor, before
 * it creates and starts the render worker.  It is therefore both the early init
 * call and the issue-time readiness guarantee: the worker's first GUI issue only
 * reads an already-ready backend instead of starting GXM on a non-GPU thread,
 * and no first GUI frame is lost to obtain that order.  This unit is still the
 * only frame owner and the only GXM starter, and nothing starts during the
 * native boot phase before the guest asks for its graphics driver.
 *
 * It performs the one lazy title_frame_init (never staging, never
 * title_frame_begin/end, never a scanout claim) under this unit's own lock.
 * True means the frame backend is ready to be used by the caller's frame; false
 * means it refused or a previous attempt already failed, with no retry (a failed
 * owner stays fail-closed).  The reason is in title_movie_present_last_error()
 * only for the install path; a lazy failure is logged with the real
 * title_frame status/native rc.  Calling it after a successful start is a no-op
 * that returns true on any pthread: it is a query, and it neither takes nor
 * moves the GPU-owner role, which only the thread that really ran the init
 * holds.  It must be called after a successful title_movie_present_install():
 * without a configured CSC policy no renderer may be started, and an
 * install-less caller is expected to check title_movie_present_installed()
 * first and say so with a bounded log. */
bool title_movie_present_prepare_frame(void);

/* Static install diagnostic: the reason of the last failed install, or
 * "no failure recorded".  Never NULL, never mutated after a successful
 * install; runtime refusals are logged with their real status/rc instead. */
const char *title_movie_present_last_error(void);

#endif /* MHGU_VITA_TITLE_MOVIE_PRESENT_H */
