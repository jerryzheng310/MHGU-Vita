/* title_gui_present -- frame-owner queue from the already-proven original GUI
 * Texture 2D consumption receipt to title_frame_draw_gui_2d.
 *
 * STATUS.  The reviewed consume hook and this unit's issue sink are installed
 * once by src/aot/runtime/boot.c right after title_movie_present_install, with
 * title_gui_capture_install(NULL, title_gui_present_issue_sink, NULL).  A
 * refused install is only logged as NOTREADY and the original boot continues;
 * nothing here presents by itself.  The single display writer stays
 * title_movie_present.c: this unit never calls title_frame_begin/end, never
 * touches SetFrameBuf/scanout, creates no second display writer, and makes no
 * "connected", "presented", "on screen" or device-acceptance claim.
 *
 * WHAT IT DOES.  Inside the synchronous TitleGuiIssue borrow it applies the
 * exact acceptance rules below to one original GUI quad, and on success
 * enqueues one draw request: four caller-decoded vertices, the original
 * Texture 2D uniforms copied verbatim, the proven blend, the proven primitive
 * and one lease on the already-associated rTexture low.  A later call,
 * between the caller's own title_frame_begin and title_frame_end, emits the
 * queue through title_frame_draw_gui_2d and returns how many draws were
 * really issued.  The only GXM calls this unit makes are
 * title_frame_draw_gui_2d and sceGxmTextureSetMinFilter/SetMagFilter/
 * SetMipFilter/SetUAddrMode/SetVAddrMode on the descriptor it already leases.
 *
 * SAMPLER AND PRIMITIVE.  The sampler value state is mapped with the reference
 * renderer's own semantics (references/MHGURecomp/runtime/nvn/vulkan/
 * textures.c:912-917 create_sampler): min filter word 0..5 and mag filter word
 * 0..1 are accepted, mag == 1 is LINEAR else NEAREST, min in {1,3,5} is LINEAR
 * else NEAREST, and the mip part is ENABLED only for min in {4,5}.  GXM has no
 * separate min/mip sub-filter (only a single mip enable bit), so the reference
 * mipmap mode collapses to SCE_GXM_TEXTURE_MIP_FILTER_ENABLED/DISABLED; this
 * mapping follows the reference Vulkan semantics, not a GXM equivalence proof.
 * The four original GUI sampler presets (wrap/linear = min 5 / mag 1, wrap/point
 * = min 2 / mag 0, wrap words 1 or 7; title-gui-original-sampler-presets-v2)
 * all pass this rule.  lod_bias == 0, max_aniso <= 1 and compare_mode == 0 stay
 * required; any other filter/wrap/aniso/bias word is refused.  The primitive is
 * a whitelist of the NVN quad topologies: issue->mode 5 (TRIANGLE_STRIP) ->
 * STRIP, 6 (TRIANGLE_FAN) -> FAN, 7 (QUADS, whose 4-vertex triangle set equals
 * the fan) -> FAN; every other mode is refused.  The actual runtime mode value
 * has not been confirmed by a device log, so these three are a whitelist, not
 * an inference.
 *
 * LEASE-DESCRIPTOR WRITE PREMISE.  The sampler writes below modify the
 * descriptor returned by title_texture_binding_acquire().  That is only legal
 * because the binding grants exactly one lease per texture entry per native
 * frame and this unit is called by a single frame-owner thread: at any moment
 * this unit holds at most one lease per entry, no other frame or thread can
 * see that descriptor, and every write happens immediately before the draw
 * that consumes it.  If that premise is broken (a second holder, a second
 * thread, a cross-frame lease) the descriptor must be treated as const and
 * this module must not be used.
 *
 * FRAME IDENTITY AND STALE QUEUES.  TitleGuiIssue.queue_begin is the original
 * frame's sorted-queue base.  The first issue of a frame records it.  If an
 * issue of ANOTHER queue_begin arrives while this frame's accepted draws were
 * never emitted (the original present was skipped, or the frame never reached
 * this unit), the whole undrawn frame is dropped first: every lease is
 * released exactly once with gpu_quiesced=true, because none of its draws was
 * ever submitted to the GPU, and then the new frame opens.  Once the queue of
 * a frame has been emitted, a different queue_begin is refused (the old leases
 * may still be named by submitted GPU work and are only released by the
 * caller's frame_done/drop); an issue with the same queue_begin after the
 * emission is refused as too late.  Within one frame queue_begin is therefore
 * constant.
 *
 * FRAME PREPARE OWNER.  The first issue of a frame runs a caller-supplied
 * prepare callback (title_gui_present_set_frame_prepare) BEFORE that issue's
 * first texture lease, because title_texture_binding_acquire() requires an
 * initialized GXM.  Without it a cold boot whose first frames carry no movie
 * would refuse every GUI issue (the movie present is the only other place that
 * started GXM, and it returns early while the GUI queue is empty), and the GUI
 * queue would stay empty forever.  A refused or missing callback refuses the
 * whole frame with its own counter and a rate-limited log: nothing is enqueued,
 * no lease is taken, and the frame never opens (honest fail-closed, no
 * fallback).  The callback runs on the issue/frame-owner thread and must not
 * begin or end a frame.
 *
 * FRAME / THREAD LIFECYCLE.  The caller must:
 *   1. title_frame_begin();
 *   2. let the original frame reach this unit's issue sink (same thread);
 *   3. if title_gui_present_pending(), call title_gui_present_draw_queued()
 *      on that same thread and use its return as the issued-draw count;
 *   4. title_frame_end();
 *   5. call title_gui_present_frame_done(gpu_quiesced) or
 *      title_gui_present_drop(gpu_quiesced) exactly once for that frame.
 * The first issue after step 5 opens the next frame.  draw_queued on a thread
 * other than the enqueue thread drops the whole frame (nothing is drawn) and
 * the queue is never carried into the next frame.  A queue overflow (more
 * than TITLE_GUI_PRESENT_MAX_DRAWS accepted draws) degrades the frame and
 * drops it entirely; a frame is never half-drawn.  When draw_queued stops on a
 * real title_frame_draw_gui_2d refusal the caller MUST NOT issue its own draw
 * into that frame (the scene is already closed); title_gui_present_draw_failed()
 * reports that case so the single frame writer can skip its movie draw and end
 * the frame with gpu_quiesced=false.
 *
 * REJECTION SEMANTICS.  Every refused quad is skipped on its own (the rest of
 * the frame may still be drawn) with a readable reason retained by
 * title_gui_present_last_error() and counted.  Four cases drop the whole
 * frame instead: a queue overflow, an issue from another thread, a
 * draw_queued call from another thread, and a title_frame_draw_gui_2d refusal
 * (title_frame has already closed that scene, so no further draw is issued).
 * Accepted-but-never-issued queue entries are discarded, never replayed.
 *
 * GLYPH ISSUES IN THE SAME QUEUE.  A second sink, title_gui_present_glyph_issue_sink,
 * accepts the glyph (TGPUParticle) candidates that title_glyph_capture resolved at the
 * original draw and appends them to THE SAME ordered queue as the 2D quads.  Arrival order is
 * the original consumption order, so a glyph run and the 2D quads around it are emitted in that
 * order by one title_gui_present_draw_queued(); there is no second queue, no second frame and no
 * re-sorting.  A glyph entry carries the vertex/index bytes it consumed (copied from guest while
 * the original scope was live), the three constant blocks verbatim, the blend/clip/sampler
 * verdicts of the draw's own fixed-function receipt, and a private 32-byte copy of the font
 * atlas descriptor it samples -- private, so that this unit never writes a descriptor owned by
 * title_font_atlas.  The 2D acceptance rules, the 2D overflow rule (more than
 * TITLE_GUI_PRESENT_MAX_DRAWS accepted 2D quads) and every 2D refusal counter are unchanged; the
 * glyph side has its own cap (TITLE_GUI_PRESENT_MAX_GLYPHS) and its own counters, and a refused
 * glyph is skipped on its own without touching the 2D entries of the frame.  Glyph rendering is
 * additionally gated on title_gui_present_set_glyph_enabled(true), which the single frame writer
 * calls once after title_frame_enable_glyph accepted the program pair; while it is false a glyph
 * entry is skipped at emit time with its own counter, which cannot close the scene or drop the
 * frame.  title_gui_present_pending() counts a pending glyph entry as a pending frame, so a
 * frame that carries only menu text still reaches the writer.
 *
 * STILL UNPROVEN.  No real device run (so the runtime primitive
 * mode and sampler values are not device-confirmed), no full-screen-only
 * scissor (any other scissor is refused, never widened), no
 * Polygon/Blend/Dev/3D or movie path coverage, and no handling of a frame
 * whose original present was skipped by [renderer+0x3baf9] != 0.  See
 * docs/formats/title-gui-frame-owner.md.
 */
