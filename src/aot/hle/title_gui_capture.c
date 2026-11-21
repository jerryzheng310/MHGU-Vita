/* Original textured GUI quad: observe the submit at 0xb3eff4 and the consumption at
 * 0xdbe9c8.  The two ends are independent observations; this module does not pair them.
 *
 * Evidence boundary.  The reviewed absolute guest addresses below are MHGU 1.4.0 main
 * addresses from the static disassembly evidence (title-gui-original-queue-sort,
 * title-gui-exact-capture-writers, title-gui-drawarrays-identity).  Every detour calls the
 * original function; nothing here creates a frame, a GXM object, an NVN translation or a
 * file, and nothing installs itself from boot.
 *
 * Recording.  0xc4feb4 is scoped only for the original texture draw's LR 0xc4fe48.  Its
 * 0xb3eff4 submit is accepted only for that draw context, LR 0xc50238 and (r1, r2) = (4, 0).
 * Before the submit only ctx+0x6c, ctx+0x40, ctx+0x3c and ctx+0x54 are read.  After the
 * original returns both counters must be old+1, the queue base must be unchanged, and the
 * 8-byte slot at queue_base + old_count*8 is read for the first time.  Its word 1 is the
 * command pointer b3f0fc writes and word 0 is the original sort key.  The slot is never read
 * before the submit, so no previous frame's command can be reported as this submit's.  The
 * first 0x1c bytes of that command are kept only when bits16..19 are 0, bits0..14 equal the
 * old serial's low 15 bits, and +0x14/+0x18 are 4/0.  The queue's word 0 is a sort key, not a
 * submission order; only the after-submit words are reported.
 *
 * Identity.  The original texture is the exact TGUI tag 0xd7376b18 at draw+0x1d8 and selector
 * 1.  The latter is the value c4fd88 reads through GOT 0x1a3efb4 -> 0x1992628 +4.  The
 * reviewed rTexture vptr 0x19936dc, its nonzero +0xd0 and its equality with draw+0x2054 are
 * still required, as are the ring flag/cell/vertex chain and the four 24-byte vertices.
 *
 * Matrix and coord.  draw+0x18bc is read for both original writers: c4eb9c (gui+0x56 bit
 * 0x40 clear, with z offset) and c3e3b0 (bit set, no z offset).  That copy is the original's
 * current writer copy, not evidence that an execution side is bound to it.  The coord buffer
 * is read only when the original DTI entry+4 bit 0x4 requests it; a failed requested read
 * rejects the snapshot.  No colour, blend or UV-shader value is derived.
 *
 * Consumption.  0xdbe9c8 is scoped only for the main consumer LR 0xdbe718; r0 is the
 * renderer and [renderer+0x94] is its original command buffer.  The scope is TLS and bounded
 * to four nested calls, and a nested call never falls back to a parent scope.  At that LR the
 * original one-frame queue interval is read as the original does at dbea08..dbea4c:
 * slot = (u32 [renderer+0x33f4c]) ^ (u8 [renderer+0x1f]) and only 0/1 is accepted; queue
 * base = [renderer+0x43bb10+slot*4]; item count = [renderer+0x43bb18+slot*4]; queue end =
 * base + count*8 in u64.  An unread, empty or overflowing interval rejects the observation.
 * The queue is not scanned and the command pointer is not a queue-slot address.  The nvn.c
 * HLE only calls title_gui_capture_observe_draw_arrays() for the exact LR 0xdc0150, passing
 * guest cmd buffer, mode, first, count and the original command pointer in R11 (never R5,
 * which the consumer overwrites).  The called HLE cell 0x1b1fcd0 is the one a685e4 registers
 * under the nvnCommandBufferDrawArrays name, and dc014c is its reviewed blx r7.  The issue is
 * only a candidate observation of that original call; it is not matched to a snapshot and is
 * not by itself GUI success or a GPU draw.
 */
#include "title_gui_capture.h"

#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

#include "aot_memory.h"
#include "rt.h"

/* Original guest entries and the reviewed return addresses. */
#define TGC_SCOPE_GUEST 0xC4FEB4u
#define TGC_SUBMIT_GUEST 0xB3EFF4u
#define TGC_CONSUMER_GUEST 0xDBE9C8u
#define TGC_LR_SCOPE 0xC4FE48u
#define TGC_LR_SUBMIT 0xC50238u
#define TGC_LR_CONSUMER 0xDBE718u

