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
 * Consumption.  0xdbe9c8 is scoped for exactly two reviewed return addresses: the scheduler
 * consumer LR 0xdbe718 (f_dbe66c, the single-renderer path) and the render-worker consumer LR
 * 0xdbd8dc (worker entry 0xdbd7fc, the renderer-multi path; its BL 0xdbe9c8 sits at 0xdbd8d8
 * and its original word is verified at install).  A static scan of the whole main text segment
 * finds BL 0xdbe9c8 at those two sites and nowhere else, so the accepted set stays closed and
 * no arbitrary caller can open a scope.  r0 is the renderer and [renderer+0x94] is its original
 * command buffer at either site.  The scope is TLS and bounded
 * to four nested calls, and a nested call never falls back to a parent scope.  At either LR the
 * original one-frame queue interval is read as the original does at dbea08..dbea4c:
 * slot = (u32 [renderer+0x33f4c]) ^ (u8 [renderer+0x1f]) and only 0/1 is accepted; queue
 * base = [renderer+0x43bb10+slot*4]; item count = [renderer+0x43bb18+slot*4]; queue end =
 * base + count*8 in u64.  An unread, empty or overflowing interval rejects the observation.
 * The queue is not scanned and the command pointer is not a queue-slot address.  The nvn.c
 * HLE only calls title_gui_capture_observe_draw_arrays() for the exact LR 0xdc0150, passing
 * guest cmd buffer, mode, first, count and the command identified at the preceding
 * 0xdc1764 call.  The called HLE cell 0x1b1fcd0 is the one a685e4 registers
 * under the nvnCommandBufferDrawArrays name, and dc014c is its reviewed blx r7.  The issue is
 * only a candidate observation of that original call; it is not matched to a snapshot and is
 * not by itself GUI success or a GPU draw.
 *
 * Consumed state.  For that exact LR, nvn.c first reads the guest command-buffer handle and
 * the command's stream-0 source chain (command+0x10 -> geometry[0] -> bufferRecord+0x20),
 * then copies the live NvnCmdBuf protocol state under g_lock: recording/recording_failed,
 * the bound program's guest pointer resolved by guest_u32(cb->program) -> prog_of(handle),
 * .guest match and source_metadata_accepted (no program-table scan, no guest call), the
 * attribute count and all 16 raw packed words, the stream count and the four raw
 * stride/divisor pairs, the four full 64-bit BindVertexBuffer spans with their resolved
 * flags, and the stream-0 geometry/record/source guest pointers plus the checked
 * NvnBuffer.address/size.  No NvnCmdBuf/NvnBuffer host address, table pointer or opaque
 * handle is copied.  The observer is called after the lock is released; an unavailable
 * state is carried as valid=0 and still emits the candidate issue.  These values are
 * protocol observations, not device acceptance.
 *
 * Source provenance.  title_gui_capture_texture2d() only accepts the four root variants and
 * then compares the original source chain against that copied state.  At 0xdc17b8 the
 * original loads [spk_program+0x38] (wrapper), and 0xdc17cc adds 8, so the NVNprogram
 * argument passed at 0xdc17d4 is wrapper+8; the guest word at wrapper+8 is the opaque HLE
 * handle and is not this identity.  [spk_program+0x3c] is the live IA table whose +0 16 raw
 * words and +0x40 four raw stride/divisor pairs must equal the state exactly.  Stream 0 is
 * pinned to stride 24 / divisor 0 and streams 1..3 to zero, so no other active geometry is
 * inferred.  command+0x10 is the original geometry record: [geom+0] is the first-stream
 * buffer record, geom+0x10 is its stride byte, and [geom+0x14] is its offset.  The
 * geometry, record and [buffer_record+0x20] NVNbuffer guest pointers must all still match
 * the state; [buffer_record+0x14] must fit the live NvnBuffer.size and its offset span must
 * equal the captured stream-0 length, be at least the 96 consumed bytes, and not underflow.
 * The live checked NvnBuffer.address + [geom+0x14] must be exactly the captured 64-bit
 * BindVertexBuffer address (no overflow), not merely the same length.  The 96 bytes are
 * copied from that captured address as four raw 24-byte TitleGuiVertex values; no colour is
 * unpacked.  The last descriptor from 0xdc1f9c..0xdc21f0 supplies the actual binding slots:
 * low index = w0>>16 and sampler index = (w0>>6)&1023, both must be less than program+0x44;
 * [record+0xc+4*index] must be nonzero, the low record's vptr must be exactly 0x19914a8, and
 * [low+0x34] / [sampler+0x30] are copied as unmodified id words.  A zero vertex record, a
 * first/count mismatch, a non-recording or failed recording, a stale/finalized command
 * buffer, an unknown format or any mismatch rejects the whole receipt rather than assuming
 * equivalence.  No GXM sampler is inferred.
 */

/* Production keeps error reports and the actual capture/submit path.
 * Define MHGU_VERBOSE_PROBES=1 to collect per-call diagnostics. */
#ifndef MHGU_VERBOSE_PROBES
#define MHGU_VERBOSE_PROBES 0
#endif

#include "title_gui_capture.h"
#include "title_gui_present.h"

#include <math.h>
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

#include "aot_memory.h"
#include "rt.h"

/* Original guest entries and the reviewed return addresses. */
#define TGC_SCOPE_GUEST 0xC4FEB4u
#define TGC_SUBMIT_GUEST 0xB3EFF4u
#define TGC_CONSUMER_GUEST 0xDBE9C8u
#define TGC_BIND_GUEST 0xDC1764u
#define TGC_LR_SCOPE 0xC4FE48u
#define TGC_LR_SUBMIT 0xC50238u
#define TGC_LR_CONSUMER 0xDBE718u
/* The render worker's consumer call: BL 0xdbe9c8 at 0xdbd8d8, inside worker entry 0xdbd7fc,
 * returns to 0xdbd8dc.  It is the second and last reviewed consumer site. */
#define TGC_LR_CONSUMER_WORKER 0xDBD8DCu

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

/* Live root SPK anchor reviewed for the title GUI (title-gui-root-spk-* and
 * title-gui-root-key-and-ps-layout-v1).  [0x1a41b88] is the 0x2326afc cell, [cell] is the
 * technique manager, [manager+0x4313c] is the root SPK object loaded from
 * "sc\\%s\\root" and [root+0x90] is its metadata header.  The header offsets below are
 * metadata-relative; the evidence also prints them as SPK-file offsets, which are these
 * values plus the 0x2c file header. */
#define TGC_TECH_MANAGER_GOT 0x1A41B88u
#define TGC_TECH_MANAGER_CELL 0x2326AFCu
#define TGC_ROOT_SPK_MANAGER_OFF 0x4313Cu
#define TGC_ROOT_SPK_META_OFF 0x90u
#define TGC_META_DESC_POOL 0x72F20u
#define TGC_META_ID_POOL 0x77BC0u
#define TGC_META_KEY_POOL 0xC6760u
#define TGC_PROGRAM_TABLE 0x4028u
#define TGC_PROGRAM_STRIDE 0x48u

/* Original SPK program source links and the consumed binding record.  [program+0x38] is the
 * live wrapper; 0xdc17cc adds 8 to that address, so the NVNprogram passed to
 * nvnCommandBufferBindProgram at 0xdc17d4 is wrapper+8 (its +0 word is the opaque HLE
 * handle, not an identity).  [program+0x3c] is the live IA table read by 0xdc17dc/0xdc1808
 * (16 attribute words at +0, four stride/divisor pairs at +0x40).  command+0x10 is the
 * geometry record consumed by 0xdc0048..0xdc00ec.  The last binding-record descriptor's low
 * index is w0>>16 and its sampler index is (w0>>6)&1023 (0xdc1f9c..0xdc21f0). */
#define TGC_SPK_WRAPPER_OFF 0x38u
#define TGC_SPK_IA_OFF 0x3Cu
#define TGC_GEOM_BYTES 0x24u
#define TGC_BUFFER_SIZE_OFF 0x14u
#define TGC_BUFFER_SOURCE_OFF 0x20u
#define TGC_QUAD_VERTEX_BYTES 96u
#define TGC_LOW_VPTR 0x19914A8u
#define TGC_LOW_ID_OFF 0x34u
#define TGC_SAMPLER_ID_OFF 0x30u
#define TGC_SAMPLER_GUEST_OFF 0x38u

typedef char tgc_vertex_size[(sizeof(TitleGuiVertex) == 24u) ? 1 : -1];
typedef char tgc_sampler_state_size[(sizeof(TitleGuiSamplerState) == 64u) ? 1 : -1];

/* Exact live IAGUI runtime IA layout, not merely equality with the draw-time copy.  MFX type 9
 * (IAGUI name key 0xfc6e2, slot 0x50, record 0x4c1c) -> 0xdd74e4..0xdd7504 -> 0xd02c48 /
 * 0xd03070 packs source elements {0x61,0xc008a,0x100041}; the 0xddc5bc..0xddc6b0 writer
 * cases (0xddc5d8/0xddc5d0/0xddc6bc, the last at case entry 0xddc6b0) write NVN formats
 * 0x22/0x16/0x25; 0xddc768..0xddc7a0 keeps stream 0 with byte offsets {0,12,16}.  The
 * packed words are exactly {0x22,0x18025,0x20016,0,...}.  The static LE reading is
 * 0x22=R32G32B32_SFLOAT, 0x25=R8G8B8A8_UNORM and 0x16=R32G32_SFLOAT; the RGBA8 bytes stay
 * raw, low-to-high, and are not unpacked here. */
