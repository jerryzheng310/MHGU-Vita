/* Explicit opt-in "arbiter caller" profile.
 *
 * WHAT THIS PROFILE IS
 *   The wrapper profile answers the libctru CreateAddressArbiter wrapper's
 *   svc #0x21 with a real Result 0 / real handle, runs the four pinned wrapper
 *   words and then has to stop at the PC the wrapper's real `bx lr` commits,
 *   because nothing modelled the caller.  That caller really does continue, and
 *   the five original words it runs are pinned
 *   (docs/evidence/runtime/arbiter-caller-c-v1/static-next-words-v1/words.json,
 *   code sha256 961dd77c...0018):
 *
 *     0x0012aac4  e2000102  and r0,r0,#0x80000000   imm 2 ROR 2, S=0: no NZCV
 *     0x0012aac8  e3500000  cmp r0,#0                real N/Z/C/V
 *     0x0012aacc  a59d0000  ldrge r0,[sp]            GE = N == V only
 *     0x0012aad0  a5840000  strge r0,[r4]            the caller's DATA global
 *     0x0012aad4  e8bd8038  pop {r3,r4,r5,pc}        pc from the saved LR slot
 *
 *   Entering it leaves SP at 0x0fffffe0 (the caller's out slot, which now holds
 *   the real handle the wrapper stored), r4 = 0x00d41058 (the initialized-data
 *   global, still 0), LR = 0x0012aac4 and NZCV from the prefix's own `cmp r0,#0`.
 *   The five words then write that live handle into the DATA global through the
 *   guest map and POP the real stack frame back: r3 becomes the handle, r4/r5 get
 *   their original (opaque) raw values and unknownness back, SP returns to
 *   0x0ffffff0 and PC comes from the saved LR slot 0x0fffffec = 0x0012aae4.
 *
 * WHAT IS DELIBERATELY NOT DONE
 *   0x0012aad8 is the literal 0x00d41058 and 0x0012aadc is another helper's
 *   entry; neither is pinned here, so neither can be fetched as an instruction.
 *   After the POP nothing at the restored PC is executed even if that PC happens
 *   to be an otherwise supported dispatch point: the stage is exactly five words.
 *   The only exception is the explicit opt-in arbiter-TLS profile, which CONTINUES
 *   at the restored PC 0x0012aae4 with its own five pinned helper words; this file
 *   then reports the fifth word as a normal committed slot (ENTRY_DISPATCH_STEP)
 *   instead of the stage stop, and the helper stage owns the stop from there.  This
 *   caller profile's own stop is unchanged.
 *   The wrapper (four words), kernel (stops at 0x0012b118) and platform (refuses
 *   the svc) profiles keep their exact previous behaviour: every entry point here
 *   checks the explicit caller opt-in first.
 *
 * ONE WORD = ONE CHECKED TRANSACTION
 *   Each word is re-read from the guest map, compared with its pinned original and
 *   decoded field by field (condition, opcode, registers, offset, S bit, the real
 *   0x80000000 AND mask, cmp #0).  A refusal leaves the CPU, NZCV, guest memory,
 *   epochs, the write counter, the PUSH provenance records, the object table and
 *   the semantic-step count exactly as they were (*evaluated == 0).  Every store
 *   goes through gr_map_write_u32(), so span permissions, knownness and the write
 *   epoch are the model's, never a host memcpy.  The fifth word reuses the shared
 *   exec_pop(), which validates every slot (raw bits, knownness, PUSH provenance,
 *   write epoch, PC legality) before committing anything, so a bad frame is
 *   refused as a whole instead of being half-popped.
 *
 * THE FIFTH WORD'S PRIVATE TRANSACTION VIEW
 *   The wrapper's own out slot IS the slot this frame's PUSH saved r3 into, and the
 *   real code overwrites that slot twice after the PUSH: the caller's own
 *   `mov r0,#0; str r0,[sp]` and the wrapper's `str r1,[r2]` with the handle the
 *   svc committed.  That ONE r3 scratch record therefore can never match the slot
 *   again (its raw value, knownness and write epoch are all superseded), while
 *   r4/r5/pc must keep their exact original identity.  So the POP runs the shared
 *   exec_pop() on a PRIVATE COPY of the backend: the inline PUSH ledger is copied
 *   with it, the guest map is only ever read, and the HLE-owned object table is
 *   neither cloned nor touched.  ONLY when this run can really prove that scratch
 *   slot -- answered svc, four wrapper words really executed, wrapper_outptr ==
 *   the current SP, the slot's live word == the committed handle, and a live write
 *   epoch exactly two writes past that record's -- is that single r3 record
 *   retired, and only inside the copy.  Nothing else is pruned: r4/r5/pc keep
 *   their records.  That proof is a PRECONDITION of this profile, not an
 *   optimisation: when it does not hold, the fifth word is REFUSED outright (no
 *   slot consumed, nothing published) and there is no fallback to the strict
 *   shared POP, because the caller's out slot is then an ordinary known slot and
 *   that POP would legitimately accept a numeric load this run cannot justify.
 *   Only a commit is published back, field by field (register file, knownness,
 *   PC, inline ledger); a refusal publishes nothing at all.
 *
 * RECEIPT
 *   The five-word receipt (stage flag, per-word count, the real GE decode, the
 *   stack word LDRGE read, the DATA store and the restored PC/SP) lives in the
 *   private gr_entry_witness only: this round adds NO field to the device state
 *   JSON, and a host witness is not a device receipt.
 */