/* Original renderer queue selection and tables read in the 0xdbe9c8 scope at
 * 0xdbea08..0xdbea4c.  Slot is the xor of the u32 word and the u8 byte; only 0/1 are
 * accepted.  The base and item-count tables are indexed by slot*4. */
#define TGC_QUEUE_SLOT_WORD 0x33F4Cu
#define TGC_QUEUE_SLOT_MIX 0x1Fu
#define TGC_QUEUE_BASE_TABLE 0x43BB10u
#define TGC_QUEUE_COUNT_TABLE 0x43BB18u

/* Original data addresses used by the reviewed texture path. */
#define TGC_RING_GOT 0x1A38EB8u
#define TGC_RING_CELL 0x232668Cu
#define TGC_TEXTURE_VPTR 0x19936DCu
#define TGC_TGUI_TAG 0xD7376B18u
#define TGC_SELECTOR_GOT 0x1A3EFB4u
#define TGC_SELECTOR_CELL 0x1992628u
#define TGC_MATRIX_WRITER_Z 0xC4EB9Cu
#define TGC_MATRIX_WRITER_NO_Z 0xC3E3B0u

/* Exact instruction words checked before any hook is installed.  These are the original BLs
 * into the three entries plus the original BLX r7 at 0xdc014c; the two entry words are the
 * already-reviewed consecutive prologues. */
#define TGC_WORD_BL_SCOPE 0xEB00001Au       /* 0xc4fe44 bl 0xc4feb4 */
#define TGC_WORD_SCOPE_ENTRY 0xE92D4FF0u    /* 0xc4feb4 push {r4-r11,lr} */
#define TGC_WORD_BL_SUBMIT 0xEBFBBB6Eu      /* 0xc50234 bl 0xb3eff4 */
#define TGC_WORD_SUBMIT_ENTRY 0xE92D4070u   /* 0xb3eff4 push {r4,r5,r6,lr} */
#define TGC_WORD_BL_CONSUMER 0xEB0000ABu    /* 0xdbe714 bl 0xdbe9c8 */
#define TGC_WORD_CONSUMER_ENTRY 0xE92D4FF0u /* 0xdbe9c8 push {r4-r11,lr} */
#define TGC_WORD_DRAW_BLX_R7 0xE12FFF37u    /* 0xdc014c blx r7 */

#define TGC_SCOPE_MAX 4u
#define TGC_CONSUMER_MAX 4u

typedef struct {
    bool valid;
    uint32_t gui;
    uint32_t gui_ctx;
    uint32_t draw_ctx;
} TgcScope;

typedef struct {
    bool valid;
    uint32_t renderer;
    uint32_t cmd_buffer;
    uint32_t queue_begin;
    uint32_t queue_end;
} TgcConsumer;

typedef struct {
    uint32_t serial_before;
    uint32_t serial_after;
    uint32_t count_before;
    uint32_t count_after;
    uint32_t state_raw;
    uint32_t queue_base;
    uint32_t queue_entry;
} TgcSubmit;

static __thread TgcScope t_scopes[TGC_SCOPE_MAX];
static __thread unsigned t_scope_depth;
static __thread unsigned t_scope_overflow;

static __thread TgcConsumer t_consumers[TGC_CONSUMER_MAX];
static __thread unsigned t_consumer_depth;
static __thread unsigned t_consumer_overflow;

static TitleGuiCaptureSink g_sink;
static TitleGuiIssueSink g_issue_sink;
static void *g_user;
static bool g_installed;
static atomic_uint g_sequence;
static atomic_uint g_issue_sequence;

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

static TgcConsumer *tgc_consumer_top(void) {
    return t_consumer_depth == 0u ? NULL : &t_consumers[t_consumer_depth - 1u];
}