static const uint32_t t_iagui_attrib_words[TITLE_GUI_ATTRIB_COUNT] = {
    0x00000022u, 0x00018025u, 0x00020016u, 0u, 0u, 0u, 0u, 0u,
    0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u,
};

/* Exact instruction words checked before any hook is installed.  These are the original BLs
 * and prologues plus the original BLX r7 at 0xdc014c. TGC_WORD_BL_CONSUMER_WORKER is the original word at
 * 0xdbd8d8, the render worker's call of 0xdbe9c8: 0xeb00043a decodes to BL with target
 * 0xdbd8d8 + 8 + 0x43a*4 = 0xdbe9c8, so its return address is exactly the accepted
 * TGC_LR_CONSUMER_WORKER. */
#define TGC_WORD_BL_SCOPE 0xEB00001Au       /* 0xc4fe44 bl 0xc4feb4 */
#define TGC_WORD_SCOPE_ENTRY 0xE92D4FF0u    /* 0xc4feb4 push {r4-r11,lr} */
#define TGC_WORD_BL_SUBMIT 0xEBFBBB6Eu      /* 0xc50234 bl 0xb3eff4 */
#define TGC_WORD_SUBMIT_ENTRY 0xE92D4070u   /* 0xb3eff4 push {r4,r5,r6,lr} */
#define TGC_WORD_BL_CONSUMER 0xEB0000ABu    /* 0xdbe714 bl 0xdbe9c8 */
#define TGC_WORD_BL_CONSUMER_WORKER 0xEB00043Au /* 0xdbd8d8 bl 0xdbe9c8 (render worker) */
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

/* All five paths converge at dc0144. The bind LR still distinguishes the
 * register used by the following three loads of record/count/first. */
static const struct {
    uint32_t lr;
    unsigned reg;
} tgc_draw_sites[] = {
    {0xDBEE3Cu, 11u}, {0xDBF840u, 4u}, {0xDBFD08u, 4u},
    {0xDBFFDCu, 4u}, {0xDC0124u, 4u}
};

typedef struct {
    uint32_t command, record, sp;
    unsigned reg;
} TgcDrawOrigin;

