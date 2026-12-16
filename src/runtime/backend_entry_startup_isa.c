/* A32 instruction subset really executed by the continuous startup stage.
 *
 * SCOPE (deliberately small)
 *   conditions       all sixteen ARM conditions, decided only from the N/Z/C/V
 *                    bits that condition really needs (three-valued: a needed
 *                    but unknown flag refuses the word with zero slots).
 *   data processing  AND EOR SUB ADD RSB TST TEQ CMP CMN ORR MOV BIC MVN with
 *                    the immediate shifter (imm8 ROR 2*rotate) and the immediate
 *                    shift forms LSL/LSR/ASR/ROR/RRX.  RSB is decoded
 *                    GENERICALLY from opcode 3 at ANY PC as `operand2 - Rn`: the
 *                    reverse operand order of SUB, with ITS OWN unsigned
 *                    no-borrow C and signed-overflow V taken from that same
 *                    order, never an EOR/constant-negation shortcut and never a
 *                    per-PC special case.  ADC/SBC/RSC are still refused instead
 *                    of being mistaken for one of these.
 *   branches         B, BL (real sign-extended imm24<<2, target pc+8+offset,
 *                    LR = pc+4).
 *   transfers        LDR/STR word AND LDRB/STRB byte, immediate offset,
 *                    pre-indexed (with or without writeback) and the literal
 *                    [pc,#imm] form.  A byte access is not forced through the
 *                    word alignment rule, needs exactly that byte's known bit
 *                    and changes exactly that byte; a byte the model cannot
 *                    represent is refused, never guessed.
 *                    BYTE KNOWLEDGE HERE IS A NARROW SUBSET, NOT A BYTE VM: only
 *                    a region that really carries a per-byte mask has it, and in
 *                    this batch that is the session's startup main-TLS
 *                    fine/epoch region alone.  BSS and STACK stay WORD-ONLY (one
 *                    known bit per four bytes) and no byte mask is ever allocated
 *                    for them.  A byte LOAD there is still refused (one byte of a
 *                    word's knownness cannot be expressed), and so is a byte STORE
 *                    into a word that is NOT yet guest-known.  A byte STORE into a
 *                    word that IS already guest-known is representable and really
 *                    executes: every one of the four bytes was already a known
 *                    value, the store changes one of them, the coarse bit stays
 *                    true and the other three raw bytes are untouched.  Its
 *                    counters are handled below (one store, no word-completion).
 *                    ALL-known backed regions keep their existing representable
 *                    paths unchanged.
 *   stacks           PUSH {..} / POP {..} through the shared, already atomic
 *                    cores (the inline PUSH ledger and write identity are not
 *                    re-implemented here).
 *   BX               through the shared core in its generic mode.
 *
 * NOT A GUESSING LAYER
 *   r15 read as an operand is pc + 8 (its architectural value); the raw r[15]
 *   slot is never used as the PC, and a data-processing or transfer destination
 *   of r15 is refused rather than modelled.  An unknown register operand is a
 *   refusal, never a zero; multiply/halfword/swap/media encodings are filtered out
 *   before any of these decoders can see them.  Every refusal leaves PC,
 *   registers, claims, flags, memory, epochs, the write counter, the PUSH ledger
 *   and the reservation untouched and reports zero slots.
 */
#include "backend_entry_startup_internal.h"

static uint32_t ror32(uint32_t value, uint32_t rotate)
{
    rotate &= 31u;
    if (rotate == 0u) {
        return value;
    }
    return (value >> rotate) | (value << (32u - rotate));
}

/* Read an operand register.  r15 reads as pc + 8 (the real ARM data-processing
 * value); every other register must be guest-known, otherwise the word is
 * refused instead of being executed with a zero guess. */
static int operand_reg(const entry_backend *b, uint32_t index, uint32_t *out, char *why,
                       size_t why_len)
{
    if (index == 15u) {
        *out = b->pc + 8u;
        return 1;
    }
    if (index >= GR_ENTRY_CPU_REGS || !reg_known(b, index)) {
        set_why(why, why_len, "instruction would read an unknown r%lu", (unsigned long)index);
        return 0;
    }
    *out = b->r[index];
    return 1;
}

