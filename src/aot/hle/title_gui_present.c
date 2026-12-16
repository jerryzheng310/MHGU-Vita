/* title_gui_present -- queue the already-proven original GUI Texture 2D
 * consumption receipt and emit it as title_frame_draw_gui_2d calls.
 *
 * INSTALLED.  src/aot/runtime/boot.c registers this unit's issue sink via
 * title_gui_capture_install(NULL, title_gui_present_issue_sink, NULL).  It owns
 * no frame, no display writer, no scanout and no GXM context:
 * title_frame_begin/end, SetFrameBuf and the single present stay with the
 * caller (and with title_frame).  The only GXM entry points used here are
 * title_frame_draw_gui_2d and the five texture sampler setters listed below.
 *
 * ORIGINAL FRAME ORDER (static evidence, same 0xdbe66c invocation):
 * 0xdbe714 -> 0xdbe9c8 consumes the original sorted GUI queue first; then
 * 0xdbe7dc -> 0xdc0524 presents at 0xdc05cc -> 0xa6a30c; then the frame owner
 * 0xdc0874 tail-branches at 0xdc0bdc -> 0xa6a28c and only then acquires the
 * next window texture.  So within one original frame the GUI consumption
 * happens before the present, and the next acquire happens after both.  A
 * future installer calls title_gui_present_issue_sink from that 0xdbe9c8
 * scope (via title_gui_capture_install) and the caller ends its own
 * title_frame after the original present, before the next acquire.
 * Evidence: build/native-title-v243/evidence/title-gui-frame-order-parent-
 * verify-v1, title-runtime-begin-end-binding, title-frame-owner-original-v1.
 *
 * COLD START / FRAME PREPARE.  Rule 8 (the texture lease) requires an
 * initialized GXM, and this unit owns no GXM: the caller does.  So the first
 * issue of a frame first calls the frame prepare owner
 * (title_gui_present_set_frame_prepare; production registers
 * title_movie_present_prepare_frame) from tgp_open_frame(), before any lease,
 * and only opens the frame when it returns true.  Without that step a cold boot
 * deadlocks: the first GUI issue is refused at its lease, the GUI queue stays
 * empty, the caller's present returns early and GXM is therefore never started.
 * A refused or missing owner refuses the whole frame with
 * TGP_REFUSE_FRAME_PREPARE (own counter, rate-limited log, reason in
 * title_gui_present_last_error): the frame never opens, nothing is enqueued and
 * no lease is taken.  The per-frame prepared flag is cleared by
 * tgp_reset_frame(), so every new frame asks once; the owner itself is one-shot
 * and never retried.
 *
 * ACCEPTANCE (inside the synchronous issue borrow; every rule must hold):
 *  1. title_gui_capture_texture2d(issue, &tex) is true, and
 *     issue->state.valid && state.recording && !state.recording_failed.
 *  2. One live RT and acquired window. Accept a direct match or stage the
 *     GUI layer until its texture is sampled by the final screen strip.
 *  3. Viewport receipt: fixed.viewport_valid and x == 0 && y == 0 && w/h equal
 *     the full RT color width/height.
 *  4. Scissor receipt: fixed.scissor_valid and exactly the same full RT
 *     rectangle; that case passes a NULL clip.  Any other scissor is refused
 *     (never approximated, never widened to the panel).
 *  5. ColorState: logic_op == 3 and ALWAYS or the zero-cut case below.
 *     color_blend_enable bit 0 selects OPAQUE(0) / SRC_ALPHA(1).  Both need
 *     channel_mask_valid && (channel_mask & 0xf) == 0xf.  SRC_ALPHA also
 *     needs blend_valid && srcC 5, dstC 6, srcA 2, dstA 6, eqC/eqA 1,
 *     advanced 0. A display-only GUI layer may also have dstA ZERO.
 *  6. DepthStencil: depth_stencil_valid && ds[1] == 0 && ds[3] == 0 &&
 *     (ds[0] == 0 || (ds[0] == 1 && ds[2] == 0)).  Polygon: polygon_valid &&
 *     poly[0] == 0 && poly[2] == 2 && poly[3] == 0.  Raw bytes, no enum
 *     decode beyond that predicate.
 *  7. Sampler: source.sampler.valid; min filter word 0..5, mag filter word
 *     0..1 and wrap words only 1 (repeat), 0 or 7 (clamp-to-edge);
 *     lod_bias == 0, max_aniso <= 1, compare_mode == 0.  min/mag/mip are
 *     mapped with the reference renderer's own semantics
 *     (references/MHGURecomp/runtime/nvn/vulkan/textures.c:912-917): mag == 1
 *     is LINEAR else NEAREST, min in {1,3,5} is LINEAR else NEAREST, and the
 *     mip part is enabled only for min in {4,5}.  GXM has no separate
 *     min/mip sub-filter, so the reference's mipmap mode collapses to
 *     SCE_GXM_TEXTURE_MIP_FILTER_ENABLED/DISABLED.  The mapped values are
 *     written on the leased descriptor immediately before the draw.
 *  8. Texture: title_texture_binding_resolve_low(low) must find exactly one
 *     live associated rTexture; then mhgu_aot_read must still see
 *     [rtexture] == 0x19936dc, [rtexture+0xd0] == low and [low] == 0x19914a8;
 *     then title_texture_binding_acquire.  BUSY means this frame already holds
 *     that exact entry, so the stored lease/descriptor is reused and released
 *     once; any other non-OK status refuses the quad.
 *  9. Vertices: the four 24-byte source vertices, xyz = 3 little-endian
 *     floats, packed_color byte 0..3 (little endian) = R,G,B,A of the proven
 *     0x25 R8G8B8A8_UNORM layout divided by 255, uv = 2 floats; every float
 *     must be finite.  The primitive is taken from issue->mode and the three
 *     quad topologies of the NVN primitive enum are accepted: 5
 *     (TRIANGLE_STRIP) -> STRIP, 6 (TRIANGLE_FAN, the same 4-vertex fan as
 *     index {0,1,2,3}) -> FAN, 7 (QUADS, whose 4-vertex triangle set is
 *     exactly the same as FAN) -> FAN.  The original topology LUT at
 *     0xdbeab0..0xdbeb18 (indexed by binding record word0 bits 21..28 at
 *     0xdc0134/0xdc0138; 0xdbea14 gives r7 = 1) proves {0, 1, 3, 4, 5, 10,
 *     11, 12, 13, 7}; the actual runtime mode value has not been confirmed by
 *     a device log, so 5/6/7 are a whitelist (not an inference) and every
 *     other mode word is refused.  Evidence:
 *     build/native-title-v243/evidence/title-gui-original-draw-topology-v1.
 * 10. Thread/queue, two separate roles.
 *     PRODUCER (per frame): the enqueue thread is recorded when the frame
 *     opens and every later issue of that frame must arrive on that same
 *     thread, or the frame is degraded.  Two threads never append to one
 *     queue and a frame is never assembled across queues.
 *     EMITTER (process lifetime): the GPU emit thread is bound by the first
 *     eligible nonempty emit attempt -- the first draw_queued() on a
 *     non-degraded frame that has accepted draws to emit, never by a discarded
 *     or degraded one -- and every later emit must use that thread or the whole
 *     frame is refused with TGP_REFUSE_THREAD.  The binding records the attempt,
 *     not a success: a later sampler refusal or a skipped quad inside that same
 *     emit leaves the emitter bound.
 *     The emitter is deliberately NOT required to be the producer: in the
 *     original renderer-multi path the queue is produced by the render worker
 *     (consumer LR 0xdbd8dc) and emitted by the main scheduler thread at the
 *     original present, only after the worker's own completion event; that
 *     release/acquire is the original SDK's own synchronization, so no extra
 *     native lock is added for the handoff.  frame_done/drop/reset never
 *     rebind the emitter, so the GPU emit owner cannot drift.  At most
 *     TITLE_GUI_PRESENT_MAX_DRAWS accepted draws per frame; an overflow
 *     degrades the frame and drops every queued draw (no half frame).
 *
 * The uniforms are copied from `tex` verbatim (matrix, world, proj, inv_size,
 * uv_rect -> rect, scale, ambient, uv_mode).  No CPU-side transform, colour
 * multiply or Y flip is applied anywhere: the title_frame GXP flips once.
 *
 * LEASE-DESCRIPTOR WRITE PREMISE.  The five sampler setters mutate the
 * SceGxmTexture returned by title_texture_binding_acquire().  That descriptor
 * is writable here only because the binding allows one lease per entry per
 * native frame and this unit is its only holder on one bound GPU emit thread;
 * the unit therefore holds at most one lease per entry, nobody else can
 * observe that descriptor, and each write happens on that emit thread
 * immediately before the draw that samples it (the queue's CPU producer may
 * legitimately be another pthread: the sampler writes are on the emit side,
 * never on the producer side).  If a second holder, a second emit thread or a
 * cross-frame lease ever appears, the descriptor must be treated as const and
 * this unit must not be used.
 *
 * NOT COVERED: a real-device run, non-full-screen scissor,
 * glyph/font, Polygon/Blend/Dev/3D or movie paths, and a frame whose original
 * present was skipped by [renderer+0x3baf9] != 0 (0xdc0574..0xdc0584 in
 * 0xdc0524).  This unit publishes nothing itself, so such a frame is simply
 * never drawn here.  See docs/formats/title-gui-frame-owner.md.
 */
#include "title_gui_present.h"

#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <psp2/gxm.h>

#include "../../platform/vita/title_frame.h"
#include "../../platform/vita/title_player.h"
#include "../../platform/vita/title_texture_binding.h"

#include "aot_memory.h"
#include "rt.h"
#include "title_gui_capture.h"
#include "title_movie_capture.h"

/* Exact guest identities re-read immediately before the acquire. */
#ifndef MHGU_VERBOSE_PROBES
#define MHGU_VERBOSE_PROBES 0
#endif
#define TGP_RTEXTURE_VPTR 0x19936DCu
#define TGP_LOW_VPTR 0x19914A8u
#define TGP_LOW_OFFSET 0xD0u
#define TGP_GUEST_LIMIT 0x100000000ull

/* The proven quad topology words of the NVN primitive enum (the runtime mode
 * value is a whitelist, not an inference: no device log pins it yet). */
#define TGP_NVN_TRIANGLE_STRIP 5u
#define TGP_NVN_TRIANGLE_FAN 6u
#define TGP_NVN_QUADS 7u

/* Every refusal has its own readable reason and its own counter. */
typedef enum TgpRefusal {
    TGP_REFUSE_ISSUE = 0,   /* NULL issue / not the exact borrowed Texture 2D issue */
    TGP_REFUSE_STATE,       /* state.valid / recording / recording_failed */
    TGP_REFUSE_RT,          /* render-target + acquired-window receipt */
    TGP_REFUSE_VIEWPORT,    /* viewport is not the full RT */
    TGP_REFUSE_SCISSOR,     /* scissor is not the full RT (never widened) */
    TGP_REFUSE_COLOR,       /* ColorState logic op / alpha test / channel mask */
    TGP_REFUSE_BLEND,       /* SRC_ALPHA preset does not match the proven blend */
    TGP_REFUSE_DEPTH,       /* depth-stencil bytes outside the proven predicate */
    TGP_REFUSE_POLYGON,     /* polygon bytes outside the proven predicate */
    TGP_REFUSE_SAMPLER,     /* sampler value state outside the proven set */
    TGP_REFUSE_TEXTURE,     /* low/rTexture identity or the lease itself */
    TGP_REFUSE_VERTEX,      /* non-finite vertex float or bad uv mode */
    TGP_REFUSE_PRIMITIVE,   /* mode word is not a proven original topology */
    TGP_REFUSE_LEASE_TABLE, /* per-frame lease table exhausted */
    TGP_REFUSE_QUEUE_FULL,  /* above the draw limit: whole frame dropped */
    TGP_REFUSE_THREAD,      /* issue/draw_queued on a foreign thread */
    TGP_REFUSE_DEGRADED,    /* issue after the frame was already degraded */
    TGP_REFUSE_SAMPLER_SET, /* one of the real GXM sampler setters failed */
    TGP_REFUSE_DRAW,        /* title_frame_draw_gui_2d refused */
    TGP_REFUSE_RELEASE,     /* title_texture_binding_release refused */
    TGP_REFUSE_COLLECT,     /* title_texture_binding_collect refused */
    TGP_REFUSE_QUEUE_IDENTITY, /* a new queue_begin arrived for an emitted, not yet done frame */
    TGP_DROP_QUEUE_REPLACED,   /* whole undrawn frame dropped when queue_begin changed */
    TGP_REFUSE_FRAME_PREPARE,  /* frame prepare owner refused or is not installed: the whole frame never opens */
    /* Glyph (TGPUParticle) entries have their own reasons.  None of them changes a 2D verdict,
     * none of them degrades the frame, and only TGP_REFUSE_GLYPH_DRAW can make
     * title_gui_present_draw_failed() true, because only a real title_frame refusal closes a
     * scene. */
    TGP_REFUSE_GLYPH_STATE,    /* live recording state outside a clean recording */
    TGP_REFUSE_GLYPH_RT,       /* render-target + acquired-window receipt */
    TGP_REFUSE_GLYPH_CLIP,     /* viewport or scissor is not the full render target */
    TGP_REFUSE_GLYPH_COLOR,    /* ColorState logic op / alpha test / channel mask */
    TGP_REFUSE_GLYPH_BLEND,    /* blend record is not the proven preset */
    TGP_REFUSE_GLYPH_DEPTH,    /* depth-stencil or polygon bytes outside the proven predicate */
    TGP_REFUSE_GLYPH_TEXTURE,  /* the consumed atlas binding or its descriptor */
    TGP_REFUSE_GLYPH_SAMPLER,  /* sampler value state outside the proven set */
    TGP_REFUSE_GLYPH_GUEST,    /* a copy of the bytes this draw consumed failed */
    TGP_REFUSE_GLYPH_GEOMETRY, /* index run is not 0xffff-separated quads, or a vertex is off-span */
    TGP_REFUSE_GLYPH_STAGING,  /* this frame's glyph staging is exhausted */
    TGP_REFUSE_GLYPH_LIMIT,    /* more than TITLE_GUI_PRESENT_MAX_GLYPHS glyph entries */
    TGP_SKIP_GLYPH_DISABLED,   /* emitted while the glyph program pair is not enabled */
    TGP_REFUSE_GLYPH_DRAW,     /* title_frame_draw_glyph refused */
    TGP_REFUSE_COUNT
} TgpRefusal;

