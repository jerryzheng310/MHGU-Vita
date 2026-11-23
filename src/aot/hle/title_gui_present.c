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
 *  2. RT receipt: rt.valid, rt.n == 1, rt.direct_texture_match == 1,
 *     state.window.valid, rt.color.valid, nonzero color width/height.
 *  3. Viewport receipt: fixed.viewport_valid and x == 0 && y == 0 && w/h equal
 *     the full RT color width/height.
 *  4. Scissor receipt: fixed.scissor_valid and exactly the same full RT
 *     rectangle; that case passes a NULL clip.  Any other scissor is refused
 *     (never approximated, never widened to the panel).
 *  5. ColorState: color_valid && logic_op == 3 && alpha_test == 8;
 *     color_blend_enable bit 0 selects OPAQUE(0) / SRC_ALPHA(1).  Both need
 *     channel_mask_valid && (channel_mask & 0xf) == 0xf.  SRC_ALPHA also
 *     needs blend_valid && srcC 5, dstC 6, srcA 2, dstA 6, eqC/eqA 1,
 *     advanced 0.  No other blend preset is mapped.
 *  6. DepthStencil: depth_stencil_valid && ds[1] == 0 && ds[3] == 0 &&
 *     (ds[0] == 0 || (ds[0] == 1 && ds[2] == 0)).  Polygon: polygon_valid &&
 *     poly[0] == 0 && poly[2] == 1 && poly[3] == 0.  Raw bytes, no enum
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
 * 10. Thread/queue: the enqueue thread is recorded; draw_queued must run on
 *     that thread or the whole frame is dropped.  At most
 *     TITLE_GUI_PRESENT_MAX_DRAWS (64) accepted draws per frame; an overflow
 *     degrades the frame and drops every queued draw (no half frame).
 *
 * The uniforms are copied from `tex` verbatim (matrix, world, proj, inv_size,
 * uv_rect -> rect, scale, ambient, uv_mode).  No CPU-side transform, colour
 * multiply or Y flip is applied anywhere: the title_frame GXP flips once.
 *
 * LEASE-DESCRIPTOR WRITE PREMISE.  The five sampler setters mutate the
 * SceGxmTexture returned by title_texture_binding_acquire().  That descriptor
 * is writable here only because the binding allows one lease per entry per
 * native frame and this unit runs on the single frame-owner thread; the unit
 * therefore holds at most one lease per entry, nobody else can observe that
 * descriptor, and each write happens immediately before the draw that samples
 * it.  If a second holder or a second thread ever exists, the descriptor must
 * be treated as const and this unit must not be used.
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
#include "../../platform/vita/title_texture_binding.h"

#include "aot_memory.h"
#include "rt.h"
#include "title_gui_capture.h"

/* Exact guest identities re-read immediately before the acquire. */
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
    TGP_REFUSE_QUEUE_FULL,  /* > 64 accepted draws: whole frame dropped */
    TGP_REFUSE_THREAD,      /* issue/draw_queued on a foreign thread */
    TGP_REFUSE_DEGRADED,    /* issue after the frame was already degraded */
    TGP_REFUSE_SAMPLER_SET, /* one of the real GXM sampler setters failed */
    TGP_REFUSE_DRAW,        /* title_frame_draw_gui_2d refused */
    TGP_REFUSE_RELEASE,     /* title_texture_binding_release refused */
    TGP_REFUSE_COLLECT,     /* title_texture_binding_collect refused */
    TGP_REFUSE_QUEUE_IDENTITY, /* a new queue_begin arrived for an emitted, not yet done frame */
    TGP_DROP_QUEUE_REPLACED,   /* whole undrawn frame dropped when queue_begin changed */
    TGP_REFUSE_FRAME_PREPARE,  /* frame prepare owner refused or is not installed: the whole frame never opens */
    TGP_REFUSE_COUNT
} TgpRefusal;

#define TGP_LEASE_NONE 0xFFFFFFFFu

typedef struct TgpDraw {
    TitleFrameGui2DVertex vertices[4];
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
} TgpDraw;

typedef struct TgpLease {
    bool live;
    uint32_t rtexture;
    uint32_t low;
    TitleTextureLease lease;
    const SceGxmTexture *texture;
} TgpLease;