int entry_a32_cond_check(entry_backend *b, uint32_t cond, int *holds, char *why, size_t why_len)
{
    uint32_t need;
    uint32_t nzcv;
    uint32_t n;
    uint32_t z;
    uint32_t c;
    uint32_t v;

    if (b == NULL || holds == NULL) {
        set_why(why, why_len, "condition check needs a backend and an output slot");
        return 0;
    }
    *holds = 0;
    switch (cond) {
    case 0x0u: /* EQ */
    case 0x1u: /* NE */
        need = ENTRY_NZCV_Z;
        break;
    case 0x2u: /* CS */
    case 0x3u: /* CC */
        need = ENTRY_NZCV_C;
        break;
    case 0x4u: /* MI */
    case 0x5u: /* PL */
        need = ENTRY_NZCV_N;
        break;
    case 0x6u: /* VS */
    case 0x7u: /* VC */
        need = ENTRY_NZCV_V;
        break;
    case 0x8u: /* HI */
    case 0x9u: /* LS */
        need = ENTRY_NZCV_C | ENTRY_NZCV_Z;
        break;
    case 0xAu: /* GE */
    case 0xBu: /* LT */
        need = ENTRY_NZCV_N | ENTRY_NZCV_V;
        break;
    case 0xCu: /* GT */
    case 0xDu: /* LE */
        need = ENTRY_NZCV_Z | ENTRY_NZCV_N | ENTRY_NZCV_V;
        break;
    case 0xEu: /* AL */
        need = 0u;
        break;
    default:
        set_why(why, why_len, "condition field 0x%lx at PC 0x%08lx is not conditional A32",
                (unsigned long)cond, (unsigned long)b->pc);
        return 0;
    }
    if ((b->cpsr_known & need) != need) {
        set_why(why, why_len,
                "condition %lu needs flag mask 0x%lx, but the known mask is 0x%02x at PC 0x%08lx",
                (unsigned long)cond, (unsigned long)need, (unsigned int)b->cpsr_known,
                (unsigned long)b->pc);
        return 0;
    }
    nzcv = b->cpsr_nzcv;
    n = (nzcv & ENTRY_NZCV_N) != 0u ? 1u : 0u;
    z = (nzcv & ENTRY_NZCV_Z) != 0u ? 1u : 0u;
    c = (nzcv & ENTRY_NZCV_C) != 0u ? 1u : 0u;
    v = (nzcv & ENTRY_NZCV_V) != 0u ? 1u : 0u;
    switch (cond) {
    case 0x0u:
        *holds = (z != 0u);
        break;
    case 0x1u:
        *holds = (z == 0u);
        break;
    case 0x2u:
        *holds = (c != 0u);
        break;
    case 0x3u:
        *holds = (c == 0u);
        break;
    case 0x4u:
        *holds = (n != 0u);
        break;
    case 0x5u:
        *holds = (n == 0u);
        break;
    case 0x6u:
        *holds = (v != 0u);
        break;
    case 0x7u:
        *holds = (v == 0u);
        break;
    case 0x8u:
        *holds = (c != 0u && z == 0u);
        break;
    case 0x9u:
        *holds = (c == 0u || z != 0u);
        break;
    case 0xAu:
        *holds = (n == v);
        break;
    case 0xBu:
        *holds = (n != v);
        break;
    case 0xCu:
        *holds = (z == 0u && n == v);
        break;
    case 0xDu:
        *holds = (z != 0u || n != v);
        break;
    default:
        *holds = 1; /* AL: the only remaining value is 0xE */
        break;
    }
    return 1;
}

/* Logical group with S=1: N and Z from the result, C from the shifter carry (only
 * when that carry is actually known) and V untouched -- the real ARM behaviour,
 * not "all four flags recomputed". */
static void set_logical_flags(entry_backend *b, uint32_t result, uint32_t carry, int carry_known)
{
    uint32_t n = (result >> 31) & 1u;
    uint32_t z = (result == 0u) ? 1u : 0u;

    b->cpsr_nzcv = (b->cpsr_nzcv & ENTRY_NZCV_V) | (n << 3) | (z << 2);
    b->cpsr_known = (b->cpsr_known & ENTRY_NZCV_V) | ENTRY_NZCV_N | ENTRY_NZCV_Z;
    if (carry_known != 0) {
        b->cpsr_nzcv |= (carry & 1u) << 1;
        b->cpsr_known |= ENTRY_NZCV_C;
    }
}