/* One queue entry is either an accepted 2D quad or an accepted glyph run.  The queue itself is
 * single and ordered by arrival, which is the original consumption order. */
typedef enum TgpKind {
    TGP_KIND_GUI_2D = 0,
    TGP_KIND_GLYPH = 1
} TgpKind;

#define TGP_GLYPH_INDEX_SEPARATOR 0xFFFFu

#define TGP_LEASE_NONE 0xFFFFFFFFu

/* The three glyph constant blocks of one accepted draw, verbatim, in the byte order the vertex
 * default uniform buffer takes them in (particle at 0, view/projection at 48) plus the fragment
 * block. */
typedef struct TgpGlyphCb {
    unsigned char particle[TITLE_FRAME_GLYPH_PARTICLE_BYTES];
    unsigned char view_proj[TITLE_FRAME_GLYPH_VIEW_PROJ_BYTES];
    unsigned char hdr[TITLE_FRAME_GLYPH_HDR_BYTES];
} TgpGlyphCb;

typedef struct TgpDraw {
    /* TGP_KIND_GUI_2D uses vertices/uniforms/texture; TGP_KIND_GLYPH uses the glyph block and
     * its own private texture copy.  The two never overlap in one entry. */
    uint32_t kind;
    TitleFrameGui2DVertex vertices[4];
    uint32_t strip_quads, strip_offset;
    bool atlas;
    TitleFrameGui2DUniforms uniforms;
    TitleFrameBlend blend;
    TitleFrameGui2DPrimitive primitive;
    /* Borrowed for the whole frame: the exact descriptor of one live lease.
     * Writable only under the lease-descriptor premise documented above. */
    SceGxmTexture *texture;
    SceGxmTextureFilter min_filter;
    SceGxmTextureFilter mag_filter;
    SceGxmTextureMipFilter mip_filter;
    SceGxmTextureAddrMode u_addr;
    SceGxmTextureAddrMode v_addr;
    /* Glyph run.  The vertex and index bytes live in this frame's glyph staging; the three
     * constant blocks live in glyph_cbs; `glyph_texture` is a private copy of the font atlas
     * descriptor, so this unit never writes a descriptor title_font_atlas owns. */
    uint32_t glyph_vertex_off;
    uint32_t glyph_vertex_count;
    uint32_t glyph_index_off;
    uint32_t glyph_index_count;
    uint32_t glyph_base_vertex;
    TgpGlyphCb glyph_cbs;
    SceGxmTexture glyph_texture;
} TgpDraw;

typedef struct TgpLease {
    bool live;
    uint32_t rtexture;
    uint32_t low;
    TitleTextureLease lease;
    const SceGxmTexture *texture;
} TgpLease;

/* The 2D cap and the glyph cap are counted apart, so a text-heavy frame can never degrade the
 * 2D queue and a quad-heavy frame can never drop the glyph runs. */
#define TGP_GLYPH_VERTEX_BYTES \
    (TITLE_FRAME_GLYPH_MAX_VERTICES * TITLE_FRAME_GLYPH_VERTEX_STRIDE)
/* Index bytes per frame, apart from the vertex bytes: 16 KiB is 8192 u16 indices, far above any
 * menu frame's text and the honest bound this unit states.  Beyond it a glyph draw is refused with
 * TGP_REFUSE_GLYPH_STAGING, never split. */
#define TGP_GLYPH_INDEX_SLOTS 8192u

/* One original dialog contains separate strips of 90, 14, 14 and
 * 172 quads. Preserve the per-command validation limit but account for
 * all strips in the frame, reserving room for ordinary GUI draws. */
#define TGP_FRAME_STRIP_QUADS (TITLE_FRAME_MAX_DRAWS - TITLE_GUI_PRESENT_MAX_DRAWS)
_Static_assert(TITLE_FRAME_MAX_DRAWS >= TITLE_GUI_PRESENT_MAX_DRAWS +
               TITLE_GUI_STRIP_MAX_QUADS, "GUI strip capacity");
static TitleFrameGui2DVertex g_strip_vertices[4u * TGP_FRAME_STRIP_QUADS];
static uint32_t g_strip_used;
static TgpDraw g_draws[TITLE_GUI_PRESENT_MAX_DRAWS + TITLE_GUI_PRESENT_MAX_GLYPHS];
static TgpLease g_leases[TITLE_GUI_PRESENT_MAX_DRAWS];
/* This frame's glyph staging.  The bytes are copied out of guest memory while the original
 * consumer scope is still live, exactly like the 2D path's four vertices, and stay here until the
 * queue is emitted.  Exhausting them refuses single draws, never the frame. */
static unsigned char g_glyph_vertices[TGP_GLYPH_VERTEX_BYTES];
static unsigned short g_glyph_indices[TGP_GLYPH_INDEX_SLOTS];
static uint32_t g_glyph_vertex_used;
static uint32_t g_glyph_index_used;
/* Expanded glyph vertices this frame already holds (six per quad, the shape title_frame_draw_glyph
 * expands into).  Checked before the entry is queued, so a text run longer than the frame layer's
 * TITLE_FRAME_GLYPH_MAX_VERTICES budget is a counted skip here rather than a real title_frame
 * refusal, which would close the scene and stop presentation. */
static uint32_t g_glyph_expanded;
static bool g_glyph_enabled;
static uint32_t g_glyph_queued;
static uint32_t g_glyph_issued;
static uint32_t g_2d_count;
static uint32_t g_draw_count;
static uint32_t g_lease_count;
static bool g_frame_open;
static bool g_frame_degraded;
static bool g_frame_issued;
static bool g_frame_draw_refused;
static bool g_thread_recorded;
static pthread_t g_frame_thread;
/* Process GPU emitter (rule 10).  Bound by the first eligible nonempty emit
 * attempt -- a draw_queued() on a non-degraded frame that has accepted draws --
 * and never rebound afterwards: frame_done/drop/reset leave it alone, so
 * the emit owner cannot drift.  g_frame_thread above is the other, per-frame
 * role: the CPU producer of this frame's queue.  The original renderer-multi
 * path produces that queue on the render worker and emits it on the main
 * scheduler thread, so the two roles are checked independently.
 * No lock guards them: the producer->emitter handoff is the original SDK
 * completion event of the renderer itself (renderer[0x1e]/[0x1f] and the
 * +0x1e0 wait in f_dbe66c), which is a real release/acquire pair. */
static bool g_emit_recorded;
static pthread_t g_emit_thread;
/* Original single-frame identity: the sorted queue base of the frame whose
 * issues are being collected.  A new value means another original frame. */
static uint32_t g_frame_queue_begin;
static bool g_frame_queue_known;
/* Frame prepare owner (title_movie_present_prepare_frame in production) and the
 * per-frame record that it accepted this frame.  Cleared with the frame by
 * tgp_reset_frame(), so the next frame asks again; the owner itself is
 * one-shot on its side and never retries. */
static bool (*g_frame_prepare)(void);
static bool g_frame_prepared;

static uint32_t g_refused[TGP_REFUSE_COUNT];
static uint32_t g_queued_total;
static uint32_t g_issued_total;
static uint32_t g_dropped_draws;
static uint32_t g_log_count;
static char g_last_error[224] = "title_gui_present: no failure recorded";

/* Round-3 bounded refusal dumps.  Observation only: every value below is already counted or
 * already stored by the acceptance path, nothing here feeds a predicate, and no lock is added. */
static uint32_t g_dump_count;
static uint32_t g_detail_issue_seen;
static uint32_t g_detail_rt_seen;
static uint32_t g_detail_vp_seen;
static uint32_t g_detail_sc_seen;
static uint32_t g_detail_color_seen;
static uint32_t g_detail_issue_x_seen;  /* Round-5: bound for tgp_dump_issue_extra */
static uint32_t g_detail_issue_c_seen;  /* Round-6: bound for tgp_dump_issue_id */

/* One readable name per refusal code, in TgpRefusal order.  Designated initializers keep the
 * table locked to the enum; the dump still guards a NULL so a future code cannot print UB. */
static const char *const tgp_refusal_names[TGP_REFUSE_COUNT] = {
    [TGP_REFUSE_ISSUE] = "ISSUE",           [TGP_REFUSE_STATE] = "STATE",
    [TGP_REFUSE_RT] = "RT",                 [TGP_REFUSE_VIEWPORT] = "VIEWPORT",
    [TGP_REFUSE_SCISSOR] = "SCISSOR",       [TGP_REFUSE_COLOR] = "COLOR",
    [TGP_REFUSE_BLEND] = "BLEND",           [TGP_REFUSE_DEPTH] = "DEPTH",
    [TGP_REFUSE_POLYGON] = "POLYGON",       [TGP_REFUSE_SAMPLER] = "SAMPLER",
    [TGP_REFUSE_TEXTURE] = "TEXTURE",       [TGP_REFUSE_VERTEX] = "VERTEX",
    [TGP_REFUSE_PRIMITIVE] = "PRIMITIVE",   [TGP_REFUSE_LEASE_TABLE] = "LEASE_TABLE",
    [TGP_REFUSE_QUEUE_FULL] = "QUEUE_FULL", [TGP_REFUSE_THREAD] = "THREAD",
    [TGP_REFUSE_DEGRADED] = "DEGRADED",     [TGP_REFUSE_SAMPLER_SET] = "SAMPLER_SET",
    [TGP_REFUSE_DRAW] = "DRAW",             [TGP_REFUSE_RELEASE] = "RELEASE",
    [TGP_REFUSE_COLLECT] = "COLLECT",       [TGP_REFUSE_QUEUE_IDENTITY] = "QUEUE_IDENTITY",
    [TGP_DROP_QUEUE_REPLACED] = "DROP_QUEUE_REPLACED",
    [TGP_REFUSE_FRAME_PREPARE] = "FRAME_PREPARE",
    [TGP_REFUSE_GLYPH_STATE] = "GLYPH_STATE",     [TGP_REFUSE_GLYPH_RT] = "GLYPH_RT",
    [TGP_REFUSE_GLYPH_CLIP] = "GLYPH_CLIP",       [TGP_REFUSE_GLYPH_COLOR] = "GLYPH_COLOR",
    [TGP_REFUSE_GLYPH_BLEND] = "GLYPH_BLEND",     [TGP_REFUSE_GLYPH_DEPTH] = "GLYPH_DEPTH",
    [TGP_REFUSE_GLYPH_TEXTURE] = "GLYPH_TEXTURE", [TGP_REFUSE_GLYPH_SAMPLER] = "GLYPH_SAMPLER",
    [TGP_REFUSE_GLYPH_GUEST] = "GLYPH_GUEST",     [TGP_REFUSE_GLYPH_GEOMETRY] = "GLYPH_GEOMETRY",
    [TGP_REFUSE_GLYPH_STAGING] = "GLYPH_STAGING", [TGP_REFUSE_GLYPH_LIMIT] = "GLYPH_LIMIT",
    [TGP_SKIP_GLYPH_DISABLED] = "SKIP_GLYPH_DISABLED",
    [TGP_REFUSE_GLYPH_DRAW] = "GLYPH_DRAW",
};

