/* Guest system registers of the continuous A32 startup stage.
 *
 * WHAT THIS TU EXECUTES
 *   Exactly two coprocessor transfers, each decoded from the word the guest map
 *   really returned at the PC and only AFTER the stage already decided the ARM
 *   condition three-valued (a false condition never reaches this decoder: it is an
 *   ordinary retired slot that reads no operand, and an unknown needed flag is the
 *   stage's atomic zero-slot FAULT):
 *
 *     mrc p15,0,Rt,c13,c0,3   TPIDRUR0      - read the thread pointer register
 *     mcr p10,7,Rt,c1,c0,0    VMSR Rt,FPSCR - write the guest FPSCR from Rt
 *
 *   Both are the encodings the ORIGINAL code really uses
 *   (docs/evidence/runtime/query-memory-c-v1/static-next-startup-v1: 0x0012C69C and
 *   0x0012C6EC read TPIDRUR0, 0x0012D664 writes FPSCR), and both are decoded field
 *   by field instead of being matched as whole constants, so a different Rt is
 *   understood rather than silently mis-executed.
 *
 * TPIDRUR0 IS THE SESSION'S OWN MAPPED TLS
 *   The answer is the base VA of the ONE mapped TLS region, re-resolved from the
 *   guest map on every execution through the very same predicate the pinned helper
 *   profile uses (entry_tls_unique_region / entry_tls_region_usable): the pinned
 *   TLS slot, real read AND write backing, word-granular tracked knownness, and no
 *   second TLS region.  It is never a constant, never an invented value, and never
 *   the Vita host's TLS.  Rt may be any register except pc.
 *
 *   The DESCRIPTOR IDENTITY is captured ONCE at successful init
 *   (entry_tls_pin_capture) and is NEVER re-pinned per execution.  After the unique
 *   usable region is re-resolved, entry_tls_pin_verify() requires the SAME map and
 *   the SAME logical descriptor: kind, VA/length, read/write backing pointers,
 *   knownness mode and granule, and the known/fine-mask/epoch ARRAY POINTERS.  A
 *   registration swapped under the same VA/length is therefore refused instead of
 *   answered.  Only those pointers are compared: guest stores legitimately change
 *   the bytes, the known bits and the epoch VALUES those arrays hold, so array
 *   contents are never part of the identity.
 *
 *   Rt = sp (r13) is NOT published directly -- that would write sp behind the
 *   ledger's back.  It goes through the shared SP transaction
 *   entry_sp_move_core(), exactly like the stage's modelled `add sp,sp,#imm`, so the
 *   stack preflight and the PUSH-provenance ledger decide.  The mapped TLS region
 *   lies outside the owned stack, so the architectural answer is the atomic
 *   zero-slot FAULT with SP, the ledger, memory and the epochs untouched.  Rt = pc
 *   stays an honest UNSUPPORTED stop; every other Rt publishes the base VA.
 *
 *   No native CP15 instruction is executed anywhere.
 *
 * THE GUEST FPSCR IS SOFTWARE STATE
 *   `fpscr_raw`/`fpscr_known` live in the backend instance and start UNKNOWN (the
 *   calloc'd zero is not a known zero).  Rt must be a known register other than pc,
 *   and the only value this model accepts is 0x03000000 -- the value the original
 *   code really writes.  An unknown source is a FAULT (zero slots, nothing moved,
 *   retryable); any other value, a VMRS read, another CRn/opc/coprocessor, an MCR to
 *   CP15 or a coprocessor load/store is an honest UNSUPPORTED stop with zero slots.
 *   VMSR writes ONLY the software FPSCR: Rt is a SOURCE, so this word never writes
 *   Rt -- in particular `vmsr fpscr,sp` reads sp and cannot set it.  Nothing here
 *   touches the host FP environment, executes a host VMSR/VMRS, or claims any other
 *   VFP state (registers, exceptions, rounding modes) exists.
 *
 * CONDITION
 *   This TU is reached ONLY after the shared dispatcher decided the word's ARM
 *   condition three-valued TRUE (a false condition is an ordinary retired slot that
 *   reads no operand; an unknown needed flag is the dispatcher's atomic zero-slot
 *   FAULT).  The field masks below therefore ignore bits 31..28 and a TRUE
 *   conditional MRC/VMSR executes exactly like the AL form: there is deliberately NO
 *   second, AL-only gate here.  A cond == 0xF word (the unconditional/extension
 *   space) is still refused defensively, so a DIRECT call cannot execute one either.
 *
 * ONE WORD = ONE ATOMIC TRANSACTION
 *   Every refusal happens before the first write, so PC, every GPR and its
 *   knownness, NZCV, the guest FPSCR, guest memory, write epochs and the exclusive
 *   reservation are exactly what they were, and the slot count does not move.  A
 *   committed word advances PC by exactly four and changes nothing else: the TPIDRUR0
 *   read publishes Rt (or, for Rt = sp, is the shared SP transaction, which commits
 *   nothing for this TLS value), the FPSCR write only publishes the FPSCR.
 */