typedef struct {
    bool valid;
    uint32_t renderer;
    TgcDrawOrigin draw;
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

/* One GUI context per native thread. The memory bridge's stable reader
 * index avoids kernel TLS lookups on every draw. The fallback serves
 * threads without an index and owns the same nested scope state. */
typedef struct {
    TgcScope scopes[TGC_SCOPE_MAX];
    unsigned scope_depth, scope_overflow;
    TgcConsumer consumers[TGC_CONSUMER_MAX];
    unsigned consumer_depth, consumer_overflow;
    const TitleGuiIssue *live_issue; /* borrowed only during the synchronous sink */
    bool indexed;
} TgcLocal;

extern unsigned mhgu_aot_thread_slot(void);
static TgcLocal tgc_contexts[256];
static __thread TgcLocal tgc_fallback;

static inline TgcLocal *tgc_local(void) {
    unsigned slot = mhgu_aot_thread_slot();
    return slot < 256u ? &tgc_contexts[slot] : &tgc_fallback;
}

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

/* Round-3 bounded diagnostic: the last guest read this unit attempted.  Every rejection in
 * tgc_texture2d_common / tgc_consumed_source is either a failed read or a comparison against a
 * value a read produced, so recording the last read plus its value pins the failing check without
 * wiring ~60 individual counters.  tgc_rd32/tgc_rd8 all funnel through here.  Observation only:
 * no state change, no predicate, no lock, and the copy below is of bytes already in dst. */
static __thread uint32_t tgc_last_addr;
static __thread uint32_t tgc_last_size;
static __thread uint32_t tgc_last_value;
static __thread uint32_t tgc_last_ok;
static __thread uint32_t tgc_last_count;
static __thread uint32_t tgc_last_fail;
/* The SPK program index derived at the draw, and whether the reviewed variant table knew it. */
static __thread uint32_t tgc_last_index;
static __thread uint32_t tgc_last_index_known;

static bool tgc_read(uint32_t guest, uint32_t size, void *dst) {
    mhgu_aot_result r;
    bool ok;

    if (MHGU_VERBOSE_PROBES) {
        tgc_last_count++;
        tgc_last_addr = guest;
        tgc_last_size = size;
        tgc_last_value = 0u;
    }
    ok = guest && size && (uint64_t)guest + size <= 0x100000000ull;
    if (ok) {
        r = mhgu_aot_read(guest, size, dst);
        ok = (r.status == MHGU_AOT_OK && r.bytes_completed == size);
    }
    if (MHGU_VERBOSE_PROBES) {
        if (ok && size == 4u) memcpy(&tgc_last_value, dst, 4u);
        tgc_last_ok = ok ? 1u : 0u;
        if (!ok) tgc_last_fail++;
    }
    return ok;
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
    TgcLocal *local = tgc_local();
    return local->scope_depth == 0u ? NULL : &local->scopes[local->scope_depth - 1u];
}

static TgcConsumer *tgc_consumer_top(void) {
    TgcLocal *local = tgc_local();
    return local->consumer_depth == 0u ? NULL : &local->consumers[local->consumer_depth - 1u];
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
    TgcLocal *local = tgc_local();
    if (!g_sink) { fnhook_call_original(c, TGC_SCOPE_GUEST); return; }
    bool pushed = false;
    if (local->scope_depth < TGC_SCOPE_MAX) {
        TgcScope *s = &local->scopes[local->scope_depth];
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
        local->scope_depth++;
        pushed = true;
    } else {
        /* The parent frame is still live but cannot represent this subtree. */
        local->scope_overflow++;
    }
    fnhook_call_original(c, TGC_SCOPE_GUEST);
    if (pushed) local->scope_depth--;
    else local->scope_overflow--;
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
    TgcLocal *local = tgc_local();
    if (!g_sink) { fnhook_call_original(c, TGC_SUBMIT_GUEST); return; }
    TgcScope *s = tgc_top();
    TgcSubmit submit;
    uint32_t draw = c->r[0];
    bool candidate = false;

    memset(&submit, 0, sizeof submit);
    if (local->scope_overflow == 0u && s != NULL && s->valid && c->r[14] == TGC_LR_SUBMIT &&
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
    TgcLocal *local = tgc_local();
    bool pushed = false;
    if (local->consumer_depth < TGC_CONSUMER_MAX) {
        TgcConsumer *s = &local->consumers[local->consumer_depth];
        uint32_t cmdbuf = 0u;
        s->draw = (TgcDrawOrigin){0};
        s->valid = false;
        s->renderer = c->r[0];
        s->cmd_buffer = 0u;
        s->queue_begin = 0u;
        s->queue_end = 0u;
        /* Exactly the two reviewed sites: the scheduler consumer returns to 0xdbe718 and the
         * render worker to 0xdbd8dc.  Every other caller keeps an invalid scope, exactly as
         * before, and no address, queue field or borrowed pointer is interpreted differently. */
        if ((c->r[14] == TGC_LR_CONSUMER || c->r[14] == TGC_LR_CONSUMER_WORKER) &&
            s->renderer != 0u) {
            /* The original loads the same field into r8 at 0xdbe9e8 and passes it as r0 to
             * the draw call; a missing buffer cannot represent the original call. */
            if (tgc_rd32(s->renderer, 0x94u, &cmdbuf) && cmdbuf != 0u &&
                tgc_queue_interval(s->renderer, &s->queue_begin, &s->queue_end)) {
                s->cmd_buffer = cmdbuf;
                s->valid = true;
            }
        }
        local->consumer_depth++;
        pushed = true;
    } else {
        /* A deeper consumer never borrows the parent's renderer or command buffer. */
        local->consumer_overflow++;
    }
    fnhook_call_original(c, TGC_CONSUMER_GUEST);
    if (pushed) local->consumer_depth--;
    else local->consumer_overflow--;
}

/* Preserve the original bind even on an unrelated call. Only publish the
 * origin after the bind returns, scoped to this invocation of the consumer. */
static void tgc_bind_detour(Cpu *c) {
    TgcLocal *local = tgc_local();
    TgcConsumer *s = local->consumer_overflow == 0u ? tgc_consumer_top() : NULL;
    TgcDrawOrigin draw = {0};
    if (s != NULL && s->valid) {
        s->draw = (TgcDrawOrigin){0};
        for (size_t i = 0; i < sizeof tgc_draw_sites / sizeof tgc_draw_sites[0]; ++i) {
            if (c->r[14] != tgc_draw_sites[i].lr) continue;
            draw.reg = tgc_draw_sites[i].reg;
            draw.command = c->r[draw.reg];
            draw.record = c->r[2];
            draw.sp = c->r[13];
            break;
        }
    }
    fnhook_call_original(c, TGC_BIND_GUEST);
    if (s != NULL && s->valid) s->draw = draw;
}

uint32_t title_gui_capture_take_draw_command(uint32_t cmd_buffer, uint32_t sp,
                                             uint32_t r4, uint32_t r11) {
    TgcLocal *local = tgc_local();
    TgcConsumer *s = tgc_consumer_top();
    TgcDrawOrigin draw;
    uint32_t record;
    if (local->consumer_overflow != 0u || s == NULL || !s->valid) return 0u;
    draw = s->draw;
    s->draw = (TgcDrawOrigin){0};
    if (cmd_buffer != s->cmd_buffer || draw.command == 0u || draw.command == cmd_buffer ||
        draw.sp != sp || draw.command != (draw.reg == 4u ? r4 : r11) ||
        draw.record == 0u || !tgc_rd32(draw.command, 0xCu, &record) || record != draw.record)
        return 0u;
    return draw.command;
}

/* ---- Round-3 bounded observe-side counters (observation only) ------------------------------
 * title_gui_capture_observe_draw_arrays() returns at ten guards before any issue exists.  Without
 * counts here, "no issue was emitted" and "the draw never arrived" are indistinguishable, and the
 * present-side refusal counters stay silent because gate1 was never reached.  Every counter always
 * counts; the paired LOG line is capped at the first 8 per name plus every 64th.  No lock, no guest
 * access, no predicate reads any of this. */
static uint32_t t_obs_entries;
static uint32_t t_obs_issued;
static uint32_t t_obs_not_installed;
static uint32_t t_obs_overflow;
static uint32_t t_obs_no_scope;
static uint32_t t_obs_cmd_mismatch;
static uint32_t t_obs_shape;
static uint32_t t_obs_no_sink;
static uint32_t t_obs_words_read;
static uint32_t t_obs_hdr_bits;
static uint32_t t_obs_hdr_count;
static uint32_t t_obs_nested;

static void tgc_obs_log(const char *name, uint32_t *n, uint32_t a, uint32_t b) {
    if (!MHGU_VERBOSE_PROBES) return;
    (*n)++;
    if (*n <= 8u || (*n & 63u) == 0u)
        LOG("[title_gui_capture-diag] %s #%u a=%08x b=%08x\n", name, (unsigned)*n,
            (unsigned)a, (unsigned)b);
}

/* Round-5 bounded identity probe (observation only).  The shape gate returns before the command
 * words are read and the hdr gate returns right after them; neither path ever builds an issue,
 * so no present-side dump can see these draws at all.  For the first 8 hits and every 64th hit
 * of each gate this records the call arguments plus the SPK program identity resolved through
 * the exact same tgc_rd32/tgc_add_u32 chain tgc_texture2d_common uses (GOT -> cell -> manager
 * -> root -> meta -> meta+TGC_PROGRAM_TABLE, stride TGC_PROGRAM_STRIDE).  Guest reads happen
 * only on hits that are actually logged; a failed read or a mismatched identity leaves its
 * field 0 with its status bit clear, never swallowed.  The probe does not perform gate1's
 * pool-pointer validation, does not touch tgc_last_index/tgc_last_index_known, changes no
 * return value, adds no lock and feeds no predicate. */
typedef struct {
    uint32_t record;  /* [command+0xc], the consumption record */
    uint32_t prog;    /* [record+8], the SPK program pointer */
    uint32_t geom;    /* [record+0x10], pointer value only, never dereferenced */
    uint32_t index;   /* derived SPK program index, 0 when not derivable */
    uint32_t status;  /* bit0 record read ok (value may be 0), bit1 prog read ok (value may be 0),
                       * bit2 index derived, bit3 geom read ok */
} TgcProbeIdentity;

static void tgc_probe_identity(uint32_t command, TgcProbeIdentity *id) {
    uint32_t cell = 0u, manager = 0u, root = 0u, meta = 0u, prog_table = 0u;
    uint64_t delta;

    memset(id, 0, sizeof *id);
    if (command == 0u) return;
    /* Round-6: bits 0/1 now mean "the bridge read succeeded", not "the value was nonzero", so
     * a readable zero record is distinguishable from an unreadable one -- exactly the ambiguity
     * the hdr batch's st=00 left open.  record/prog still print their values, so no information
     * is lost, and no additional guest read is made. */
    if (tgc_rd32(command, 0xCu, &id->record)) id->status |= 1u;
    if (id->record == 0u) return;
    if (tgc_rd32(id->record, 8u, &id->prog)) id->status |= 2u;
    if (id->prog == 0u) return;
    if (tgc_rd32(id->record, 0x10u, &id->geom)) id->status |= 8u;
    /* Same chain, same cell identity and same stride guards as tgc_texture2d_common(). */
    if (!tgc_rd32(TGC_TECH_MANAGER_GOT, 0u, &cell) || cell != TGC_TECH_MANAGER_CELL) return;
    if (!tgc_rd32(cell, 0u, &manager) || manager == 0u) return;
    if (!tgc_rd32(manager, TGC_ROOT_SPK_MANAGER_OFF, &root) || root == 0u) return;
    if (!tgc_rd32(root, TGC_ROOT_SPK_META_OFF, &meta) || meta == 0u) return;
    if (!tgc_add_u32(meta, TGC_PROGRAM_TABLE, &prog_table)) return;
    if ((uint64_t)id->prog < (uint64_t)prog_table) return;
    delta = (uint64_t)id->prog - (uint64_t)prog_table;
    if ((delta % (uint64_t)TGC_PROGRAM_STRIDE) != 0u) return;
    if ((delta / (uint64_t)TGC_PROGRAM_STRIDE) > 0xFFFFFFFFull) return;
    id->index = (uint32_t)(delta / (uint64_t)TGC_PROGRAM_STRIDE);
    id->status |= 4u;
}

static uint32_t t_probe_shape_seen;
static uint32_t t_probe_hdr_seen;

/* Round-7 bounded live-state summary for the shape/hdr probes.  The state pointer is the very
 * same TitleGuiLiveState nvn.c filled under g_lock at the 0xdc0150 draw and passed into
 * observe_draw_arrays; every field below is already stored there, so this makes no guest read,
 * adds no lock, touches no gate and feeds no predicate.  A NULL pointer (defensive only: the
 * single caller passes the address of a local) and valid=0 are printed as-is, never swallowed.
 * rt.color.valid is echoed alongside width/height because those two are only meaningful when
 * the color meta was resolved -- it is an existing stored value, not a new one. */
static void tgc_probe_state_line(const char *gate, uint32_t n,
                                 const TitleGuiLiveState *state) {
    if (state == NULL) {
        LOG("[title_gui_capture-probe] %s #%u state NULL (observer called without live state)\n",
            gate, (unsigned)n);
        return;
    }
    LOG("[title_gui_capture-probe] %s #%u state(valid %u rec %u failed %u cv %u) prog %08x "
        "attrib_count %u stream_count %u stride0 %u divisor0 %u aw0 %08x "
        "rt(valid %u n %u fc %08x %ux%u dtm %u) window(valid %u token %llu match %u) "
        "smp(v %u texid %08x sid %u comb %llu)\n",
        gate, (unsigned)n, (unsigned)state->valid, (unsigned)state->recording,
        (unsigned)state->recording_failed, (unsigned)state->rt.color.valid,
        (unsigned)state->program, (unsigned)state->attrib_count, (unsigned)state->stream_count,
        (unsigned)state->stream_stride[0], (unsigned)state->stream_divisor[0],
        (unsigned)state->attrib_words[0],
        (unsigned)state->rt.valid, (unsigned)state->rt.n, (unsigned)state->rt.first_color,
        (unsigned)state->rt.color.width, (unsigned)state->rt.color.height,
        (unsigned)state->rt.direct_texture_match,
        (unsigned)state->window.valid, (unsigned long long)state->window.acquire_token,
        (unsigned)state->window.rt_binding_match,
        /* Round-8 E1: the source texture identity this gated draw sampled.  Both fields are
         * already stored in the sampler receipt nvn.c resolved at the draw (capture.h:238-246);
         * texid is the documented low 20 bits of combined_handle, not a new read.  Without this
         * the shape/hdr batches have no source identity at all, so "video frame root" and
         * "static image root" cannot be told apart. */
        (unsigned)state->sampler.valid,
        (unsigned)(state->sampler.combined_handle & 0xFFFFFull),
        (unsigned)state->sampler.sampler_id,
        (unsigned long long)state->sampler.combined_handle);
}

static void tgc_probe_shape(uint32_t cmd_buffer, uint32_t mode, uint32_t first,
                            uint32_t count, uint32_t command,
                            const TitleGuiLiveState *state) {
    if (!MHGU_VERBOSE_PROBES) return;
    TgcProbeIdentity id;

    t_probe_shape_seen++;
    if (t_probe_shape_seen > 8u && (t_probe_shape_seen & 63u) != 0u) return;
    tgc_probe_identity(command, &id);
    LOG("[title_gui_capture-probe] SHAPE #%u cmd %08x mode %08x first %08x count %08x "
        "command %08x record %08x prog %08x index %u st %02x geom %08x\n",
        (unsigned)t_probe_shape_seen, (unsigned)cmd_buffer, (unsigned)mode, (unsigned)first,
        (unsigned)count, (unsigned)command, (unsigned)id.record, (unsigned)id.prog,
        (unsigned)id.index, (unsigned)id.status, (unsigned)id.geom);
    /* Round-7: the RT/window identity this gated draw carried, from the live state nvn.c
     * already filled at the draw.  The gate itself (first != 0 || count != 4) is untouched and
     * this draw still never becomes an issue. */
    tgc_probe_state_line("SHAPE", t_probe_shape_seen, state);
}

static void tgc_probe_hdr(uint32_t cmd_buffer, uint32_t mode, uint32_t first,
                          uint32_t count, uint32_t command, const uint32_t *words,
                          const TgcConsumer *scope, const TitleGuiLiveState *state) {
    if (!MHGU_VERBOSE_PROBES) return;
    TgcProbeIdentity id;

    t_probe_hdr_seen++;
    if (t_probe_hdr_seen > 8u && (t_probe_hdr_seen & 63u) != 0u) return;
    tgc_probe_identity(command, &id);
    /* scope is non-NULL here: the hdr gate runs after the consumer-scope and cmd-buffer checks,
     * so scope->cmd_buffer == cmd_buffer is already guaranteed; it is printed for self-contained
     * lines and queue_begin/queue_end are the genuinely new values.  w0/w6 of the words line ARE
     * [command+0x0]/[command+0x18] (the 28-byte words read covers 0x00..0x1B), so the Round-6
     * "adjacent words" need no separate reads. */
    LOG("[title_gui_capture-probe] HDR #%u cmd %08x mode %08x first %08x count %08x "
        "command %08x record %08x prog %08x index %u st %02x geom %08x "
        "scope_cmd %08x q_begin %08x q_end %08x\n",
        (unsigned)t_probe_hdr_seen, (unsigned)cmd_buffer, (unsigned)mode, (unsigned)first,
        (unsigned)count, (unsigned)command, (unsigned)id.record, (unsigned)id.prog,
        (unsigned)id.index, (unsigned)id.status, (unsigned)id.geom,
        (unsigned)scope->cmd_buffer, (unsigned)scope->queue_begin, (unsigned)scope->queue_end);
    /* TITLE_GUI_COMMAND_WORDS is 7: w0..w6 are all the words this gate ever reads. */
    LOG("[title_gui_capture-probe] HDR #%u words w0 %08x w1 %08x w2 %08x w3 %08x w4 %08x "
        "w5 %08x w6 %08x\n",
        (unsigned)t_probe_hdr_seen, (unsigned)words[0], (unsigned)words[1], (unsigned)words[2],
        (unsigned)words[3], (unsigned)words[4], (unsigned)words[5], (unsigned)words[6]);
    /* Keep the independent live state even if the header disagrees with the draw. */
    tgc_probe_state_line("HDR", t_probe_hdr_seen, state);
}

void title_gui_capture_observe_draw_arrays(uint32_t cmd_buffer, uint32_t mode, uint32_t first,
                                           uint32_t count, uint32_t command,
                                           const TitleGuiLiveState *state, uint64_t sampled) {
    TgcLocal *local = tgc_local();
    const TgcConsumer *scope;
    TitleGuiIssue issue;
    TitleGuiIssueSink sink;
    void *user;
    uint32_t words[TITLE_GUI_COMMAND_WORDS];

    memset(words, 0, sizeof words);
    t_obs_entries++;
    if (!g_installed) { tgc_obs_log("OBS_NOT_INSTALLED", &t_obs_not_installed, 0u, 0u); return; }
    if (local->consumer_overflow != 0u) {
        tgc_obs_log("OBS_OVERFLOW", &t_obs_overflow, local->consumer_overflow, 0u);
        return;
    }
    scope = tgc_consumer_top();
    if (scope == NULL || !scope->valid) {
        tgc_obs_log("OBS_NO_SCOPE", &t_obs_no_scope, scope != NULL ? 1u : 0u,
                    scope != NULL ? scope->valid : 0u);
        return;
    }
    /* [renderer+0x94] captured at consumer entry must be the cmd buffer the original passed
     * to nvnCommandBufferDrawArrays. */
    if (cmd_buffer == 0u || cmd_buffer != scope->cmd_buffer) {
        tgc_obs_log("OBS_CMD_MISMATCH", &t_obs_cmd_mismatch, cmd_buffer, scope->cmd_buffer);
        return;
    }
    /* first is a vertex offset into this recording's screen strip buffer.
     * Its title value (24) does not identify the pass. Require the actual
     * SPK, stream range, render target and sampled lifetime instead. */
    if (command && mode == 5u && count == 4u && state &&
        state->rt.direct_texture_match && state->program && state->attrib_count == 16u &&
        state->attrib_words[0] == 0x2eu && state->stream_stride[0] == 16u &&
        state->stream_divisor[0] == 0u) {
        TgcProbeIdentity id;
        tgc_probe_identity(command, &id);
        if (first != 24u || id.index != 5943u) {
            static unsigned reports;
            if (reports < 3u) {
                ++reports;
                LOG("[title_gui_capture] window strip program %u first %u bytes %llu source %llu\n",
                    (unsigned)id.index, (unsigned)first, (unsigned long long)state->vb_size[0],
                    (unsigned long long)sampled);
            }
        }
        if (id.status == 15u && id.index == 5943u &&
            ((uint64_t)first + 4u) * 16u <= state->vb_size[0]) {
            title_gui_present_observe_composite(scope->queue_begin, cmd_buffer, state, sampled);
            return;
        }
    }
    /* Non-indexed IAGUI strips may start partway through a shared
     * vertex buffer. Preserve the first vertex from the original call.
     * The 16-byte fullscreen passes above do not carry GUI vertices. */
    if (!state || state->stream_stride[0] != sizeof(TitleGuiVertex) ||
        state->attrib_words[0] != 0x22u) return;
    bool strip = mode == 5u && count >= 4u && count <= 6u * TITLE_GUI_STRIP_MAX_QUADS - 2u &&
                 (count + 2u) % 6u == 0u;
    if (command == 0u || (count != 4u && !strip)) {
        tgc_obs_log("OBS_SHAPE", &t_obs_shape, first, count);
        tgc_probe_shape(cmd_buffer, mode, first, count, command, state);
        return;
    }

    sink = g_issue_sink;
    user = g_user;
    if (sink == NULL) { tgc_obs_log("OBS_NO_SINK", &t_obs_no_sink, 0u, 0u); return; }
    if (!tgc_read(command, (uint32_t)sizeof words, words)) {
        tgc_obs_log("OBS_WORDS_READ", &t_obs_words_read, command, 0u);
        return;
    }
    if ((words[0] & 0x000F0000u) != 0u) {
        tgc_obs_log("OBS_HDR_BITS", &t_obs_hdr_bits, words[0] & 0x000F0000u, 1u);
        return;
    }
    if (words[5] != count || words[6] != first) {
        tgc_obs_log("OBS_HDR_COUNT", &t_obs_hdr_count, words[5], words[6]);
        tgc_probe_hdr(cmd_buffer, mode, first, count, command, words, scope, state);
        return;
    }

    /* Independent original-semantic candidate: the queue interval is the original frame's
     * sort input, not a match against a snapshot.  state is a value copy; its valid flag is 0
     * when nvn.c could not read the live command buffer, and the issue is still emitted. */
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
    if (state != NULL) issue.state = *state;
    issue.sequence = atomic_fetch_add_explicit(&g_issue_sequence, 1u, memory_order_relaxed) + 1u;

    /* The issue sink is the only window in which title_gui_capture_texture2d() may see the
     * borrow, and it must be the exact pointer, not a copy.  Nested issue calls are refused
     * rather than replacing the live pointer. */
    if (local->live_issue != NULL) { tgc_obs_log("OBS_NESTED", &t_obs_nested, 0u, 0u); return; }
    t_obs_issued++;
    local->live_issue = &issue;
    sink(user, &issue);
    local->live_issue = NULL;
}

/* A merged strip is one original draw. Between quads the original adds
 * the last and next indices again, keeping winding and generating only
 * degenerate triangles. Require this exact pattern before rebasing. */
void title_gui_capture_indexed_strip(uint32_t cmd_buffer, uint32_t body, uint32_t count,
                                     uint64_t address, uint32_t base, const TitleGuiLiveState *state) {
    TgcLocal *local = tgc_local();
    const TgcConsumer *scope = tgc_consumer_top();
    uint16_t idx[6u * TITLE_GUI_STRIP_MAX_QUADS - 2u];
    TitleGuiIssue issue;
    uint32_t record, size, first, quads, i;
    static uint32_t seen;
    if (!g_installed || !g_issue_sink || local->live_issue || local->consumer_overflow || !scope ||
        !scope->valid || scope->cmd_buffer != cmd_buffer || !body || !state ||
        count < 4u || count > sizeof idx / sizeof idx[0] || (count + 2u) % 6u ||
        !address || (address & 1u) || address > 0x100000000ull - count * 2u) return;
    quads = (count + 2u) / 6u;
    if (!state->vb_geometry || !tgc_rd32(state->vb_geometry, 0x28u, &record) || !record ||
        !tgc_rd32(record, TGC_BUFFER_SIZE_OFF, &size) || count * 2u > size ||
        !tgc_read((uint32_t)address, count * 2u, idx)) return;
    for (i = 0u; i < count; i++) {
        uint32_t lane = i % 6u;
        uint32_t expected = idx[0] + 4u * (i / 6u) + (lane < 4u ? lane : lane - 1u);
        if (idx[i] != expected || expected >= 0xffffu) return;
    }
    if (base > UINT32_MAX - idx[0]) return;
    first = base + idx[0];
    if (((uint64_t)first + 4u * quads) * sizeof(TitleGuiVertex) > state->vb_size[0]) return;
    memset(&issue, 0, sizeof issue);
    if (!tgc_read(body, sizeof issue.command_words, issue.command_words) ||
        issue.command_words[4] != state->vb_geometry) return;
    issue.renderer = scope->renderer;
    issue.cmd_buffer = cmd_buffer;
    issue.command = body;
    issue.mode = 5u;
    issue.first = first;
    issue.count = count;
    issue.serial_low = issue.command_words[0] & 0x7fffu;
    issue.queue_begin = scope->queue_begin;
    issue.queue_end = scope->queue_end;
    issue.state = *state;
    issue.sequence = atomic_fetch_add_explicit(&g_issue_sequence, 1u, memory_order_relaxed) + 1u;
    if (++seen <= 5u) {
        TgcProbeIdentity id;
        tgc_probe_identity(body, &id);
        LOG("[title_gui_capture] indexed program %u count %u first %u quads %u "
            "vb %08x map %08x slot %x\n", (unsigned)id.index, (unsigned)count,
            (unsigned)first, (unsigned)quads, (unsigned)state->vb_address[0],
            (unsigned)state->vb_geometry, (unsigned)(state->sampler.combined_handle & 0xfffffu));
    }
    local->indexed = true;
    local->live_issue = &issue;
    g_issue_sink(g_user, &issue);
    local->live_issue = NULL;
    local->indexed = false;
}

/* Round-3 bounded diagnostic dump (declared in title_gui_capture.h): the observe-side guard
 * counters and the issue total.  Called from title_gui_present's frame-loss dump.  Observation
 * only: no state change, no guest reads, and nothing here feeds a predicate. */
void title_gui_capture_dump_refusals(void) {
    LOG("[title_gui_capture] DUMP: observe entries %u issues %u | not_installed %u overflow %u "
        "no_scope %u cmd_mismatch %u shape %u no_sink %u words_read %u hdr_bits %u hdr_count %u "
        "nested %u\n",
        (unsigned)t_obs_entries, (unsigned)t_obs_issued, (unsigned)t_obs_not_installed,
        (unsigned)t_obs_overflow, (unsigned)t_obs_no_scope, (unsigned)t_obs_cmd_mismatch,
        (unsigned)t_obs_shape, (unsigned)t_obs_no_sink, (unsigned)t_obs_words_read,
        (unsigned)t_obs_hdr_bits, (unsigned)t_obs_hdr_count, (unsigned)t_obs_nested);
    LOG("[title_gui_capture] DUMP: gate-1 sub-check counters are NOT wired in this build; the "
        "present-side TGP_REFUSE_ISSUE count is the gate-1 refusal total\n");
}

/* Round-3 bounded diagnostic: the last guest read attempted, with the value it produced, plus the
 * derived SPK program index.  Called from title_gui_present at the TGP_REFUSE_ISSUE site, i.e. at
 * the exact refusal, so the recorded read is that refusal's own last read.  `index_known`:
 * 1 = the reviewed variant table knew the index, 2 = the lookup ran and it did not,
 * 0 = the lookup was never reached.  Observation only. */
void title_gui_capture_dump_last_read(void) {
    if (!MHGU_VERBOSE_PROBES) return;
    LOG("[title_gui_capture] LAST-READ #%u: addr %08x size %u ok %u value %08x | total_reads %u "
        "failed %u | spk index %u index_known %u\n",
        (unsigned)tgc_last_count, (unsigned)tgc_last_addr, (unsigned)tgc_last_size,
        (unsigned)tgc_last_ok, (unsigned)tgc_last_value, (unsigned)tgc_last_count,
        (unsigned)tgc_last_fail, (unsigned)tgc_last_index, (unsigned)tgc_last_index_known);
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
    if (!tgc_word_is(0xDBD8D8u, TGC_WORD_BL_CONSUMER_WORKER)) return false;
    if (!tgc_word_is(0xDBE9C8u, TGC_WORD_CONSUMER_ENTRY)) return false;
    if (!tgc_word_is(TGC_BIND_GUEST, 0xE92D4FF0u)) return false;
    for (size_t i = 0; i < sizeof tgc_draw_sites / sizeof tgc_draw_sites[0]; ++i) {
        uint32_t lr = tgc_draw_sites[i].lr;
        uint32_t rn = tgc_draw_sites[i].reg << 16;
        /* A32 BL at lr-4 uses pc=lr+4. Check the original loads at its return too. */
        if (!tgc_word_is(lr - 4u, 0xEB000000u | ((TGC_BIND_GUEST - lr - 4u) >> 2)) ||
            !tgc_word_is(lr,      0xE590000Cu | rn) ||
            !tgc_word_is(lr + 4u, 0xE5903014u | rn) ||
            !tgc_word_is(lr + 8u, 0xE5902018u | rn)) return false;
    }
    if (!tgc_word_is(0xDC014Cu, TGC_WORD_DRAW_BLX_R7)) return false;
    return true;
}

bool title_gui_capture_install(TitleGuiCaptureSink sink, TitleGuiIssueSink issue_sink, void *user) {
    uint32_t scope_detour;
    uint32_t submit_detour;
    uint32_t consumer_detour;
    uint32_t bind_detour;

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
        dispatch_lookup(TGC_CONSUMER_GUEST) == NULL || dispatch_lookup(TGC_BIND_GUEST) == NULL)
        return false;
    if (fnhook_get(TGC_SCOPE_GUEST) != 0u || fnhook_get(TGC_SUBMIT_GUEST) != 0u ||
        fnhook_get(TGC_CONSUMER_GUEST) != 0u || fnhook_get(TGC_BIND_GUEST) != 0u)
        return false;

    scope_detour = hle_register("<title_gui_capture_scope>", tgc_scope_detour);
    submit_detour = hle_register("<title_gui_capture_submit>", tgc_submit_detour);
    consumer_detour = hle_register("<title_gui_capture_consumer>", tgc_consumer_detour);
    bind_detour = hle_register("<title_gui_capture_bind>", tgc_bind_detour);
    if (scope_detour == 0u || submit_detour == 0u || consumer_detour == 0u || bind_detour == 0u)
        return false;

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
    if (!fnhook_set(TGC_BIND_GUEST, bind_detour)) {
        (void)fnhook_set(TGC_CONSUMER_GUEST, 0u);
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

bool title_gui_capture_current_consumer(uint32_t *renderer, uint32_t *cmd_buffer) {
    TgcLocal *local = tgc_local();
    const TgcConsumer *scope;

    if (local->consumer_overflow != 0u) return false;
    scope = tgc_consumer_top();
    if (scope == NULL || !scope->valid) return false;
    if (renderer != NULL) *renderer = scope->renderer;
    if (cmd_buffer != NULL) *cmd_buffer = scope->cmd_buffer;
    return true;
}

bool title_gui_capture_installed(void) {
    return g_installed;
}

/* The four GUI Texture 2D variants that are actually covered by the reviewed root-SPK key,
 * descriptor and opcode evidence.  The descriptor words are the exact 8-byte entries in the
 * metadata desc pool; the ID words are the exact u32 MFX parameter IDs at the relocated
 * [program+0x40] array.  The IDs are ordered matrix, global, view-projection, coord,
 * [colour], SSGUI, tGUIBaseMap, while the descriptors are ordered matrix, global,
 * view-projection, coord, SSGUI, [colour], texture-group, so the colour descriptor is
 * ordinal 5 only for the 4035 variant. */
typedef struct {
    uint32_t program_index;
    uint32_t key_lo;
    uint32_t key_hi;
    uint32_t program_code;  /* [program+0xc] */
    uint32_t binding_bound; /* [program+0x44], also the idx upper bound */
    uint32_t desc_index;    /* static [program+4] desc-pool index */
    uint32_t id_index;      /* static [program+0x40] ID-pool index */
    uint32_t uv_mode;
    uint8_t desc_count;     /* descriptors actually used by this original variant */
    uint8_t id_count;
    bool has_color;
    uint32_t desc_words[7];
    uint32_t ids[7];
} TgcTexture2DVariant;

static const TgcTexture2DVariant t_texture2d_variants[] = {
    /* Menu bars. The 16-byte binding at ordinal 4 supplies colour in
     * place of the per-vertex RGBA used by ordinary textured quads. */
    {6303u, 0xE6F6CF84u, 0xFFA5D3A3u, 0x401002u, 7u, 0x972u, 0x1301u, TITLE_GUI_UV_WRAP,
     7u, 7u, false,
     {0x00400000u, 0x00400041u, 0x01B00082u, 0x002000C3u, 0x00100104u, 0x002000C0u, 0x00060140u},
     {0x2D7u, 0x2D6u, 0x16Fu, 0x2DBu, 0x2D8u, 0x2DEu, 0x3CAu}},
    {3688u, 0x1D3C7246u, 0x960F97F8u, 0x1001u, 6u, 0x8ABu, 0x90Eu, TITLE_GUI_UV_BASIC,
     5u, 6u, false,
     {0x00400000u, 0x00400041u, 0x01B00082u, 0x002000C3u, 0x00050100u, 0u, 0u},
     {0x2D7u, 0x2D6u, 0x16Fu, 0x2DBu, 0x2DEu, 0x3CAu, 0u}},
    {2952u, 0x91096496u, 0x77B35083u, 0x401002u, 6u, 0x521u, 0x90Eu, TITLE_GUI_UV_WRAP,
     6u, 6u, false,
     {0x00400000u, 0x00400041u, 0x01B00082u, 0x002000C3u, 0x002000C0u, 0x00050100u, 0u},
     {0x2D7u, 0x2D6u, 0x16Fu, 0x2DBu, 0x2DEu, 0x3CAu, 0u}},
    {2550u, 0x2668B51Fu, 0x67DEE14Du, 0x401002u, 6u, 0x521u, 0x90Eu, TITLE_GUI_UV_CLAMP,
     6u, 6u, false,
     {0x00400000u, 0x00400041u, 0x01B00082u, 0x002000C3u, 0x002000C0u, 0x00050100u, 0u},
     {0x2D7u, 0x2D6u, 0x16Fu, 0x2DBu, 0x2DEu, 0x3CAu, 0u}},
    {4035u, 0x93711A03u, 0xA39F04C2u, 0x801003u, 7u, 0x8C2u, 0x822u, TITLE_GUI_UV_WRAP,
     7u, 7u, true,
     {0x00400000u, 0x00400041u, 0x01B00082u, 0x002000C3u, 0x002000C0u, 0x00200101u, 0x00060140u},
     {0x2D7u, 0x2D6u, 0x16Fu, 0x2DBu, 0x2D9u, 0x2DEu, 0x3CAu}},
};

static const TgcTexture2DVariant *tgc_texture2d_variant(uint32_t program_index) {
    size_t i;
    for (i = 0u; i < sizeof t_texture2d_variants / sizeof t_texture2d_variants[0]; i++) {
        if (t_texture2d_variants[i].program_index == program_index) return &t_texture2d_variants[i];
    }
    return NULL;
}

static bool tgc_texture2d_finite(const float *values, size_t count) {
    size_t i;
    for (i = 0u; i < count; i++) {
        if (!isfinite(values[i])) return false;
    }
    return true;
}

/* A descriptor's w0 carries the binding index in bits 6..15 and the byte length in bits
 * 16..31.  [record+0xc+4*idx] is the original binding slot; the original clears its low
 * four bits before using it.  Only the needed prefix is read, and its end is stated by
 * `bytes` against the descriptor's own length. */
static bool tgc_texture2d_read_cb(uint32_t record, uint32_t binding_bound, uint32_t desc_w0,
                                  uint32_t ordinal, uint32_t bytes, void *dst) {
    uint32_t idx, off, addr_word, addr, length;
    if (ordinal >= binding_bound) return false;
    idx = (desc_w0 >> 6) & 1023u;
    if (idx >= binding_bound) return false;
    off = 0xCu + idx * 4u;
    if (!tgc_rd32(record, off, &addr_word)) return false;
    addr = addr_word & ~0xFu;
    if (addr == 0u) return false;
    length = desc_w0 >> 16;
    if (length < bytes) return false;
    return tgc_read(addr, bytes, dst);
}

static bool tgc_consumed_source(const TitleGuiIssue *issue, uint32_t record, uint32_t prog,
                                uint32_t w44, const TgcTexture2DVariant *variant,
                                const uint32_t *desc_words, uint32_t geometry,
                                TitleGuiConsumedSource *out) {
    TgcLocal *local = tgc_local();
    TitleGuiConsumedSource source;
    uint32_t wrapper, nvn_program, ia;
    uint32_t ia_words[TITLE_GUI_ATTRIB_COUNT + 2u * TITLE_GUI_STREAM_COUNT];
    uint32_t geom_words[TGC_GEOM_BYTES / 4u];
    uint32_t owner, buffer_size, buffer_source;
    uint32_t texture_w0, low_index, sampler_index;
    uint32_t low_record, sampler_record, low_vptr, low_id, sampler_id;
    uint32_t sampler_guest_addr;
    uint64_t offset, span, expected_handle;
    unsigned i;

    memset(&source, 0, sizeof source);
    memset(ia_words, 0, sizeof ia_words);
    memset(geom_words, 0, sizeof geom_words);

    /* Live protocol state from the exact draw.  Not recording, a poisoned recording or an
     * unavailable command buffer is a stale source: refuse instead of treating the last
     * binds as this draw's input. */
    if (!issue->state.valid || issue->state.recording == 0u ||
        issue->state.recording_failed != 0u)
        return false;
    if (issue->state.program == 0u ||
        issue->state.attrib_count != TITLE_GUI_ATTRIB_COUNT ||
        issue->state.stream_count != TITLE_GUI_STREAM_COUNT)
        return false;

    /* Original source table: 0xdc17b8 loads [program+0x38] into r0 and 0xdc17cc adds 8, so
     * the NVNprogram argument passed at 0xdc17d4 is wrapper+8.  The guest word at wrapper+8
     * is the opaque HLE handle and is not this identity. */
    if (!tgc_rd32(prog, TGC_SPK_WRAPPER_OFF, &wrapper) || wrapper == 0u) return false;
    if (!tgc_add_u32(wrapper, 8u, &nvn_program)) return false;
    if (nvn_program != issue->state.program) return false;

    /* 0xdc17dc/0xdc1808 pass exactly 16 attributes from IA+0 and 4 streams from IA+0x40. */
    if (!tgc_rd32(prog, TGC_SPK_IA_OFF, &ia) || ia == 0u) return false;
    if (!tgc_read(ia, (uint32_t)sizeof ia_words, ia_words)) return false;
    for (i = 0u; i < TITLE_GUI_ATTRIB_COUNT; i++) {
        if (ia_words[i] != issue->state.attrib_words[i]) return false;
        /* The exact IAGUI layout is required in addition to the draw-time equality: an
         * unrelated IA that happened to match the copied state is not this source. */
        /* SPK 6303 supplies RGBA via CB slot 4. Its IA omits the
         * colour attribute while retaining the original 24-byte stride.
         * The live state's comparison above still covers all 16 words. */
        uint32_t expected = (variant->program_index == 6303u && i == 1u)
                                ? 0u : t_iagui_attrib_words[i];
        if (ia_words[i] != expected) return false;
    }
    for (i = 0u; i < TITLE_GUI_STREAM_COUNT; i++) {
        if (ia_words[TITLE_GUI_ATTRIB_COUNT + 2u * i] != issue->state.stream_stride[i] ||
            ia_words[TITLE_GUI_ATTRIB_COUNT + 2u * i + 1u] != issue->state.stream_divisor[i])
            return false;
    }
    /* Only the reviewed stream 0 is active: 24-byte vertices, no instancing.  Streams 1..3
     * must be idle, so no other active geometry is inferred from a leftover slot. */
    if (issue->state.stream_stride[0] != 24u || issue->state.stream_divisor[0] != 0u)
        return false;
    for (i = 1u; i < TITLE_GUI_STREAM_COUNT; i++) {
        if (issue->state.stream_stride[i] != 0u || issue->state.stream_divisor[i] != 0u)
            return false;
    }

    /* command+0x10 is the original geometry record: four owner pointers at +0, four stride
     * bytes at +0x10 and four u32 offsets at +0x14.  0xdc0048..0xdc00ec uses only the stream
     * 0 owner/stride/offset to bind the source. */
    if (geometry == 0u) return false;
    if (!tgc_read(geometry, (uint32_t)sizeof geom_words, geom_words)) return false;
    owner = geom_words[0];
    if (owner == 0u || ((geom_words[4] >> 0) & 0xFFu) != 24u) return false;
    /* 0xdc0048 skips a null owner before reading its stride byte, so only owners 1..3 are
     * required to be idle; their stride bytes are not consumed and are not constrained. */
    for (i = 1u; i < TITLE_GUI_STREAM_COUNT; i++) {
        if (geom_words[i] != 0u) return false;
    }
    if (!tgc_rd32(owner, TGC_BUFFER_SIZE_OFF, &buffer_size)) return false;
    if (!tgc_rd32(owner, TGC_BUFFER_SOURCE_OFF, &buffer_source) || buffer_source == 0u)
        return false;
    /* The exact chain the live state resolved at the draw must still be here:
     * command+0x10, geometry[0], and [geometry[0]+0x20] are all guest pointers. */
    if (issue->state.vb_geometry != geometry || issue->state.vb_record != owner ||
        issue->state.vb_source != buffer_source)
        return false;
    offset = geom_words[5];
    if (offset > (uint64_t)buffer_size) return false;
    span = (uint64_t)buffer_size - offset;
    if (span < (uint64_t)TGC_QUAD_VERTEX_BYTES) return false;
    /* The original 0xdc0084..0xdc00ec path took BufferGetAddress([record+0x20]) and added
     * [geom+0x14]; this module reuses only the checked NvnBuffer.address/size prefix from
     * the live table, without calling the guest HLE.  A matching length is not source
     * proof: the record's declared size must fit the live buffer, and the live base plus
     * this geometry offset must be exactly the observed 64-bit bind address. */
    if ((uint64_t)buffer_size > issue->state.vb_source_size) return false;
    if (issue->state.vb_base == 0u) return false;
    if ((uint64_t)offset > UINT64_MAX - issue->state.vb_base) return false;
    if (issue->state.vb_base + (uint64_t)offset != issue->state.vb_address[0]) return false;
    if (issue->state.vb_size[0] != span) return false;
    if (issue->state.vb_address[0] == 0u || issue->state.vb_address[0] > 0xFFFFFFFFull)
        return false;
    /* vb_resolved covers the entire capacity at bind time. In the rotating
     * GUI buffers a tail can still be uncommitted. Bound the consumed range
     * against the original binding instead. The first quad is read below,
     * and tgp_stage_strip checks every remaining read before queueing.
     * Indexed strips use four distinct vertices per quad. DrawArrays also
     * reads the two degenerate vertices at each join. */
    uint64_t start = (uint64_t)issue->first * sizeof(TitleGuiVertex);
    uint32_t vertices = local->indexed ? ((issue->count + 2u) / 6u) * 4u : issue->count;
    if (start + (uint64_t)vertices * sizeof(TitleGuiVertex) > span ||
        issue->state.vb_address[0] + span > 0x100000000ull) return false;
    if (!tgc_read((uint32_t)(issue->state.vb_address[0] + start), TGC_QUAD_VERTEX_BYTES,
                  source.vertices)) return false;

    /* 0xdc1f9c..0xdc21f0: the last descriptor is the texture-group descriptor.  Its w0 high
     * 16 bits are the low record index and bits 6..15 the sampler record index; both are
     * bounded by the program's binding count w44.  [record+0xc+4*idx] is the actual binding
     * slot, not a snapshot guess.  The low vptr is the reviewed class; the two id words are
     * copied unchanged and no GXM sampler is inferred. */
    if (variant->desc_count == 0u) return false;
    texture_w0 = desc_words[2u * (uint32_t)(variant->desc_count - 1u)];
    /* 0x50100/0x60140 both have low six bits 0: that is the original BindTexture
     * index, so this source can only describe the observed stage1/index0 slot. */
    if ((texture_w0 & 0x3Fu) != 0u) return false;
    low_index = texture_w0 >> 16;
    sampler_index = (texture_w0 >> 6) & 1023u;
    if (low_index >= w44 || sampler_index >= w44) return false;
    if (!tgc_rd32(record, 0xCu + 4u * low_index, &low_record) || low_record == 0u)
        return false;
    if (!tgc_rd32(record, 0xCu + 4u * sampler_index, &sampler_record) || sampler_record == 0u)
        return false;
    if (!tgc_rd32(low_record, 0u, &low_vptr) || low_vptr != TGC_LOW_VPTR) return false;
    if (!tgc_rd32(low_record, TGC_LOW_ID_OFF, &low_id)) return false;
    if (!tgc_rd32(sampler_record, TGC_SAMPLER_ID_OFF, &sampler_id)) return false;

    /* Optional sampler sub-receipt.  GetTextureHandle packs exactly
     * (textureID & 0xfffff) | ((samplerID & 0xfff) << 20), so the raw low/sampler
     * words must fit those widths before masking, and their formula must equal the
     * combined handle observed at this draw.  The constructor 0xecc380 passes
     * sampler_record+0x38 as the registered sampler guest, so that address must be
     * exactly the registration's guest pointer.  A missing/mismatched sampler receipt
     * leaves only source.sampler zero: it must not make the existing geometry and
     * uniform receipt fail.  This is the draw-time NVN descriptor value, never a
     * chosen preset or a real GXM sampler; the four preset tuples are static
     * documentation only and are never selected here. */
    if (issue->state.sampler.valid) {
        expected_handle = (uint64_t)(low_id & 0xFFFFFu) |
                          ((uint64_t)(sampler_id & 0xFFFu) << 20);
        if (low_id <= 0xFFFFFu && sampler_id <= 0xFFFu &&
            issue->state.sampler.combined_handle == expected_handle &&
            issue->state.sampler.sampler_id == (sampler_id & 0xFFFu) &&
            issue->state.sampler.sampler_guest != 0u &&
            tgc_add_u32(sampler_record, TGC_SAMPLER_GUEST_OFF, &sampler_guest_addr) &&
            sampler_guest_addr == issue->state.sampler.sampler_guest) {
            source.sampler = issue->state.sampler;
            source.sampler.valid = 1u;
        }
    }

    source.program_index = variant->program_index;
    source.wrapper = wrapper;
    source.nvn_program = nvn_program;
    source.ia = ia;
    source.attrib_count = TITLE_GUI_ATTRIB_COUNT;
    memcpy(source.attrib_words, ia_words, sizeof source.attrib_words);
    source.stream_count = TITLE_GUI_STREAM_COUNT;
    for (i = 0u; i < TITLE_GUI_STREAM_COUNT; i++) {
        source.stream_stride[i] = ia_words[TITLE_GUI_ATTRIB_COUNT + 2u * i];
        source.stream_divisor[i] = ia_words[TITLE_GUI_ATTRIB_COUNT + 2u * i + 1u];
    }
    source.stream0_address = issue->state.vb_address[0];
    source.stream0_size = span;
    source.stream0_resolved = issue->state.vb_resolved[0];
    source.geom = geometry;
    source.buffer_record = owner;
    source.geom_stride = (geom_words[4] >> 0) & 0xFFu;
    source.geom_offset = geom_words[5];
    source.buffer_size = buffer_size;
    source.buffer_source = buffer_source;
    source.record = record;
    source.texture_group_word = texture_w0;
    source.low_index = low_index;
    source.sampler_index = sampler_index;
    source.low_record = low_record;
    source.sampler_record = sampler_record;
    source.low_id = low_id;
    source.sampler_id = sampler_id;
    *out = source;
    return true;
}

static bool tgc_texture2d_common(const TitleGuiIssue *issue, TitleGuiTexture2D *tex_out,
                                 TitleGuiConsumedSource *src_out) {
    TgcLocal *local = tgc_local();
    const TgcTexture2DVariant *variant;
    TitleGuiTexture2D result;
    TitleGuiConsumedSource source;
    uint32_t words[TITLE_GUI_COMMAND_WORDS];
    uint32_t cell, manager, root, meta;
    uint32_t desc_pool, id_pool, key_pool, expected;
    uint32_t record, prog, prog_table, desc_ptr, id_ptr;
    uint32_t w8, w12, w44, keybase;
    uint32_t desc_words[14];
    uint32_t ids[7];
    uint32_t key[4];
    uint32_t index;
    uint64_t delta, key_off;
    uint8_t proj_bytes[0x130];
    float coord[6];
    float color[8];
    double wrap_u, wrap_v, denom, numer;
    unsigned i;

    memset(&result, 0, sizeof result);
    memset(&source, 0, sizeof source);
    if (!g_installed || issue == NULL || issue != local->live_issue) return false;
    if (tex_out == NULL && src_out == NULL) return false;
    if (MHGU_VERBOSE_PROBES) tgc_last_index = 0u;
    if (MHGU_VERBOSE_PROBES) tgc_last_index_known = 0u;
    if (!issue->command || issue->count < 4u ||
        issue->count > TITLE_GUI_STRIP_MAX_QUADS * 6u - 2u ||
        (issue->count + 2u) % 6u || (issue->count > 4u && issue->mode != 5u)) return false;
    if (!tgc_read(issue->command, (uint32_t)sizeof words, words)) return false;
    if (memcmp(words, issue->command_words, sizeof words) != 0) return false;
    if (!local->indexed && ((words[0] & 0x000F0000u) != 0u || words[5] != issue->count ||
                       words[6] != issue->first)) return false;
    if (issue->serial_low != (words[0] & 0x7FFFu)) return false;

    if (!tgc_rd32(TGC_TECH_MANAGER_GOT, 0u, &cell) || cell != TGC_TECH_MANAGER_CELL)
        return false;
    if (!tgc_rd32(cell, 0u, &manager) || manager == 0u) return false;
    if (!tgc_rd32(manager, TGC_ROOT_SPK_MANAGER_OFF, &root) || root == 0u) return false;
    if (!tgc_rd32(root, TGC_ROOT_SPK_META_OFF, &meta) || meta == 0u) return false;

    /* The live loader has already relocated the three metadata bases to absolute pointers.
     * A raw file offset here means this is not the reviewed live root SPK. */
    if (!tgc_add_u32(meta, TGC_META_DESC_POOL, &expected)) return false;
    if (!tgc_rd32(meta, 0u, &desc_pool) || desc_pool != expected) return false;
    if (!tgc_add_u32(meta, TGC_META_ID_POOL, &expected)) return false;
    if (!tgc_rd32(meta, 4u, &id_pool) || id_pool != expected) return false;
    if (!tgc_add_u32(meta, TGC_META_KEY_POOL, &expected)) return false;
    if (!tgc_rd32(meta, 0x24u, &key_pool) || key_pool != expected) return false;

    /* The consumption record is [command+0xc]; its +8 is the SPK program. */
    if (!tgc_rd32(issue->command, 0xCu, &record) || record == 0u) return false;
    if (!tgc_rd32(record, 8u, &prog) || prog == 0u) return false;

    if (!tgc_add_u32(meta, TGC_PROGRAM_TABLE, &prog_table)) return false;
    if ((uint64_t)prog < (uint64_t)prog_table) return false;
    delta = (uint64_t)prog - (uint64_t)prog_table;
    if ((delta % (uint64_t)TGC_PROGRAM_STRIDE) != 0u) return false;
    if ((delta / (uint64_t)TGC_PROGRAM_STRIDE) > 0xFFFFFFFFull) return false;
    index = (uint32_t)(delta / (uint64_t)TGC_PROGRAM_STRIDE);
    variant = tgc_texture2d_variant(index);
    /* Round-3 diagnostic: the derived SPK index and whether the reviewed variant table knew it.
     * This is the one gate-1 value that no log line has ever carried.  Observation only. */
    if (MHGU_VERBOSE_PROBES) tgc_last_index = index;
    /* 1 = the reviewed variant table knew this index, 2 = the lookup ran and it did not,
     * 0 = the lookup was never reached (the refusal happened earlier). */
    if (MHGU_VERBOSE_PROBES) tgc_last_index_known = (variant != NULL) ? 1u : 2u;
    if (variant == NULL) return false;

    /* Key record index+1 is the whole 16-byte {lo, hi, next, program} entry.  The program
     * field is the index used by the original lookup; the next field is a hash-chain link
     * and is intentionally not interpreted here. */
    if (!tgc_rd32(meta, 0x24u, &keybase) || keybase != key_pool) return false;
    key_off = ((uint64_t)index + 1u) * 16u;
    if ((uint64_t)keybase + key_off + 16u > 0x100000000ull) return false;
    if (!tgc_read((uint32_t)((uint64_t)keybase + key_off), 16u, key)) return false;
    if (key[0] != variant->key_lo || key[1] != variant->key_hi) return false;
    if ((key[3] & 0x7FFFFFFFu) != index) return false;

    /* program+0x20/+0x24 are live relocated code pointers; +0x38 and +0x3c are the live
     * wrapper and IA pointers (raw file indices before relocation).  They are not compared
     * with their file values.  Only the reviewed immutable words and the two relocated pool
     * pointers below are checked. */
    if (!tgc_rd32(prog, 8u, &w8) || w8 != (index == 6303u ? 0x01400005u : 0x01000004u)) return false;
    if (!tgc_rd32(prog, 0xCu, &w12) || w12 != variant->program_code) return false;
    if (!tgc_rd32(prog, 0x44u, &w44) || w44 != variant->binding_bound) return false;

    /* [program+4] and [program+0x40] are live relocated pointers, not raw indices.  Their
     * metadata-relative values are the evidence's SPK-file offsets minus the 0x2c header:
     *   basic desc 0x774a4 -> meta+0x77478, ids 0x7a024 -> meta+0x79ff8;
     *   wrap/clamp desc 0x75854 -> meta+0x75828, ids as basic;
     *   4035 desc 0x7755c -> meta+0x77530, ids 0x79c74 -> meta+0x79c48. */
    if (!tgc_add_u32(desc_pool, 8u * variant->desc_index, &expected)) return false;
    if (!tgc_rd32(prog, 4u, &desc_ptr) || desc_ptr != expected) return false;
    if (!tgc_add_u32(id_pool, 4u * variant->id_index, &expected)) return false;
    if (!tgc_rd32(prog, 0x40u, &id_ptr) || id_ptr != expected) return false;

    memset(desc_words, 0, sizeof desc_words);
    if (!tgc_read(desc_ptr, (uint32_t)variant->desc_count * 8u, desc_words)) return false;
    for (i = 0u; i < variant->desc_count; i++) {
        if (desc_words[2u * i] != variant->desc_words[i] || desc_words[2u * i + 1u] != 0u)
            return false;
    }
    /* The last descriptor is the known texture-group descriptor (0x50100 for basic /
     * wrap / clamp and 0x60140 for 4035).  It is validated above and is the actual
     * low/sampler binding record used by the source check below, never a UBO read. */

    memset(ids, 0, sizeof ids);
    if (!tgc_read(id_ptr, (uint32_t)variant->id_count * 4u, ids)) return false;
    for (i = 0u; i < variant->id_count; i++) {
        if (ids[i] != variant->ids[i]) return false;
    }

    /* The original source chain must exactly match the live state copied at the draw. */
    if (!tgc_consumed_source(issue, record, prog, w44, variant, desc_words, words[4], &source))
        return false;

    if (tex_out != NULL) {
        result.program_id = variant->program_index;
        result.uv_mode = variant->uv_mode;

        /* CBGUIMatrix is all 64 bytes; CBGUIGlobal only the first 16 bytes are consumed by the
         * reviewed VS.  The view-projection prefix reaches +0x12c; CBGUICoord is the first 24
         * bytes; CBGUIColor is 16 bytes scale followed by 16 bytes ambient. */
        if (!tgc_texture2d_read_cb(record, w44, desc_words[0], 0u, 64u, result.matrix))
            return false;
        if (!tgc_texture2d_read_cb(record, w44, desc_words[2], 1u, 16u, result.world))
            return false;
        if (!tgc_texture2d_read_cb(record, w44, desc_words[4], 2u, 0x130u, proj_bytes))
            return false;
        if (!tgc_texture2d_read_cb(record, w44, desc_words[6], 3u, 24u, coord))
            return false;

        memcpy(&result.proj[0], proj_bytes + 0x118u, sizeof result.proj[0]);
        memcpy(&result.proj[1], proj_bytes + 0x11Cu, sizeof result.proj[1]);
        memcpy(&result.proj[2], proj_bytes + 0x128u, sizeof result.proj[2]);
        memcpy(&result.proj[3], proj_bytes + 0x12Cu, sizeof result.proj[3]);
        result.uv_rect[0] = coord[0];
        result.uv_rect[1] = coord[1];
        result.uv_rect[2] = coord[2];
        result.uv_rect[3] = coord[3];
        result.inv_size[0] = coord[4];
        result.inv_size[1] = coord[5];

        if (index == 6303u) {
            if (!tgc_texture2d_read_cb(record, w44, desc_words[8], 4u, 16u, result.scale))
                return false;
        } else if (variant->has_color) {
            if (!tgc_texture2d_read_cb(record, w44, desc_words[10], 5u, 32u, color))
                return false;
            memcpy(result.scale, color, sizeof result.scale);
            memcpy(result.ambient, color + 4u, sizeof result.ambient);
        } else {
            for (i = 0u; i < 4u; i++) {
                result.scale[i] = 1.0f;
                result.ambient[i] = 0.0f;
            }
        }

        /* Reject non-finite values before publishing any of them. */
        if (!tgc_texture2d_finite(result.matrix, 16u) ||
            !tgc_texture2d_finite(result.world, 4u) ||
            !tgc_texture2d_finite(result.proj, 4u) ||
            !tgc_texture2d_finite(result.inv_size, 2u) ||
            !tgc_texture2d_finite(result.uv_rect, 4u) ||
            !tgc_texture2d_finite(result.scale, 4u) ||
            !tgc_texture2d_finite(result.ambient, 4u))
            return false;
        if (!(result.inv_size[0] > 0.0f) || !(result.inv_size[1] > 0.0f)) return false;

        wrap_u = (double)result.uv_rect[2] - (double)result.uv_rect[0];
        wrap_v = (double)result.uv_rect[3] - (double)result.uv_rect[1];
        if (variant->uv_mode == TITLE_GUI_UV_WRAP) {
            if (!(wrap_u > 0.0) || !(wrap_v > 0.0) || !isfinite(wrap_u) || !isfinite(wrap_v))
                return false;
        } else if (variant->uv_mode == TITLE_GUI_UV_CLAMP) {
            /* Clamp needs a finite, non-inverted rect; equality is allowed (a degenerate but
             * still defined clamp window), while basic has no reviewed rect range condition. */
            if (!(wrap_u >= 0.0) || !(wrap_v >= 0.0)) return false;
        }

        /* The reviewed VS depth denominator: P[0x12c] - M[14]*P[0x11c]. */
        denom = (double)result.proj[3] - (double)result.matrix[14] * (double)result.proj[1];
        numer = (double)result.proj[2] - (double)result.matrix[14] * (double)result.proj[0];
        if (!isfinite(denom) || denom == 0.0 || !isfinite(numer)) return false;

        result.source = source;
        *tex_out = result;
    }
    if (src_out != NULL) *src_out = source;
    return true;
}

bool title_gui_capture_texture2d(const TitleGuiIssue *issue, TitleGuiTexture2D *out) {
    if (out == NULL) return false;
    return tgc_texture2d_common(issue, out, NULL);
}

bool title_gui_capture_quad_sources(const TitleGuiIssue *issue, TitleGuiConsumedSource *out) {
    if (out == NULL) return false;
    return tgc_texture2d_common(issue, NULL, out);
}