static void tgp_release_all(bool gpu_quiesced);
static void tgp_reset_frame(void);
static bool tgp_frame_track(uint32_t queue_begin);

/* New diagnostics are rate-limited: the first four and every 64th event, so a
 * game that keeps replaying the same bad frame cannot flood the log. */
static void tgp_log(const char *what) {
    g_log_count++;
    if (g_log_count <= 4u || (g_log_count & 63u) == 0u)
        LOG("[title_gui_present] %s\n", what);
}

static void tgp_note(TgpRefusal code, const char *what) {
    uint32_t n = ++g_refused[code];

    (void)snprintf(g_last_error, sizeof g_last_error,
                   "title_gui_present: %s [code %u, this code %u, queued %u, accepted %u, issued %u, dropped %u]",
                   what, (unsigned)code, (unsigned)n, (unsigned)g_draw_count,
                   (unsigned)g_queued_total, (unsigned)g_issued_total, (unsigned)g_dropped_draws);
    if (n <= 3u) LOG("[title_gui_present] %s\n", g_last_error);
}

static void tgp_note_value(TgpRefusal code, const char *what, long value) {
    uint32_t n = ++g_refused[code];

    (void)snprintf(g_last_error, sizeof g_last_error,
                   "title_gui_present: %s (value %ld) [code %u, this code %u, queued %u, accepted %u, issued %u]",
                   what, value, (unsigned)code, (unsigned)n, (unsigned)g_draw_count,
                   (unsigned)g_queued_total, (unsigned)g_issued_total);
    if (n <= 3u) LOG("[title_gui_present] %s\n", g_last_error);
}

static void tgp_degrade(TgpRefusal code, const char *what) {
    tgp_note(code, what);
    g_dropped_draws += g_draw_count;
    g_frame_degraded = true;
    g_draw_count = 0u;
    /* pending() already excludes degraded frames. Keep the actual issue
     * state so a discarded CPU queue can retire at the original present. */
    /* g_draw_count bounds access to the initialized prefix. */
}

/* Round-3 bounded full-distribution dump: frame counters, every refusal code that fired, the
 * zero-code tail, the retained last error, then the gate-1 capture and movie detour counters.
 * Bounded (~14 lines worst case) and frame-loss triggered only.  Observation only: every value
 * printed here was already counted or stored by the acceptance path; nothing feeds a predicate. */
static void tgp_dump_refusals(const char *why) {
    uint32_t i, nonzero = 0u, total = 0u;
    char zeros[512];
    size_t off = 0u;

    LOG("[title_gui_present] DUMP #%u why=%s: queued %u draw_count %u issued %u dropped %u "
        "open %u prepared %u degraded %u emitted %u leases %u 2d %u glyph_q %u glyph_i %u\n",
        (unsigned)g_dump_count, why, (unsigned)g_queued_total, (unsigned)g_draw_count,
        (unsigned)g_issued_total, (unsigned)g_dropped_draws, (unsigned)g_frame_open,
        (unsigned)g_frame_prepared, (unsigned)g_frame_degraded, (unsigned)g_frame_issued,
        (unsigned)g_lease_count, (unsigned)g_2d_count, (unsigned)g_glyph_queued,
        (unsigned)g_glyph_issued);
    for (i = 0u; i < (uint32_t)TGP_REFUSE_COUNT; i++) {
        total += g_refused[i];
        if (g_refused[i] != 0u) {
            nonzero++;
            LOG("[title_gui_present] DUMP refuse %s=%u\n",
                tgp_refusal_names[i] != NULL ? tgp_refusal_names[i] : "(unnamed)",
                (unsigned)g_refused[i]);
        }
    }
    for (i = 0u; i < (uint32_t)TGP_REFUSE_COUNT && off + 24u < sizeof zeros; i++) {
        if (g_refused[i] == 0u && tgp_refusal_names[i] != NULL) {
            int w = snprintf(zeros + off, sizeof zeros - off, "%s ", tgp_refusal_names[i]);
            if (w > 0) off += (size_t)w;
        }
    }
    zeros[off < sizeof zeros ? off : sizeof zeros - 1u] = '\0';
    if (off != 0u) LOG("[title_gui_present] DUMP zero codes: %s\n", zeros);
    LOG("[title_gui_present] DUMP total=%u nonzero=%u of %u; last_error: %s\n",
        (unsigned)total, (unsigned)nonzero, (unsigned)TGP_REFUSE_COUNT,
        title_gui_present_last_error());
    title_gui_capture_dump_refusals();
    title_movie_capture_dump_stats();
}

/* Frame-loss trigger: the first loss ALWAYS dumps, every 64th repeats.  The app is killed by a
 * timeout rather than exiting cleanly, so a periodic/exit-only dump would never be reached. */
static void tgp_dump_trigger(const char *why) {
    g_dump_count++;
    if (g_dump_count == 1u || (g_dump_count & 63u) == 0u)
        tgp_dump_refusals(why);
}

/* First-8 (+ every 64th) echo of the STORED receipt values at one refusal site.  Pure
 * observation: every field comes from issue->state, the copy of the live cmd state nvn.c took
 * under g_lock at the 0xdc0150 draw.  This never re-reads guest memory and never changes a
 * verdict.  `seen` is the per-site counter. */
static void tgp_dump_receipt(const TitleGuiIssue *issue, uint32_t *seen, const char *tag) {
    if (!MHGU_VERBOSE_PROBES) return;
    const TitleGuiLiveState *st = &issue->state;
    const TitleGuiFixedState *fx = &st->fixed;
    const TitleGuiRenderTarget *rt = &st->rt;

    (*seen)++;
    if (*seen > 8u && (*seen & 63u) != 0u) return;
    LOG("[title_gui_present] %s detail #%u: state(valid %u rec %u failed %u) rt(valid %u n %u "
        "direct %u color(valid %u %ux%u)) window(valid %u token %llu match %u)\n",
        tag, (unsigned)*seen, (unsigned)st->valid, (unsigned)st->recording,
        (unsigned)st->recording_failed, (unsigned)rt->valid, (unsigned)rt->n,
        (unsigned)rt->direct_texture_match, (unsigned)rt->color.valid,
        (unsigned)rt->color.width, (unsigned)rt->color.height, (unsigned)st->window.valid,
        (unsigned long long)st->window.acquire_token, (unsigned)st->window.rt_binding_match);
    LOG("[title_gui_present] %s detail fixed: vp(valid %u %d,%d,%d,%d) sc(valid %u %d,%d,%d,%d) "
        "colorblob(valid %u byte0_en %u byte1_logic %u byte2_alpha %u) mask(valid %u %08x)\n",
        tag, (unsigned)fx->viewport_valid, (int)fx->viewport_x, (int)fx->viewport_y,
        (int)fx->viewport_w, (int)fx->viewport_h, (unsigned)fx->scissor_valid,
        (int)fx->scissor_x, (int)fx->scissor_y, (int)fx->scissor_w, (int)fx->scissor_h,
        (unsigned)fx->color_valid, (unsigned)fx->color_blend_enable,
        (unsigned)fx->color_logic_op, (unsigned)fx->color_alpha_test,
        (unsigned)fx->channel_mask_valid, (unsigned)fx->channel_mask);
}

/* Round-5 bounded full-issue echo at the TGP_REFUSE_ISSUE site (first 8 + every 64th, own
 * counter).  Every field is a stored value of the exact borrowed issue: the observe-side
 * arguments plus issue->state, the copy nvn.c took under g_lock at the 0xdc0150 draw.  This
 * never re-reads guest memory, never re-derives anything and never changes a verdict.  It
 * answers what the refused draws' real IA layout, stream strides, stream-0 VB geometry chain,
 * sampler receipt and queue interval were -- fields tgp_dump_receipt does not echo. */
static void tgp_dump_issue_extra(const TitleGuiIssue *issue, uint32_t *seen, const char *tag) {
    if (!MHGU_VERBOSE_PROBES) return;
    const TitleGuiLiveState *st = &issue->state;
    const TitleGuiSamplerReceipt *sp = &st->sampler;
    const TitleGuiSamplerState *ss = &sp->state;

    (*seen)++;
    if (*seen > 8u && (*seen & 63u) != 0u) return;
    LOG("[title_gui_present] %s issue-extra #%u: renderer %08x cmd_buffer %08x command %08x "
        "mode %u first %u count %u serial %u queue_begin %08x queue_end %08x sequence %u\n",
        tag, (unsigned)*seen, (unsigned)issue->renderer, (unsigned)issue->cmd_buffer,
        (unsigned)issue->command, (unsigned)issue->mode, (unsigned)issue->first,
        (unsigned)issue->count, (unsigned)issue->serial_low, (unsigned)issue->queue_begin,
        (unsigned)issue->queue_end, (unsigned)issue->sequence);
    LOG("[title_gui_present] %s issue-extra #%u words w0 %08x w1 %08x w2 %08x w3 %08x "
        "w4 %08x w5 %08x w6 %08x\n",
        tag, (unsigned)*seen, (unsigned)issue->command_words[0], (unsigned)issue->command_words[1],
        (unsigned)issue->command_words[2], (unsigned)issue->command_words[3],
        (unsigned)issue->command_words[4], (unsigned)issue->command_words[5],
        (unsigned)issue->command_words[6]);
    LOG("[title_gui_present] %s issue-extra #%u IA: program %08x attrib_count %u "
        "stream_count %u stride0 %u stride1 %u stride2 %u stride3 %u "
        "divisor0 %u divisor1 %u divisor2 %u divisor3 %u\n",
        tag, (unsigned)*seen, (unsigned)st->program, (unsigned)st->attrib_count,
        (unsigned)st->stream_count, (unsigned)st->stream_stride[0], (unsigned)st->stream_stride[1],
        (unsigned)st->stream_stride[2], (unsigned)st->stream_stride[3],
        (unsigned)st->stream_divisor[0], (unsigned)st->stream_divisor[1],
        (unsigned)st->stream_divisor[2], (unsigned)st->stream_divisor[3]);
    LOG("[title_gui_present] %s issue-extra #%u attrib_words %08x %08x %08x %08x %08x %08x "
        "%08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
        tag, (unsigned)*seen, (unsigned)st->attrib_words[0], (unsigned)st->attrib_words[1],
        (unsigned)st->attrib_words[2], (unsigned)st->attrib_words[3],
        (unsigned)st->attrib_words[4], (unsigned)st->attrib_words[5],
        (unsigned)st->attrib_words[6], (unsigned)st->attrib_words[7],
        (unsigned)st->attrib_words[8], (unsigned)st->attrib_words[9],
        (unsigned)st->attrib_words[10], (unsigned)st->attrib_words[11],
        (unsigned)st->attrib_words[12], (unsigned)st->attrib_words[13],
        (unsigned)st->attrib_words[14], (unsigned)st->attrib_words[15]);
    LOG("[title_gui_present] %s issue-extra #%u VB: geometry %08x record %08x source %08x "
        "base %llu size %llu resolved %u %u %u %u addr0 %llu addr1 %llu addr2 %llu addr3 %llu "
        "size0 %llu size1 %llu size2 %llu size3 %llu\n",
        tag, (unsigned)*seen, (unsigned)st->vb_geometry, (unsigned)st->vb_record,
        (unsigned)st->vb_source, (unsigned long long)st->vb_base,
        (unsigned long long)st->vb_source_size, (unsigned)st->vb_resolved[0],
        (unsigned)st->vb_resolved[1], (unsigned)st->vb_resolved[2], (unsigned)st->vb_resolved[3],
        (unsigned long long)st->vb_address[0], (unsigned long long)st->vb_address[1],
        (unsigned long long)st->vb_address[2], (unsigned long long)st->vb_address[3],
        (unsigned long long)st->vb_size[0], (unsigned long long)st->vb_size[1],
        (unsigned long long)st->vb_size[2], (unsigned long long)st->vb_size[3]);
    /* texid is the documented low-20-bit textureID of combined_handle (capture.h:236-244), not a
     * new read.  The float lod/border fields of the sampler state blob are deliberately not
     * echoed; only the cheap u32 identity/wrap fields are. */
    LOG("[title_gui_present] %s issue-extra #%u sampler(valid %u pool %08x gen %llu id %u "
        "guest %08x combined %llu texid %08x) state(min %u mag %u wrap %u %u %u cmp %u fn %u "
        "red %u) modes(origin %u set %u depth %u set %u)\n",
        tag, (unsigned)*seen, (unsigned)sp->valid, (unsigned)sp->pool_guest,
        (unsigned long long)sp->pool_generation, (unsigned)sp->sampler_id,
        (unsigned)sp->sampler_guest, (unsigned long long)sp->combined_handle,
        (unsigned)(sp->combined_handle & 0xFFFFFull),
        (unsigned)ss->min_filter, (unsigned)ss->mag_filter, (unsigned)ss->wrap[0],
        (unsigned)ss->wrap[1], (unsigned)ss->wrap[2], (unsigned)ss->compare_mode,
        (unsigned)ss->compare_func, (unsigned)ss->reduction,
        (unsigned)st->window_origin_mode, (unsigned)st->window_origin_mode_set,
        (unsigned)st->depth_mode, (unsigned)st->depth_mode_set);
}

