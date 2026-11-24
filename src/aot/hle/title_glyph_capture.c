/* title_glyph_capture -- pure observation of the two glyph DrawElementsBaseVertex seams.
 *
 * The contract, the two LRs, the command-body register per LR and the IAGPUParticle rule are
 * stated in include/title_glyph_capture.h.  This unit owns no guest code and changes no original
 * behaviour:
 *   - no fnhook: the observation point is the existing
 *     nvnCommandBufferDrawElementsBaseVertex HLE entry, whose LR gate lives in nvn.c;
 *   - no guest write, no GXM call, no NVN or GXM object, no index decode, no primitive restart,
 *     no rasterization and no second frame writer;
 *   - the only mutable state is the counter block below, guarded by this unit's own mutex, and
 *     the log is emitted after that mutex is released -- never inside the NVN g_lock, which
 *     nvn.c has already dropped before calling in;
 *   - the classification counters (LR, mode, recording cleanliness, exact IAGPUParticle layout)
 *     are labels only.  Nothing here gates, refuses or drops a draw, and a mismatch never
 *     changes what the caller does.
 *
 * What the observation deliberately does not claim.  A recorded program guest pointer is the
 * value BindProgram left on the live command buffer, not a resolved SPK program index; the IA
 * words are the live packed attribute words, not a technique name; the VB receipt is the
 * command-body source chain resolved by nvn.c, not a GPU binding; and the sampler flag is the
 * optional registration receipt's own valid bit.  CB contents, the PS bank and the actual
 * primitive semantics are still open questions this seam only helps to answer.
 */
#include "title_glyph_capture.h"

#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "aot_memory.h"
#include "rt.h"

/* Rate limit: the first four observations and then every 64th.  Glyph batches are thousands of
 * draws per frame, so an unbounded line per draw would bury the boot log. */
#define TGY_LOG_FIRST 4u
#define TGY_LOG_EVERY 64u

/* Fixed primitive-mode histogram.  Bucket TGY_MODE_BUCKETS - 1 collects every mode at or above
 * it, so an unexpected value is still counted without an unbounded table. */
#define TGY_MODE_BUCKETS 33u
#define TGY_MODE_OTHER (TGY_MODE_BUCKETS - 1u)

/* The static IAGPUParticle rule (docs/formats/title-font-resident.md): the merged runtime
 * elements are R32G32B32_SFLOAT, R8G8B8A8_UNORM, R16G16B16A16_UINT, R16G16_SNORM and
 * R32_SFLOAT at byte offsets 0/12/16/24/28, i.e. these five packed words, with the other eleven
 * live attribute words zero and stream-0 stride 32. */
static const uint32_t tgy_ia_particle[TITLE_GLYPH_IA_PARTICLE_WORDS] = {
    0x22u, 0x18025u, 0x2002cu, 0x30013u, 0x3800au
};

/* ---- the render side's reviewed constants ---------------------------------------------
 *
 * Live root SPK anchor and program table, the same chain the accepted 2D seam reads
 * (title_gui_capture.c TGC_*; restated here because that unit's macros are file-private).
 * The metadata pool offsets are metadata-relative; the live loader already relocated them.
 * The program record is metadata+0x4028 + index*0x48, exactly as 0xee25bc..0xee25dc walks it.
 */
#define TGY_TECH_MANAGER_GOT 0x1A41B88u
#define TGY_TECH_MANAGER_CELL 0x2326AFCu
#define TGY_ROOT_SPK_MANAGER_OFF 0x4313Cu
#define TGY_ROOT_SPK_META_OFF 0x90u
#define TGY_META_DESC_POOL 0x72F20u
#define TGY_META_ID_POOL 0x77BC0u
#define TGY_META_KEY_POOL 0xC6760u
#define TGY_PROGRAM_TABLE 0x4028u
#define TGY_PROGRAM_STRIDE 0x48u
#define TGY_PROGRAM_COUNT 6311u /* the SPK header's program count, section B of the same dump */

/* The renderer's one-frame queue interval, read exactly as the reviewed 0xdbe9c8 scope reads it
 * (title_gui_capture.c TGC_QUEUE_*): slot = (u32 [renderer+0x33f4c]) ^ (u8 [renderer+0x1f]),
 * only 0/1 accepted; base = [renderer+0x43bb10+slot*4]; items = [renderer+0x43bb18+slot*4]. */
#define TGY_QUEUE_SLOT_WORD 0x33F4Cu
#define TGY_QUEUE_SLOT_MIX 0x1Fu
#define TGY_QUEUE_BASE_TABLE 0x43BB10u
#define TGY_QUEUE_COUNT_TABLE 0x43BB18u
#define TGY_QUEUE_ENTRY_BYTES 8u

/* The consumed binding record and the consumed vertex/index map. */
#define TGY_COMMAND_RECORD_OFF 0xCu
#define TGY_COMMAND_MAP_OFF 0x10u
#define TGY_COMMAND_BASE_VERTEX_OFF 0x1Cu
#define TGY_RECORD_PROGRAM_OFF 0x8u
#define TGY_RECORD_BINDING_OFF 0xCu
#define TGY_MAP_STREAM0_OFF 0x0u
#define TGY_MAP_INDEX_BUFFER_OFF 0x28u
#define TGY_BUFFER_SIZE_OFF 0x14u
#define TGY_BUFFER_SOURCE_OFF 0x20u
#define TGY_LOW_VPTR 0x19914A8u
#define TGY_LOW_ID_OFF 0x34u
#define TGY_SAMPLER_ID_OFF 0x30u
#define TGY_SAMPLER_GUEST_OFF 0x38u
#define TGY_GUEST_LIMIT 0x100000000ull
#define TGY_BINDING_INDEX_MAX 1024u /* the descriptor field is 10 bits (0xdc1fac ubfx #6,#0xa) */
#define TGY_BINDINGS_PER_RECORD_SLOT 4u
#define TGY_BINDINGS_PER_RECORD_INDEX (TGY_BINDING_INDEX_MAX * TGY_BINDINGS_PER_RECORD_SLOT)

/* NVN's quad topologies, the same three the accepted 2D seam accepts. */
#define TGY_NVN_TRIANGLE_STRIP 5u
#define TGY_NVN_TRIANGLE_FAN 6u
#define TGY_NVN_QUADS 7u
#define TGY_NVN_INDEX_U16 1u