static void tgc_publish(const TgcScope *scope, const TgcSubmit *submit, uint32_t sort_key,
                        uint32_t command,
                        const uint32_t command_words[TITLE_GUI_COMMAND_WORDS]) {
    TitleGuiSnapshot snap;
    TitleGuiCaptureSink sink;
    void *user;
    uint32_t off, gui_off, gui_c0, tag, selector, cell, ring, base, vaddr;
    uint32_t selector_cell, selector_value;
    uint32_t dti, tex, vptr, tex_d0, draw_2054, matrix_ptr, coord_ptr = 0u;
    uint32_t entry4 = 0u;
    uint8_t tag8, flags56;
    bool has_coord = false;
    unsigned i;

    /* The submitted command ABI: kind bits16..19 = 0, low 15-bit serial match, count 4,
     * first 0.  The consumer checks its own read against the same reviewed ABI. */
    if (command == 0u) return;
    if ((command_words[0] & 0x000F0000u) != 0u) return;
    if ((command_words[0] & 0x7FFFu) != (submit->serial_before & 0x7FFFu)) return;
    if (command_words[5] != 4u || command_words[6] != 0u) return;

    memset(&snap, 0, sizeof snap);
    if (scope->gui == 0u || scope->gui_ctx == 0u || scope->draw_ctx == 0u) return;
    if (!tgc_rd8(scope->draw_ctx, 0x134u, &tag8) || tag8 != 0x18u) return;
    if (!tgc_rd32(scope->draw_ctx, 0x138u, &off) ||
        !tgc_rd32(scope->gui, 0xBCu, &gui_off) || off != gui_off)
        return;
    if (!tgc_rd32(scope->gui, 0xC0u, &gui_c0) || (gui_c0 & 0x800000u) == 0u) return;

    /* Exact texture identity: c4fdc8 writes 0xd7376b18 at draw+0x1d8 and c4fd88 reads
     * GOT 0x1a3efb4 -> 0x1992628 +4 = 1 (the second MFX 0xb18/TGUI pass).  The low
     * 0xb18 tag family alone is not the textured GUI. */
    if (!tgc_rd32(scope->draw_ctx, 0x1D8u, &tag) || tag != TGC_TGUI_TAG) return;
    if (!tgc_rd32(scope->draw_ctx, 0x168u, &selector)) return;
    if (!tgc_rd32(TGC_SELECTOR_GOT, 0u, &selector_cell) ||
        selector_cell != TGC_SELECTOR_CELL)
        return;
    if (!tgc_rd32(selector_cell, 4u, &selector_value) || selector_value != 1u) return;
    if (((selector >> 8) & 0xFFu) != selector_value) return;

    if (!tgc_rd32(TGC_RING_GOT, 0u, &cell) || cell != TGC_RING_CELL) return;
    /* GOT -> cell 0x232668c -> ring state; ring+0xb0 is the vertex base. */
    if (!tgc_rd32(cell, 0u, &ring) || ring == 0u) return;
    if (!tgc_rd32(ring, 0xB0u, &base) || base == 0u) return;
    if (!tgc_add_u32(base, off, &vaddr)) return;
    if (!tgc_read(vaddr, (uint32_t)sizeof snap.vertices, snap.vertices)) return;

    if (!tgc_rd32(scope->gui, 0x104u, &dti) || dti == 0u) return;
    if (!tgc_rd32(dti, 0x28u, &tex) || tex == 0u) return;
    if (!tgc_rd32(tex, 0u, &vptr) || vptr != TGC_TEXTURE_VPTR) return;
    if (!tgc_rd32(tex, 0xD0u, &tex_d0) || tex_d0 == 0u) return;
    if (!tgc_rd32(scope->draw_ctx, 0x2054u, &draw_2054) || tex_d0 != draw_2054) return;

    if (!tgc_rd8(scope->gui, 0x56u, &flags56)) return;

    /* Both original writers put the 64-byte matrix address in [draw+0x18bc].  Reading it
     * here records the original's current writer copy; it does not bind the execution side. */
    if (!tgc_rd32(scope->draw_ctx, 0x18BCu, &matrix_ptr) || matrix_ptr == 0u) return;
    if (!tgc_read(matrix_ptr, (uint32_t)sizeof snap.matrix, snap.matrix)) return;

    if (!tgc_rd32(dti, 4u, &entry4)) return;
    if ((entry4 & 4u) != 0u) {
        /* The original marks CBGUICoord required here; a partial read must not publish a
         * snapshot without the six floats it asked for. */
        if (!tgc_rd32(scope->draw_ctx, 0x18DCu, &coord_ptr) || coord_ptr == 0u ||
            !tgc_read(coord_ptr, (uint32_t)sizeof snap.coord, snap.coord))
            return;
        has_coord = true;
    }

    snap.guest_gui = scope->gui;
    snap.guest_gui_ctx = scope->gui_ctx;
    snap.guest_draw_ctx = scope->draw_ctx;
    snap.guest_texture = tex;
    snap.guest_low_texture = tex_d0;
    snap.guest_texture_tag = tag;
    snap.guest_vertices = vaddr;
    snap.vertex_base = base;
    snap.vertex_offset = off;
    snap.guest_matrix = matrix_ptr;
    snap.guest_coord = has_coord ? coord_ptr : 0u;
    snap.shader_selector = selector_value;
    snap.matrix_writer = (flags56 & 0x40u) != 0u ? TGC_MATRIX_WRITER_NO_Z
                                                 : TGC_MATRIX_WRITER_Z;
    snap.draw_serial = submit->serial_before;
    snap.draw_serial_after = submit->serial_after;
    snap.serial_low = submit->serial_before & 0x7FFFu;
    snap.draw_state_raw = submit->state_raw;
    snap.gui_flags56 = flags56;
    snap.queue_base = submit->queue_base;
    snap.queue_entry = submit->queue_entry;
    snap.queue_count = submit->count_before;
    snap.queue_count_after = submit->count_after;
    snap.queue_sort_key = sort_key;
    snap.guest_command = command;
    for (i = 0; i < TITLE_GUI_COMMAND_WORDS; i++) snap.command_words[i] = command_words[i];
    snap.has_matrix = true;
    snap.has_coord = has_coord;
    snap.sequence = atomic_fetch_add_explicit(&g_sequence, 1u, memory_order_relaxed) + 1u;

    /* The sink borrows the snapshot only for the callback; no record is retained. */
    sink = g_sink;
    user = g_user;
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

static bool tgc_submit_begin(uint32_t draw, TgcSubmit *submit) {
    uint32_t serial, count, state, base;
    uint64_t entry;

    if (!tgc_rd32(draw, 0x6Cu, &serial) || serial == 0xFFFFFFFFu) return false;
    if (!tgc_rd32(draw, 0x40u, &count) || count == 0xFFFFFFFFu) return false;
    if (!tgc_rd32(draw, 0x3Cu, &base) || base == 0u) return false;
    entry = (uint64_t)base + (uint64_t)count * 8u;
    if (entry + 8u > 0x100000000ull) return false;
    if (!tgc_rd32(draw, 0x54u, &state)) return false;

    submit->serial_before = serial;
    submit->count_before = count;
    submit->state_raw = state;
    submit->queue_base = base;
    submit->queue_entry = (uint32_t)entry;
    return true;
}

static void tgc_submit_finish(const TgcScope *scope, TgcSubmit *submit) {
    uint32_t serial_after, count_after, base_after;
    uint32_t entry_after[2];
    uint32_t sort_key, command;
    uint32_t command_words[TITLE_GUI_COMMAND_WORDS];

    memset(entry_after, 0, sizeof entry_after);
    memset(command_words, 0, sizeof command_words);

    /* Both counters are required to have advanced by exactly one, and the queue base must not
     * have moved under the observed slot address. */
    if (!tgc_rd32(scope->draw_ctx, 0x6Cu, &serial_after) ||
        serial_after != submit->serial_before + 1u)
        return;
    if (!tgc_rd32(scope->draw_ctx, 0x40u, &count_after) ||
        count_after != submit->count_before + 1u)
        return;
    if (!tgc_rd32(scope->draw_ctx, 0x3Cu, &base_after) || base_after != submit->queue_base)
        return;
    if (!tgc_read(submit->queue_entry, 8u, entry_after)) return;

    sort_key = entry_after[0];
    command = entry_after[1];
    if (command == 0u) return;
    if (!tgc_read(command, (uint32_t)sizeof command_words, command_words)) return;

    submit->serial_after = serial_after;
    submit->count_after = count_after;
    tgc_publish(scope, submit, sort_key, command, command_words);
}

static void tgc_submit_detour(Cpu *c) {
    TgcScope *s = tgc_top();
    TgcSubmit submit;
    uint32_t draw = c->r[0];
    bool candidate = false;

    memset(&submit, 0, sizeof submit);
    if (t_scope_overflow == 0u && s != NULL && s->valid && c->r[14] == TGC_LR_SUBMIT &&
        c->r[1] == 4u && c->r[2] == 0u && draw == s->draw_ctx &&
        tgc_submit_begin(draw, &submit))
        candidate = true;

    fnhook_call_original(c, TGC_SUBMIT_GUEST); /* never replace the submit */
    if (candidate) tgc_submit_finish(s, &submit);
}

static bool tgc_queue_interval(uint32_t renderer, uint32_t *begin, uint32_t *end) {
    uint32_t slot, base = 0u, items = 0u;
    uint8_t mix = 0u;
    uint64_t stop;

    /* The original at 0xdbea08..0xdbea4c xor-selects slot 0/1, then its base and item-count
     * table entries.  Only that range is reported; the queue is never scanned. */
    if (!tgc_rd32(renderer, TGC_QUEUE_SLOT_WORD, &slot) ||
        !tgc_rd8(renderer, TGC_QUEUE_SLOT_MIX, &mix))
        return false;
    slot ^= (uint32_t)mix;
    if (slot > 1u) return false;
    if (!tgc_rd32(renderer, TGC_QUEUE_BASE_TABLE + slot * 4u, &base) || base == 0u)
        return false;
    if (!tgc_rd32(renderer, TGC_QUEUE_COUNT_TABLE + slot * 4u, &items) || items == 0u)
        return false;
    stop = (uint64_t)base + (uint64_t)items * 8u;
    if (stop > 0xFFFFFFFFu) return false;
    *begin = base;
    *end = (uint32_t)stop;
    return true;
}

static void tgc_consumer_detour(Cpu *c) {
    bool pushed = false;
    if (t_consumer_depth < TGC_CONSUMER_MAX) {
        TgcConsumer *s = &t_consumers[t_consumer_depth];
        uint32_t cmdbuf = 0u;
        s->valid = false;
        s->renderer = c->r[0];
        s->cmd_buffer = 0u;
        s->queue_begin = 0u;
        s->queue_end = 0u;
        if (c->r[14] == TGC_LR_CONSUMER && s->renderer != 0u) {
            /* The original loads the same field into r8 at 0xdbe9e8 and passes it as r0 to
             * the draw call; a missing buffer cannot represent the original call. */
            if (tgc_rd32(s->renderer, 0x94u, &cmdbuf) && cmdbuf != 0u &&
                tgc_queue_interval(s->renderer, &s->queue_begin, &s->queue_end)) {
                s->cmd_buffer = cmdbuf;
                s->valid = true;
            }
        }
        t_consumer_depth++;
        pushed = true;
    } else {
        /* A deeper consumer never borrows the parent's renderer or command buffer. */
        t_consumer_overflow++;
    }
    fnhook_call_original(c, TGC_CONSUMER_GUEST);
    if (pushed) t_consumer_depth--;
    else t_consumer_overflow--;
}

void title_gui_capture_observe_draw_arrays(uint32_t cmd_buffer, uint32_t mode, uint32_t first,
                                           uint32_t count, uint32_t command) {
    const TgcConsumer *scope;
    TitleGuiIssue issue;
    TitleGuiIssueSink sink;
    void *user;
    uint32_t words[TITLE_GUI_COMMAND_WORDS];

    memset(words, 0, sizeof words);
    if (!g_installed) return;
    if (t_consumer_overflow != 0u) return;
    scope = tgc_consumer_top();
    if (scope == NULL || !scope->valid) return;
    /* [renderer+0x94] captured at consumer entry must be the cmd buffer the original passed
     * to nvnCommandBufferDrawArrays. */
    if (cmd_buffer == 0u || cmd_buffer != scope->cmd_buffer) return;
    if (command == 0u || first != 0u || count != 4u) return;

    sink = g_issue_sink;
    user = g_user;
    if (sink == NULL) return;
    if (!tgc_read(command, (uint32_t)sizeof words, words)) return;
    if ((words[0] & 0x000F0000u) != 0u) return;
    if (words[5] != 4u || words[6] != 0u) return;

    /* Independent original-semantic candidate: the queue interval is the original frame's
     * sort input, not a match against a snapshot. */
    memset(&issue, 0, sizeof issue);
    issue.renderer = scope->renderer;
    issue.cmd_buffer = cmd_buffer;
    issue.command = command;
    issue.mode = mode;
    issue.first = first;
    issue.count = count;
    memcpy(issue.command_words, words, sizeof issue.command_words);
    issue.serial_low = words[0] & 0x7FFFu;
    issue.queue_begin = scope->queue_begin;
    issue.queue_end = scope->queue_end;
    issue.sequence = atomic_fetch_add_explicit(&g_issue_sequence, 1u, memory_order_relaxed) + 1u;
    sink(user, &issue);
}

static bool tgc_word_is(uint32_t guest, uint32_t expected) {
    uint32_t word = 0u;
    return tgc_read(guest, 4u, &word) && word == expected;
}

static bool tgc_preflight(void) {
    if (!tgc_word_is(0xC4FE44u, TGC_WORD_BL_SCOPE)) return false;
    if (!tgc_word_is(0xC4FEB4u, TGC_WORD_SCOPE_ENTRY)) return false;
    if (!tgc_word_is(0xC50234u, TGC_WORD_BL_SUBMIT)) return false;
    if (!tgc_word_is(0xB3EFF4u, TGC_WORD_SUBMIT_ENTRY)) return false;
    if (!tgc_word_is(0xDBE714u, TGC_WORD_BL_CONSUMER)) return false;
    if (!tgc_word_is(0xDBE9C8u, TGC_WORD_CONSUMER_ENTRY)) return false;
    if (!tgc_word_is(0xDC014Cu, TGC_WORD_DRAW_BLX_R7)) return false;
    return true;
}

bool title_gui_capture_install(TitleGuiCaptureSink sink, TitleGuiIssueSink issue_sink, void *user) {
    uint32_t scope_detour;
    uint32_t submit_detour;
    uint32_t consumer_detour;

    if (g_installed) {
        g_sink = sink;
        g_issue_sink = issue_sink;
        g_user = user;
        return true;
    }

    /* Preflight every original entry and the exact draw-call return site before registering
     * or hooking anything. */
    if (!tgc_preflight()) return false;
    if (dispatch_lookup(TGC_SCOPE_GUEST) == NULL || dispatch_lookup(TGC_SUBMIT_GUEST) == NULL ||
        dispatch_lookup(TGC_CONSUMER_GUEST) == NULL)
        return false;
    if (fnhook_get(TGC_SCOPE_GUEST) != 0u || fnhook_get(TGC_SUBMIT_GUEST) != 0u ||
        fnhook_get(TGC_CONSUMER_GUEST) != 0u)
        return false;

    scope_detour = hle_register("<title_gui_capture_scope>", tgc_scope_detour);
    submit_detour = hle_register("<title_gui_capture_submit>", tgc_submit_detour);
    consumer_detour = hle_register("<title_gui_capture_consumer>", tgc_consumer_detour);
    if (scope_detour == 0u || submit_detour == 0u || consumer_detour == 0u) return false;

    if (!fnhook_set(TGC_SCOPE_GUEST, scope_detour)) return false;
    if (!fnhook_set(TGC_SUBMIT_GUEST, submit_detour)) {
        (void)fnhook_set(TGC_SCOPE_GUEST, 0u);
        return false;
    }
    if (!fnhook_set(TGC_CONSUMER_GUEST, consumer_detour)) {
        (void)fnhook_set(TGC_SUBMIT_GUEST, 0u);
        (void)fnhook_set(TGC_SCOPE_GUEST, 0u);
        return false;
    }

    atomic_store_explicit(&g_sequence, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_issue_sequence, 0u, memory_order_relaxed);
    g_sink = sink;
    g_issue_sink = issue_sink;
    g_user = user;
    g_installed = true;
    return true;
}

void title_gui_capture_set_sink(TitleGuiCaptureSink sink, void *user) {
    g_sink = sink;
    g_user = user;
}

void title_gui_capture_set_issue_sink(TitleGuiIssueSink issue_sink) {
    g_issue_sink = issue_sink;
}

bool title_gui_capture_installed(void) {
    return g_installed;
}