/* Round-6 bounded compact issue echo (first 64 + every 64th, own counter; ~76 lines per run at
 * the observed 769 refusals).  One line per refused issue carrying only the values that
 * distinguish "video frame upload" from "static UI": sampler texid/combined handle, stream-0 VB
 * address/size/base/source-size, the IA word and stride, the program pointer, and the RT color
 * identity (first_color is colors[0] when n > 0 and the array was read).  Every field is a stored
 * issue value; nothing is re-read from guest memory and no verdict changes. */
static void tgp_dump_issue_id(const TitleGuiIssue *issue, uint32_t *seen, const char *tag) {
    if (!MHGU_VERBOSE_PROBES) return;
    const TitleGuiLiveState *st = &issue->state;
    const TitleGuiRenderTarget *rt = &st->rt;

    (*seen)++;
    if (*seen > 64u && (*seen & 63u) != 0u) return;
    LOG("[title_gui_present] %s issue-id #%u: seq %u first %u count %u q_begin %08x "
        "smp(v %u texid %08x sid %u comb %llu) "
        "vb0(addr %llu size %llu base %llu srcsz %llu) "
        "ia(prog %08x aw0 %08x stride0 %u) "
        "rt(n %u fc %08x %ux%u dtm %u)\n",
        tag, (unsigned)*seen, (unsigned)issue->sequence, (unsigned)issue->first,
        (unsigned)issue->count, (unsigned)issue->queue_begin,
        (unsigned)st->sampler.valid, (unsigned)(st->sampler.combined_handle & 0xFFFFFull),
        (unsigned)st->sampler.sampler_id, (unsigned long long)st->sampler.combined_handle,
        (unsigned long long)st->vb_address[0], (unsigned long long)st->vb_size[0],
        (unsigned long long)st->vb_base, (unsigned long long)st->vb_source_size,
        (unsigned)st->program, (unsigned)st->attrib_words[0], (unsigned)st->stream_stride[0],
        (unsigned)rt->n, (unsigned)rt->first_color, (unsigned)rt->color.width,
        (unsigned)rt->color.height, (unsigned)rt->direct_texture_match);
}

static uint32_t tgp_find_lease(uint32_t rtexture, uint32_t low) {
    uint32_t i;

    for (i = 0u; i < TITLE_GUI_PRESENT_MAX_DRAWS; i++) {
        if (g_leases[i].live && g_leases[i].rtexture == rtexture && g_leases[i].low == low)
            return i;
    }
    return TGP_LEASE_NONE;
}

static bool tgp_map_min_filter(uint32_t value, SceGxmTextureFilter *out,
                               SceGxmTextureMipFilter *mip) {
    /* Same semantics as the reference renderer's create_sampler
     * (references/MHGURecomp/runtime/nvn/vulkan/textures.c:912-917):
     * minFilter is LINEAR only for 1/3/5, mipmapMode only for 4/5.  GXM has
     * no separate min/mip sub-filter (it only enables/disables mip
     * filtering), so the mip part collapses to ENABLED/DISABLED. */
    switch (value) {
    case 0u:
    case 2u:
    case 4u:
        *out = SCE_GXM_TEXTURE_FILTER_POINT;
        break;
    case 1u:
    case 3u:
    case 5u:
        *out = SCE_GXM_TEXTURE_FILTER_LINEAR;
        break;
    default:
        return false;
    }
    *mip = (value == 4u || value == 5u) ? SCE_GXM_TEXTURE_MIP_FILTER_ENABLED
                                        : SCE_GXM_TEXTURE_MIP_FILTER_DISABLED;
    return true;
}

static bool tgp_map_mag_filter(uint32_t value, SceGxmTextureFilter *out) {
    /* magFilter = (mag == 1 ? LINEAR : NEAREST) in the same reference.  Only
     * 0 and 1 are proven mag words, so anything else is refused. */
    if (value == 1u) {
        *out = SCE_GXM_TEXTURE_FILTER_LINEAR;
        return true;
    }
    if (value == 0u) {
        *out = SCE_GXM_TEXTURE_FILTER_POINT;
        return true;
    }
    return false;
}

static bool tgp_map_wrap(uint32_t value, SceGxmTextureAddrMode *out) {
    /* 1 = REPEAT, 0 or 7 = CLAMP_TO_EDGE in the proven GUI sampler set. */
    if (value == 1u) {
        *out = SCE_GXM_TEXTURE_ADDR_REPEAT;
        return true;
    }
    if (value == 0u || value == 7u) {
        *out = SCE_GXM_TEXTURE_ADDR_CLAMP;
        return true;
    }
    return false;
}

static bool tgp_map_uv_mode(uint32_t uv_mode, TitleFrameGui2DUvMode *out) {
    switch (uv_mode) {
    case TITLE_GUI_UV_BASIC: *out = TITLE_FRAME_GUI_UV_BASIC; return true;
    case TITLE_GUI_UV_WRAP: *out = TITLE_FRAME_GUI_UV_WRAP; return true;
    case TITLE_GUI_UV_CLAMP: *out = TITLE_FRAME_GUI_UV_CLAMP; return true;
    default: return false;
    }
}

/* Original GUI goes to the full-size intermediate before the final screen
 * strip. Hold the actual GUI draws until the latter samples that same lifetime.
 * This extracts the GUI layer only, without reproducing post-processing. */
static struct {
    uint64_t source, token, window, destination;
    uint32_t cmd;
    bool resolved;
} g_composite;

static bool tgp_same_acquire(const TitleGuiLiveState *s, uint32_t cmd) {
    return cmd == g_composite.cmd && s->window.acquire_token == g_composite.token &&
           s->window.window_lifetime == g_composite.window &&
           s->window.texture.lifetime == g_composite.destination;
}

static bool tgp_gui_surface(const TitleGuiIssue *issue) {
    const TitleGuiLiveState *s = &issue->state;
    const TitleGuiTextureMeta *t = &s->rt.color;
    const TitleGuiWindowReceipt *w = &s->window;
    if (!w->acquire_token || !w->window_lifetime || !w->texture.valid || !w->texture.lifetime ||
        !t->lifetime || !t->guest || t->guest != s->rt.first_color ||
        t->guest == w->texture.guest || t->lifetime == w->texture.lifetime ||
        s->rt.first_view || s->rt.depth_view || t->width != 1920u || t->height != 1080u ||
        t->width != w->texture.width || t->height != w->texture.height) return false;
    if (!g_composite.source) return g_draw_count == 0u;
    return !g_composite.resolved && t->lifetime == g_composite.source &&
           tgp_same_acquire(s, issue->cmd_buffer);
}

void title_gui_present_observe_composite(uint32_t queue_begin, uint32_t cmd_buffer,
                                         const TitleGuiLiveState *s, uint64_t sampled) {
    static uint32_t reports;
    static uint32_t observations;
    if (s && ++observations <= 4u)
        LOG("[title_gui_present] final strip token %llu sampled %llu slot %x cmd %08x\n",
            (unsigned long long)s->window.acquire_token, (unsigned long long)sampled,
            (unsigned)(s->sampler.combined_handle & 0xfffffu), (unsigned)cmd_buffer);
    if (!g_frame_open || !g_composite.source || g_frame_issued || g_frame_degraded ||
        !g_thread_recorded || !pthread_equal(pthread_self(), g_frame_thread) ||
        queue_begin != g_frame_queue_begin || !s || !tgp_same_acquire(s, cmd_buffer)) return;
    g_composite.resolved = s->valid && s->recording && !s->recording_failed &&
        s->window.valid && s->rt.direct_texture_match && !s->rt.first_view &&
        s->sampler.valid && sampled == g_composite.source;
    if (++reports <= 4u || !(reports & 1023u))
        LOG("[title_gui_present] composite #%u token %llu surface %llu sampled %llu "
            "slot %x resolved %u draws %u\n", (unsigned)reports,
            (unsigned long long)g_composite.token, (unsigned long long)g_composite.source,
            (unsigned long long)sampled, (unsigned)(s->sampler.combined_handle & 0xfffffu),
            (unsigned)g_composite.resolved, (unsigned)g_draw_count);
}

static bool tgp_unresolved(void) {
    return g_composite.source && !g_composite.resolved;
}

static bool tgp_quad_vertices(const TitleGuiVertex *source, TitleFrameGui2DVertex *dest) {
    uint32_t i;
    /* 9. Vertices: exact 24-byte source cells, finite floats, R8G8B8A8. */
    for (i = 0u; i < 4u; i++) {
        const TitleGuiVertex *v = &source[i];
        if (!isfinite(v->x) || !isfinite(v->y) || !isfinite(v->z) || !isfinite(v->u) ||
            !isfinite(v->v)) {
            tgp_note_value(TGP_REFUSE_VERTEX, "non-finite vertex float at vertex", (long)i);
            return false;
        }
        dest[i].xyz[0] = v->x;
        dest[i].xyz[1] = v->y;
        dest[i].xyz[2] = v->z;
        dest[i].rgba[0] = (float)(v->packed_color & 0xFFu) * (1.0f / 255.0f);
        dest[i].rgba[1] = (float)((v->packed_color >> 8) & 0xFFu) * (1.0f / 255.0f);
        dest[i].rgba[2] = (float)((v->packed_color >> 16) & 0xFFu) * (1.0f / 255.0f);
        dest[i].rgba[3] = (float)((v->packed_color >> 24) & 0xFFu) * (1.0f / 255.0f);
        dest[i].uv[0] = v->u;
        dest[i].uv[1] = v->v;
    }
    return true;
}