/* The stride this IA declares, restated here so the observer stays free of the render layer's
 * header.  title_frame_draw_glyph checks its own TITLE_FRAME_GLYPH_VERTEX_STRIDE independently. */
#define TGY_VERTEX_BYTES 32u
/* Longest index run this build will copy, matching the frame layer's glyph staging cap.  A
 * longer run is counted and refused, never split across frames. */
#define TGY_MAX_INDICES 4096u

/* The immutable identity of the two rendered programs, from
 * build/native-title-v243/evidence/title-spk-glyph-cb-identity-v1/stdout.bin:
 *   record +4 = 1250 (desc-pool index), +8 = 0x800002, +0xc = 0x401002, +0x40 = 2156 (ID-pool
 *   index), +0x44 = 5 (binding count); 547 uses VS 547 / PS 547 and 6240 uses VS 6240 /
 *   PS 6232, and both share the same desc and ID arrays.
 * The five descriptor words are {len<<16 | ordinal<<6 | stageSlot} for CBGPUParticleTex (48 B,
 * ordinal 0), CBViewProjection (432 B, ordinal 1), CBHDRFactor (16 B, ordinal 2), SSLinear and
 * the texture group tBaseMap (w0 = 0x01b00000: low slot 432, sampler slot 0). */
#define TGY_PROGRAM_BINDING_COUNT 5u
#define TGY_PROGRAM_CODE_547 0x800002u
#define TGY_PROGRAM_CODE_COMMON 0x401002u
#define TGY_PROGRAM_DESC_INDEX 1250u
#define TGY_PROGRAM_ID_INDEX 2156u
#define TGY_TEXTURE_LOW_INDEX 432u /* tBaseMap w0 >> 16 */
#define TGY_TEXTURE_SAMPLER_INDEX 0u /* (w0 >> 6) & 0x3ff */
#define TGY_SPK_WRAPPER_OFF 0x38u
#define TGY_SPK_IA_OFF 0x3Cu

/* The eight glyph candidates of IA key 0x77562000.  Rendering this round is gated to
 * {547, 6240}; any other member of the list is a reviewed candidate that is counted and not
 * rendered, and anything outside the list is an unreviewed program. */
static const uint32_t tgy_candidate_programs[] = {
    547u, 6240u, 731u, 1118u, 2120u, 2500u, 4551u, 5027u
};

static const uint32_t tgy_desc_words[TGY_PROGRAM_BINDING_COUNT] = {
    0x00300000u, 0x01b00041u, 0x00100080u, 0x000400c0u, 0x01b00000u
};
static const uint32_t tgy_id_words[TGY_PROGRAM_BINDING_COUNT] = {
    0x2f6u, 0x16fu, 0x177u, 0x17bu, 0x33cu
};

/* Why a draw did not reach the sink.  Each counter is independent. */
typedef enum TgyRefusal {
    TGY_OK = 0,
    TGY_NO_SINK,
    TGY_CANDIDATE_OTHER,
    TGY_PROGRAM_UNKNOWN,
    TGY_SCOPE_MISSING,
    TGY_STATE_MISSING,
    TGY_IDENTITY,
    TGY_DRAW,
    TGY_SPAN,
    TGY_CB,
    TGY_TEXTURE,
    TGY_REENTER,
    TGY_REFUSAL_COUNT
} TgyRefusal;

typedef struct TgyRenderCounters {
    uint32_t published;
    uint32_t refused[TGY_REFUSAL_COUNT];
    uint32_t queue_hint;   /* the queue entry the last accepted body was found at */
    uint32_t queue_base;   /* the queue this hint belongs to; a new base clears the hint */
} TgyRenderCounters;

/* Resolved SPK identity of a live NVNprogram, memoised because a glyph batch binds one program
 * for thousands of draws and the resolution walks the live program table once.  The key is the
 * guest NVNprogram pointer the live state reported; a slot is rebuilt whenever the key differs,
 * so a program change is never served a stale entry.  Nothing here is cached across programs. */
#define TGY_IDENTITY_CACHE 4u
typedef struct TgyIdentity {
    uint32_t key;        /* state.program; 0 = empty slot */
    uint32_t found;      /* the live program table named a record for this key */
    uint32_t index;      /* SPK program index of that record */
    uint32_t prog;       /* that program record */
    uint32_t desc_pool;  /* the live [meta+0] this record was resolved against */
    uint32_t id_pool;    /* the live [meta+4] */
    uint32_t key_pool;   /* the live [meta+0x24] */
    uint32_t probed;     /* tgy_prove_family ran for this key */
    uint32_t family;     /* and proved the glyph family contract */
    uint32_t desc[TGY_PROGRAM_BINDING_COUNT]; /* the five live descriptor words */
} TgyIdentity;

typedef struct TgyCounters {
    uint32_t observed;                /* every observation the two LRs produced */
    uint32_t lr_flush;                /* LR 0xdbf738 */
    uint32_t lr_merged;               /* LR 0xdc03a0 */
    uint32_t lr_other;                /* an LR nvn.c should never forward: still counted */
    uint32_t mode_hist[TGY_MODE_BUCKETS];
    uint32_t recording_clean;         /* recording != 0 && recording_failed == 0 */
    uint32_t recording_unclean;       /* anything else, including an unreadable state */
    uint32_t ia_particle;             /* exact IAGPUParticle layout */
    uint32_t ia_other;                /* any other live IA layout */
} TgyCounters;

/* Written once by title_glyph_capture_install() on the boot thread before guest threads exist,
 * then read-only; the counter block is mutated only under tgy_lock. */
static bool tgy_installed;
static pthread_mutex_t tgy_lock = PTHREAD_MUTEX_INITIALIZER;
static TgyCounters tgy_counters;

/* The render side is single-threaded by construction: only the original 0xdbe9c8 consumer thread
 * reaches it, and the counters below are mutated only from that thread.  The observation counters
 * above keep their own mutex because they are also read from the log path. */
static TitleGlyphIssueSink tgy_issue_sink;
static TgyRenderCounters tgy_render;
static TgyIdentity tgy_identity[TGY_IDENTITY_CACHE];
static bool tgy_in_sink;