#include "backend_entry_internal.h"

#define CALLER_AND_PC 0x0012aac4u
#define CALLER_CMP_PC 0x0012aac8u
#define CALLER_LDRGE_PC 0x0012aaccu
#define CALLER_STRGE_PC 0x0012aad0u
#define CALLER_POP_PC 0x0012aad4u

/* The five real original words, in original order.  Each one is verified through
 * the guest map both at init and immediately before it is executed. */
static const entry_pin ENTRY_CALLER_PINS[] = {
    {CALLER_AND_PC, 0xe2000102u},  /* and r0,r0,#0x80000000 */
    {CALLER_CMP_PC, 0xe3500000u},  /* cmp r0,#0             */
    {CALLER_LDRGE_PC, 0xa59d0000u}, /* ldrge r0,[sp]        */
    {CALLER_STRGE_PC, 0xa5840000u}, /* strge r0,[r4]        */
    {CALLER_POP_PC, 0xe8bd8038u}   /* pop {r3,r4,r5,pc}     */
};
#define ENTRY_CALLER_PIN_COUNT (sizeof(ENTRY_CALLER_PINS) / sizeof(ENTRY_CALLER_PINS[0]))

#define CALLER_SP_INDEX 13u
#define CALLER_GLOBAL_INDEX 4u
#define CALLER_HANDLE_INDEX 1u /* r1 the answered svc published   */
#define CALLER_OUT_SLOT_REG 3u /* the register this frame's PUSH saved into [SP] */
#define CALLER_AND_MASK 0x80000000u
#define CALLER_NZCV_N 0x8u
#define CALLER_NZCV_V 0x1u

typedef enum {
    CALLER_REFUSED = 0, /* nothing was committed; *evaluated stays 0 */
    CALLER_COMMITTED = 1
} caller_commit;

static uint32_t caller_ror32(uint32_t value, uint32_t rotate)
{
    rotate &= 31u;
    if (rotate == 0u) {
        return value;
    }
    return (value >> rotate) | (value << (32u - rotate));
}

const entry_pin *entry_caller_pin_for(const entry_backend *b, uint32_t pc)
{
    size_t i;

    if (b == NULL || b->caller_profile == 0u) {
        return NULL;
    }
    for (i = 0u; i < ENTRY_CALLER_PIN_COUNT; ++i) {
        if (ENTRY_CALLER_PINS[i].pc == pc) {
            return &ENTRY_CALLER_PINS[i];
        }
    }
    return NULL;
}

/* The mapped region that fully contains [va, va+len), or NULL. */
static const gr_region *caller_region(const gr_map *map, uint32_t va, uint32_t len)
{
    size_t i;

    if (map == NULL) {
        return NULL;
    }
    for (i = 0u; i < map->count; ++i) {
        const gr_region *region = &map->regions[i];

        if ((uint64_t)va >= region->va && (uint64_t)va + len <=
                                              (uint64_t)region->va + region->len) {
            return region;
        }
    }
    return NULL;
}