static bool tgp_accept_receipt(const TitleGuiIssue *issue, const TitleGuiTexture2D *tex,
                               TgpDraw *draw) {
    const TitleGuiLiveState *state = &issue->state;
    const TitleGuiFixedState *fixed = &state->fixed;
    const TitleGuiRenderTarget *rt = &state->rt;
    const TitleGuiSamplerState *sampler = &tex->source.sampler.state;
    SceGxmTextureAddrMode wrap_w;

    /* 1. The captured Texture 2D plus its live recording state. */
    if (!state->valid || state->recording == 0u || state->recording_failed != 0u) {
        tgp_note(TGP_REFUSE_STATE, "live NVN recording state is not a clean recording");
        return false;
    }
    /* 2. Render target and acquired-window receipt. */
    if (rt->valid == 0u || rt->n != 1u || state->window.valid == 0u || !rt->color.valid ||
        (rt->direct_texture_match ? tgp_unresolved() : !tgp_gui_surface(issue))) {
        tgp_dump_receipt(issue, &g_detail_rt_seen, "TGP_REFUSE_RT");
        tgp_note(TGP_REFUSE_RT, "no matching window or eligible GUI surface");
        return false;
    }
    if (rt->color.width == 0u || rt->color.height == 0u) {
        tgp_dump_receipt(issue, &g_detail_rt_seen, "TGP_REFUSE_RT_WH");
        tgp_note(TGP_REFUSE_RT, "render target width/height is zero");
        return false;
    }
    /* 3. Viewport must be the full render target. */
    if (fixed->viewport_valid == 0u || fixed->viewport_x != 0 || fixed->viewport_y != 0 ||
        (uint32_t)fixed->viewport_w != rt->color.width ||
        (uint32_t)fixed->viewport_h != rt->color.height) {
        tgp_dump_receipt(issue, &g_detail_vp_seen, "TGP_REFUSE_VIEWPORT");
        tgp_note(TGP_REFUSE_VIEWPORT, "viewport is not (0,0,rt.width,rt.height)");
        return false;
    }
    /* 4. Scissor must be exactly the same full rectangle; anything else is
     * refused, never approximated and never widened to the panel. */
    if (fixed->scissor_valid == 0u || fixed->scissor_x != 0 || fixed->scissor_y != 0 ||
        (uint32_t)fixed->scissor_w != rt->color.width ||
        (uint32_t)fixed->scissor_h != rt->color.height) {
        tgp_dump_receipt(issue, &g_detail_sc_seen, "TGP_REFUSE_SCISSOR");
        tgp_note(TGP_REFUSE_SCISSOR, "scissor is not the full render target");
        return false;
    }
    /* 5. ColorState and display blend. */
    /* GREATER 0 only discards zero-alpha fragments for these non-negative
     * inputs. The exact source-alpha blend below leaves RGB and A unchanged
     * for them, and the depth/stencil gates disallow writes. */
    bool zero_cut = fixed->color_alpha_test == 5u && fixed->alpha_ref_valid &&
                    fixed->alpha_ref == 0.0f && (fixed->color_blend_enable & 1u) &&
                    tex->scale[3] >= 0.0f && tex->ambient[3] >= 0.0f;
    static uint32_t receipts;
    if (++receipts <= 4u)
        LOG("[title_gui_present] GUI surface %llu alpha %u ref %u/%f scale %f ambient %f "
            "blend %u/%u %u/%u %u/%u adv %u ds %u/%u/%u/%u poly %u/%u/%u/%u\n",
            (unsigned long long)rt->color.lifetime, (unsigned)fixed->color_alpha_test,
            (unsigned)fixed->alpha_ref_valid, (double)fixed->alpha_ref,
            (double)tex->scale[3], (double)tex->ambient[3],
            (unsigned)fixed->blend_src_color, (unsigned)fixed->blend_dst_color,
            (unsigned)fixed->blend_src_alpha, (unsigned)fixed->blend_dst_alpha,
            (unsigned)fixed->blend_eq_color, (unsigned)fixed->blend_eq_alpha,
            (unsigned)fixed->blend_advanced, fixed->depth_stencil[0], fixed->depth_stencil[1],
            fixed->depth_stencil[2], fixed->depth_stencil[3], fixed->polygon[0],
            fixed->polygon[1], fixed->polygon[2], fixed->polygon[3]);
    if (!fixed->color_valid || fixed->color_logic_op != 3u ||
        (fixed->color_alpha_test != 8u && !zero_cut)) {
        tgp_dump_receipt(issue, &g_detail_color_seen, "TGP_REFUSE_COLOR");
        tgp_note(TGP_REFUSE_COLOR, "unsupported GUI logic op or alpha test");
        return false;
    }
    if (fixed->channel_mask_valid == 0u || (fixed->channel_mask & 0xFu) != 0xFu) {
        tgp_dump_receipt(issue, &g_detail_color_seen, "TGP_REFUSE_COLOR_MASK");
        tgp_note(TGP_REFUSE_COLOR, "channel mask is missing or not the full RT0 mask");
        return false;
    }
    if ((fixed->color_blend_enable & 1u) != 0u) {
        /* For this extracted GUI layer only the RGB channels reach scanout.
         * No supported title_frame blend reads destination alpha. The original
         * ONE/ZERO alpha pair can therefore use the same RGB program here.
         * Never expose its output alpha as the original render target. */
        bool display_alpha = !rt->direct_texture_match && fixed->blend_dst_alpha == 1u;
        draw->blend = TITLE_FRAME_BLEND_SRC_ALPHA;
        if (fixed->blend_valid == 0u || fixed->blend_src_color != 5u ||
            fixed->blend_dst_color != 6u || fixed->blend_src_alpha != 2u ||
            (fixed->blend_dst_alpha != 6u && !display_alpha) || fixed->blend_eq_color != 1u ||
            fixed->blend_eq_alpha != 1u || fixed->blend_advanced != 0u) {
            tgp_note(TGP_REFUSE_BLEND, "unsupported GUI blend factors or equations");
            return false;
        }
    } else {
        draw->blend = TITLE_FRAME_BLEND_OPAQUE;
    }
    /* 6. Depth-stencil and polygon raw bytes. */
    if (fixed->depth_stencil_valid == 0u || fixed->depth_stencil[1] != 0u ||
        fixed->depth_stencil[3] != 0u ||
        !(fixed->depth_stencil[0] == 0u ||
          (fixed->depth_stencil[0] == 1u && fixed->depth_stencil[2] == 0u))) {
        tgp_note(TGP_REFUSE_DEPTH, "depth-stencil bytes are outside the proven predicate");
        return false;
    }
    if (fixed->polygon_valid == 0u || fixed->polygon[0] != 0u || fixed->polygon[2] != 2u ||
        fixed->polygon[3] != 0u) {
        tgp_note(TGP_REFUSE_POLYGON, "polygon bytes are outside the proven predicate");
        return false;
    }
    /* 7. Sampler value state, mapped to the reference renderer's semantics. */
    if (tex->source.sampler.valid == 0u) {
        tgp_note(TGP_REFUSE_SAMPLER, "no draw-time sampler value receipt");
        return false;
    }
    if (!tgp_map_min_filter(sampler->min_filter, &draw->min_filter, &draw->mip_filter)) {
        tgp_note_value(TGP_REFUSE_SAMPLER, "min filter is outside 0..5", (long)sampler->min_filter);
        return false;
    }
    if (!tgp_map_mag_filter(sampler->mag_filter, &draw->mag_filter)) {
        tgp_note_value(TGP_REFUSE_SAMPLER, "mag filter is outside 0..1", (long)sampler->mag_filter);
        return false;
    }
    if (!tgp_map_wrap(sampler->wrap[0], &draw->u_addr)) {
        tgp_note_value(TGP_REFUSE_SAMPLER, "wrap U is not repeat/clamp-to-edge", (long)sampler->wrap[0]);
        return false;
    }
    if (!tgp_map_wrap(sampler->wrap[1], &draw->v_addr)) {
        tgp_note_value(TGP_REFUSE_SAMPLER, "wrap V is not repeat/clamp-to-edge", (long)sampler->wrap[1]);
        return false;
    }
    if (!tgp_map_wrap(sampler->wrap[2], &wrap_w)) {
        tgp_note_value(TGP_REFUSE_SAMPLER, "wrap W is not repeat/clamp-to-edge", (long)sampler->wrap[2]);
        return false;
    }
    if (sampler->lod_bias != 0.0f || !(sampler->max_aniso <= 1.0f) ||
        sampler->compare_mode != 0u) {
        tgp_note(TGP_REFUSE_SAMPLER, "lod_bias/max_aniso/compare_mode is outside 0/<=1/0");
        return false;
    }
    if (!tgp_quad_vertices(tex->source.vertices, draw->vertices)) return false;
    if (tex->program_id == 6303u)
        for (unsigned v = 0; v < 4; ++v)
            for (unsigned c = 0; c < 4; ++c) draw->vertices[v].rgba[c] = 1.0f;
    if (!tgp_map_uv_mode(tex->uv_mode, &draw->uniforms.uv_mode)) {
        tgp_note_value(TGP_REFUSE_VERTEX, "uv_mode is not basic/wrap/clamp", (long)tex->uv_mode);
        return false;
    }
    /* 9 (continued).  Primitive: the NVN triangle-strip/fan and quads words
     * are the only accepted quad topologies; the runtime value itself is not
     * yet confirmed by a device log, so this is a whitelist. */
    switch (issue->mode) {
    case TGP_NVN_TRIANGLE_STRIP:
        draw->primitive = TITLE_FRAME_GUI_STRIP;
        break;
    case TGP_NVN_TRIANGLE_FAN:
        /* NVN TRIANGLE_FAN (6) on 4 vertices is exactly the GXM fan. */
        draw->primitive = TITLE_FRAME_GUI_FAN;
        break;
    case TGP_NVN_QUADS:
        /* NVN QUADS (7) on 4 vertices has the same triangle set as the fan. */
        draw->primitive = TITLE_FRAME_GUI_FAN;
        break;
    default:
        tgp_note_value(TGP_REFUSE_PRIMITIVE, "mode is not an accepted quad topology (5/6/7)",
                       (long)issue->mode);
        return false;
    }
    /* Uniforms: verbatim original values, no transform and no Y flip. */
    memcpy(draw->uniforms.matrix, tex->matrix, sizeof draw->uniforms.matrix);
    memcpy(draw->uniforms.world, tex->world, sizeof draw->uniforms.world);
    memcpy(draw->uniforms.proj, tex->proj, sizeof draw->uniforms.proj);
    memcpy(draw->uniforms.inv_size, tex->inv_size, sizeof draw->uniforms.inv_size);
    memcpy(draw->uniforms.rect, tex->uv_rect, sizeof draw->uniforms.rect);
    memcpy(draw->uniforms.scale, tex->scale, sizeof draw->uniforms.scale);
    memcpy(draw->uniforms.ambient, tex->ambient, sizeof draw->uniforms.ambient);
    return true;
}

/* 8. Texture/lease.  Resolve, re-verify the live guest identity and lease the
 * low of one accepted quad.  Returns the slot of the frame's single lease for
 * that entry, or TGP_LEASE_NONE with a recorded reason. */
static uint32_t tgp_lease_for(const TitleGuiTexture2D *tex, SceGxmTexture **out_texture) {
    uint32_t low = tex->source.low_record;
    uint32_t rtexture = 0u;
    uint32_t word = 0u;
    bool found = false;
    TitleTextureInfo info;
    TitleTextureLease lease;
    const SceGxmTexture *texture = NULL;
    TitleTextureBindingResult result;
    uint32_t slot;

    if (low == 0u) {
        tgp_note(TGP_REFUSE_TEXTURE, "consumed low record is zero");
        return TGP_LEASE_NONE;
    }
    memset(&info, 0, sizeof info);
    result = title_texture_binding_resolve_low(low, &found, &rtexture, &info);
    if (result.status != TITLE_TEXTURE_BINDING_OK || !found || rtexture == 0u) {
        tgp_note_value(TGP_REFUSE_TEXTURE, "low is not exactly one live associated rTexture low",
                       (long)result.status);
        return TGP_LEASE_NONE;
    }
    if ((uint64_t)rtexture + TGP_LOW_OFFSET >= TGP_GUEST_LIMIT) {
        tgp_note(TGP_REFUSE_TEXTURE, "rTexture + 0xd0 leaves the 32-bit guest space");
        return TGP_LEASE_NONE;
    }
    if (mhgu_aot_read(rtexture, 4u, &word).status != MHGU_AOT_OK || word != TGP_RTEXTURE_VPTR) {
        tgp_note(TGP_REFUSE_TEXTURE, "live [rtexture] is not the reviewed rTexture vptr");
        return TGP_LEASE_NONE;
    }
    if (mhgu_aot_read(rtexture + TGP_LOW_OFFSET, 4u, &word).status != MHGU_AOT_OK ||
        word != low) {
        tgp_note(TGP_REFUSE_TEXTURE, "live [rtexture+0xd0] is not the consumed low");
        return TGP_LEASE_NONE;
    }
    if (mhgu_aot_read(low, 4u, &word).status != MHGU_AOT_OK || word != TGP_LOW_VPTR) {
        tgp_note(TGP_REFUSE_TEXTURE, "live [low] is not the reviewed low vptr");
        return TGP_LEASE_NONE;
    }
    result = title_texture_binding_acquire(rtexture, low, &lease, &texture);
    if (result.status == TITLE_TEXTURE_BINDING_BUSY) {
        /* This frame already leases that exact entry: reuse it, never acquire
         * twice and never release twice. */
        slot = tgp_find_lease(rtexture, low);
        if (slot == TGP_LEASE_NONE) {
            tgp_note(TGP_REFUSE_TEXTURE, "texture is leased by another holder in this frame");
            return TGP_LEASE_NONE;
        }
        *out_texture = (SceGxmTexture *)g_leases[slot].texture;
        return slot;
    }
    if (result.status != TITLE_TEXTURE_BINDING_OK || texture == NULL || lease.slot == 0u) {
        tgp_note_value(TGP_REFUSE_TEXTURE, "texture lease refused", (long)result.status);
        return TGP_LEASE_NONE;
    }
    if (g_lease_count >= TITLE_GUI_PRESENT_MAX_DRAWS) {
        /* No slot for a new lease: release it now, before anything sampled it.
         * A failing release stays retained inside the binding; the refusal
         * below is this module's recorded, counted reason. */
        (void)title_texture_binding_release(lease, false);
        tgp_note(TGP_REFUSE_LEASE_TABLE, "per-frame texture lease table is full");
        return TGP_LEASE_NONE;
    }
    for (slot = 0u; slot < TITLE_GUI_PRESENT_MAX_DRAWS; slot++) {
        if (!g_leases[slot].live) break;
    }
    if (slot >= TITLE_GUI_PRESENT_MAX_DRAWS) {
        /* Same as above: never sampled, so releasing before any GPU use is safe. */
        (void)title_texture_binding_release(lease, false);
        tgp_note(TGP_REFUSE_LEASE_TABLE, "per-frame texture lease table has no free slot");
        return TGP_LEASE_NONE;
    }
    g_leases[slot].live = true;
    g_leases[slot].rtexture = rtexture;
    g_leases[slot].low = low;
    g_leases[slot].lease = lease;
    g_leases[slot].texture = texture;
    g_lease_count++;
    *out_texture = (SceGxmTexture *)texture;
    return slot;
}