void title_glyph_capture_set_issue_sink(TitleGlyphIssueSink sink) {
    tgy_issue_sink = sink;
}

void title_glyph_capture_get_stats(TitleGlyphStats *out) {
    if (out == NULL) return;
    memset(out, 0, sizeof *out);
    out->published = tgy_render.published;
    out->no_sink = tgy_render.refused[TGY_NO_SINK];
    out->candidate_other = tgy_render.refused[TGY_CANDIDATE_OTHER];
    out->program_unknown = tgy_render.refused[TGY_PROGRAM_UNKNOWN];
    out->scope_missing = tgy_render.refused[TGY_SCOPE_MISSING];
    out->state_missing = tgy_render.refused[TGY_STATE_MISSING];
    out->identity_refused = tgy_render.refused[TGY_IDENTITY];
    out->draw_refused = tgy_render.refused[TGY_DRAW];
    out->span_refused = tgy_render.refused[TGY_SPAN];
    out->cb_refused = tgy_render.refused[TGY_CB];
    out->texture_refused = tgy_render.refused[TGY_TEXTURE];
    out->sink_reentered = tgy_render.refused[TGY_REENTER];
}

static void tgy_refuse(TgyRefusal reason) {
    if (reason < TGY_REFUSAL_COUNT) tgy_render.refused[reason]++;
}

static bool tgy_add_u32(uint32_t a, uint32_t b, uint32_t *out) {
    uint64_t v = (uint64_t)a + (uint64_t)b;
    if (v > 0xFFFFFFFFu) return false;
    *out = (uint32_t)v;
    return true;
}

static bool tgy_read(uint32_t guest, uint32_t size, void *dst) {
    mhgu_aot_result r;

    if (guest == 0u || size == 0u) return false;
    if ((uint64_t)guest + (uint64_t)size > TGY_GUEST_LIMIT) return false;
    r = mhgu_aot_read(guest, size, dst);
    return r.status == MHGU_AOT_OK && r.bytes_completed == size;
}

static bool tgy_rd32(uint32_t base, uint32_t off, uint32_t *out) {
    uint32_t addr;

    if (!tgy_add_u32(base, off, &addr)) return false;
    return tgy_read(addr, 4u, out);
}

static bool tgy_rd8(uint32_t base, uint32_t off, uint8_t *out) {
    uint32_t addr;

    if (!tgy_add_u32(base, off, &addr)) return false;
    return tgy_read(addr, 1u, out);
}

static bool tgy_finite(const float *values, uint32_t count) {
    uint32_t i;

    for (i = 0u; i < count; i++) {
        if (!isfinite(values[i])) return false;
    }
    return true;
}

static bool tgy_is_candidate(uint32_t index) {
    uint32_t i;

    for (i = 0u; i < (uint32_t)(sizeof tgy_candidate_programs / sizeof tgy_candidate_programs[0]);
         i++) {
        if (tgy_candidate_programs[i] == index) return true;
    }
    return false;
}

/* The binding slot of a descriptor word, exactly as the accepted 2D read rule computes it, and
 * the block length the descriptor declares.  Only the prefix `bytes` is read, and only after the
 * descriptor's own length was found to cover it. */
static bool tgy_read_cb(uint32_t record, uint32_t desc_w0, uint32_t bytes, void *dst) {
    uint32_t index = (desc_w0 >> 6) & 1023u;
    uint32_t addr_word;
    uint32_t addr;
    uint32_t off;

    if (index >= TGY_BINDING_INDEX_MAX) return false;
    if ((desc_w0 >> 16) < bytes) return false;
    if (!tgy_add_u32(record, TGY_RECORD_BINDING_OFF + index * 4u, &off)) return false;
    if (!tgy_rd32(off, 0u, &addr_word)) return false;
    addr = addr_word & ~0xFu;
    if (addr == 0u) return false;
    return tgy_read(addr, bytes, dst);
}

/* Resolve the live NVNprogram into its SPK program record once and memoise it.  The identity
 * proven here is the whole static contract of this program family; a failed resolution is
 * remembered as failed for that key, so a wrong program never becomes a second guess. */
/* Resolve a live NVNprogram to its SPK program record and index, memoised per program.
 *
 * The live state's program is the NVNprogram the original bound, and 0xdc17b8 -> 0xdc17cc build
 * that argument as [spk+0x38]+8 (docs/formats/title-gui-consumption.md).  The program table is
 * contiguous with stride 0x48 over the 6311 records the SPK header declares -- the loader itself
 * walks it with add r8,r8,#0x48 (title-spk-glyph-cb-identity-v1 section B) -- so one linear pass
 * over [record+0x38] finds the record whose wrapper+8 is this program.  A glyph batch binds one
 * program for thousands of draws, hence the memo; a program that is not found stays not found. */
static TgyIdentity *tgy_identity_for(uint32_t program_guest, uint32_t table, uint32_t desc_pool,
                                     uint32_t id_pool, uint32_t key_pool) {
    TgyIdentity *slot = NULL;
    uint32_t i;

    for (i = 0u; i < TGY_IDENTITY_CACHE; i++) {
        if (tgy_identity[i].key == program_guest) return &tgy_identity[i];
    }
    for (i = 0u; i < TGY_IDENTITY_CACHE; i++) {
        if (tgy_identity[i].key == 0u) {
            slot = &tgy_identity[i];
            break;
        }
    }
    if (slot == NULL) slot = &tgy_identity[TGY_IDENTITY_CACHE - 1u];
    memset(slot, 0, sizeof *slot);
    slot->key = program_guest;
    slot->desc_pool = desc_pool; /* the live metadata bases are process-wide constants */
    slot->id_pool = id_pool;
    slot->key_pool = key_pool;

    for (i = 0u; i < TGY_PROGRAM_COUNT; i++) {
        uint32_t candidate = table + i * TGY_PROGRAM_STRIDE;
        uint32_t link = 0u;

        if ((uint64_t)candidate + TGY_SPK_WRAPPER_OFF + 4u > TGY_GUEST_LIMIT) break;
        if (!tgy_rd32(candidate, TGY_SPK_WRAPPER_OFF, &link)) continue;
        if (link == 0u || link + 8u != program_guest) continue;
        slot->prog = candidate;
        slot->index = i;
        slot->found = 1u;
        break;
    }
    return slot;
}