/* ADD/CMN with S=1: N, Z, the unsigned carry out and the signed overflow. */
static void set_add_flags(entry_backend *b, uint32_t a, uint32_t c, uint32_t result)
{
    uint32_t n = (result >> 31) & 1u;
    uint32_t z = (result == 0u) ? 1u : 0u;
    uint32_t carry = (result < a) ? 1u : 0u;
    uint32_t v = ((~(a ^ c)) & (a ^ result)) >> 31;

    b->cpsr_nzcv = (n << 3) | (z << 2) | (carry << 1) | (v & 1u);
    b->cpsr_known = ENTRY_NZCV_API;
}

entry_dispatch entry_a32_dp(entry_backend *b, uint32_t word, int imm_form, char *why,
                            size_t why_len)
{
    uint32_t opcode = (word >> 21) & 0xFu;
    uint32_t s = (word >> 20) & 1u;
    uint32_t rn = (word >> 16) & 0xFu;
    uint32_t rd = (word >> 12) & 0xFu;
    uint32_t rm = word & 0xFu;
    uint32_t op2 = 0u;
    uint32_t a = 0u;
    uint32_t result = 0u;
    uint32_t carry = 0u;
    int carry_known = 1;
    int reads_rn;

    if (opcode == 0x5u || opcode == 0x6u || opcode == 0x7u) {
        set_why(why, why_len, "DP opcode 0x%lx (ADC/SBC/RSC) at PC 0x%08lx is not modelled",
                (unsigned long)opcode, (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (opcode >= 0x8u && opcode <= 0xBu) {
        /* TST/TEQ/CMP/CMN force S=1 and write no register.  Requiring both keeps
         * e.g. `msr cpsr_c,#imm` (which shares this encoding space with S=0) from
         * being executed as a TEQ. */
        if (s == 0u) {
            set_why(why, why_len,
                    "DP opcode 0x%lx without S=1 at PC 0x%08lx is not one of TST/TEQ/CMP/CMN",
                    (unsigned long)opcode, (unsigned long)b->pc);
            return ENTRY_DISPATCH_UNSUPPORTED;
        }
        if (rd != 0u) {
            set_why(why, why_len, "flag-only DP opcode 0x%lx with non-SBZ Rd=%lu at PC 0x%08lx",
                    (unsigned long)opcode, (unsigned long)rd, (unsigned long)b->pc);
            return ENTRY_DISPATCH_UNSUPPORTED;
        }
    }
    if (rd == 15u) {
        set_why(why, why_len, "DP into pc at PC 0x%08lx is not modelled", (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    reads_rn = (opcode != 0xDu && opcode != 0xFu); /* MOV/MVN have no first operand */
    if (reads_rn == 0 && rn != 0u) {
        set_why(why, why_len, "MOV/MVN with non-SBZ Rn=%lu at PC 0x%08lx", (unsigned long)rn,
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }

    if (imm_form != 0) {
        uint32_t rotate = ((word >> 8) & 0xFu) * 2u;

        op2 = ror32(word & 0xFFu, rotate);
        if (rotate != 0u) {
            carry = (op2 >> 31) & 1u;
            carry_known = 1;
        } else {
            /* The carry-out of a non-rotated immediate is the CURRENT C flag. */
            carry = (b->cpsr_nzcv & ENTRY_NZCV_C) != 0u ? 1u : 0u;
            carry_known = (b->cpsr_known & ENTRY_NZCV_C) != 0u ? 1 : 0;
        }
    } else {
        uint32_t rm_value = 0u;
        uint32_t type = (word >> 5) & 3u;
        uint32_t amount = (word >> 7) & 0x1Fu;

        if ((word & 0x10u) != 0u) {
            set_why(why, why_len,
                    "register-specified shift at PC 0x%08lx is not modelled (no Rs decode)",
                    (unsigned long)b->pc);
            return ENTRY_DISPATCH_UNSUPPORTED;
        }
        if (!operand_reg(b, rm, &rm_value, why, why_len)) {
            return ENTRY_DISPATCH_FAULT;
        }
        switch (type) {
        case 0u: /* LSL */
            if (amount == 0u) {
                op2 = rm_value;
                carry = (b->cpsr_nzcv & ENTRY_NZCV_C) != 0u ? 1u : 0u;
                carry_known = (b->cpsr_known & ENTRY_NZCV_C) != 0u ? 1 : 0;
            } else {
                op2 = rm_value << amount;
                carry = (rm_value >> (32u - amount)) & 1u;
            }
            break;
        case 1u: /* LSR: the zero amount encodes a shift by 32 */
            if (amount == 0u) {
                op2 = 0u;
                carry = (rm_value >> 31) & 1u;
            } else {
                op2 = rm_value >> amount;
                carry = (rm_value >> (amount - 1u)) & 1u;
            }
            break;
        case 2u: /* ASR: the zero amount encodes a shift by 32 */
            if (amount == 0u) {
                op2 = (uint32_t)((int32_t)rm_value >> 31);
                carry = (rm_value >> 31) & 1u;
            } else {
                op2 = (uint32_t)((int32_t)rm_value >> amount);
                carry = (rm_value >> (amount - 1u)) & 1u;
            }
            break;
        default: /* ROR: the zero amount encodes RRX, which consumes the C flag */
            if (amount == 0u) {
                if ((b->cpsr_known & ENTRY_NZCV_C) == 0u) {
                    set_why(why, why_len, "RRX at PC 0x%08lx needs the C flag, which is unknown",
                            (unsigned long)b->pc);
                    return ENTRY_DISPATCH_FAULT;
                }
                op2 = (((b->cpsr_nzcv & ENTRY_NZCV_C) != 0u ? 1u : 0u) << 31) | (rm_value >> 1);
                carry = rm_value & 1u;
            } else {
                op2 = ror32(rm_value, amount);
                carry = (rm_value >> (amount - 1u)) & 1u;
            }
            break;
        }
    }

    if (reads_rn != 0 && !operand_reg(b, rn, &a, why, why_len)) {
        return ENTRY_DISPATCH_FAULT;
    }
    switch (opcode) {
    case 0x0u: /* AND */
        result = a & op2;
        break;
    case 0x1u: /* EOR */
        result = a ^ op2;
        break;
    case 0x2u: /* SUB */
        result = a - op2;
        break;
    case 0x3u: /* RSB: the SAME subtraction with the operands the other way round */
        result = op2 - a;
        break;
    case 0x4u: /* ADD */
        result = a + op2;
        break;
    case 0x8u: /* TST */
        result = a & op2;
        break;
    case 0x9u: /* TEQ */
        result = a ^ op2;
        break;
    case 0xAu: /* CMP */
        result = a - op2;
        break;
    case 0xBu: /* CMN */
        result = a + op2;
        break;
    case 0xCu: /* ORR */
        result = a | op2;
        break;
    case 0xDu: /* MOV */
        result = op2;
        break;
    case 0xEu: /* BIC */
        result = a & ~op2;
        break;
    case 0xFu: /* MVN */
        result = ~op2;
        break;
    default:
        set_why(why, why_len, "DP opcode 0x%lx at PC 0x%08lx is not modelled",
                (unsigned long)opcode, (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    /* A data-processing word whose destination is SP is a real FRAME/LIFETIME
     * event, not an ordinary register write: the generic stage used to commit it
     * with the GPR-only path, which would move SP while leaving the PUSH provenance
     * records of the released slots behind (the caller's own epilogue really does
     * `add sp,sp,#24`).  Only ADD/SUB with S=0 (which cannot change flags) are
     * handled, and through the shared checked transaction: it validates the old and
     * new SP against the mapped stack, commits r13+PC as one slot, and only then
     * retires the records inside a released (upward) interval.  Every other form that
     * writes SP is refused as unsupported instead of silently moving the stack. */
    if (rd == 13u) {
        if ((opcode != 0x2u && opcode != 0x4u) || s != 0u) {
            set_why(why, why_len,
                    "DP opcode 0x%lx writing SP at PC 0x%08lx is not a provable stack move; "
                    "refusing instead of moving SP behind the ledger's back",
                    (unsigned long)opcode, (unsigned long)b->pc);
            return ENTRY_DISPATCH_UNSUPPORTED;
        }
        return entry_sp_move_core(b, result, why, why_len);
    }
    if (s != 0u) {
        if (opcode == 0x2u || opcode == 0xAu) {
            set_nzcv_sub(b, a, op2);
        } else if (opcode == 0x3u) {
            /* RSB computes operand2 - Rn, so the shared rule is fed in the order
             * the instruction really has: the unsigned no-borrow C and the signed
             * overflow V come from operand2 - Rn, not from Rn - operand2.  That
             * difference is what makes `rsbs r0,r1,#0` differ from `subs r0,r1,#0`
             * even when both results look alike, so it is never faked. */
            set_nzcv_sub(b, op2, a);
        } else if (opcode == 0x4u || opcode == 0xBu) {
            set_add_flags(b, a, op2, result);
        } else {
            set_logical_flags(b, result, carry, carry_known);
        }
    }
    if (opcode < 0x8u || opcode > 0xBu) {
        b->r[rd] = result;
        b->r_known_mask |= (1u << rd);
    }
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

entry_dispatch entry_a32_branch(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t l = (word >> 24) & 1u;
    int32_t offset = (int32_t)(word << 8) >> 6; /* sign-extended imm24 << 2 */
    uint32_t target = b->pc + 8u + (uint32_t)offset;

    if ((target & 3u) != 0u) {
        set_why(why, why_len, "branch target 0x%08lx is not word aligned",
                (unsigned long)target);
        return ENTRY_DISPATCH_FAULT;
    }
    if (l != 0u) {
        b->r[14] = b->pc + 4u; /* architectural return address, never hardcoded */
        b->r_known_mask |= (1u << 14);
    }
    b->pc = target;
    return ENTRY_DISPATCH_STEP;
}

/* One append to the bounded "store into an already-known BSS word" ring.  It is
 * kept in ONE place so a word store and a byte-store observation maintain the ring
 * identically (newest eight, never an unbounded per-store report). */
static void note_bss_rewrite(entry_backend *b, uint32_t va, uint32_t value)
{
    uint32_t i;

    if (b->rewrite_count < ENTRY_REWRITE_WITNESS) {
        b->rewrites[b->rewrite_count].va = va;
        b->rewrites[b->rewrite_count].value = value;
        b->rewrite_count += 1u;
        return;
    }
    for (i = 1u; i < ENTRY_REWRITE_WITNESS; ++i) {
        b->rewrites[i - 1u] = b->rewrites[i];
    }
    b->rewrites[ENTRY_REWRITE_WITNESS - 1u].va = va;
    b->rewrites[ENTRY_REWRITE_WITNESS - 1u].value = value;
}

/* Is the whole 4-byte word at `va` inside the BSS this instance models? */
static int in_bss_words(const entry_backend *b, uint32_t va)
{
    return (uint64_t)va >= b->bss_va && (uint64_t)va + 4u <= (uint64_t)b->bss_va + b->bss_bytes;
}

/* What the whole word at a store target was BEFORE that store: whether this backend
 * tracks it at all, and whether the guest ALREADY owned it.  The fact has to be
 * captured before the write because the write itself is what makes the word known:
 * a re-read afterwards reports every FIRST store as an "already known" rewrite, so
 * the counter could never grow while the map really did learn the word. */
typedef enum {
    STORE_WORD_UNTRACKED = 0, /* neither a modelled BSS word nor a sampled stack word */
    STORE_WORD_NO_GRID,       /* inside a window, but the map models no knownness     */
    STORE_WORD_UNKNOWN,       /* tracked, and the guest did NOT own the whole word    */
    STORE_WORD_KNOWN          /* tracked, and the guest already owned the whole word */
} store_word_state;

/* Typed knownness query of the PRE-store word: never a numeric read of an unknown
 * word and never a guess.  A word outside both windows is UNTRACKED, and a query the
 * map refuses is NO_GRID, so an unanswerable question is neither called known nor
 * silently turned into a count. */
static store_word_state sample_store_word(const entry_backend *b, uint32_t va)
{
    uint8_t known = 0u;
    int in_stack = ((uint64_t)va >= b->stack_va &&
                    (uint64_t)va + 4u <= (uint64_t)b->stack_va + b->stack_bytes);

    if (in_bss_words(b, va) == 0 && in_stack == 0) {
        return STORE_WORD_UNTRACKED;
    }
    if (gr_map_known_word(b->map, va, &known) != GR_OK) {
        return STORE_WORD_NO_GRID;
    }
    return (known != 0u) ? STORE_WORD_KNOWN : STORE_WORD_UNKNOWN;
}

/* Keep the two "known word count" counters exact for generic word stores, exactly as
 * the older store paths do: only a word the guest did NOT already own can grow the
 * count, and a rewrite of an already-known BSS word is recorded in the same bounded
 * ring (so a report never counts one word twice).  `value` is the value the store just
 * committed and `state` is the PRE-store state sampled by sample_store_word(); this
 * runs only AFTER the map accepted the write, so a refused store (read-only, unmapped,
 * saturated identity) publishes nothing at all and there is no rollback to undo. */
static void note_guest_store(entry_backend *b, uint32_t va, uint32_t value,
                             store_word_state state)
{
    if (in_bss_words(b, va) != 0) {
        if (state == STORE_WORD_KNOWN) {
            note_bss_rewrite(b, va, value);
        } else {
            b->bss_words_known += 1u;
        }
        return;
    }
    /* A stack word the guest did not own becomes known with exactly this store, so it
     * grows the count once; an already-known one and an unmodelled grid do not. */
    if (state == STORE_WORD_UNKNOWN) {
        b->stack_words_known += 1u;
    }
}

/* A byte store really committed (the map accepted it, so on a word-only region the
 * word was ALREADY guest-known and the value was known).  What that means here:
 *   * the word-granular "known word" counters do NOT move -- one byte can never
 *     complete a word on its own, so nothing became newly known and no counter may
 *     claim a word from a byte;
 *   * the ONE observation that is still honest is the AFFECTED ALIGNED WORD: the
 *     map is asked for its ACTUAL post-write value, which exists only because all
 *     four bytes are guest-known, and that value is recorded.  The single byte is
 *     never presented as a word, and an unknown word is never read untyped.
 * Called only AFTER the store committed, so a refused store changes nothing. */
static void note_guest_byte_store(entry_backend *b, uint32_t va)
{
    uint32_t aligned = va & ~3u;
    uint32_t word = 0u;

    if (in_bss_words(b, aligned) == 0) {
        return; /* only BSS carries this bounded rewrite observation */
    }
    if (gr_map_read_u32(b->map, aligned, &word) != GR_OK) {
        return; /* a partially known word has no whole-word value to record */
    }
    note_bss_rewrite(b, aligned, word);
}

entry_dispatch entry_a32_transfer(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t rn = (word >> 16) & 0xFu;
    uint32_t rd = (word >> 12) & 0xFu;
    uint32_t offset = word & 0xFFFu;
    uint32_t base = 0u;
    uint32_t address;
    uint32_t value = 0u;
    uint32_t p = (word >> 24) & 1u;
    uint32_t u = (word >> 23) & 1u;
    uint32_t byte = (word >> 22) & 1u;
    uint32_t w = (word >> 21) & 1u;
    uint32_t l = (word >> 20) & 1u;
    uint64_t address64;
    const gr_region *region;
    gr_status status;

    if ((word & (1u << 25)) != 0u) {
        set_why(why, why_len, "register-offset single data transfer at PC 0x%08lx is not modelled",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    /* ---------- canonical single-register stack aliases ----------
     * The original image saves and restores a one-word frame with `str Rt,[sp,#-4]!`
     * (0xE52DE004 at 0x0012BA80, 0xE52D0004 at 0x0012C254) and `ldr Rt,[sp],#4`
     * (0xE49DF004 at 0x0012BAB4).  They are decoded HERE, by their FIELDS and at ANY
     * PC, and committed through the shared frame transactions.  They may not go
     * through the generic transfer below: its writeback would assign SP directly and
     * bypass the PUSH ledger, the stack preflight and the SP move rules.  The word is
     * executed as fetched -- no E92D/E8BD substitute word is ever synthesised, so
     * verify_word still compares the REAL instruction and the receipt stays original. */
    if ((word & 0x0FFF0000u) == 0x052D0000u && (word & 0xFFFu) == 4u) {
        return entry_push_single_core(b, rd, why, why_len);
    }
    if ((word & 0x0FFF0000u) == 0x049D0000u && (word & 0xFFFu) == 4u) {
        return entry_pop_single_core(b, rd, why, why_len);
    }
    /* SP WRITEBACK IS NOT A GENERIC REGISTER WRITE.  Every remaining transfer whose
     * base is sp and which would move sp (a pre-index writeback, or ANY post-index
     * form, which always writes back) refuses BEFORE it reads or writes a single
     * guest byte: the shared frame transactions above are the only permitted way to
     * move the guest stack. */
    if (rn == 13u && (w != 0u || p == 0u)) {
        set_why(why, why_len,
                "transfer 0x%08lx at PC 0x%08lx writes back SP but is not a canonical "
                "single-register stack alias; refusing before any memory access",
                (unsigned long)word, (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (p == 0u) {
        set_why(why, why_len, "post-indexed/unprivileged transfer at PC 0x%08lx is not modelled",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (rd == 15u) {
        set_why(why, why_len, "transfer with pc as the data register at PC 0x%08lx is not modelled",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (l != 0u && rd == 13u) {
        /* A LOAD into SP is a frame move whose released/allocated interval would have
         * to be reasoned about exactly like an ADD/SUB; the immediate forms are the
         * only ones this stage can prove, so anything else is refused here instead of
         * bypassing entry_sp_move_core(). */
        set_why(why, why_len,
                "load into SP at PC 0x%08lx is not a provable stack move; refusing instead of "
                "moving SP behind the ledger's back",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (w != 0u && rd == rn) {
        /* ARMv6: base writeback combined with the base as the data register is
         * UNPREDICTABLE (the writeback and the loaded/stored value conflict).  The
         * guard sits BEFORE the base is even read, so no operand is consumed and no
         * ordering is invented for the guest.  "ldr r0,[r0]" without writeback stays
         * legal and is what the real chain uses. */
        set_why(why, why_len,
                "pre-indexed transfer with Rd == Rn and writeback at PC 0x%08lx is "
                "UNPREDICTABLE; refusing instead of inventing a result",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (rn == 15u) {
        if (w != 0u) {
            set_why(why, why_len, "literal transfer with base writeback at PC 0x%08lx",
                    (unsigned long)b->pc);
            return ENTRY_DISPATCH_UNSUPPORTED;
        }
        base = b->pc + 8u; /* the architectural PC value, never the raw r[15] slot */
    } else if (!operand_reg(b, rn, &base, why, why_len)) {
        return ENTRY_DISPATCH_FAULT;
    }
    if (u != 0u) {
        address64 = (uint64_t)base + (uint64_t)offset;
        if (address64 > 0xFFFFFFFFu) {
            set_why(why, why_len, "transfer address 0x%08lx + 0x%lx wraps the 32-bit space",
                    (unsigned long)base, (unsigned long)offset);
            return ENTRY_DISPATCH_FAULT;
        }
    } else {
        if ((uint64_t)base < (uint64_t)offset) {
            set_why(why, why_len, "transfer address 0x%08lx - 0x%lx underflows",
                    (unsigned long)base, (unsigned long)offset);
            return ENTRY_DISPATCH_FAULT;
        }
        address64 = (uint64_t)base - (uint64_t)offset;
    }
    address = (uint32_t)address64;
    if (byte == 0u && (address & 3u) != 0u) {
        /* A WORD access must be word aligned.  A byte access has no alignment
         * requirement on ARMv6 and is therefore not forced through this rule. */
        set_why(why, why_len, "transfer address 0x%08lx is not word aligned",
                (unsigned long)address);
        return ENTRY_DISPATCH_FAULT;
    }
    region = entry_region_at(b->map, address, (byte != 0u) ? 1u : 4u);
    if (region == NULL) {
        set_why(why, why_len, "transfer address 0x%08lx is not inside one mapped region",
                (unsigned long)address);
        return ENTRY_DISPATCH_FAULT;
    }
    if (l != 0u) {
        if (region->host == NULL) {
            set_why(why, why_len, "load from declared-only region at 0x%08lx",
                    (unsigned long)address);
            return ENTRY_DISPATCH_FAULT;
        }
        if (byte != 0u) {
            /* LDRB: exactly the ONE known bit of that byte is required.  A byte
             * whose bit is clear is refused (GR_E_MAP_UNKNOWN) instead of being
             * filled from the raw poison byte, and no neighbouring byte is read. */
            uint8_t byte_value = 0u;

            status = gr_map_read_u8(b->map, address, &byte_value);
            if (status != GR_OK) {
                set_why(why, why_len, "byte load at 0x%08lx refused: %s",
                        (unsigned long)address, gr_status_name(status));
                return ENTRY_DISPATCH_FAULT;
            }
            b->r[rd] = (uint32_t)byte_value;
        } else {
            status = gr_map_read_u32(b->map, address, &value);
            if (status != GR_OK) {
                set_why(why, why_len, "load at 0x%08lx refused: %s", (unsigned long)address,
                        gr_status_name(status));
                return ENTRY_DISPATCH_FAULT;
            }
            b->r[rd] = value;
            /* The generic reply-consumption observer of a word load that REALLY read
             * (backend_entry_startup.c).  It runs after the value reached Rd, records
             * only what the run's own service/reply state can prove, and returns without
             * touching Rd, PC, flags, guest memory or a counter -- a diagnostic that can
             * never veto this load.  A refused load, a byte load and a word whose
             * condition was false never reach it, and a service-off run returns at once. */
            entry_startup_note_reply_load(b, b->pc, address, rd, value);
        }
        b->r_known_mask |= (1u << rd);
        if (w != 0u) {
            b->r[rn] = address; /* writeback only after the load really succeeded */
            b->r_known_mask |= (1u << rn);
        }
        b->pc += 4u;
        return ENTRY_DISPATCH_STEP;
    }
    if (region->whost == NULL) {
        set_why(why, why_len, "store target 0x%08lx is not writable (read-only region)",
                (unsigned long)address);
        return ENTRY_DISPATCH_FAULT;
    }
    if (!reg_known(b, rd)) {
        set_why(why, why_len, "store at 0x%08lx would store an unknown r%lu",
                (unsigned long)address, (unsigned long)rd);
        return ENTRY_DISPATCH_FAULT;
    }
    if (byte != 0u) {
        /* STRB: the model changes exactly one raw byte, and the word's write
         * identity advances for EVERY such store (same value included), so a
         * reservation taken on that word is invalidated.  The map accepts a byte
         * store into a word-only region only when that word is ALREADY guest-known
         * and the value is known (then the coarse bit stays true as a fact and the
         * other three raw bytes are untouched); an UNKNOWN word is still refused, so
         * this can never be rounded up to "the word is known". */
        status = gr_map_write_u8(b->map, address, (uint8_t)(b->r[rd] & 0xffu), 1);
        if (status != GR_OK) {
            set_why(why, why_len, "byte store at 0x%08lx refused: %s",
                    (unsigned long)address, gr_status_name(status));
            return ENTRY_DISPATCH_FAULT;
        }
        /* ONE store was performed (the shared tail counts it once, not four).  The
         * word-granular counters deliberately do not move, and the only recorded
         * observation is the affected aligned word with its real post-write value. */
        note_guest_byte_store(b, address);
    } else {
        /* Sample the word's PRE-store knownness BEFORE the map mutates it: the store is
         * what makes the word known, so the bookkeeping below is handed the captured
         * fact instead of re-reading a word this very store created.  Nothing is mutated
         * before the write commits, so a refused store (read-only, unmapped, saturated
         * identity) leaves every counter, record and byte untouched without a rollback. */
        store_word_state state = sample_store_word(b, address);

        status = gr_map_write_u32(b->map, address, b->r[rd]);
        if (status != GR_OK) {
            set_why(why, why_len, "store at 0x%08lx refused: %s", (unsigned long)address,
                    gr_status_name(status));
            return ENTRY_DISPATCH_FAULT;
        }
        note_guest_store(b, address, b->r[rd], state);
    }
    b->writes += 1u;
    if (w != 0u) {
        b->r[rn] = address; /* writeback only after the store really committed */
        b->r_known_mask |= (1u << rn);
    }
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

entry_dispatch entry_a32_block(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t list = word & 0xFFFFu;
    int is_push = ((word & 0x0FFF0000u) == 0x092D0000u) ? 1 : 0;
    int is_pop = ((word & 0x0FFF0000u) == 0x08BD0000u) ? 1 : 0;

    /* Only the two stack forms are candidates for the shared cores. */
    if (is_push == 0 && is_pop == 0) {
        set_why(why, why_len,
                "block transfer at PC 0x%08lx is not PUSH {..}/POP {..}; not modelled",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    /* A list containing SP is UNPREDICTABLE on ARMv6, and the shared cores were
     * written for the older pinned frames (which never list SP).  The GENERIC stage
     * therefore refuses it up front: the cores, their ledger rules and every old
     * pinned list keep their exact previous behaviour. */
    if ((list & (1u << 13)) != 0u) {
        set_why(why, why_len,
                "block transfer list 0x%04lx at PC 0x%08lx contains sp, which is "
                "UNPREDICTABLE; refusing instead of inventing an order",
                (unsigned long)list, (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (is_push != 0) {
        return entry_push_core(b, word, why, why_len);
    }
    /* POP: the PC this POP restores is a REAL return target, so it is not required
     * to be one of the older pinned dispatch points. */
    return entry_pop_core(b, word, 0, why, why_len);
}

entry_dispatch entry_a32_bx(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    /* generic == 1: a legal ARM target is committed and execution continues (the
     * next fetch decides), and a Thumb target commits the observed state first so
     * the runtime's existing unsupported-Thumb stop is reported from real state. */
    return entry_bx_core(b, word, 1, why, why_len);
}