/* Open a frame: the prepare owner runs first, before anything can lease a
 * texture, because the lease requires an initialized GXM.  A missing or
 * refusing callback means the frame never opens: no thread is recorded, nothing
 * is enqueued, no lease is taken, and the reason is counted + rate-limited. */
static bool tgp_open_frame(uint32_t queue_begin) {
    char what[160];

    g_frame_prepared = false;
    if (g_frame_prepare == NULL) {
        (void)snprintf(what, sizeof what,
                       "no frame prepare owner is installed; frame refused (code %u)",
                       (unsigned)TGP_REFUSE_FRAME_PREPARE);
        tgp_note(TGP_REFUSE_FRAME_PREPARE, "frame prepare owner is not installed");
        tgp_log(what);
        return false;
    }
    if (!g_frame_prepare()) {
        (void)snprintf(what, sizeof what,
                       "frame prepare owner refused this frame; frame refused, no lease "
                       "taken (code %u)", (unsigned)TGP_REFUSE_FRAME_PREPARE);
        tgp_note(TGP_REFUSE_FRAME_PREPARE, "frame prepare owner refused to prepare the frame");
        tgp_log(what);
        return false;
    }
    g_frame_prepared = true;
    g_frame_open = true;
    g_thread_recorded = true;
    g_frame_thread = pthread_self();
    g_frame_queue_begin = queue_begin;
    g_frame_queue_known = true;
    g_frame_draw_refused = false;
    return true;
}

void title_gui_present_set_frame_prepare(bool (*fn)(void)) {
    g_frame_prepare = fn;
}

/* Drop one whole frame: release every lease exactly once, collect, then clear
 * the queue and the frame identity.  The caller states whether the GPU is
 * known quiesced; a frame that was never begun/drawn has submitted no GPU work,
 * so true is the honest value for that case (see the queue_begin drop below). */
static void tgp_abandon_frame(bool gpu_quiesced, TgpRefusal code, const char *reason) {
    title_player_discard();
    tgp_note(code, reason);
    g_dropped_draws += g_draw_count;
    tgp_release_all(gpu_quiesced);
    tgp_reset_frame();
}

static bool tgp_guest_read(uint32_t guest, uint32_t size, void *dst);

/* Indexed commands reference four consecutive source vertices per quad.
 * DrawArrays carries two repeated vertices at each join instead. Validate
 * those pairs before compacting to the layout consumed by title_frame. */
static bool tgp_stage_strip(const TitleGuiIssue *issue, TgpDraw *draw, uint32_t program) {
    uint32_t quads = (issue->count + 2u) / 6u;
    bool arrays = (issue->command_words[0] & 0x000f0000u) == 0u;
    uint32_t step = arrays ? 6u : 4u;
    uint64_t offset = (uint64_t)issue->first * sizeof(TitleGuiVertex);
    uint64_t start = issue->state.vb_address[0] + offset;
    uint32_t vertices = arrays ? issue->count : quads * 4u;
    TitleGuiVertex batch[48];
    if (quads + g_strip_used + g_glyph_queued > TGP_FRAME_STRIP_QUADS ||
        offset + vertices * sizeof(TitleGuiVertex) > issue->state.vb_size[0])
        return false;
    draw->strip_quads = quads;
    draw->strip_offset = g_strip_used * 4u;
    for (uint32_t i = 0; i < quads; i += 8u) {
        uint32_t n = quads - i < 8u ? quads - i : 8u;
        uint32_t cells = step * n - (arrays && i + n == quads ? 2u : 0u);
        if (!tgp_guest_read((uint32_t)(start + i * step * sizeof(TitleGuiVertex)),
                            cells * sizeof(TitleGuiVertex), batch)) return false;
        for (uint32_t j = 0; j < n; j++) {
            TitleGuiVertex *src = batch + j * step;
            if (arrays && i + j + 1 < quads) {
                TitleGuiVertex next;
                if (j + 1u < n) next = src[6];
                else if (!tgp_guest_read((uint32_t)(start + (i+n)*step*sizeof(next)),
                                         sizeof(next), &next)) return false;
                if (memcmp(src + 3, src + 4, sizeof(next)) ||
                    memcmp(src + 5, &next, sizeof(next))) return false;
            }
            TitleFrameGui2DVertex *dst = &g_strip_vertices[draw->strip_offset + (i+j)*4u];
            if (!tgp_quad_vertices(src, dst)) return false;
            if (program == 6303u)
                for (unsigned v = 0; v < 4; ++v)
                    for (unsigned c = 0; c < 4; ++c) dst[v].rgba[c] = 1.0f;
        }
    }
    return true;
}

static void tgp_enqueue(const TitleGuiIssue *issue) {
    TitleGuiTexture2D tex;
    TgpDraw draw;
    SceGxmTexture *texture = NULL;

    /* 10. Thread/queue: the enqueue thread was recorded by the sink; a
     * degraded frame, an issue after the queue was emitted, or a queue
     * overflow (more than TITLE_GUI_PRESENT_MAX_DRAWS accepted draws) refuses/drops instead of
     * drawing a partial frame. */
    if (g_frame_degraded) {
        g_refused[TGP_REFUSE_DEGRADED]++;
        return;
    }
    if (g_frame_issued) {
        /* The queue of this frame was already emitted; a later quad cannot be
         * drawn by a second pass, so it is skipped with a reason instead of
         * being silently discarded at frame_done. */
        tgp_note(TGP_REFUSE_STATE, "issue arrived after draw_queued consumed this frame's queue");
        return;
    }
    if (g_2d_count >= TITLE_GUI_PRESENT_MAX_DRAWS) {
        tgp_degrade(TGP_REFUSE_QUEUE_FULL, "queue overflow: whole frame dropped");
        tgp_dump_trigger("queue_full_degrade");
        return;
    }
    memset(&tex, 0, sizeof tex);
    if (!title_gui_capture_texture2d(issue, &tex)) {
        /* Round-3: gate1 refused before any gate2 receipt was examined, so the bare refusal count
         * is the only visible fact.  Echo the stored issue state here instead: it is the copy
         * nvn.c took under g_lock at this very draw, so a zero valid/recording flag points
         * straight at tgc_consumed_source's first check.  Observation only. */
        tgp_dump_receipt(issue, &g_detail_issue_seen, "TGP_REFUSE_ISSUE");
        tgp_dump_issue_extra(issue, &g_detail_issue_x_seen, "TGP_REFUSE_ISSUE");
        tgp_dump_issue_id(issue, &g_detail_issue_c_seen, "TGP_REFUSE_ISSUE");
        /* Same bound as the receipt echo above (tgp_dump_receipt already advanced the counter). */
        if (MHGU_VERBOSE_PROBES && (g_detail_issue_seen <= 8u || (g_detail_issue_seen & 63u) == 0u))
            title_gui_capture_dump_last_read();
        tgp_note(TGP_REFUSE_ISSUE, "not the exact borrowed GUI Texture 2D issue");
        return;
    }
    memset(&draw, 0, sizeof draw);
    if (!tgp_accept_receipt(issue, &tex, &draw)) return;
    if (issue->count > 4u && !tgp_stage_strip(issue, &draw, tex.program_id)) {
        tgp_note(TGP_REFUSE_VERTEX, "invalid or oversized indexed GUI strip");
        return;
    }
    TitleFontAtlasBinding atlas;
    if (draw.strip_quads && title_font_atlas_lookup(tex.source.low_record, &atlas) && atlas.texture &&
        atlas.guest_low == tex.source.low_record) {
        draw.atlas = true;
        draw.glyph_texture = *atlas.texture;
    } else if (tgp_lease_for(&tex, &texture) == TGP_LEASE_NONE) return;
    if (draw.strip_quads) {
        static uint32_t reports;
        g_strip_used += draw.strip_quads;
        if (++reports <= 5u)
            LOG("[title_gui_present] queued indexed program %u quads %u low %08x atlas %u\n",
                (unsigned)tex.program_id, (unsigned)draw.strip_quads,
                (unsigned)tex.source.low_record, (unsigned)draw.atlas);
    }
    if (!issue->state.rt.direct_texture_match && !g_composite.source) {
        static uint32_t staged;
        if (++staged <= 3u)
            LOG("[title_gui_present] staged GUI token %llu surface %llu cmd %08x low %08x\n",
                (unsigned long long)issue->state.window.acquire_token,
                (unsigned long long)issue->state.rt.color.lifetime,
                (unsigned)issue->cmd_buffer, (unsigned)tex.source.low_record);
        g_composite.source = issue->state.rt.color.lifetime;
        g_composite.token = issue->state.window.acquire_token;
        g_composite.window = issue->state.window.window_lifetime;
        g_composite.destination = issue->state.window.texture.lifetime;
        g_composite.cmd = issue->cmd_buffer;
    }
    draw.texture = draw.atlas ? NULL : texture;
    draw.kind = (uint32_t)TGP_KIND_GUI_2D;
    g_draws[g_draw_count] = draw;
    g_draw_count++;
    g_2d_count++;
    g_queued_total++;
}

/* ---------------------------------------------------------------------------
 * Glyph (TGPUParticle) entries.
 *
 * Same frame, same thread rule, same ordered queue: the entries arrive in the original
 * consumption order, because title_glyph_capture publishes them from the draw itself.
 *
 * What is copied.  The index run this draw consumes and exactly the vertex prefix its indices
 * can reach (max absolute index + 1), both read out of guest memory here and now, while the
 * original consumer scope is live.  The three constant blocks are copied verbatim, unmodified:
 * this unit never repairs, rescales or reorders a byte of them, and title_frame_draw_glyph
 * uploads them at the bank offsets the GXP reflects.
 *
 * What is judged.  The draw's own fixed-function receipt, with the same proven predicates the
 * 2D path uses: the single direct-matched acquired window, a viewport and scissor that are
 * exactly that render target, the proven ColorState and blend preset, the proven depth-stencil
 * and polygon bytes, and a sampler value state inside the mapped set.  A glyph is never widened,
 * never approximated and never drawn with an inferred state; each refusal is its own counter and
 * skips only itself.
 *
 * What is written.  Nothing of the atlas: each entry carries a private 32-byte copy of the font
 * atlas descriptor and the sampler filters are written on that copy immediately before its own
 * draw, so title_font_atlas' own descriptor is never mutated by this unit.
 * ------------------------------------------------------------------------- */
static bool tgp_guest_read(uint32_t guest, uint32_t size, void *dst) {
    mhgu_aot_result r;

    if (guest == 0u || size == 0u) return false;
    if ((uint64_t)guest + (uint64_t)size > TGP_GUEST_LIMIT) return false;
    r = mhgu_aot_read(guest, size, dst);
    return r.status == MHGU_AOT_OK && r.bytes_completed == size;
}

void title_gui_present_set_glyph_enabled(bool enabled) {
    g_glyph_enabled = enabled;
}

bool title_gui_present_glyph_enabled(void) {
    return g_glyph_enabled;
}

void title_gui_present_glyph_stats(uint32_t *queued, uint32_t *issued) {
    if (queued != NULL) *queued = g_glyph_queued;
    if (issued != NULL) *issued = g_glyph_issued;
}