/* GE = (N == V).  Only those two flags are consulted: the caller's `and` has S=0
 * and its `cmp` sets all four, so Z/C are irrelevant to GE and are never
 * required.  An unknown N or V is refused -- an unknown condition is not a
 * "false" condition and consumes no slot. */
static int caller_condition(entry_backend *b, uint8_t *ge, char *why, size_t why_len)
{
    uint32_t need = CALLER_NZCV_N | CALLER_NZCV_V;

    if ((b->cpsr_known & need) != need) {
        set_why(why, why_len,
                "caller conditional word needs known N and V, but N is %s and V is %s",
                ((b->cpsr_known & CALLER_NZCV_N) != 0u) ? "known" : "unknown",
                ((b->cpsr_known & CALLER_NZCV_V) != 0u) ? "known" : "unknown");
        return 0;
    }
    *ge = (uint8_t)((((b->cpsr_nzcv & CALLER_NZCV_N) != 0u) ==
                     ((b->cpsr_nzcv & CALLER_NZCV_V) != 0u))
                        ? 1u
                        : 0u);
    return 1;
}

/* 0x0012aac4: and r0,r0,#0x80000000.  S=0, so NZCV and their knownness must not
 * move.  An unknown r0 is refused: the raw host slot is not a guest-known zero. */
static caller_commit caller_and(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t rn = (word >> 16) & 0xFu;
    uint32_t rd = (word >> 12) & 0xFu;
    uint32_t immediate;

    /* Data-processing immediate, cond=AL, I=1, opcode AND (0000), S=0. */
    if ((word & 0x0FE00000u) != 0x02000000u || (word >> 28) != 0xEu ||
        (word & (1u << 20)) != 0u || rn != 0u || rd != 0u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not the caller's and r0,r0,#imm",
                (unsigned long)b->pc);
        return CALLER_REFUSED;
    }
    immediate = caller_ror32(word & 0xFFu, ((word >> 8) & 0xFu) * 2u);
    if (immediate != CALLER_AND_MASK) {
        set_why(why, why_len, "caller AND mask decodes to 0x%08lx, not 0x%08lx",
                (unsigned long)immediate, (unsigned long)CALLER_AND_MASK);
        return CALLER_REFUSED;
    }
    if (!reg_known(b, 0u)) {
        set_why(why, why_len,
                "caller and r0,r0,#0x80000000 would read an unknown r0 (a raw zero is not a "
                "known zero)");
        return CALLER_REFUSED;
    }
    b->r[0] &= CALLER_AND_MASK;
    b->r_known_mask |= (1u << 0);
    /* The real word has S=0: NZCV and its knownness stay exactly as they were. */
    b->pc += 4u;
    return CALLER_COMMITTED;
}

/* 0x0012aac8: cmp r0,#0.  Real N/Z/C/V through the shared NZCV helper. */
static caller_commit caller_cmp(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t rn = (word >> 16) & 0xFu;

    /* Data-processing immediate, cond=AL, I=1, opcode CMP (0011), S=1 in the mask. */
    if ((word & 0x0FF00000u) != 0x03500000u || (word >> 28) != 0xEu || rn != 0u ||
        ((word >> 12) & 0xFu) != 0u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not the caller's cmp r0,#imm",
                (unsigned long)b->pc);
        return CALLER_REFUSED;
    }
    if (caller_ror32(word & 0xFFu, ((word >> 8) & 0xFu) * 2u) != 0u) {
        set_why(why, why_len, "pinned word at 0x%08lx does not compare against zero",
                (unsigned long)b->pc);
        return CALLER_REFUSED;
    }
    if (!reg_known(b, 0u)) {
        set_why(why, why_len, "caller cmp r0,#0 would read an unknown r0");
        return CALLER_REFUSED;
    }
    set_nzcv_sub(b, b->r[0], 0u);
    b->pc += 4u;
    return CALLER_COMMITTED;
}

/* 0x0012aacc: ldrge r0,[sp].  GE is evaluated from known N/V only.  When it is
 * false the word still retires (one slot, PC+4) but neither SP nor r0 is read and
 * no memory is touched. */