/* Prove the reviewed glyph-family contract of an already-indexed program record, once per
 * program: the two immutable words, the binding count, the two relocated pool pointers, the five
 * descriptor words, the five MFX IDs and the key record that names this index.  Values come from
 * build/native-title-v243/evidence/title-spk-glyph-cb-identity-v1/stdout.bin section A; the pool
 * bases are the live relocated [meta+0]/[meta+4]/[meta+0x24], the same three the accepted 2D seam
 * proves.  The accepted VS/PS pairs are 547/547 and 6240/6232 -- the other six candidates of the
 * same IA key have other descriptor tables and never reach here. */
static bool tgy_prove_family(TgyIdentity *id, uint32_t meta) {
    uint32_t desc_ptr;
    uint32_t id_ptr;
    uint32_t keybase;
    uint32_t key[4];
    uint32_t descs[TGY_PROGRAM_BINDING_COUNT * 2u];
    uint32_t ids[TGY_PROGRAM_BINDING_COUNT];
    uint32_t w;
    uint32_t vs_id;
    uint32_t ps_id;
    uint32_t expected;
    uint64_t key_off;
    uint32_t i;

    if (id->probed != 0u) return id->family != 0u;
    id->probed = 1u;

    if (!tgy_rd32(id->prog, 8u, &w) || w != TGY_PROGRAM_CODE_547) return false;
    if (!tgy_rd32(id->prog, 0xCu, &w) || w != TGY_PROGRAM_CODE_COMMON) return false;
    if (!tgy_rd32(id->prog, 0x44u, &w) || w != TGY_PROGRAM_BINDING_COUNT) return false;
    if (!tgy_rd32(id->prog, 0x20u, &vs_id) || !tgy_rd32(id->prog, 0x24u, &ps_id)) return false;
    if (id->index == TITLE_GLYPH_PROGRAM_PARTICLE) {
        if (vs_id != 547u || ps_id != 547u) return false;
    } else {
        if (vs_id != 6240u || ps_id != 6232u) return false;
    }
    if (!tgy_add_u32(id->desc_pool, TGY_PROGRAM_DESC_INDEX * 8u, &expected)) return false;
    if (!tgy_rd32(id->prog, 4u, &desc_ptr) || desc_ptr != expected) return false;
    if (!tgy_add_u32(id->id_pool, TGY_PROGRAM_ID_INDEX * 4u, &expected)) return false;
    if (!tgy_rd32(id->prog, 0x40u, &id_ptr) || id_ptr != expected) return false;
    if (!tgy_read(desc_ptr, (uint32_t)sizeof descs, descs)) return false;
    for (i = 0u; i < TGY_PROGRAM_BINDING_COUNT; i++) {
        if (descs[2u * i] != tgy_desc_words[i] || descs[2u * i + 1u] != 0u) return false;
    }
    if (!tgy_read(id_ptr, (uint32_t)sizeof ids, ids)) return false;
    for (i = 0u; i < TGY_PROGRAM_BINDING_COUNT; i++) {
        if (ids[i] != tgy_id_words[i]) return false;
    }

    /* Key record index+1 is the whole {lo, hi, next, program} entry; its program field must name
     * this index.  The two key halves are not compared: this round identifies the program by its
     * index, descriptor table and MFX IDs, all proved above. */
    if (!tgy_rd32(meta, 0x24u, &keybase) || keybase != id->key_pool) return false;
    key_off = ((uint64_t)id->index + 1u) * 16u;
    if ((uint64_t)keybase + key_off + 16u > TGY_GUEST_LIMIT) return false;
    if (!tgy_read(keybase + (uint32_t)key_off, 16u, key)) return false;
    if ((key[3] & 0x7FFFFFFFu) != id->index) return false;

    memcpy(id->desc, descs, sizeof id->desc);
    id->family = 1u;
    return true;
}

bool title_glyph_capture_install(void) {
    /* Nothing to preflight: there is no instruction word to verify and no hook slot to claim,
     * because the observation point is an HLE entry this build already owns.  A repeated call
     * keeps the counters that the running observation already collected. */
    if (tgy_installed) return true;
    pthread_mutex_lock(&tgy_lock);
    memset(&tgy_counters, 0, sizeof tgy_counters);
    pthread_mutex_unlock(&tgy_lock);
    tgy_installed = true;
    return true;
}

bool title_glyph_capture_installed(void) {
    return tgy_installed;
}

/* Exact-label test only; never a gate.  A state nvn.c could not read has valid = 0 and every
 * field zero, so it is classified as ia_other rather than being mistaken for the particle
 * layout. */
static bool tgy_ia_is_particle(const TitleGuiLiveState *state) {
    uint32_t i;

    if (state == NULL || state->valid == 0u) return false;
    for (i = 0u; i < TITLE_GLYPH_IA_PARTICLE_WORDS; i++)
        if (state->attrib_words[i] != tgy_ia_particle[i]) return false;
    for (i = TITLE_GLYPH_IA_PARTICLE_WORDS; i < TITLE_GUI_ATTRIB_COUNT; i++)
        if (state->attrib_words[i] != 0u) return false;
    return state->stream_stride[0] == TITLE_GLYPH_IA_STRIDE0;
}

/* Find the command body this draw consumed.  nvn.c selects the register the disassembly proves
 * (r11 at 0xdbf738, r6 at 0xdc03a0) but the observer signature carries no register value, so the
 * body is recovered from the frame's own sorted queue -- the same interval the 2D seam reads and
 * the same interval this round's ordering requirement is about:
 *   - every entry is {sort key, command body pointer} (0xb3eff4 writes word 1, 0xdbe9c8 walks
 *     the interval in order), and the consumed body is the one whose +0x10 is the live
 *     vertex/index map the state just resolved and whose +0x1c is the raw baseVertex;
 *   - the search starts at the entry after the last accepted body, because the original consumer
 *     walks the interval in order, and takes the first candidate that then passes the whole SPK
 *     identity check below -- the record found at [body+0xc] must name the very program the live
 *     state reported, which is what makes a wrong candidate impossible rather than unlikely;
 *   - if the window finds nothing, the whole interval is scanned once.  No match is a counted
 *     refusal; the observer never guesses a body.
 */