static bool tgp_accept_glyph(const TitleGlyphIssue *issue, TgpDraw *draw) {
    const TitleGuiLiveState *state = &issue->state;
    const TitleGuiFixedState *fixed = &state->fixed;
    const TitleGuiRenderTarget *rt = &state->rt;
    const TitleGuiSamplerState *sampler = &issue->sampler.state;
    SceGxmTextureAddrMode wrap_w;

    if (!state->valid || state->recording == 0u || state->recording_failed != 0u) {
        tgp_note(TGP_REFUSE_GLYPH_STATE,
                 "glyph draw is not inside a clean live NVN recording");
        return false;
    }
    if (rt->valid == 0u || rt->n != 1u || rt->direct_texture_match != 1u ||
        state->window.valid == 0u || rt->color.valid == 0u) {
        tgp_note(TGP_REFUSE_GLYPH_RT,
                 "glyph render target is not the single direct-matched acquired window");
        return false;
    }
    if (rt->color.width == 0u || rt->color.height == 0u) {
        tgp_note(TGP_REFUSE_GLYPH_RT, "glyph render target width/height is zero");
        return false;
    }
    /* The same full-target rule as the 2D path: GXM's region clip is tile-granular, so a
     * scissor that is not the whole render target is refused rather than approximated. */
    if (fixed->viewport_valid == 0u || fixed->viewport_x != 0 || fixed->viewport_y != 0 ||
        (uint32_t)fixed->viewport_w != rt->color.width ||
        (uint32_t)fixed->viewport_h != rt->color.height) {
        tgp_note(TGP_REFUSE_GLYPH_CLIP, "glyph viewport is not (0,0,rt.width,rt.height)");
        return false;
    }
    if (fixed->scissor_valid == 0u || fixed->scissor_x != 0 || fixed->scissor_y != 0 ||
        (uint32_t)fixed->scissor_w != rt->color.width ||
        (uint32_t)fixed->scissor_h != rt->color.height) {
        tgp_note(TGP_REFUSE_GLYPH_CLIP, "glyph scissor is not the full render target");
        return false;
    }
    if (fixed->color_valid == 0u || fixed->color_logic_op != 3u || fixed->color_alpha_test != 8u) {
        tgp_note(TGP_REFUSE_GLYPH_COLOR, "glyph ColorState logic op / alpha test is not 3 / 8");
        return false;
    }
    if (fixed->channel_mask_valid == 0u || (fixed->channel_mask & 0xFu) != 0xFu) {
        tgp_note(TGP_REFUSE_GLYPH_COLOR, "glyph channel mask is missing or not the full RT0 mask");
        return false;
    }
    if ((fixed->color_blend_enable & 1u) != 0u) {
        draw->blend = TITLE_FRAME_BLEND_SRC_ALPHA;
        if (fixed->blend_valid == 0u || fixed->blend_src_color != 5u ||
            fixed->blend_dst_color != 6u || fixed->blend_src_alpha != 2u ||
            fixed->blend_dst_alpha != 6u || fixed->blend_eq_color != 1u ||
            fixed->blend_eq_alpha != 1u || fixed->blend_advanced != 0u) {
            tgp_note(TGP_REFUSE_GLYPH_BLEND,
                     "glyph blend record is not the proven 5/6 2/6 1/1 advanced 0 preset");
            return false;
        }
    } else {
        draw->blend = TITLE_FRAME_BLEND_OPAQUE;
    }
    if (fixed->depth_stencil_valid == 0u || fixed->depth_stencil[1] != 0u ||
        fixed->depth_stencil[3] != 0u ||
        !(fixed->depth_stencil[0] == 0u ||
          (fixed->depth_stencil[0] == 1u && fixed->depth_stencil[2] == 0u))) {
        tgp_note(TGP_REFUSE_GLYPH_DEPTH, "glyph depth-stencil bytes are outside the proven predicate");
        return false;
    }
    if (fixed->polygon_valid == 0u || fixed->polygon[0] != 0u || fixed->polygon[2] != 2u ||
        fixed->polygon[3] != 0u) {
        tgp_note(TGP_REFUSE_GLYPH_DEPTH, "glyph polygon bytes are outside the proven predicate");
        return false;
    }
    if (issue->sampler.valid == 0u) {
        tgp_note(TGP_REFUSE_GLYPH_SAMPLER, "glyph draw has no draw-time sampler value receipt");
        return false;
    }
    if (!tgp_map_min_filter(sampler->min_filter, &draw->min_filter, &draw->mip_filter)) {
        tgp_note_value(TGP_REFUSE_GLYPH_SAMPLER, "glyph min filter is outside 0..5",
                       (long)sampler->min_filter);
        return false;
    }
    if (!tgp_map_mag_filter(sampler->mag_filter, &draw->mag_filter)) {
        tgp_note_value(TGP_REFUSE_GLYPH_SAMPLER, "glyph mag filter is outside 0..1",
                       (long)sampler->mag_filter);
        return false;
    }
    if (!tgp_map_wrap(sampler->wrap[0], &draw->u_addr)) {
        tgp_note_value(TGP_REFUSE_GLYPH_SAMPLER, "glyph wrap U is not repeat/clamp-to-edge",
                       (long)sampler->wrap[0]);
        return false;
    }
    if (!tgp_map_wrap(sampler->wrap[1], &draw->v_addr)) {
        tgp_note_value(TGP_REFUSE_GLYPH_SAMPLER, "glyph wrap V is not repeat/clamp-to-edge",
                       (long)sampler->wrap[1]);
        return false;
    }
    if (!tgp_map_wrap(sampler->wrap[2], &wrap_w)) {
        tgp_note_value(TGP_REFUSE_GLYPH_SAMPLER, "glyph wrap W is not repeat/clamp-to-edge",
                       (long)sampler->wrap[2]);
        return false;
    }
    if (sampler->lod_bias != 0.0f || !(sampler->max_aniso <= 1.0f) || sampler->compare_mode != 0u) {
        tgp_note(TGP_REFUSE_GLYPH_SAMPLER, "glyph lod_bias/max_aniso/compare_mode is outside 0/<=1/0");
        return false;
    }
    if (issue->atlas.texture == NULL || issue->atlas.guest_low != issue->low_record) {
        tgp_note(TGP_REFUSE_GLYPH_TEXTURE, "consumed low has no live font atlas descriptor");
        return false;
    }
    return true;
}

/* Copy what this draw consumed into this frame's staging.  The index run is read first, because
 * it says how much of the vertex buffer the draw can actually reach: every segment must be four
 * indices ending in the 0xffff separator, and the largest absolute index plus baseVertex must fit
 * the vertex span title_glyph_capture already proved.  Anything else refuses this draw only. */
static bool tgp_stage_glyph(const TitleGlyphIssue *issue, TgpDraw *draw) {
    uint32_t count = issue->count;
    uint32_t i;
    uint32_t max_index = 0u;
    uint32_t needed;
    uint32_t bytes;
    unsigned short *idx;

    if (count == 0u || (count & 3u) != 0u || count > TITLE_FRAME_GLYPH_MAX_INDICES) {
        tgp_note_value(TGP_REFUSE_GLYPH_GEOMETRY, "glyph index count is not a 4-index quad run",
                       (long)count);
        return false;
    }
    if (g_glyph_index_used + count > TGP_GLYPH_INDEX_SLOTS) {
        tgp_note(TGP_REFUSE_GLYPH_STAGING, "this frame's glyph index staging is full");
        return false;
    }
    idx = &g_glyph_indices[g_glyph_index_used];
    if (!tgp_guest_read(issue->ib_address, count * 2u, idx)) {
        tgp_note_value(TGP_REFUSE_GLYPH_GUEST, "reading the glyph index run failed", (long)count);
        return false;
    }
    /* The reviewed run: {a,b,c,0xffff} repeated.  title_frame_draw_glyph re-checks this exactly
     * the same way on the bytes it is given; checking here too is what bounds the vertex copy. */
    for (i = 0u; i < count; i++) {
        if ((i & 3u) != 3u) {
            uint32_t absolute;

            if (idx[i] == TGP_GLYPH_INDEX_SEPARATOR) {
                tgp_note_value(TGP_REFUSE_GLYPH_GEOMETRY,
                               "glyph separator 0xffff is not at the end of its 4-index segment",
                               (long)i);
                return false;
            }
            absolute = (uint32_t)idx[i] + issue->base_vertex;
            if (absolute > max_index) max_index = absolute;
        } else if (idx[i] != TGP_GLYPH_INDEX_SEPARATOR) {
            tgp_note_value(TGP_REFUSE_GLYPH_GEOMETRY,
                           "glyph index segment does not end in the 0xffff separator", (long)i);
            return false;
        }
    }
    needed = max_index + 1u;
    if (needed > TITLE_FRAME_GLYPH_MAX_VERTICES) {
        tgp_note_value(TGP_REFUSE_GLYPH_GEOMETRY, "glyph run needs more vertices than this build stages",
                       (long)needed);
        return false;
    }
    bytes = needed * TITLE_FRAME_GLYPH_VERTEX_STRIDE;
    if ((uint64_t)bytes > (uint64_t)issue->vb_size) {
        tgp_note_value(TGP_REFUSE_GLYPH_GEOMETRY, "glyph index reaches past the vertex span",
                       (long)needed);
        return false;
    }
    if (g_glyph_vertex_used + bytes > TGP_GLYPH_VERTEX_BYTES) {
        tgp_note(TGP_REFUSE_GLYPH_STAGING, "this frame's glyph vertex staging is full");
        return false;
    }
    if (g_glyph_expanded + (count / 4u) * 6u > TITLE_FRAME_GLYPH_MAX_VERTICES) {
        tgp_note(TGP_REFUSE_GLYPH_STAGING, "this frame's expanded glyph vertex budget is full");
        return false;
    }
    if (!tgp_guest_read(issue->vb_address, bytes, &g_glyph_vertices[g_glyph_vertex_used])) {
        tgp_note_value(TGP_REFUSE_GLYPH_GUEST, "reading the glyph vertices failed", (long)needed);
        return false;
    }

    draw->glyph_vertex_off = g_glyph_vertex_used;
    draw->glyph_vertex_count = needed;
    draw->glyph_index_off = g_glyph_index_used;
    draw->glyph_index_count = count;
    draw->glyph_base_vertex = issue->base_vertex;
    memcpy(draw->glyph_cbs.particle, issue->particle, sizeof draw->glyph_cbs.particle);
    memcpy(draw->glyph_cbs.view_proj, issue->view_proj, sizeof draw->glyph_cbs.view_proj);
    memcpy(draw->glyph_cbs.hdr, issue->hdr, sizeof draw->glyph_cbs.hdr);
    draw->glyph_texture = *issue->atlas.texture; /* private copy; the atlas' own stays const */
    g_glyph_vertex_used += bytes;
    g_glyph_index_used += count;
    return true;
}

static void tgp_enqueue_glyph(const TitleGlyphIssue *issue) {
    TgpDraw draw;

    if (g_frame_degraded) {
        g_refused[TGP_REFUSE_DEGRADED]++;
        return;
    }
    if (g_frame_issued) {
        tgp_note(TGP_REFUSE_GLYPH_STATE,
                 "glyph issue arrived after draw_queued consumed this frame's queue");
        return;
    }
    if (g_glyph_queued >= TITLE_GUI_PRESENT_MAX_GLYPHS ||
        g_strip_used + g_glyph_queued >= TGP_FRAME_STRIP_QUADS) {
        /* Unlike the 2D queue, a glyph overflow never degrades the frame: the 2D quads of this
         * frame are still drawn in their original order. */
        tgp_note(TGP_REFUSE_GLYPH_LIMIT, "glyph queue is full: this run was skipped");
        return;
    }
    memset(&draw, 0, sizeof draw);
    draw.kind = (uint32_t)TGP_KIND_GLYPH;
    if (!tgp_accept_glyph(issue, &draw)) return;
    if (!tgp_stage_glyph(issue, &draw)) return;
    g_draws[g_draw_count] = draw;
    g_draw_count++;
    g_glyph_queued++;
    g_glyph_expanded += (draw.glyph_index_count / 4u) * 6u;
    g_queued_total++;
}

void title_gui_present_glyph_issue_sink(const TitleGlyphIssue *issue) {
    if (issue == NULL) {
        tgp_note(TGP_REFUSE_GLYPH_STATE, "NULL glyph issue pointer");
        return;
    }
    if (!tgp_frame_track(issue->queue_begin)) return;
    tgp_enqueue_glyph(issue);
}

/* The frame identity rule, shared by the 2D and the glyph sink so both open, follow and refuse
 * one frame in exactly one way.  True means the frame is open for this issue's queue_begin on
 * this thread. */
static bool tgp_frame_track(uint32_t queue_begin) {
    if (!g_frame_open) {
        return tgp_open_frame(queue_begin);
    }
    if (!g_thread_recorded || !pthread_equal(pthread_self(), g_frame_thread)) {
        tgp_degrade(TGP_REFUSE_THREAD,
                    "issue arrived on a thread other than this frame's CPU producer");
        tgp_dump_trigger("thread_degrade");
        return false;
    }
    if (g_frame_queue_known && queue_begin == g_frame_queue_begin) return true;
    if (!g_frame_issued && g_draw_count == 0u && !g_frame_degraded && g_lease_count == 0u) {
        /* Even a skipped original present cannot turn rejected candidates
         * into a lost drawable frame. No lease or submitted work exists. */
        tgp_reset_frame();
        return tgp_open_frame(queue_begin);
    }
    if (!g_frame_issued) {
        /* Another original frame's sorted queue is being filled while this
         * frame's accepted draws were never emitted (the original present
         * was skipped, or the frame never reached this unit).  Drop the
         * whole undrawn frame first.  None of its draws was submitted to
         * the GPU, so gpu_quiesced=true is the honest claim and every lease
         * is released exactly once here, before the new frame opens. */
        tgp_log("queue_begin changed before draw_queued: dropped the undrawn frame");
        /* Before the abandon, so the dump still reports this frame's own counters. */
        tgp_dump_trigger("queue_begin_replaced");
        tgp_abandon_frame(true, TGP_DROP_QUEUE_REPLACED,
                          "new queue_begin before draw_queued: undrawn frame dropped");
        return tgp_open_frame(queue_begin);
    }
    /* The emitted frame has not been frame_done'd yet, so its leases may
     * still be named by submitted GPU work: never release them early.
     * Refuse only this issue instead of opening a second frame. */
    tgp_note(TGP_REFUSE_QUEUE_IDENTITY,
             "queue_begin changed before frame_done of the emitted frame");
    tgp_log("refused an issue from a new queue_begin while the emitted frame awaited frame_done");
    return false;
}