static caller_commit caller_ldrge(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t rn = (word >> 16) & 0xFu;
    uint32_t rd = (word >> 12) & 0xFu;
    uint32_t address;
    uint32_t value = 0u;
    uint8_t ge = 0u;
    gr_status status;

    /* LDR, immediate offset, cond=GE (1010), P=1 U=1 B=0 W=0 L=1 I=0, no writeback. */
    if ((word & 0x0FF00000u) != 0x05900000u || (word >> 28) != 0xAu ||
        rn != CALLER_SP_INDEX || rd != 0u || (word & 0xFFFu) != 0u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not the caller's ldrge r0,[sp]",
                (unsigned long)b->pc);
        return CALLER_REFUSED;
    }
    if (!caller_condition(b, &ge, why, why_len)) {
        return CALLER_REFUSED;
    }
    if (ge == 0u) {
        /* Condition false: the slot retires and PC advances, nothing else moves.
         * Publishing GE=false here IS the honest receipt of a normal commit; the
         * refusals below publish no GE and no load receipt at all. */
        b->caller_ge_valid = 1u;
        b->caller_ge = ge;
        b->pc += 4u;
        return CALLER_COMMITTED;
    }
    if (!reg_known(b, CALLER_SP_INDEX)) {
        set_why(why, why_len, "caller ldrge would read an unknown SP");
        return CALLER_REFUSED;
    }
    address = b->r[CALLER_SP_INDEX];
    if ((address & 3u) != 0u) {
        set_why(why, why_len, "caller ldrge source 0x%08lx is not word aligned",
                (unsigned long)address);
        return CALLER_REFUSED;
    }
    if (!slot_in_stack(b, address, 4u)) {
        set_why(why, why_len, "caller ldrge source 0x%08lx is outside the mapped main stack",
                (unsigned long)address);
        return CALLER_REFUSED;
    }
    /* gr_map_read_u32() refuses a tracked granule no guest store established, so a
     * poisoned/unknown stack word is never read as a number here. */
    status = gr_map_read_u32(b->map, address, &value);
    if (status != GR_OK) {
        set_why(why, why_len, "caller ldrge at 0x%08lx failed: %s", (unsigned long)address,
                gr_status_name(status));
        return CALLER_REFUSED;
    }
    b->r[0] = value;
    b->r_known_mask |= (1u << 0);
    /* The GE decode and the stack read are published only now that this word has
     * really retired: an unknown/unreadable SP, an unaligned or out-of-stack
     * source or a failed read above leaves both receipts exactly as they were. */
    b->caller_ge_valid = 1u;
    b->caller_ge = ge;
    b->caller_load_va = address;
    b->caller_load_value = value;
    b->caller_load_valid = 1u;
    b->pc += 4u;
    return CALLER_COMMITTED;
}

/* 0x0012aad0: strge r0,[r4].  The value is whatever r0 really holds (the live
 * handle the stack load brought in) and the target is whatever r4 really holds:
 * the store is not limited to one hardcoded global value, it must land on a
 * backed, writable DATA word through gr_map_write_u32(), which is what advances
 * the model's knownness/epoch.  When GE is false the word still retires (one
 * slot, PC+4) and neither r4 nor r0 is read, nor is any memory touched. */
