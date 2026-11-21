/* Original textured GUI quad capture: see title_gui_capture.h for the proof
 * boundary.  This file only observes the reviewed AOT entries, always runs the
 * original function, and never creates a texture, frame or GXM object. */
#include "title_gui_capture.h"

#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

#include "aot_memory.h"
#include "rt.h"

#define TGC_SCOPE_GUEST 0xC4FEB4u
#define TGC_SUBMIT_GUEST 0xB3EFF4u
#define TGC_LR_SCOPE 0xC4FE48u
#define TGC_LR_SUBMIT 0xC50238u
#define TGC_RING_GOT 0x1A38EB8u
#define TGC_RING_CELL 0x232668Cu
#define TGC_TEXTURE_VPTR 0x19936DCu
#define TGC_SCOPE_MAX 4u

typedef struct {
    bool valid;
    uint32_t gui;
    uint32_t gui_ctx;
    uint32_t draw_ctx;
} TgcScope;

static __thread TgcScope t_scopes[TGC_SCOPE_MAX];
static __thread unsigned t_scope_depth;
static __thread unsigned t_scope_overflow;
static TitleGuiCaptureSink g_sink;
static void *g_sink_user;
static bool g_installed;
static atomic_uint g_sequence;

static bool tgc_add_u32(uint32_t a, uint32_t b, uint32_t *out) {
    uint64_t v = (uint64_t)a + (uint64_t)b;
    if (v > 0xFFFFFFFFu) return false;
    *out = (uint32_t)v;
    return true;
}

static bool tgc_read(uint32_t guest, uint32_t size, void *dst) {
    mhgu_aot_result r;
    if (guest == 0u || size == 0u) return false;
    if ((uint64_t)guest + (uint64_t)size > 0x100000000ull) return false;
    r = mhgu_aot_read(guest, size, dst);
    return r.status == MHGU_AOT_OK && r.bytes_completed == size;
}

static bool tgc_rd32(uint32_t base, uint32_t off, uint32_t *out) {
    uint32_t addr;
    if (!tgc_add_u32(base, off, &addr)) return false;
    return tgc_read(addr, 4u, out);
}

static bool tgc_rd8(uint32_t base, uint32_t off, uint8_t *out) {
    uint32_t addr;
    if (!tgc_add_u32(base, off, &addr)) return false;
    return tgc_read(addr, 1u, out);
}

static TgcScope *tgc_top(void) {
    return t_scope_depth == 0u ? NULL : &t_scopes[t_scope_depth - 1u];
}

static void tgc_publish(uint32_t gui, uint32_t gui_ctx, uint32_t draw,
                        uint32_t serial_before, uint32_t serial_after,
                        uint32_t state_raw) {
    TitleGuiSnapshot snap;
    TitleGuiCaptureSink sink;
    void *user;
    uint32_t off, gui_off, gui_c0, tag, selector, cell, ring, base, vaddr;
    uint32_t dti, tex, vptr, tex_d0, draw_2054, matrix_ptr = 0u, coord_ptr = 0u;
    uint32_t entry4 = 0u;
    uint8_t tag8, flags56;
    bool has_matrix = false;
    bool has_coord = false;

    memset(&snap, 0, sizeof snap);
    if (gui == 0u || gui_ctx == 0u || draw == 0u) return;
    if (!tgc_rd8(draw, 0x134u, &tag8) || tag8 != 0x18u) return;
    if (!tgc_rd32(draw, 0x138u, &off) || !tgc_rd32(gui, 0xBCu, &gui_off) ||
        off != gui_off) return;
    if (!tgc_rd32(gui, 0xC0u, &gui_c0) || (gui_c0 & 0x800000u) == 0u) return;
    if (!tgc_rd32(draw, 0x1D8u, &tag) || (tag & 0xFFFu) != 0xB18u) return;
    if (!tgc_rd32(draw, 0x168u, &selector)) return;
    if (!tgc_rd32(TGC_RING_GOT, 0u, &cell) || cell != TGC_RING_CELL) return;
    /* GOT -> cell 0x232668c -> ring state; ring+0xb0 is the vertex base. */
    if (!tgc_rd32(cell, 0u, &ring) || ring == 0u) return;
    if (!tgc_rd32(ring, 0xB0u, &base) || base == 0u) return;
    if (!tgc_add_u32(base, off, &vaddr)) return;
    if (!tgc_read(vaddr, (uint32_t)sizeof snap.vertices, snap.vertices)) return;
    if (!tgc_rd32(gui, 0x104u, &dti) || dti == 0u) return;
    if (!tgc_rd32(dti, 0x28u, &tex) || tex == 0u) return;
    if (!tgc_rd32(tex, 0u, &vptr) || vptr != TGC_TEXTURE_VPTR) return;
    if (!tgc_rd32(tex, 0xD0u, &tex_d0) || tex_d0 == 0u ||
        !tgc_rd32(draw, 0x2054u, &draw_2054) || tex_d0 != draw_2054) return;
    if (!tgc_rd8(gui, 0x56u, &flags56)) return;
    if ((flags56 & 0x40u) == 0u) {
        if (!tgc_rd32(draw, 0x18BCu, &matrix_ptr) || matrix_ptr == 0u) return;
        if (!tgc_read(matrix_ptr, (uint32_t)sizeof snap.matrix, snap.matrix)) return;
        has_matrix = true;
    }
    if (!tgc_rd32(dti, 4u, &entry4)) return;
    if ((entry4 & 4u) != 0u) {
        /* The original marks CBGUICoord required here; a partial read must not
         * publish a snapshot without the six floats it asked for. */
        if (!tgc_rd32(draw, 0x18DCu, &coord_ptr) || coord_ptr == 0u ||
            !tgc_read(coord_ptr, (uint32_t)sizeof snap.coord, snap.coord)) return;
        has_coord = true;
    }

    snap.guest_gui = gui;
    snap.guest_gui_ctx = gui_ctx;
    snap.guest_draw_ctx = draw;
    snap.guest_texture = tex;
    snap.guest_low_texture = tex_d0;
    snap.guest_vertices = vaddr;
    snap.vertex_base = base;
    snap.vertex_offset = off;
    snap.guest_matrix = has_matrix ? matrix_ptr : 0u;
    snap.guest_coord = has_coord ? coord_ptr : 0u;
    snap.shader_selector = (selector >> 8) & 0xFFu;
    snap.draw_serial = serial_before;
    snap.draw_serial_after = serial_after;
    snap.serial_low = serial_before & 0x7FFFu;
    snap.draw_state_raw = state_raw;
    snap.gui_flags56 = flags56;
    snap.has_matrix = has_matrix;
    snap.has_coord = has_coord;
    snap.sequence = atomic_fetch_add_explicit(&g_sequence, 1u, memory_order_relaxed) + 1u;

    sink = g_sink;
    user = g_sink_user;
    if (sink != NULL) sink(user, &snap);
}