void title_gui_present_issue_sink(void *user, const TitleGuiIssue *issue) {
    (void)user;
    if (issue == NULL) {
        tgp_note(TGP_REFUSE_ISSUE, "NULL issue pointer");
        return;
    }
    if (!tgp_frame_track(issue->queue_begin)) return;
    tgp_enqueue(issue);
}

bool title_gui_present_draw_failed(void) {
    return g_frame_draw_refused;
}

bool title_gui_present_pending(void) {
    /* g_frame_prepared is only true when the frame's prepare owner accepted it
     * (frame_open cannot be true without it); it stays in this predicate so a
     * frame that never got its backend can never be reported as drawable. */
    return g_frame_open && g_frame_prepared && !g_frame_degraded && !g_frame_issued &&
           g_draw_count != 0u && !tgp_unresolved();
}

bool title_gui_present_retire_empty(void) {
    /* The original present has returned and its owner confirmed no GPU
     * work is outstanding. Never consume a real queue or an issued frame. */
    if (!g_frame_open || g_frame_issued) return false;
    if (tgp_unresolved()) {
        static uint32_t misses;
        if (++misses <= 3u)
            LOG("[title_gui_present] unresolved token %llu surface %llu cmd %08x draws %u\n",
                (unsigned long long)g_composite.token, (unsigned long long)g_composite.source,
                (unsigned)g_composite.cmd, (unsigned)g_draw_count);
        tgp_abandon_frame(true, TGP_REFUSE_RT, "GUI surface did not reach the acquired window");
        return true;
    }
    if (g_draw_count != 0u) return false;
    title_gui_present_frame_done(true);
    return true;
}

/* The five sampler writes, on a descriptor the caller owns: the leased one for a 2D quad, the
 * entry's private copy for a glyph run. */
static bool tgp_apply_sampler_on(SceGxmTexture *texture, const TgpDraw *draw) {
    int rc;

    rc = sceGxmTextureSetMinFilter(texture, draw->min_filter);
    if (rc != 0) {
        tgp_note_value(TGP_REFUSE_SAMPLER_SET, "sceGxmTextureSetMinFilter failed", (long)rc);
        return false;
    }
    rc = sceGxmTextureSetMagFilter(texture, draw->mag_filter);
    if (rc != 0) {
        tgp_note_value(TGP_REFUSE_SAMPLER_SET, "sceGxmTextureSetMagFilter failed", (long)rc);
        return false;
    }
    /* GXM only has enabled/disabled mip filtering; the reference's mipmap
     * mode is collapsed to that single bit (see tgp_map_min_filter). */
    rc = sceGxmTextureSetMipFilter(texture, draw->mip_filter);
    if (rc != 0) {
        tgp_note_value(TGP_REFUSE_SAMPLER_SET, "sceGxmTextureSetMipFilter failed", (long)rc);
        return false;
    }
    rc = sceGxmTextureSetUAddrMode(texture, draw->u_addr);
    if (rc != 0) {
        tgp_note_value(TGP_REFUSE_SAMPLER_SET, "sceGxmTextureSetUAddrMode failed", (long)rc);
        return false;
    }
    rc = sceGxmTextureSetVAddrMode(texture, draw->v_addr);
    if (rc != 0) {
        tgp_note_value(TGP_REFUSE_SAMPLER_SET, "sceGxmTextureSetVAddrMode failed", (long)rc);
        return false;
    }
    return true;
}

static bool tgp_apply_sampler(const TgpDraw *draw) {
    return tgp_apply_sampler_on(draw->texture, draw);
}

uint32_t title_gui_present_draw_queued(void) {
    uint32_t issued = 0u;
    uint32_t i;

    if (!g_frame_open) {
        tgp_note(TGP_REFUSE_STATE, "draw_queued without an open frame");
        return 0u;
    }
    if (g_frame_issued || tgp_unresolved()) return 0u;
    if (!g_thread_recorded) {
        /* Producer role: an open frame always has its recorded producer.  This
         * is a defensive check, not the emit rule below. */
        tgp_note(TGP_REFUSE_STATE, "draw_queued without a recorded frame producer thread");
        return 0u;
    }
    /* Emitter role (rule 10), independent of the producer role above: the
     * original present runs on the main scheduler thread after the render
     * worker finished consuming, so the emitting pthread is legitimately a
     * different thread than the one that filled this frame's queue.  Once an
     * emit attempt bound the emitter, any later emit on another thread is
     * refused whole (fail-closed, nothing is drawn) instead of moving the GPU
     * owner, and that refusal stays ahead of every GPU call below.  The first
     * binding itself belongs after the degraded-frame handling: only an
     * eligible nonempty attempt -- a non-degraded frame that really has accepted
     * draws -- may claim the process emitter, so a frame discarded here can no
     * longer occupy it.  It is still only the attempt that binds: the sampler
     * writes and the per-quad skips further down may refuse every draw of that
     * frame and the emitter stays bound all the same. */
    if (g_emit_recorded && !pthread_equal(pthread_self(), g_emit_thread)) {
        tgp_degrade(TGP_REFUSE_THREAD,
                    "draw_queued on a thread other than the bound GPU emitter");
        return 0u;
    }
    g_frame_issued = true;
    if (g_frame_degraded) {
        g_dropped_draws += g_draw_count;
        g_draw_count = 0u;
        /* Every new entry is fully initialized by its producer. */
        return 0u;
    }
    if (!g_emit_recorded && g_draw_count != 0u) {
        g_emit_thread = pthread_self();
        g_emit_recorded = true;
    }
    for (i = 0u; i < g_draw_count; i++) {
        TgpDraw *draw = &g_draws[i];
        TitleFrameResult result;

        if (draw->kind == (uint32_t)TGP_KIND_GLYPH) {
            /* One ordered pass: a glyph run is emitted at exactly the place the original
             * consumer reached it, between the 2D quads around it. */
            TitleFrameGlyphDraw glyph;

            if (!g_glyph_enabled) {
                g_refused[TGP_SKIP_GLYPH_DISABLED]++;
                continue; /* the program pair was never enabled: skip, keep the frame */
            }
            if (!tgp_apply_sampler_on(&draw->glyph_texture, draw))
                continue; /* skip this run, keep the frame */
            memset(&glyph, 0, sizeof glyph);
            glyph.vertices = &g_glyph_vertices[draw->glyph_vertex_off];
            glyph.vertex_count = draw->glyph_vertex_count;
            glyph.indices = &g_glyph_indices[draw->glyph_index_off];
            glyph.index_count = draw->glyph_index_count;
            glyph.base_vertex = draw->glyph_base_vertex;
            glyph.particle_cb = draw->glyph_cbs.particle;
            glyph.view_proj = draw->glyph_cbs.view_proj;
            glyph.hdr_cb = draw->glyph_cbs.hdr;
            glyph.texture = &draw->glyph_texture;
            glyph.blend = draw->blend;
            glyph.clip = NULL; /* the accepted scissor is exactly the whole render target */
            result = title_frame_draw_glyph(&glyph, NULL);
            if (result.status != TITLE_FRAME_OK) {
                char what[96];

                (void)snprintf(what, sizeof what,
                               "title_frame_draw_glyph refused (status %ld native %d)",
                               (long)result.status, result.native_error);
                tgp_note(TGP_REFUSE_GLYPH_DRAW, what);
                tgp_log(what);
                /* Same rule as the 2D path: title_frame closed the scene, so nothing further is
                 * drawn into this frame and the writer must not draw the movie either. */
                g_frame_draw_refused = true;
                g_dropped_draws += g_draw_count - i;
                break;
            }
            issued++;
            g_issued_total++;
            g_glyph_issued++;
            continue;
        }

        if (draw->atlas) draw->texture = &draw->glyph_texture;
        if (!tgp_apply_sampler(draw)) continue;
        if (draw->strip_quads)
            result = title_frame_draw_gui_strip(&g_strip_vertices[draw->strip_offset],
                        draw->strip_quads, draw->texture, &draw->uniforms, draw->blend);
        else
            result = title_frame_draw_gui_2d(draw->vertices, draw->texture, &draw->uniforms,
                                             draw->blend, draw->primitive, NULL);
        if (result.status != TITLE_FRAME_OK) {
            char what[96];
            (void)snprintf(what, sizeof what,
                           "title_frame_draw_gui_2d refused (status %ld native %d)",
                           (long)result.status, result.native_error);
            tgp_note(TGP_REFUSE_DRAW, what);
            tgp_log(what);
            /* title_frame has already closed that scene: no further draw, and
             * the caller must not issue its own draw into this frame. */
            g_frame_draw_refused = true;
            g_dropped_draws += g_draw_count - i;
            break;
        }
        issued++;
        g_issued_total++;
    }
    g_draw_count = 0u;
    /* g_draw_count bounds access to the initialized prefix. */
    return issued;
}

static void tgp_release_all(bool gpu_quiesced) {
    uint32_t i;

    for (i = 0u; i < TITLE_GUI_PRESENT_MAX_DRAWS; i++) {
        TitleTextureBindingResult result;

        if (!g_leases[i].live) continue;
        result = title_texture_binding_release(g_leases[i].lease, gpu_quiesced);
        if (result.status != TITLE_TEXTURE_BINDING_OK)
            tgp_note_value(TGP_REFUSE_RELEASE, "title_texture_binding_release refused",
                           (long)result.status);
        g_leases[i].live = false;
        g_leases[i].rtexture = 0u;
        g_leases[i].low = 0u;
        g_leases[i].lease.slot = 0u;
        g_leases[i].lease.generation = 0u;
        g_leases[i].texture = NULL;
    }
    g_lease_count = 0u;
    {
        TitleTextureBindingResult result = title_texture_binding_collect(gpu_quiesced);
        if (result.status != TITLE_TEXTURE_BINDING_OK)
            tgp_note_value(TGP_REFUSE_COLLECT, "title_texture_binding_collect refused",
                           (long)result.status);
    }
}

static void tgp_reset_frame(void) {
    memset(&g_composite, 0, sizeof g_composite);
    g_strip_used = 0u;
    g_draw_count = 0u;
    g_2d_count = 0u;
    g_glyph_queued = 0u;
    g_glyph_vertex_used = 0u;
    g_glyph_index_used = 0u;
    g_glyph_expanded = 0u;
    g_lease_count = 0u;
    g_frame_open = false;
    g_frame_degraded = false;
    g_frame_issued = false;
    g_frame_draw_refused = false;
    g_thread_recorded = false;
    /* g_emit_recorded/g_emit_thread are deliberately NOT reset here: the GPU
     * emitter is a process-lifetime role (rule 10), so frame_done, drop and an
     * abnormal drop can never move it to another thread. */
    g_frame_queue_begin = 0u;
    g_frame_queue_known = false;
    g_frame_prepared = false;
    /* g_draw_count bounds access to the initialized prefix. */
    memset(g_leases, 0, sizeof g_leases);
}

void title_gui_present_frame_done(bool gpu_quiesced) {
    if (g_frame_open && !g_frame_degraded && !g_frame_issued && g_draw_count != 0u) {
        /* The caller ended the frame without asking for its queue: discard it,
         * never replay it into the next frame. */
        g_dropped_draws += g_draw_count;
        tgp_note(TGP_REFUSE_STATE, "frame ended with accepted draws that were never issued");
    }
    tgp_release_all(gpu_quiesced);
    tgp_reset_frame();
}

void title_gui_present_drop(bool gpu_quiesced) {
    if (g_frame_open && g_draw_count != 0u) g_dropped_draws += g_draw_count;
    tgp_release_all(gpu_quiesced);
    tgp_reset_frame();
}

const char *title_gui_present_last_error(void) {
    return g_last_error;
}