static caller_commit caller_strge(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t rn = (word >> 16) & 0xFu;
    uint32_t rd = (word >> 12) & 0xFu;
    uint32_t address;
    uint8_t ge = 0u;
    uint8_t was_known = 0u;
    uint8_t epoch_valid = 0u;
    uint32_t epoch = 0u;
    uint32_t epoch_after = 0u;
    const gr_region *region;
    gr_status status;

    /* STR, immediate offset, cond=GE, P=1 U=1 B=0 W=0 L=0 I=0, no writeback. */
    if ((word & 0x0FF00000u) != 0x05800000u || (word >> 28) != 0xAu ||
        rn != CALLER_GLOBAL_INDEX || rd != 0u || (word & 0xFFFu) != 0u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not the caller's strge r0,[r4]",
                (unsigned long)b->pc);
        return CALLER_REFUSED;
    }
    if (!caller_condition(b, &ge, why, why_len)) {
        return CALLER_REFUSED;
    }
    if (ge == 0u) {
        /* Untaken store: the slot retires, no operand and no memory is touched.
         * Publishing GE=false is the receipt of a normal commit. */
        b->caller_ge_valid = 1u;
        b->caller_ge = ge;
        b->pc += 4u;
        return CALLER_COMMITTED;
    }
    if (!reg_known(b, rn) || !reg_known(b, rd)) {
        set_why(why, why_len, "caller strge would read an unknown pointer or value (r4=%s r0=%s)",
                reg_known(b, rn) ? "known" : "unknown", reg_known(b, rd) ? "known" : "unknown");
        return CALLER_REFUSED;
    }
    address = b->r[rn];
    if ((address & 3u) != 0u) {
        set_why(why, why_len, "caller strge target 0x%08lx is not word aligned",
                (unsigned long)address);
        return CALLER_REFUSED;
    }
    region = caller_region(b->map, address, 4u);
    if (region == NULL) {
        set_why(why, why_len, "caller strge target 0x%08lx is not inside one mapped region",
                (unsigned long)address);
        return CALLER_REFUSED;
    }
    if (region->kind != GR_REGION_DATA || region->host == NULL || region->whost == NULL) {
        set_why(why, why_len,
                "caller strge target 0x%08lx is not a backed owned/writable DATA word",
                (unsigned long)address);
        return CALLER_REFUSED;
    }
    if (gr_map_known_word(b->map, address, &was_known) != GR_OK) {
        set_why(why, why_len, "caller strge target 0x%08lx has no modelled knownness",
                (unsigned long)address);
        return CALLER_REFUSED;
    }
    /* Write identity is observed only when the region really carries it; the
     * all-known DATA copy has no epoch array, and 0 there must not be read as
     * "the epoch did not advance".  It is kept in LOCALS until the store has
     * really committed through gr_map_write_u32(): a refused store publishes no
     * DATA receipt and no epoch receipt, exactly like every other refusal. */
    epoch_valid = (uint8_t)((gr_map_word_epoch(b->map, address, &epoch) == GR_OK) ? 1u : 0u);
    if (epoch_valid == 0u) {
        epoch = 0u;
    }
    status = gr_map_write_u32(b->map, address, b->r[rd]);
    if (status != GR_OK) {
        set_why(why, why_len, "caller strge at 0x%08lx refused: %s", (unsigned long)address,
                gr_status_name(status));
        return CALLER_REFUSED;
    }
    b->writes += 1u;
    if (epoch_valid != 0u) {
        uint32_t after = 0u;

        if (gr_map_word_epoch(b->map, address, &after) == GR_OK) {
            epoch_after = after;
        }
    }
    b->caller_ge_valid = 1u;
    b->caller_ge = ge;
    b->caller_data_epoch_valid = epoch_valid;
    b->caller_data_epoch_before = epoch;
    b->caller_data_epoch_after = epoch_after;
    b->caller_data_va = address;
    b->caller_data_value = b->r[rd];
    b->caller_data_valid = 1u;
    b->pc += 4u;
    return CALLER_COMMITTED;
}

/* Proof that the slot this POP reads at SP is THIS profile's own r3 scratch/out
 * slot and not a preserved callee-saved value.  Every part is a fact of this run,
 * read from the map or from receipts the run really took:
 *   - the svc committed a real handle in the per-run object table and all four
 *     wrapper words (including its store) really executed;
 *   - the out slot the wrapper's own ldr recorded IS the current SP, i.e. exactly
 *     the slot this frame's PUSH put r3 into;
 *   - r1 still holds that committed handle and the slot's live word is that same
 *     known handle;
 *   - exactly one r3 PUSH record exists for that slot (two would be ambiguous),
 *     and the live write epoch is exactly two writes past its saved epoch: the
 *     caller's own `mov r0,#0; str r0,[sp]` and the wrapper's `str r1,[r2]`.  A
 *     write epoch advances on EVERY successful store, so +2 is the only delta
 *     those two stores can produce; the guard keeps the addition from wrapping.
 * 1 = proven (the record index is returned), 0 = not proven, and then the caller
 * POP refuses the word outright: nothing is retired, the frame is NOT judged by
 * the strict shared POP instead, and the live backend is not touched at all. */