#ifndef MHGU_VITA_TITLE_GUI_PRESENT_H
#define MHGU_VITA_TITLE_GUI_PRESENT_H

#include <stdbool.h>
#include <stdint.h>

#include "title_gui_capture.h"
#include "title_glyph_capture.h"

/* One original GUI frame's queue is bounded: more accepted 2D quads than this
 * degrade and drop the frame instead of drawing a partial frame. */
#define TITLE_GUI_PRESENT_MAX_DRAWS 64u
/* The same frame's glyph cap, counted separately so a text-heavy frame can never
 * degrade the 2D queue, and vice versa. */
#define TITLE_GUI_PRESENT_MAX_GLYPHS 64u

/* Future installer entry point.  `user` is the same pointer that would be
 * passed to title_gui_capture_install(); this unit owns one fixed queue, so
 * it is recorded only to keep the sink ABI and is not dereferenced.  The
 * issue pointer is borrowed for this call only and is never retained.
 * Must be called on the frame-owner thread, synchronously inside the
 * original consume scope; title_gui_capture_texture2d() is called here. */
void title_gui_present_issue_sink(void *user, const TitleGuiIssue *issue);

/* The glyph twin of the sink above: same frame, same thread rule, same queue, called by
 * title_glyph_capture on the original consumer thread with the issue borrowed for this call.
 * It never writes guest memory and never calls GXM; it copies what the draw consumed into this
 * frame's staging and appends one queue entry, or refuses with its own counter. */