#include "backend_entry_startup_internal.h"

/* Bit 31..28 is the condition, which this stage has ALREADY decided, so the masks
 * below ignore it and pin every remaining field of the encoding. */
#define SYSREG_RT_MASK 0x0000F000u
#define SYSREG_TPIDRUR0_MASK 0x0FFF0FFFu
/* mrc p15,0,Rt,c13,c0,3: bits 27..24 = 1110 (coproc), opc1 = 000, L = 1 (READ),
 * CRn = c13, coproc = p15, opc2 = 3, CRm = c0. */
#define SYSREG_TPIDRUR0_WORD 0x0E1D0F70u
#define SYSREG_VMSR_FPSCR_MASK 0x0FFF0FFFu
/* mcr p10,7,Rt,c1,c0,0 (VMSR Rt,FPSCR): bits 27..24 = 1110, opc1 = 111, L = 0
 * (WRITE to the coprocessor), CRn = c1, coproc = p10, opc2 = 0, CRm = c0. */
#define SYSREG_VMSR_FPSCR_WORD 0x0EE10A10u
#define SYSREG_COND_NV 0xFu /* bits 31..28 == 0xF: the unconditional/extension space */
/* The one FPSCR value the guest really establishes in this chain
 * (`mov r0,#0x03000000` immediately before the `vmsr fpscr,r0`). */
#define SYSREG_FPSCR_SUPPORTED 0x03000000u
#define SYSREG_RT_PC 15u
#define SYSREG_RT_SP 13u

/* mrc p15,0,Rt,c13,c0,3: publish the base VA of the ONE usable mapped TLS region.
 * Rt = sp goes through the shared SP transaction instead (see the file header). */