static int caller_scratch_record(const entry_backend *b, int *index_out)
{
    uint32_t slot;
    uint32_t live_raw = 0u;
    uint32_t live_epoch = 0u;
    uint32_t saved_epoch;
    uint8_t live_known = 0u;
    int found = -1;
    uint32_t i;

    *index_out = -1;
    if (b->wrapper_svc_answered == 0u || b->wrapper_steps < (uint8_t)4u ||
        b->wrapper_outptr_valid == 0u || b->kernel_profile == 0u ||
        b->kernel_last_handle == GR_KO_HANDLE_INVALID) {
        return 0;
    }
    if (!reg_known(b, CALLER_SP_INDEX) || !reg_known(b, CALLER_HANDLE_INDEX)) {
        return 0;
    }
    slot = b->r[CALLER_SP_INDEX];
    if (b->wrapper_outptr != slot || b->r[CALLER_HANDLE_INDEX] != b->kernel_last_handle) {
        return 0;
    }
    if (gr_map_known_word(b->map, slot, &live_known) != GR_OK || live_known == 0u) {
        return 0;
    }
    if (gr_map_read_u32(b->map, slot, &live_raw) != GR_OK || live_raw != b->kernel_last_handle) {
        return 0;
    }
    if (gr_map_word_epoch(b->map, slot, &live_epoch) != GR_OK) {
        return 0;
    }
    for (i = 0u; i < b->push_count; ++i) {
        if (b->pushes[i].slot != slot || b->pushes[i].reg != (uint8_t)CALLER_OUT_SLOT_REG) {
            continue;
        }
        if (found >= 0) {
            return 0; /* ambiguous provenance: nothing here may be called stale */
        }
        found = (int)i;
    }
    if (found < 0) {
        return 0;
    }
    saved_epoch = b->pushes[found].epoch;
    if (saved_epoch > 0xFFFFFFFDu || saved_epoch + 2u != live_epoch) {
        return 0;
    }
    *index_out = found;
    return 1;
}

/* 0x0012aad4: pop {r3,r4,r5,pc}, executed by the SAME checked POP the ctor path
 * uses (shared exec_pop): every slot is validated -- raw bits, knownness, PUSH
 * provenance, write epoch, PC known/ARM/aligned -- before anything commits, so a
 * bad frame is refused as a whole and never half-popped.  It runs on a PRIVATE
 * COPY of the backend (see the header comment): the only thing this profile may
 * ever remove before the shared POP judges the frame is the one r3 scratch record
 * its own wrapper really overwrote, and only when caller_scratch_record() proves
 * it.  That proof is a precondition: if it does not hold, the word is refused
 * here -- *evaluated stays 0, the live CPU, ledger, receipts and map are not
 * touched, and the frame is NOT handed to the strict POP as a fallback.  A commit
 * is published back field by field; a refusal publishes nothing.
 * On success PC comes from the saved LR slot (never a hardcoded skip), and that
 * restored PC is an unconditional stop: this stage is five words, so it is not
 * fetched even when it happens to be an otherwise supported dispatch point. */