void title_gui_present_glyph_issue_sink(const TitleGlyphIssue *issue);

/* Whether glyph entries may be emitted (the frame writer sets it true once
 * title_frame_enable_glyph accepted the program pair).  False is the boot state and the
 * fail-closed one: entries are still accepted and counted, but emitting skips them without
 * refusing the frame. */
void title_gui_present_set_glyph_enabled(bool enabled);
bool title_gui_present_glyph_enabled(void);

/* Total glyph runs this process accepted into a queue, and total glyph runs a real
 * title_frame_draw_glyph issued.  Diagnostic only; either argument may be NULL. */
void title_gui_present_glyph_stats(uint32_t *queued, uint32_t *issued);

/* Install the frame prepare owner called once at the opening of every GUI
 * frame, before that frame's first texture lease (NULL clears it).  The
 * callback must return true only when the native frame backend is ready for
 * the caller's own title_frame_begin(); a false return refuses the whole frame
 * with its own refusal code and a rate-limited log, and this unit never calls
 * the callback twice for one frame or retries it.  Installing NULL is legal
 * but then every frame is refused (fail-closed), because an unprepared frame
 * cannot lease a texture.  Set this before the first issue; the setter stores
 * one function pointer and calls nothing. */
void title_gui_present_set_frame_prepare(bool (*fn)(void));

/* True when the current frame holds at least one accepted-but-not-yet-issued
 * draw (never true for a degraded frame, and never true for a frame the prepare
 * owner refused, because such a frame never opens). */
bool title_gui_present_pending(void);

/* Requires an open frame and the caller's own title_frame_begin().  Emits the
 * queued draws through title_frame_draw_gui_2d on the enqueue thread and
 * returns the number of draws really issued (0 for an empty, degraded or
 * foreign-thread frame).  The queue is consumed; a second call returns 0. */
uint32_t title_gui_present_draw_queued(void);

/* True only when the last title_gui_present_draw_queued() stopped because
 * title_frame_draw_gui_2d itself refused a draw.  title_frame has then already
 * closed that scene, so the single frame writer must not issue a movie draw
 * into it and must end the frame with gpu_quiesced=false.  Reset when the next
 * frame opens. */
bool title_gui_present_draw_failed(void);

/* Release every lease of this frame exactly once, then call
 * title_texture_binding_collect(gpu_quiesced), then clear the queue.  Legal
 * with or without a preceding draw_queued. */
void title_gui_present_frame_done(bool gpu_quiesced);

/* Same release/collect path with no drawing at all (an aborted or refused
 * frame).  Never presents anything. */
void title_gui_present_drop(bool gpu_quiesced);

/* Readable reason of the most recent refusal; never NULL and never empty. */
const char *title_gui_present_last_error(void);

#endif /* MHGU_VITA_TITLE_GUI_PRESENT_H */