static void tgc_scope_detour(Cpu *c) {
    bool pushed = false;
    if (t_scope_depth < TGC_SCOPE_MAX) {
        TgcScope *s = &t_scopes[t_scope_depth];
        uint32_t draw = 0u;
        s->valid = false;
        s->gui = c->r[0];
        s->gui_ctx = c->r[1];
        s->draw_ctx = 0u;
        if (c->r[14] == TGC_LR_SCOPE) {
            s->valid = s->gui != 0u && s->gui_ctx != 0u &&
                       tgc_rd32(s->gui_ctx, 4u, &draw) && draw != 0u;
            if (s->valid) s->draw_ctx = draw;
        }
        t_scope_depth++;
        pushed = true;
    } else {
        /* The parent frame is still live but cannot represent this subtree. */
        t_scope_overflow++;
    }
    fnhook_call_original(c, TGC_SCOPE_GUEST);
    if (pushed) t_scope_depth--;
    else t_scope_overflow--;
}

static void tgc_submit_detour(Cpu *c) {
    TgcScope *s = tgc_top();
    uint32_t draw = c->r[0];
    uint32_t before = 0u;
    uint32_t state = 0u;
    bool candidate = t_scope_overflow == 0u && s != NULL && s->valid &&
                     c->r[14] == TGC_LR_SUBMIT &&
                     c->r[1] == 4u && c->r[2] == 0u && draw == s->draw_ctx &&
                     tgc_rd32(draw, 0x6Cu, &before) &&
                     tgc_rd32(draw, 0x54u, &state);

    fnhook_call_original(c, TGC_SUBMIT_GUEST); /* never replace the submit */
    if (candidate) {
        uint32_t after = 0u;
        if (tgc_rd32(draw, 0x6Cu, &after) && after == before + 1u)
            tgc_publish(s->gui, s->gui_ctx, draw, before, after, state);
    }
}

bool title_gui_capture_install(TitleGuiCaptureSink sink, void *user) {
    uint32_t scope_detour;
    uint32_t submit_detour;

    if (g_installed) {
        g_sink = sink;
        g_sink_user = user;
        return true;
    }
    /* Both entries must already be recompiled functions and neither may be
     * owned by another hook; a chained hook is refused rather than guessed. */
    if (dispatch_lookup(TGC_SCOPE_GUEST) == NULL ||
        dispatch_lookup(TGC_SUBMIT_GUEST) == NULL ||
        fnhook_get(TGC_SCOPE_GUEST) != 0u ||
        fnhook_get(TGC_SUBMIT_GUEST) != 0u)
        return false;

    scope_detour = hle_register("<title_gui_capture_scope>", tgc_scope_detour);
    submit_detour = hle_register("<title_gui_capture_submit>", tgc_submit_detour);
    if (scope_detour == 0u || submit_detour == 0u) return false;

    if (!fnhook_set(TGC_SCOPE_GUEST, scope_detour)) return false;
    if (!fnhook_set(TGC_SUBMIT_GUEST, submit_detour)) {
        (void)fnhook_set(TGC_SCOPE_GUEST, 0u);
        return false;
    }

    atomic_store_explicit(&g_sequence, 0u, memory_order_relaxed);
    g_sink = sink;
    g_sink_user = user;
    g_installed = true;
    return true;
}

void title_gui_capture_set_sink(TitleGuiCaptureSink sink, void *user) {
    g_sink = sink;
    g_sink_user = user;
}

bool title_gui_capture_installed(void) {
    return g_installed;
}