static entry_dispatch caller_pop(entry_backend *b, int *evaluated, char *why, size_t why_len)
{
    entry_backend staged;
    entry_dispatch result;
    int index = -1;
    uint32_t i;

    /* Prove first, judge second.  Without the proof this profile has no justified
     * POP at all: the slot at SP is then an ordinary known slot, so the shared
     * POP would accept a numeric load this run cannot account for.  Refusing
     * before the copy means nothing of the live backend is cloned, pruned or
     * published, and the word can be retried identically. */
    if (!caller_scratch_record(b, &index)) {
        *evaluated = 0;
        set_why(why, why_len,
                "caller pop 0x%08lx refused: this run cannot prove that SP 0x%08lx is its own r3 "
                "scratch/out slot (answered svc, four wrapper words, out pointer == SP, live word "
                "== committed handle, exactly one r3 PUSH record, live write epoch exactly two "
                "writes past it), so no frame is judged and nothing is retired",
                (unsigned long)b->pc, (unsigned long)b->r[CALLER_SP_INDEX]);
        return ENTRY_DISPATCH_FAULT;
    }
    staged = *b;
    for (i = (uint32_t)index; i + 1u < staged.push_count; ++i) {
        staged.pushes[i] = staged.pushes[i + 1u];
    }
    staged.push_count -= 1u;
    result = exec_pop(&staged, why, why_len);
    if (result == ENTRY_DISPATCH_FAULT) {
        /* Refused atomically: the live backend -- every register, SP, PC, NZCV,
         * caller receipt, PUSH record and push_count -- is exactly as it was, so
         * *evaluated stays 0 and the word can be retried. */
        *evaluated = 0;
        return ENTRY_DISPATCH_FAULT;
    }
    /* Publish only what exec_pop actually committed in the private view: the
     * register file, its knownness, PC and the inline PUSH ledger it moved.  The
     * HLE-owned context/object table, epochs, receipts and write counter are
     * never overwritten from the copy. */
    for (i = 0u; i < GR_ENTRY_CPU_REGS; ++i) {
        b->r[i] = staged.r[i];
    }
    b->r_known_mask = staged.r_known_mask;
    b->pc = staged.pc;
    for (i = 0u; i < staged.push_count; ++i) {
        b->pushes[i] = staged.pushes[i];
    }
    b->push_count = staged.push_count;
    b->caller_steps += 1u;
    b->caller_pop_pc = b->pc;
    b->caller_pop_sp = b->r[CALLER_SP_INDEX];
    *evaluated = 1;
    if (b->tls_profile != 0u && b->pc == ENTRY_TLS_ENTRY_PC) {
        /* The opt-in arbiter-TLS profile continues at the PC the real saved LR
         * restored (0x0012aae4 is its own pinned helper entry).  Only here, and only
         * for that profile, does this fifth caller word count as a normal committed
         * slot: the helper stage then owns the next five words and the final stop.
         * The caller profile keeps the stage stop below. */
        set_why(why, why_len,
                "caller pop restored the saved LR PC 0x%08lx and SP 0x%08lx; the opt-in TLS "
                "helper stage continues from there",
                (unsigned long)b->pc, (unsigned long)b->r[CALLER_SP_INDEX]);
        return ENTRY_DISPATCH_STEP;
    }
    set_why(why, why_len,
            "caller pop restored the saved LR PC 0x%08lx and SP 0x%08lx; the opt-in caller stage "
            "ends after its five words, so that PC is not fetched or executed",
            (unsigned long)b->pc, (unsigned long)b->r[CALLER_SP_INDEX]);
    return ENTRY_DISPATCH_UNSUPPORTED;
}