static TgpDraw g_draws[TITLE_GUI_PRESENT_MAX_DRAWS];
static TgpLease g_leases[TITLE_GUI_PRESENT_MAX_DRAWS];
static uint32_t g_draw_count;
static uint32_t g_lease_count;
static bool g_frame_open;
static bool g_frame_degraded;
static bool g_frame_issued;
static bool g_frame_draw_refused;
static bool g_thread_recorded;
static pthread_t g_frame_thread;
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

static void tgp_release_all(bool gpu_quiesced);
static void tgp_reset_frame(void);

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
}

static void tgp_note_value(TgpRefusal code, const char *what, long value) {
    uint32_t n = ++g_refused[code];

    (void)snprintf(g_last_error, sizeof g_last_error,
                   "title_gui_present: %s (value %ld) [code %u, this code %u, queued %u, accepted %u, issued %u]",
                   what, value, (unsigned)code, (unsigned)n, (unsigned)g_draw_count,
                   (unsigned)g_queued_total, (unsigned)g_issued_total);
}

static void tgp_degrade(TgpRefusal code, const char *what) {
    tgp_note(code, what);
    g_dropped_draws += g_draw_count;
    g_frame_degraded = true;
    g_draw_count = 0u;
    g_frame_issued = true; /* a degraded frame is never issued, even after frame_done */
    memset(g_draws, 0, sizeof g_draws);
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

static bool tgp_accept_receipt(const TitleGuiIssue *issue, const TitleGuiTexture2D *tex,
                               TgpDraw *draw) {
    const TitleGuiLiveState *state = &issue->state;
    const TitleGuiFixedState *fixed = &state->fixed;
    const TitleGuiRenderTarget *rt = &state->rt;
    const TitleGuiSamplerState *sampler = &tex->source.sampler.state;
    SceGxmTextureAddrMode wrap_w;
    uint32_t i;

    /* 1. The captured Texture 2D plus its live recording state. */
    if (!state->valid || state->recording == 0u || state->recording_failed != 0u) {
        tgp_note(TGP_REFUSE_STATE, "live NVN recording state is not a clean recording");
        return false;
    }
    /* 2. Render target and acquired-window receipt. */
    if (rt->valid == 0u || rt->n != 1u || rt->direct_texture_match != 1u ||
        state->window.valid == 0u || rt->color.valid == 0u) {
        tgp_note(TGP_REFUSE_RT, "render target is not the single direct-matched acquired window");
        return false;
    }
    if (rt->color.width == 0u || rt->color.height == 0u) {
        tgp_note(TGP_REFUSE_RT, "render target width/height is zero");
        return false;
    }
    /* 3. Viewport must be the full render target. */
    if (fixed->viewport_valid == 0u || fixed->viewport_x != 0 || fixed->viewport_y != 0 ||
        (uint32_t)fixed->viewport_w != rt->color.width ||
        (uint32_t)fixed->viewport_h != rt->color.height) {
        tgp_note(TGP_REFUSE_VIEWPORT, "viewport is not (0,0,rt.width,rt.height)");
        return false;
    }
    /* 4. Scissor must be exactly the same full rectangle; anything else is
     * refused, never approximated and never widened to the panel. */
    if (fixed->scissor_valid == 0u || fixed->scissor_x != 0 || fixed->scissor_y != 0 ||
        (uint32_t)fixed->scissor_w != rt->color.width ||
        (uint32_t)fixed->scissor_h != rt->color.height) {
        tgp_note(TGP_REFUSE_SCISSOR, "scissor is not the full render target");
        return false;
    }
    /* 5. ColorState and the exact blend preset. */
    if (fixed->color_valid == 0u || fixed->color_logic_op != 3u || fixed->color_alpha_test != 8u) {
        tgp_note(TGP_REFUSE_COLOR, "ColorState logic op / alpha test is not 3 / 8");
        return false;
    }
    if (fixed->channel_mask_valid == 0u || (fixed->channel_mask & 0xFu) != 0xFu) {
        tgp_note(TGP_REFUSE_COLOR, "channel mask is missing or not the full RT0 mask");
        return false;
    }
    if ((fixed->color_blend_enable & 1u) != 0u) {
        draw->blend = TITLE_FRAME_BLEND_SRC_ALPHA;
        if (fixed->blend_valid == 0u || fixed->blend_src_color != 5u ||
            fixed->blend_dst_color != 6u || fixed->blend_src_alpha != 2u ||
            fixed->blend_dst_alpha != 6u || fixed->blend_eq_color != 1u ||
            fixed->blend_eq_alpha != 1u || fixed->blend_advanced != 0u) {
            tgp_note(TGP_REFUSE_BLEND, "blend record is not the proven 5/6 2/6 1/1 advanced 0 preset");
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
    if (fixed->polygon_valid == 0u || fixed->polygon[0] != 0u || fixed->polygon[2] != 1u ||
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
    /* 9. Vertices: exact 24-byte source cells, finite floats, R8G8B8A8. */
    for (i = 0u; i < 4u; i++) {
        const TitleGuiVertex *v = &tex->source.vertices[i];
        if (!isfinite(v->x) || !isfinite(v->y) || !isfinite(v->z) || !isfinite(v->u) ||
            !isfinite(v->v)) {
            tgp_note_value(TGP_REFUSE_VERTEX, "non-finite vertex float at vertex", (long)i);
            return false;
        }
        draw->vertices[i].xyz[0] = v->x;
        draw->vertices[i].xyz[1] = v->y;
        draw->vertices[i].xyz[2] = v->z;
        draw->vertices[i].rgba[0] = (float)(v->packed_color & 0xFFu) * (1.0f / 255.0f);
        draw->vertices[i].rgba[1] = (float)((v->packed_color >> 8) & 0xFFu) * (1.0f / 255.0f);
        draw->vertices[i].rgba[2] = (float)((v->packed_color >> 16) & 0xFFu) * (1.0f / 255.0f);
        draw->vertices[i].rgba[3] = (float)((v->packed_color >> 24) & 0xFFu) * (1.0f / 255.0f);
        draw->vertices[i].uv[0] = v->u;
        draw->vertices[i].uv[1] = v->v;
    }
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
    tgp_note(code, reason);
    tgp_release_all(gpu_quiesced);
    tgp_reset_frame();
}

static void tgp_enqueue(const TitleGuiIssue *issue) {
    TitleGuiTexture2D tex;
    TgpDraw draw;
    SceGxmTexture *texture = NULL;

    /* 10. Thread/queue: the enqueue thread was recorded by the sink; a
     * degraded frame, an issue after the queue was emitted, or a queue
     * overflow (more than 64 accepted draws) refuses/drops instead of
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
    if (g_draw_count >= TITLE_GUI_PRESENT_MAX_DRAWS) {
        tgp_degrade(TGP_REFUSE_QUEUE_FULL, "queue overflow: whole frame dropped");
        return;
    }
    memset(&tex, 0, sizeof tex);
    if (!title_gui_capture_texture2d(issue, &tex)) {
        tgp_note(TGP_REFUSE_ISSUE, "not the exact borrowed GUI Texture 2D issue");
        return;
    }
    memset(&draw, 0, sizeof draw);
    if (!tgp_accept_receipt(issue, &tex, &draw)) return;
    if (tgp_lease_for(&tex, &texture) == TGP_LEASE_NONE) return;
    draw.texture = texture;
    g_draws[g_draw_count] = draw;
    g_draw_count++;
    g_queued_total++;
}

void title_gui_present_issue_sink(void *user, const TitleGuiIssue *issue) {
    (void)user;
    if (issue == NULL) {
        tgp_note(TGP_REFUSE_ISSUE, "NULL issue pointer");
        return;
    }
    if (!g_frame_open) {
        if (!tgp_open_frame(issue->queue_begin)) return;
    } else if (!g_thread_recorded || !pthread_equal(pthread_self(), g_frame_thread)) {
        tgp_degrade(TGP_REFUSE_THREAD, "issue arrived on a thread other than the frame owner");
        return;
    } else if (!g_frame_queue_known || issue->queue_begin != g_frame_queue_begin) {
        if (!g_frame_issued) {
            /* Another original frame's sorted queue is being filled while this
             * frame's accepted draws were never emitted (the original present
             * was skipped, or the frame never reached this unit).  Drop the
             * whole undrawn frame first.  None of its draws was submitted to
             * the GPU, so gpu_quiesced=true is the honest claim and every lease
             * is released exactly once here, before the new frame opens. */
            tgp_log("queue_begin changed before draw_queued: dropped the undrawn frame");
            tgp_abandon_frame(true, TGP_DROP_QUEUE_REPLACED,
                              "new queue_begin before draw_queued: undrawn frame dropped");
            if (!tgp_open_frame(issue->queue_begin)) return;
        } else {
            /* The emitted frame has not been frame_done'd yet, so its leases may
             * still be named by submitted GPU work: never release them early.
             * Refuse only this issue instead of opening a second frame. */
            tgp_note(TGP_REFUSE_QUEUE_IDENTITY,
                     "queue_begin changed before frame_done of the emitted frame");
            tgp_log("refused an issue from a new queue_begin while the emitted frame awaited frame_done");
            return;
        }
    }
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
           g_draw_count != 0u;
}

static bool tgp_apply_sampler(const TgpDraw *draw) {
    int rc;

    rc = sceGxmTextureSetMinFilter(draw->texture, draw->min_filter);
    if (rc != 0) {
        tgp_note_value(TGP_REFUSE_SAMPLER_SET, "sceGxmTextureSetMinFilter failed", (long)rc);
        return false;
    }
    rc = sceGxmTextureSetMagFilter(draw->texture, draw->mag_filter);
    if (rc != 0) {
        tgp_note_value(TGP_REFUSE_SAMPLER_SET, "sceGxmTextureSetMagFilter failed", (long)rc);
        return false;
    }
    /* GXM only has enabled/disabled mip filtering; the reference's mipmap
     * mode is collapsed to that single bit (see tgp_map_min_filter). */
    rc = sceGxmTextureSetMipFilter(draw->texture, draw->mip_filter);
    if (rc != 0) {
        tgp_note_value(TGP_REFUSE_SAMPLER_SET, "sceGxmTextureSetMipFilter failed", (long)rc);
        return false;
    }
    rc = sceGxmTextureSetUAddrMode(draw->texture, draw->u_addr);
    if (rc != 0) {
        tgp_note_value(TGP_REFUSE_SAMPLER_SET, "sceGxmTextureSetUAddrMode failed", (long)rc);
        return false;
    }
    rc = sceGxmTextureSetVAddrMode(draw->texture, draw->v_addr);
    if (rc != 0) {
        tgp_note_value(TGP_REFUSE_SAMPLER_SET, "sceGxmTextureSetVAddrMode failed", (long)rc);
        return false;
    }
    return true;
}

uint32_t title_gui_present_draw_queued(void) {
    uint32_t issued = 0u;
    uint32_t i;

    if (!g_frame_open) {
        tgp_note(TGP_REFUSE_STATE, "draw_queued without an open frame");
        return 0u;
    }
    if (g_frame_issued) return 0u;
    if (!g_thread_recorded || !pthread_equal(pthread_self(), g_frame_thread)) {
        tgp_degrade(TGP_REFUSE_THREAD, "draw_queued on a thread other than the frame owner");
        return 0u;
    }
    g_frame_issued = true;
    if (g_frame_degraded) {
        g_dropped_draws += g_draw_count;
        g_draw_count = 0u;
        memset(g_draws, 0, sizeof g_draws);
        return 0u;
    }
    for (i = 0u; i < g_draw_count; i++) {
        TgpDraw *draw = &g_draws[i];
        TitleFrameResult result;

        if (!tgp_apply_sampler(draw)) continue; /* skip this quad, keep the frame */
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
    memset(g_draws, 0, sizeof g_draws);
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
    g_draw_count = 0u;
    g_lease_count = 0u;
    g_frame_open = false;
    g_frame_degraded = false;
    g_frame_issued = false;
    g_frame_draw_refused = false;
    g_thread_recorded = false;
    g_frame_queue_begin = 0u;
    g_frame_queue_known = false;
    g_frame_prepared = false;
    memset(g_draws, 0, sizeof g_draws);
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