static uint32_t tgy_find_command(uint32_t renderer, uint32_t map, uint32_t base_vertex,
                                 uint32_t program_guest, uint32_t *queue_begin_out,
                                 uint32_t *queue_end_out) {
    uint32_t slot_word = 0u;
    uint8_t mix = 0u;
    uint32_t slot;
    uint32_t base = 0u;
    uint32_t items = 0u;
    uint32_t end;
    uint32_t scanned;
    uint32_t start;

    if (queue_begin_out != NULL) *queue_begin_out = 0u;
    if (queue_end_out != NULL) *queue_end_out = 0u;
    if (renderer == 0u || map == 0u) return 0u;
    if (!tgy_rd32(renderer, TGY_QUEUE_SLOT_WORD, &slot_word)) return 0u;
    if (!tgy_rd8(renderer, TGY_QUEUE_SLOT_MIX, &mix)) return 0u;
    slot = slot_word ^ (uint32_t)mix;
    if (slot > 1u) return 0u;
    if (!tgy_rd32(renderer, TGY_QUEUE_BASE_TABLE + slot * 4u, &base) || base == 0u) return 0u;
    if (!tgy_rd32(renderer, TGY_QUEUE_COUNT_TABLE + slot * 4u, &items) || items == 0u)
        return 0u;
    if ((uint64_t)base + (uint64_t)items * TGY_QUEUE_ENTRY_BYTES > TGY_GUEST_LIMIT) return 0u;
    end = base + items * TGY_QUEUE_ENTRY_BYTES;
    if (queue_begin_out != NULL) *queue_begin_out = base;
    if (queue_end_out != NULL) *queue_end_out = end;

    if (tgy_render.queue_base != base) {
        tgy_render.queue_base = base;
        tgy_render.queue_hint = 0u;
    }
    start = tgy_render.queue_hint;
    if (start >= items) start = 0u;

    for (scanned = 0u; scanned < items; scanned++) {
        uint32_t entry_index = start + scanned;
        uint32_t entry;
        uint32_t body;
        uint32_t body_map;
        uint32_t body_base_vertex;
        uint32_t record;
        uint32_t prog;
        uint32_t wrapper;

        if (entry_index >= items) entry_index -= items; /* one pass, wrapping inside this frame */
        entry = base + entry_index * TGY_QUEUE_ENTRY_BYTES;
        if (!tgy_rd32(entry + 4u, 0u, &body) || body == 0u) continue;
        if (!tgy_rd32(body, TGY_COMMAND_MAP_OFF, &body_map) || body_map != map) continue;
        if (!tgy_rd32(body, TGY_COMMAND_BASE_VERTEX_OFF, &body_base_vertex) ||
            body_base_vertex != base_vertex)
            continue;
        if (!tgy_rd32(body, TGY_COMMAND_RECORD_OFF, &record) || record == 0u) continue;
        if (!tgy_rd32(record, TGY_RECORD_PROGRAM_OFF, &prog) || prog == 0u) continue;
        if (!tgy_rd32(prog, TGY_SPK_WRAPPER_OFF, &wrapper) || wrapper == 0u) continue;
        if (wrapper + 8u != program_guest) continue;
        tgy_render.queue_hint = entry_index + 1u;
        if (tgy_render.queue_hint >= items) tgy_render.queue_hint = 0u;
        return body;
    }
    return 0u;
}