entry_dispatch entry_caller_step(entry_backend *b, int *evaluated, char *why, size_t why_len)
{
    const entry_pin *pin;
    caller_commit committed = CALLER_REFUSED;

    *evaluated = 0;
    if (b == NULL || b->caller_profile == 0u) {
        /* Every other profile stops here exactly as it did before: 0x0012aac4 is
         * the wrapper profile's honest stop PC, not an instruction it executes. */
        set_why(why, why_len,
                "PC 0x%08lx is the arbiter wrapper's caller, which only the opt-in caller "
                "profile executes",
                (unsigned long)((b != NULL) ? b->pc : 0u));
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (b->caller_stage == 0u || b->wrapper_svc_answered == 0u ||
        b->wrapper_steps < (uint8_t)4u) {
        set_why(why, why_len,
                "caller word 0x%08lx was reached without the wrapper's real bx committing "
                "0x%08lx as PC",
                (unsigned long)b->pc, (unsigned long)ENTRY_CALLER_ENTRY_PC);
        return ENTRY_DISPATCH_FAULT;
    }
    if (b->caller_steps >= (uint8_t)ENTRY_CALLER_WORDS) {
        set_why(why, why_len, "all %u caller words were already executed at 0x%08lx",
                (unsigned int)ENTRY_CALLER_WORDS, (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    pin = entry_caller_pin_for(b, b->pc);
    if (pin == NULL) {
        set_why(why, why_len, "0x%08lx is not one of the five pinned caller words",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    /* Re-read the real word through the guest map before decoding it. */
    if (!verify_word(b, pin->pc, pin->word, why, why_len)) {
        return ENTRY_DISPATCH_FAULT;
    }
    if (pin->pc == CALLER_POP_PC) {
        return caller_pop(b, evaluated, why, why_len);
    }
    switch (pin->pc) {
    case CALLER_AND_PC:
        committed = caller_and(b, pin->word, why, why_len);
        break;
    case CALLER_CMP_PC:
        committed = caller_cmp(b, pin->word, why, why_len);
        break;
    case CALLER_LDRGE_PC:
        committed = caller_ldrge(b, pin->word, why, why_len);
        break;
    case CALLER_STRGE_PC:
        committed = caller_strge(b, pin->word, why, why_len);
        break;
    default:
        set_why(why, why_len, "0x%08lx is not a caller dispatch point", (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    if (committed != CALLER_COMMITTED) {
        /* Refused: no register, flag, byte, epoch or slot moved. */
        return ENTRY_DISPATCH_FAULT;
    }
    b->caller_steps += 1u;
    *evaluated = 1;
    return ENTRY_DISPATCH_STEP;
}

void entry_caller_witness(const entry_backend *b, gr_entry_witness *out)
{
    out->caller_profile = b->caller_profile;
    out->caller_stage = b->caller_stage;
    out->caller_ge_valid = b->caller_ge_valid;
    out->caller_ge = b->caller_ge;
    out->caller_load_valid = b->caller_load_valid;
    out->caller_data_valid = b->caller_data_valid;
    out->caller_data_epoch_valid = b->caller_data_epoch_valid;
    out->caller_steps = b->caller_steps;
    out->caller_load_va = b->caller_load_va;
    out->caller_load_value = b->caller_load_value;
    out->caller_data_va = b->caller_data_va;
    out->caller_data_value = b->caller_data_value;
    out->caller_data_epoch_before = b->caller_data_epoch_before;
    out->caller_data_epoch_after = b->caller_data_epoch_after;
    out->caller_pop_pc = b->caller_pop_pc;
    out->caller_pop_sp = b->caller_pop_sp;
}

/* Initialiser: the wrapper profile's pinned prefix/stack/object table plus its
 * four wrapper words, then the five caller words.  A caller word that is not the
 * original one is a pin mismatch HERE, before any guest byte can move. */
static gr_status caller_init_common(void **self, const gr_map *map, const gr_log *log,
                                    const gr_entry_launch *launch, char *why, size_t why_len)
{
    entry_backend *b;
    gr_status status;
    size_t i;

    if (launch != NULL) {
        status = gr_backend_entry_arbiter_wrapper_init_with_launch(self, map, log, launch, why,
                                                                 why_len);
    } else {
        status = gr_backend_entry_arbiter_wrapper_init(self, map, log, why, why_len);
    }
    if (status != GR_OK) {
        return status;
    }
    b = (entry_backend *)*self;
    for (i = 0u; i < ENTRY_CALLER_PIN_COUNT; ++i) {
        if (!verify_word(b, ENTRY_CALLER_PINS[i].pc, ENTRY_CALLER_PINS[i].word, why, why_len)) {
            gr_backend_entry_fini(b);
            *self = NULL;
            return GR_E_BACKEND_PIN_MISMATCH;
        }
    }
    b->caller_profile = 1u;
    return GR_OK;
}

gr_status gr_backend_entry_arbiter_caller_init(void **self, const gr_map *map, const gr_log *log,
                                               char *why, size_t why_len)
{
    return caller_init_common(self, map, log, NULL, why, why_len);
}

gr_status gr_backend_entry_arbiter_caller_init_with_launch(void **self, const gr_map *map,
                                                           const gr_log *log,
                                                           const gr_entry_launch *launch, char *why,
                                                           size_t why_len)
{
    return caller_init_common(self, map, log, launch, why, why_len);
}

static gr_status entry_caller_ops_init(void **self, const gr_map *map, const gr_log *log,
                                       char *why, size_t why_len)
{
    return gr_backend_entry_arbiter_caller_init(self, map, log, why, why_len);
}

/* A separate builtin ops identity: the runtime's typed witness guard recognises
 * exactly this pointer before it reads the entry_backend behind it. */
const gr_backend_ops gr_backend_entry_arbiter_caller_ops = {
    GR_ENTRY_ARBITER_CALLER_BACKEND_NAME,
    entry_caller_ops_init,
    entry_ops_step,
    gr_backend_entry_fini,
};