static entry_dispatch sysreg_tpidrur0(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t rt = (word & SYSREG_RT_MASK) >> 12;
    const gr_region *region;

    if (rt == SYSREG_RT_PC) {
        set_why(why, why_len,
                "TPIDRUR0 read at PC 0x%08lx with pc as its destination (Rt=c15) is not "
                "modelled",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED; /* an encoding this stage does not execute */
    }
    region = entry_tls_unique_region(b->map);
    if (!entry_tls_region_usable(region, why, why_len)) {
        /* The encoding is understood, but this address space has no single
         * session-owned, backed, word-tracked TLS region to answer from: an atomic
         * refusal with zero slots (retryable), never an invented base VA. */
        return ENTRY_DISPATCH_FAULT;
    }
    if (!entry_tls_pin_verify(b, region, why, why_len)) {
        /* The unique usable region is no longer the descriptor init pinned: the
         * answer would come from a backing this run never owned.  Atomic. */
        return ENTRY_DISPATCH_FAULT;
    }
    if (rt == SYSREG_RT_SP) {
        /* A REAL write of sp must never happen here: it goes through the one shared
         * SP transaction so the stack preflight and the PUSH-provenance ledger
         * decide.  The mapped TLS region is outside the owned stack, so this is the
         * atomic zero-slot FAULT with SP, the ledger, memory and the epochs intact. */
        return entry_sp_move_core(b, region->va, why, why_len);
    }
    b->r[rt] = region->va;
    b->r_known_mask |= (1u << rt);
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

/* mcr p10,7,Rt,c1,c0,0: write the software guest FPSCR from Rt. */
static entry_dispatch sysreg_vmsr_fpscr(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t rt = (word & SYSREG_RT_MASK) >> 12;

    if (rt == SYSREG_RT_PC) {
        set_why(why, why_len,
                "VMSR FPSCR at PC 0x%08lx with pc as its source (Rt=c15) is not modelled",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (!reg_known(b, rt)) {
        /* Nothing may be written from a value the guest never established: that
         * would turn an unknown register into a known FPSCR.  Atomic refusal. */
        set_why(why, why_len,
                "VMSR FPSCR at PC 0x%08lx would write the unknown r%lu into the guest FPSCR; "
                "nothing committed, no slot",
                (unsigned long)b->pc, (unsigned long)rt);
        return ENTRY_DISPATCH_FAULT;
    }
    if (b->r[rt] != SYSREG_FPSCR_SUPPORTED) {
        set_why(why, why_len,
                "VMSR FPSCR at PC 0x%08lx would write 0x%08lx; only the modelled value "
                "0x%08lx is supported",
                (unsigned long)b->pc, (unsigned long)b->r[rt],
                (unsigned long)SYSREG_FPSCR_SUPPORTED);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    b->fpscr_raw = SYSREG_FPSCR_SUPPORTED;
    b->fpscr_known = 1u;
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

entry_dispatch entry_startup_sysreg(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t cond;

    if (b == NULL) {
        set_why(why, why_len, "a coprocessor word needs a backend");
        return ENTRY_DISPATCH_FAULT;
    }
    cond = word >> 28;
    if (cond == SYSREG_COND_NV) {
        /* 0xF is not a condition: it selects the unconditional/extension space,
         * which the shared dispatcher already stops before this decoder is reached.
         * Refused again here so a DIRECT call can never execute one either. */
        set_why(why, why_len,
                "unconditional coprocessor-space word 0x%08lx at PC 0x%08lx is not modelled",
                (unsigned long)word, (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    /* NO AL-only gate: the dispatcher already decided this word's condition
     * three-valued TRUE (a false one is an ordinary retired slot that never reaches
     * this TU, an unknown needed flag is its atomic zero-slot FAULT), and the masks
     * below ignore bits 31..28, so a TRUE conditional MRC/VMSR executes exactly like
     * the AL form. */
    if ((word & SYSREG_TPIDRUR0_MASK) == SYSREG_TPIDRUR0_WORD) {
        return sysreg_tpidrur0(b, word, why, why_len);
    }
    if ((word & SYSREG_VMSR_FPSCR_MASK) == SYSREG_VMSR_FPSCR_WORD) {
        return sysreg_vmsr_fpscr(b, word, why, why_len);
    }
    /* Everything else in the coprocessor space: another CP15 register, an MCR write
     * to CP15, a VMRS read of FPSCR, another CRn/opc2/coprocessor, or a coprocessor
     * register transfer this model does not own.  Honest refusal, nothing executed
     * natively. */
    set_why(why, why_len,
            "coprocessor transfer 0x%08lx at PC 0x%08lx is not modelled (only "
            "mrc p15,0,Rt,c13,c0,3 and the one supported VMSR FPSCR are executed)",
            (unsigned long)word, (unsigned long)b->pc);
    return ENTRY_DISPATCH_UNSUPPORTED;
}