static TgyRefusal tgy_parse(uint32_t cmd_buffer, uint32_t mode, uint32_t type, int32_t count,
                            uint64_t index_buffer, int32_t base_vertex, uint32_t lr,
                            const TitleGuiLiveState *state, TitleGlyphIssue *out) {
    TitleGlyphIssue issue;
    TgyIdentity *id;
    uint32_t renderer = 0u;
    uint32_t scope_cmd = 0u;
    uint32_t meta = 0u;
    uint32_t cell = 0u;
    uint32_t manager = 0u;
    uint32_t root = 0u;
    uint32_t expected = 0u;
    uint32_t desc_pool = 0u;
    uint32_t id_pool = 0u;
    uint32_t key_pool = 0u;
    uint32_t table = 0u;
    uint32_t prog = 0u;
    uint32_t bound = 0u;
    uint32_t body = 0u;
    uint32_t record = 0u;
    uint32_t probe = 0u;
    uint32_t qb = 0u;
    uint32_t qe = 0u;
    uint32_t map = 0u;
    uint32_t buffer_record = 0u;
    uint32_t buffer_source = 0u;
    uint32_t buffer_size = 0u;
    uint32_t offset = 0u;
    uint32_t span = 0u;
    uint32_t ib_record = 0u;
    uint32_t ib_source = 0u;
    uint32_t ib_size = 0u;
    uint32_t desc_w0 = 0u;
    uint32_t low_index = 0u;
    uint32_t sampler_index = 0u;
    uint32_t low_record = 0u;
    uint32_t sampler_record = 0u;
    uint32_t sampler_guest = 0u;
    uint32_t vptr = 0u;
    uint32_t ia = 0u;
    uint32_t ia_words[TITLE_GUI_ATTRIB_COUNT + 2u * TITLE_GUI_STREAM_COUNT];
    uint64_t ib_u64 = index_buffer;
    unsigned i;

    memset(&issue, 0, sizeof issue);

    /* The frame identity and the ordering base: the live 0xdbe9c8 consumer scope, which this
     * draw is inside of.  A scope of another command buffer means the observer was reached
     * outside the reviewed consumer, and nothing here is provable. */
    if (!title_gui_capture_current_consumer(&renderer, &scope_cmd) || renderer == 0u ||
        scope_cmd != cmd_buffer)
        return TGY_SCOPE_MISSING;
    if (!state->valid || state->recording == 0u || state->recording_failed != 0u ||
        state->program == 0u)
        return TGY_STATE_MISSING;

    /* Draw shape, the same quad topologies and u16 index type the accepted 2D seam accepts. */
    if (mode != TGY_NVN_TRIANGLE_STRIP && mode != TGY_NVN_TRIANGLE_FAN && mode != TGY_NVN_QUADS)
        return TGY_DRAW;
    if (type != TGY_NVN_INDEX_U16) return TGY_DRAW;
    if (count <= 0 || (uint32_t)count > TGY_MAX_INDICES) return TGY_DRAW;
    if ((count & 3) != 0) return TGY_DRAW; /* quad runs end on a 0xffff separator */
    if (base_vertex < 0) return TGY_DRAW;
    if (ib_u64 == 0u || (ib_u64 & 1u) != 0u || ib_u64 + (uint64_t)count * 2u > TGY_GUEST_LIMIT)
        return TGY_DRAW;

    /* The live root SPK and its three relocated metadata bases, exactly as the 2D seam proves
     * them.  A raw file offset means this is not the live root SPK and nothing is inferred. */
    if (!tgy_rd32(TGY_TECH_MANAGER_GOT, 0u, &cell) || cell != TGY_TECH_MANAGER_CELL)
        return TGY_IDENTITY;
    if (!tgy_rd32(cell, 0u, &manager) || manager == 0u) return TGY_IDENTITY;
    if (!tgy_rd32(manager, TGY_ROOT_SPK_MANAGER_OFF, &root) || root == 0u) return TGY_IDENTITY;
    if (!tgy_rd32(root, TGY_ROOT_SPK_META_OFF, &meta) || meta == 0u) return TGY_IDENTITY;
    if (!tgy_add_u32(meta, TGY_META_DESC_POOL, &expected)) return TGY_IDENTITY;
    if (!tgy_rd32(meta, 0u, &desc_pool) || desc_pool != expected) return TGY_IDENTITY;
    if (!tgy_add_u32(meta, TGY_META_ID_POOL, &expected)) return TGY_IDENTITY;
    if (!tgy_rd32(meta, 4u, &id_pool) || id_pool != expected) return TGY_IDENTITY;
    if (!tgy_add_u32(meta, TGY_META_KEY_POOL, &expected)) return TGY_IDENTITY;
    if (!tgy_rd32(meta, 0x24u, &key_pool) || key_pool != expected) return TGY_IDENTITY;
    if (!tgy_add_u32(meta, TGY_PROGRAM_TABLE, &table)) return TGY_IDENTITY;

    id = tgy_identity_for(state->program, table, desc_pool, id_pool, key_pool);
    if (id == NULL || id->found == 0u) return TGY_IDENTITY;
    if (id->index != TITLE_GLYPH_PROGRAM_PARTICLE &&
        id->index != TITLE_GLYPH_PROGRAM_PARTICLE_HDR) {
        /* A program of this IA key that this round does not render is counted, not guessed at;
         * a program outside the reviewed candidate list is refused. */
        return tgy_is_candidate(id->index) ? TGY_CANDIDATE_OTHER : TGY_PROGRAM_UNKNOWN;
    }
    if (!tgy_prove_family(id, meta)) return TGY_IDENTITY;
    prog = id->prog;

    /* The program's live IA table must be IAGPUParticle, and the attribute state the draw
     * copied must equal it word for word: the same double check the accepted 2D seam makes. */
    if (!tgy_rd32(prog, TGY_SPK_IA_OFF, &ia) || ia == 0u) return TGY_IDENTITY;
    if (!tgy_read(ia, (uint32_t)sizeof ia_words, ia_words)) return TGY_IDENTITY;
    /* 0xdc17dc/0xdc1808 pass 16 attribute words from IA+0 and 4 stream pairs from IA+0x40, so
     * the table is compared word for word with the state this draw copied, and the first five
     * words additionally against the reviewed IAGPUParticle layout. */
    for (i = 0u; i < TITLE_GUI_ATTRIB_COUNT; i++) {
        if (ia_words[i] != state->attrib_words[i]) return TGY_IDENTITY;
        if (i < TITLE_GLYPH_IA_PARTICLE_WORDS && ia_words[i] != tgy_ia_particle[i])
            return TGY_IDENTITY;
    }
    for (i = 0u; i < TITLE_GUI_STREAM_COUNT; i++) {
        if (ia_words[TITLE_GUI_ATTRIB_COUNT + 2u * i] != state->stream_stride[i])
            return TGY_IDENTITY;
        if (ia_words[TITLE_GUI_ATTRIB_COUNT + 2u * i + 1u] != state->stream_divisor[i])
            return TGY_IDENTITY;
    }
    if (!tgy_ia_is_particle(state)) return TGY_STATE_MISSING;
    if (!tgy_rd32(prog, 0x44u, &bound) || bound != TGY_PROGRAM_BINDING_COUNT) return TGY_IDENTITY;

    /* The command body of this draw, from the frame's own sorted queue.  The live state's
     * resolved stream-0 chain is the search anchor, so a state that never resolved one is a
     * span refusal rather than an identity one; a queue that names no such body is identity. */
    map = state->vb_geometry;
    if (map == 0u) return TGY_SPAN;
    body = tgy_find_command(renderer, map, (uint32_t)base_vertex, state->program, &qb, &qe);
    if (body == 0u) return TGY_IDENTITY;
    if (!tgy_rd32(body, TGY_COMMAND_RECORD_OFF, &record) || record == 0u) return TGY_IDENTITY;
    if (!tgy_rd32(record, TGY_RECORD_PROGRAM_OFF, &probe) || probe != prog) return TGY_IDENTITY;

    /* The three constant blocks, each through its own descriptor word and the reviewed read
     * rule.  All 48/432/16 bytes are carried verbatim; only the floats this program actually
     * reads are required to be finite, because the rest is bytes the original also read and
     * ignored, and refusing on them would refuse a draw the original drew. */
    if (!tgy_read_cb(record, id->desc[0], (uint32_t)sizeof issue.particle, issue.particle))
        return TGY_CB;
    if (!tgy_read_cb(record, id->desc[1], (uint32_t)sizeof issue.view_proj, issue.view_proj))
        return TGY_CB;
    if (!tgy_read_cb(record, id->desc[2], (uint32_t)sizeof issue.hdr, issue.hdr)) return TGY_CB;
    if (!tgy_finite(issue.particle, (uint32_t)(sizeof issue.particle / sizeof issue.particle[0])))
        return TGY_CB;
    if (!tgy_finite(issue.hdr, (uint32_t)(sizeof issue.hdr / sizeof issue.hdr[0])))
        return TGY_CB;
    if (!tgy_finite(issue.view_proj, 16u)) return TGY_CB;          /* the matrix and translation */
    if (!tgy_finite(&issue.view_proj[44], 7u)) return TGY_CB;      /* the two axis vectors */

    /* The sampled surface.  0xdc1f9c..0xdc1fb0 reads the texture descriptor's word 0 as
     * low slot = w0 >> 16 and sampler slot = (w0 >> 6) & 0x3ff, both dereferenced from
     * record+0xc (add sl, r0, #0xc at 0xdc1f50) with no bound and no alignment mask.  For this
     * family w0 is 0x01b00000, i.e. low slot 432 -- far above the program's binding count of 5,
     * so the 2D seam's low_index < w44 bound does not apply here and cannot be reused.  What is
     * asserted instead is the 10-bit field itself, a readable 32-bit slot value, and the low's
     * own vptr being 0x19914a8, which is what makes an unrelated word fail closed. */
    desc_w0 = id->desc[TGY_PROGRAM_BINDING_COUNT - 1u];
    low_index = desc_w0 >> 16;
    sampler_index = (desc_w0 >> 6) & (TGY_BINDING_INDEX_MAX - 1u);
    if (low_index >= TGY_BINDING_INDEX_MAX || sampler_index >= TGY_BINDING_INDEX_MAX)
        return TGY_TEXTURE;
    if (!tgy_rd32(record, TGY_RECORD_BINDING_OFF + low_index * 4u, &low_record) ||
        low_record == 0u)
        return TGY_TEXTURE;
    if (!tgy_rd32(low_record, 0u, &vptr) || vptr != TGY_LOW_VPTR) return TGY_TEXTURE;
    if (!title_font_atlas_lookup(low_record, &issue.atlas) || issue.atlas.texture == NULL)
        return TGY_TEXTURE;
    if (issue.atlas.guest_low != low_record) return TGY_TEXTURE;
    if (!tgy_rd32(low_record, TGY_LOW_ID_OFF, &issue.low_id)) return TGY_TEXTURE;

    /* The sampler this draw really bound is the live host receipt the accepted GUI path uses.
     * The descriptor's sampler slot is cross-checked against it when the slot names that
     * record; the cross-check is not required, because a slot value is not what this render
     * samples with.  Without a live sampler receipt there is nothing to bind, so that is a
     * counted refusal. */
    if (state->sampler.valid == 0u) return TGY_TEXTURE;
    issue.sampler = state->sampler;
    if (tgy_rd32(record, TGY_RECORD_BINDING_OFF + sampler_index * 4u, &sampler_record) &&
        sampler_record != 0u) {
        issue.sampler_record = sampler_record;
        if (tgy_rd32(sampler_record, TGY_SAMPLER_ID_OFF, &issue.sampler_id) &&
            issue.sampler_id == (issue.sampler.sampler_id & 0xFFFu) &&
            tgy_add_u32(sampler_record, TGY_SAMPLER_GUEST_OFF, &sampler_guest) &&
            sampler_guest == issue.sampler.sampler_guest) {
            issue.sampler_matched = 1u;
        } else {
            issue.sampler_record = 0u;
            issue.sampler_id = 0u;
        }
    }

    /* The vertex span, proved the way the 2D seam proves it: the geometry record the live state
     * resolved, its stream-0 owner, that owner's source buffer, the geometry offset, and the
     * live bind address and size.  Streams 1..3 must be idle, so no other active geometry is
     * inferred from a leftover slot. */
    if (!tgy_rd32(map, TGY_MAP_STREAM0_OFF, &buffer_record) || buffer_record == 0u)
        return TGY_SPAN;
    if (state->vb_record != buffer_record || state->vb_geometry != map) return TGY_SPAN;
    if (!tgy_rd32(buffer_record, TGY_BUFFER_SOURCE_OFF, &buffer_source) || buffer_source == 0u)
        return TGY_SPAN;
    if (state->vb_source != buffer_source) return TGY_SPAN;
    if (!tgy_rd32(buffer_record, TGY_BUFFER_SIZE_OFF, &buffer_size) || buffer_size == 0u)
        return TGY_SPAN;
    if (buffer_size > state->vb_source_size || state->vb_base == 0u) return TGY_SPAN;
    if (state->vb_address[0] < state->vb_base) return TGY_SPAN;
    offset = (uint32_t)(state->vb_address[0] - state->vb_base);
    if ((uint64_t)offset > (uint64_t)buffer_size) return TGY_SPAN;
    span = buffer_size - offset;
    if ((uint64_t)span < (uint64_t)count * TGY_VERTEX_BYTES) return TGY_SPAN;
    if (state->vb_size[0] != span) return TGY_SPAN;
    if (state->vb_address[0] > 0xFFFFFFFFull || state->vb_resolved[0] == 0u) return TGY_SPAN;
    if (state->stream_stride[0] != TGY_VERTEX_BYTES ||
        state->stream_divisor[0] != 0u)
        return TGY_SPAN;
    for (i = 1u; i < TITLE_GUI_STREAM_COUNT; i++) {
        if (state->stream_stride[i] != 0u || state->stream_divisor[i] != 0u) return TGY_SPAN;
    }
    if (state->vb_address[0] + (uint64_t)span > TGY_GUEST_LIMIT) return TGY_SPAN;
    issue.vb_address = (uint32_t)state->vb_address[0];
    issue.vb_size = span;

    /* The index span.  [map+0x28] is the index buffer record and +0x20 its source; the drawn
     * count must fit the record's declared size and the address must stay in 32-bit guest
     * space.  `first` is already folded into the address by the original (0xdbf718), and the
     * buffer's base address lives in the host NVNbuffer table this unit cannot reach, so the
     * declared size plus the present layer's own successful read are the bounds asserted here. */
    if (!tgy_rd32(map, TGY_MAP_INDEX_BUFFER_OFF, &ib_record) || ib_record == 0u) return TGY_SPAN;
    if (!tgy_rd32(ib_record, TGY_BUFFER_SOURCE_OFF, &ib_source) || ib_source == 0u) return TGY_SPAN;
    if (!tgy_rd32(ib_record, TGY_BUFFER_SIZE_OFF, &ib_size) || ib_size == 0u) return TGY_SPAN;
    if ((uint64_t)count * 2u > (uint64_t)ib_size) return TGY_SPAN;

    issue.renderer = renderer;
    issue.cmd_buffer = cmd_buffer;
    issue.command = body;
    issue.lr = lr;
    issue.queue_begin = qb;
    issue.queue_end = qe;
    issue.sequence = tgy_render.published + 1u;
    issue.program_index = id->index;
    issue.record = record;
    issue.prog = prog;
    issue.binding_bound = bound;
    issue.low_record = low_record;
    issue.mode = mode;
    issue.type = type;
    issue.count = (uint32_t)count;
    issue.base_vertex = (uint32_t)base_vertex;
    issue.ib_address = (uint32_t)ib_u64;
    issue.ib_record = ib_record;
    issue.ib_size = ib_size;
    issue.state = *state;
    *out = issue;
    return TGY_OK;
}

void title_glyph_capture_observe_draw_elements(uint32_t cmd_buffer, uint32_t mode, uint32_t type,
                                               int32_t count, uint64_t index_buffer,
                                               int32_t base_vertex, uint32_t lr,
                                               const TitleGuiLiveState *state) {
    TitleGuiLiveState unread;
    TgyCounters now;
    uint32_t bucket;
    bool particle;

    if (!tgy_installed) return;
    if (state == NULL) {
        memset(&unread, 0, sizeof unread);
        state = &unread;
    }
    bucket = (mode < TGY_MODE_OTHER) ? mode : TGY_MODE_OTHER;
    particle = tgy_ia_is_particle(state);

    pthread_mutex_lock(&tgy_lock);
    {
        tgy_counters.observed++;
        if (lr == TITLE_GLYPH_LR_FLUSH) tgy_counters.lr_flush++;
        else if (lr == TITLE_GLYPH_LR_MERGED) tgy_counters.lr_merged++;
        else tgy_counters.lr_other++;
        tgy_counters.mode_hist[bucket]++;
        if (state->recording != 0u && state->recording_failed == 0u) tgy_counters.recording_clean++;
        else tgy_counters.recording_unclean++;
        if (particle) tgy_counters.ia_particle++;
        else tgy_counters.ia_other++;
        now = tgy_counters;
    }
    pthread_mutex_unlock(&tgy_lock);

    /* The render side, outside the observation lock.  Without a sink this unit stays exactly the
     * observer it was; with one, every candidate draw is parsed and published or counted as a
     * named refusal.  Nothing here writes guest memory, calls GXM or changes the observed call. */
    if (tgy_issue_sink == NULL) {
        tgy_refuse(TGY_NO_SINK);
    } else if (tgy_in_sink) {
        /* A draw issued from inside the sink (a render callback that reached NVN) is refused
         * rather than recursed into the same borrowed issue. */
        tgy_refuse(TGY_REENTER);
    } else {
        TitleGlyphIssue issue;
        TgyRefusal reason = tgy_parse(cmd_buffer, mode, type, count, index_buffer, base_vertex,
                                      lr, state, &issue);

        if (reason != TGY_OK) {
            tgy_refuse(reason);
        } else {
            tgy_render.published = issue.sequence;
            tgy_in_sink = true;
            tgy_issue_sink(&issue);
            tgy_in_sink = false;
        }
    }

    if (now.observed > TGY_LOG_FIRST && (now.observed % TGY_LOG_EVERY) != 0u) return;

    /* One record line, emitted with no lock held: the raw consumed call, the live-state flags
     * nvn.c copied, the stream-0 source receipt, the sampler validity, then the counters. */
    LOG("[glyph] observe %u lr %08x cmd %08x mode %u type %u count %d baseVertex %d ib %016llx | "
        "state valid %u recording %u failed %u program %08x attribs %u ia %08x %08x %08x %08x %08x "
        "s0 stride %u divisor %u vb base %llu size %llu resolved %u sampler %u | "
        "counters total %u flush %u merged %u other %u mode %u clean %u unclean %u particleIa %u "
        "otherIa %u | render published %u cand %u unk %u scope %u state %u ident %u draw %u "
        "span %u cb %u tex %u reenter %u\n",
        (unsigned)now.observed, (unsigned)lr, (unsigned)cmd_buffer, (unsigned)mode, (unsigned)type,
        (int)count, (int)base_vertex, (unsigned long long)index_buffer,
        (unsigned)state->valid, (unsigned)state->recording, (unsigned)state->recording_failed,
        (unsigned)state->program, (unsigned)state->attrib_count,
        (unsigned)state->attrib_words[0], (unsigned)state->attrib_words[1],
        (unsigned)state->attrib_words[2], (unsigned)state->attrib_words[3],
        (unsigned)state->attrib_words[4],
        (unsigned)state->stream_stride[0], (unsigned)state->stream_divisor[0],
        (unsigned long long)state->vb_base, (unsigned long long)state->vb_source_size,
        (unsigned)state->vb_resolved[0], (unsigned)state->sampler.valid,
        (unsigned)now.observed, (unsigned)now.lr_flush, (unsigned)now.lr_merged,
        (unsigned)now.lr_other, (unsigned)now.mode_hist[bucket],
        (unsigned)now.recording_clean, (unsigned)now.recording_unclean,
        (unsigned)now.ia_particle, (unsigned)now.ia_other,
        (unsigned)tgy_render.published, (unsigned)tgy_render.refused[TGY_CANDIDATE_OTHER],
        (unsigned)tgy_render.refused[TGY_PROGRAM_UNKNOWN],
        (unsigned)tgy_render.refused[TGY_SCOPE_MISSING],
        (unsigned)tgy_render.refused[TGY_STATE_MISSING],
        (unsigned)tgy_render.refused[TGY_IDENTITY], (unsigned)tgy_render.refused[TGY_DRAW],
        (unsigned)tgy_render.refused[TGY_SPAN], (unsigned)tgy_render.refused[TGY_CB],
        (unsigned)tgy_render.refused[TGY_TEXTURE], (unsigned)tgy_render.refused[TGY_REENTER]);
}
