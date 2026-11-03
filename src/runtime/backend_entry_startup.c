/* The continuous A32 startup stage itself: fetch, classify, dispatch.
 *
 * WHY THIS FILE EXISTS
 *   The older opt-in profiles are word stages with a pinned PC table.  This one
 *   is the first stage that keeps running the ORIGINAL instruction stream: after
 *   the arbiter-TLS helper's real `bx lr` commits a legal ARM PC, every further
 *   word is fetched from the guest map and decoded on its own merits.  There is
 *   deliberately NO per-PC table here, so the stage is not a whitelist of the
 *   addresses the evidence happens to mention, and it never stops "because the
 *   PC changed" -- it stops when the ISA, an SVC, a memory access or the semantic
 *   budget really says so.
 *
 * WHAT IS AND IS NOT CLAIMED
 *   Not a general ARM/Thumb interpreter: the decoded subset is exactly what
 *   backend_entry_startup_isa.c / _excl.c document, everything else stops
 *   honestly with zero slots.  Thumb is still unsupported.  The BSS/ctor/
 *   platform/kernel/wrapper/caller/TLS stops of the older profiles are untouched:
 *   this profile activates only through its own flag, and only the profile's own
 *   initialiser sets that flag.
 *
 * SLOT AND FAILURE DISCIPLINE
 *   One retired word = one semantic slot, including a word whose condition is
 *   false (it really retired) -- but a false condition reads no operand and no
 *   memory.  A refusal (unknown needed flag, unknown operand, unaligned or
 *   unmapped or read-only access, unknown store value, missing write identity)
 *   moves NOTHING and consumes zero slots, so it stays retryable.  An unsupported
 *   encoding/SVC/memory form latches a halt so a repeated step costs zero slots
 *   and does not even fetch, while a FAULT never latches.
 */
#include "backend_entry_startup_internal.h"
#include "process_info.h"

#include <string.h>

/* Real per-instance owner ids for the exclusive monitor.  A plain counter is
 * enough: this runtime has one writer and no threads, and two concurrently open
 * sessions must still never accept each other's reservation. */
static uint32_t g_startup_owner_seq;
/* Once the id space is used up it stays used up: a wrapped or reused owner id would
 * let a stale reservation (or a later run) look like the same instance. */
static uint8_t g_startup_owner_exhausted;

void entry_startup_activate(entry_backend *b)
{
    if (b == NULL) {
        return;
    }
    b->startup_active = 1u;
    b->startup_halt = 0u;
    b->startup_halt_kind = ENTRY_STARTUP_HALT_NONE;
}

static entry_dispatch startup_stop(entry_backend *b, uint8_t kind)
{
    b->startup_halt = 1u;
    b->startup_halt_kind = kind;
    return ENTRY_DISPATCH_UNSUPPORTED;
}

static void startup_retire(entry_backend *b)
{
    b->startup_steps += 1u;
}

/* Is this region one the model really enumerates as executable?  The guest map
 * has no separate execute bit: GR_REGION_TEXT is the verified, owned-read-only
 * code section (its bytes came from the user's own image), and it is the only
 * kind with instruction semantics.  ro/data/bss/stack/tls describe data and must
 * never be fetched from; a PC there is an honest stop, not a fetch. */
static int startup_region_is_executable(const gr_region *region)
{
    if (region == NULL || region->host == NULL) {
        return 0;
    }
    return region->kind == GR_REGION_TEXT;
}

entry_dispatch entry_startup_step(entry_backend *b, int *evaluated, char *why, size_t why_len)
{
    uint32_t word = 0u;
    uint32_t pc_at;
    uint32_t cond;
    uint32_t group;
    const gr_region *region;
    gr_status status;
    int holds = 0;
    int exclusive;
    entry_dispatch result;

    if (evaluated == NULL) {
        return ENTRY_DISPATCH_FAULT;
    }
    *evaluated = 0;
    if (b == NULL || b->startup_profile == 0u || b->startup_active == 0u) {
        set_why(why, why_len, "the continuous startup stage is not active on this backend");
        return ENTRY_DISPATCH_FAULT;
    }
    if (b->thumb != 0u) {
        /* The runtime's existing explicit unsupported-Thumb policy: the state was
         * already committed by the word that selected Thumb, so this is a stop
         * with no further fetch and no further slot. */
        set_why(why, why_len,
                "backend is in unsupported Thumb state at PC 0x%08lx; no fetch and no slot",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (b->startup_halt != 0u) {
        set_why(why, why_len,
                "continuous stage already halted (kind %u) at PC 0x%08lx; a repeated step "
                "executes nothing and fetches nothing",
                (unsigned int)b->startup_halt_kind, (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if ((b->pc & 3u) != 0u) {
        set_why(why, why_len, "PC 0x%08lx is not word aligned; refusing to fetch A32",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    region = entry_region_at(b->map, b->pc, 4u);
    if (region == NULL) {
        set_why(why, why_len, "PC 0x%08lx is not inside one mapped region; nothing fetched",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    if (!startup_region_is_executable(region)) {
        set_why(why, why_len,
                "PC 0x%08lx is in region '%s' (kind %u), which carries no execute permission; "
                "nothing fetched",
                (unsigned long)b->pc, region->name, (unsigned int)region->kind);
        return startup_stop(b, ENTRY_STARTUP_HALT_MEMORY);
    }
    status = gr_map_read_u32(b->map, b->pc, &word);
    if (status != GR_OK) {
        set_why(why, why_len, "instruction fetch at 0x%08lx failed: %s", (unsigned long)b->pc,
                gr_status_name(status));
        return ENTRY_DISPATCH_FAULT;
    }
    pc_at = b->pc;
    b->startup_fetches += 1u;
    b->startup_last_pc = pc_at;

    cond = word >> 28;
    if (cond == 0xFu) {
        /* 0xF is not a condition: it is the unconditional/extended space (BLX
         * immediate, PLD, coprocessor-in-unconditional-space, ...).  Nothing in this
         * space is an ALWAYS-taken conditional instruction, so none of it is executed
         * by default; in particular a 0xF word in the SVC bit pattern is NOT an
         * executable SVC here and stays an honest ISA refusal with zero slots. */
        set_why(why, why_len,
                "unconditional/extension encoding 0x%08lx at PC 0x%08lx is not modelled",
                (unsigned long)word, (unsigned long)pc_at);
        return startup_stop(b, ENTRY_STARTUP_HALT_ISA);
    }
    if (!entry_a32_cond_check(b, cond, &holds, why, why_len)) {
        return ENTRY_DISPATCH_FAULT;
    }
    b->startup_last_cond = (uint8_t)cond;
    if (holds == 0) {
        /* False condition: the word retired (one slot) and the PC advanced, but no
         * operand register and no memory byte was read. */
        b->startup_last_cond_false = 1u;
        b->startup_cond_false_slots += 1u;
        b->pc = pc_at + 4u;
        startup_retire(b);
        *evaluated = 1;
        set_why(why, why_len,
                "condition %lu is false at PC 0x%08lx: one slot retired, PC advanced, no operand "
                "or memory read",
                (unsigned long)cond, (unsigned long)pc_at);
        return ENTRY_DISPATCH_STEP;
    }
    b->startup_last_cond_false = 0u;

    /* The ONE ARM hint this stage executes: the original caller's own
     * `nop {0}` at 0x0012AB24 (0xE320F000).  It is matched by EXACT word equality
     * and only AFTER the condition was decided above, so the AL condition is still
     * evaluated three-valued (an unknown flag never makes it execute) and the word
     * retires one slot while touching no GPR, no flag, no guest byte and no
     * reservation.  Every other hint/MSR/MRS encoding stays an honest refusal: in
     * particular the DP test opcodes 8..11 with S=0 are NOT translated into a
     * flag-writing CMP/TEQ, and this hint is never decoded as one. */
    if (word == ENTRY_STARTUP_NOP_HINT_WORD) {
        b->pc = pc_at + 4u;
        startup_retire(b);
        *evaluated = 1;
        set_why(why, why_len,
                "the pinned ARM NOP hint 0x%08lx at PC 0x%08lx retired one slot: no GPR, flag, "
                "memory or reservation change",
                (unsigned long)word, (unsigned long)pc_at);
        return ENTRY_DISPATCH_STEP;
    }

    /* Exclusive encodings are classified before every other decoder: their bits
     * overlap the multiply/swap space and the single-transfer space. */
    exclusive = entry_a32_exclusive_class(word);
    if (exclusive != ENTRY_EXCL_NONE) {
        result = entry_a32_exclusive(b, word, why, why_len);
    } else {
        group = (word >> 25) & 7u;
        switch (group) {
        case 0u: /* DP register / multiply / extra load-store / misc */
            if ((word & 0x90u) == 0x90u) {
                set_why(why, why_len,
                        "multiply/swap/extra load-store encoding 0x%08lx at PC 0x%08lx is not "
                        "modelled",
                        (unsigned long)word, (unsigned long)pc_at);
                return startup_stop(b, ENTRY_STARTUP_HALT_ISA);
            }
            if ((word & 0x0F900000u) == 0x01000000u) {
                if ((word & 0x0FFFFFF0u) == 0x012FFF10u) {
                    result = entry_a32_bx(b, word, why, why_len);
                    break;
                }
                set_why(why, why_len,
                        "MRS/MSR/CLZ/BLX-register misc encoding 0x%08lx at PC 0x%08lx is not "
                        "modelled",
                        (unsigned long)word, (unsigned long)pc_at);
                return startup_stop(b, ENTRY_STARTUP_HALT_ISA);
            }
            result = entry_a32_dp(b, word, 0, why, why_len);
            break;
        case 1u: /* DP immediate */
            result = entry_a32_dp(b, word, 1, why, why_len);
            break;
        case 2u: /* single data transfer, immediate offset */
            result = entry_a32_transfer(b, word, why, why_len);
            break;
        case 3u: /* register-offset transfer (bit4 = 0) or media/undefined (bit4 = 1) */
            if ((word & 0x10u) != 0u) {
                set_why(why, why_len,
                        "media/undefined encoding 0x%08lx at PC 0x%08lx is not modelled",
                        (unsigned long)word, (unsigned long)pc_at);
                return startup_stop(b, ENTRY_STARTUP_HALT_ISA);
            }
            result = entry_a32_transfer(b, word, why, why_len);
            break;
        case 4u: /* block transfer (only PUSH/POP are modelled) */
            result = entry_a32_block(b, word, why, why_len);
            break;
        case 5u: /* B / BL */
            result = entry_a32_branch(b, word, why, why_len);
            break;
        default: /* 6 = coprocessor load/store, 7 = coprocessor data/SVC space */
            if ((word & 0x0F000000u) == 0x0F000000u) {
                /* The real conditional `svc #imm24`.  It is reached only here, i.e.
                 * only AFTER the three-valued condition decided TRUE, so an unknown
                 * needed flag is still the atomic FAULT above and a false condition is
                 * still an ordinary retired slot.  EXACTLY ONE service number is
                 * answered: #0x02 QueryMemory, from the compat-kernel memory model
                 * (backend_entry_memory_query.c), which only needs R2 to be known and
                 * commits the six-register answer as one transaction.  Every other
                 * number -- including the CreateAddressArbiter #0x21 -- keeps the
                 * honest latched stop that moves no CPU/PC/memory/monitor state and
                 * retires no slot. */
                if ((word & 0x00FFFFFFu) == ENTRY_MQ_SVC_NUMBER) {
                    /* A committed answer is an ORDINARY retired word like every other
                     * one, so it must leave through the shared tail below: the svc
                     * itself already moved the PC and set *evaluated, and the tail is
                     * the single place that calls startup_retire().  Returning here
                     * directly would execute the query for real while the semantic
                     * slot counter silently stayed behind.  A refusal moves nothing
                     * and comes back as FAULT, which that same tail passes through
                     * without retiring a slot and without latching a halt. */
                    result = entry_memory_query_svc(b, word, evaluated, why, why_len);
                    break;
                }
                if ((word & 0x00FFFFFFu) == GR_PI_SVC_NUMBER) {
                    /* SVC #0x2B GetProcessInfo, answered from the guest-process
                     * descriptor this run PINNED at init (process_info.[ch]).  It is
                     * the SAME shape as the query above: a committed answer leaves
                     * through the shared tail (one retired slot), while a refusal comes
                     * back as FAULT with nothing moved and no slot retired.  A run whose
                     * session bound no descriptor, or whose descriptor is not ready,
                     * refuses atomically and is never answered with 0. */
                    result = entry_process_info_svc(b, word, evaluated, why, why_len);
                    break;
                }
                set_why(why, why_len,
                        "unsupported SVC #0x%06lx at PC 0x%08lx is not implemented by the "
                        "continuous stage (only #0x02 QueryMemory and #0x2b GetProcessInfo "
                        "are answered)",
                        (unsigned long)(word & 0x00FFFFFFu), (unsigned long)pc_at);
                return startup_stop(b, ENTRY_STARTUP_HALT_SVC);
            }
            if ((word & 0x0F000000u) == 0x0E000000u) {
                /* Coprocessor data operations and register transfers.  EXACTLY two
                 * members of this space are modelled (see
                 * backend_entry_startup_sysreg.c): the TPIDRUR0 read with a decoded
                 * Rt, and the single supported VMSR of the software guest FPSCR.
                 * A committed one is an ORDINARY retired word, so it must leave
                 * through the shared tail below; a refusal comes back as
                 * UNSUPPORTED (latched ISA halt, zero slots) or FAULT (atomic, zero
                 * slots, not latched) exactly like every other decoder. */
                result = entry_startup_sysreg(b, word, why, why_len);
                break;
            }
            set_why(why, why_len,
                    "coprocessor encoding 0x%08lx at PC 0x%08lx is not modelled",
                    (unsigned long)word, (unsigned long)pc_at);
            return startup_stop(b, ENTRY_STARTUP_HALT_ISA);
        }
    }
    if (result == ENTRY_DISPATCH_STEP) {
        startup_retire(b);
        *evaluated = 1;
        return ENTRY_DISPATCH_STEP;
    }
    if (result == ENTRY_DISPATCH_UNSUPPORTED) {
        /* A real encoding this stage does not execute: honest stop, zero slots,
         * latched so a repeated step cannot re-fetch it. */
        return startup_stop(b, ENTRY_STARTUP_HALT_ISA);
    }
    /* FAULT: atomic refusal, zero slots, deliberately NOT latched. */
    return result;
}

void entry_startup_witness(const entry_backend *b, gr_entry_witness *out)
{
    out->startup_profile = b->startup_profile;
    out->startup_active = b->startup_active;
    out->startup_halt = b->startup_halt;
    out->startup_halt_kind = b->startup_halt_kind;
    out->startup_last_cond = b->startup_last_cond;
    out->startup_last_cond_false = b->startup_last_cond_false;
    out->startup_steps = b->startup_steps;
    out->startup_fetches = b->startup_fetches;
    out->startup_last_pc = b->startup_last_pc;
    out->startup_cond_false_slots = b->startup_cond_false_slots;
    /* Software guest FPSCR: the raw bits the one supported VMSR established, and
     * whether the guest really established them.  Host-only witness; the device
     * state document keeps its exact schema and no host FP state is involved. */
    out->fpscr_raw = b->fpscr_raw;
    out->fpscr_known = b->fpscr_known;
    out->excl_reserved = b->excl_valid;
    out->excl_last_state_valid = b->excl_last_state_valid;
    out->excl_last_ok = b->excl_last_ok;
    out->excl_owner = b->excl_owner;
    out->excl_va = b->excl_va;
    out->excl_epoch = b->excl_epoch;
    out->excl_region_va = b->excl_region_va;
    out->excl_region_len = b->excl_region_len;
    out->excl_acquired = b->excl_acquired;
    out->excl_succeeded = b->excl_succeeded;
    out->excl_failed = b->excl_failed;
    out->excl_cleared = b->excl_cleared;
    out->excl_last_va = b->excl_last_va;
    /* Host-only SVC #0x02 receipt (the device JSON keeps its schema). */
    entry_memory_query_witness(b, out);
    /* Host-only SVC #0x2B GetProcessInfo receipt (same rule: no device JSON field). */
    entry_process_info_witness(b, out);
}

/* Initialiser: the whole arbiter-TLS profile (pinned entry/BSS/ctor/platform
 * prefix, real svc #0x21 through the per-run object table, four wrapper words,
 * five caller words, five helper words and the ONE session-owned mapped TLS
 * region) PLUS the continuous stage's own requirements:
 *
 *   * the session's BSS region must carry real per-word write identity, because a
 *     reservation on BSS memory that cannot observe a later same-value write
 *     would be a fake monitor.  Only the explicit startup open profile allocates
 *     that array; a session opened without it is refused HERE, before any guest
 *     byte moves.  (The array is calloc'd METADATA initialised to 0 -- it never
 *     makes an unwritten BSS word guest-known.)
 *   * this instance gets a real owner id for its reservation.
 *
 * The stage is NOT activated here: it activates only when the TLS helper's own
 * `bx` really committed an ARM PC.
 */
static gr_status startup_init_common(void **self, const gr_map *map, const gr_log *log,
                                     const gr_entry_launch *launch, char *why, size_t why_len)
{
    entry_backend *b;
    const gr_region *bss = NULL;
    uint32_t epoch_probe = 0u;
    gr_status status;
    size_t i;

    if (launch != NULL) {
        status = gr_backend_entry_arbiter_tls_init_with_launch(self, map, log, launch, why,
                                                               why_len);
    } else {
        status = gr_backend_entry_arbiter_tls_init(self, map, log, why, why_len);
    }
    if (status != GR_OK) {
        return status;
    }
    b = (entry_backend *)*self;
    for (i = 0u; i < map->count; ++i) {
        if (map->regions[i].kind != GR_REGION_BSS) {
            continue;
        }
        if (bss != NULL) {
            bss = NULL;
            set_why(why, why_len, "more than one BSS region is registered");
            break;
        }
        bss = &map->regions[i];
    }
    if (bss == NULL) {
        if (why != NULL && why_len > 0u && why[0] == '\0') {
            set_why(why, why_len, "no single BSS region is registered");
        }
        gr_backend_entry_fini(b);
        *self = NULL;
        return GR_E_BACKEND_PIN_MISMATCH;
    }
    if (gr_map_word_epoch(map, bss->va, &epoch_probe) != GR_OK) {
        set_why(why, why_len,
                "the continuous startup profile needs the session-owned BSS write-identity array "
                "(BSS [0x%08lx,0x%08lx) has none); open the session with the startup profile",
                (unsigned long)bss->va, (unsigned long)(bss->va + bss->len));
        gr_backend_entry_fini(b);
        *self = NULL;
        return GR_E_BACKEND_PIN_MISMATCH;
    }
    if (g_startup_owner_exhausted != 0u || g_startup_owner_seq == 0xFFFFFFFFu) {
        /* No wrap and no reuse: refuse the run instead of publishing an identity a
         * previous instance may still be known by.  The partially built backend is
         * released through the same single fini every other failure path uses. */
        g_startup_owner_exhausted = 1u;
        set_why(why, why_len,
                "exclusive-monitor owner identities are exhausted; refusing to reuse one");
        gr_backend_entry_fini(b);
        *self = NULL;
        return GR_E_OUT_OF_MEMORY;
    }
    g_startup_owner_seq += 1u;
    b->excl_owner = g_startup_owner_seq;
    b->startup_profile = 1u;
    b->startup_active = 0u;
    b->startup_halt = 0u;
    b->startup_halt_kind = ENTRY_STARTUP_HALT_NONE;
    /* The compat-kernel memory-query model of this run.  It is inline in this
     * instance, owned by the same real monitor identity, allocates nothing and is
     * released by the same fini path.  A model that does not validate leaves
     * usable == 0, which makes every SVC #0x02 an atomic refusal: the stage itself
     * keeps running, so a session whose stack does not fit the policy loses only the
     * query service, never an invented answer. */
    gr_mq_model_init(&b->mq, map, b->excl_owner);
    gr_log_emit(log,
                "entry-backend: memory-query model usable=%u domain=[0x%08lx,0x%08lx) "
                "stack=[0x%08lx,0x%08lx) free=[0x%08lx,0x%08lx)",
                (unsigned int)b->mq.usable, (unsigned long)b->mq.domain_base,
                (unsigned long)b->mq.domain_top, (unsigned long)b->mq.stack_va,
                (unsigned long)((uint64_t)b->mq.stack_va + b->mq.stack_len),
                (unsigned long)b->mq.free_va,
                (unsigned long)((uint64_t)b->mq.free_va + b->mq.free_len));
    /* Pin the session's guest-process descriptor ONCE, by POINTER and ownership
     * GENERATION.  Nothing is copied, no global current-process pointer exists and a
     * session whose map carries no descriptor (every earlier entry point) keeps
     * NULL/0 -- in which case every svc #0x2b is refused atomically instead of
     * naming a process.  Revalidation later re-checks the pointer, the generation,
     * the live state and the live map/stack identity, so neither a substituted nor a
     * released descriptor can answer. */
    b->pi = gr_map_process(map);
    b->pi_generation = (b->pi != NULL) ? b->pi->generation : 0u;
    b->pi_attempts = 0u;
    b->pi_refused = 0u;
    b->pi_last_valid = 0u;
    b->pi_last_handle = 0u;
    b->pi_last_type = 0u;
    b->pi_last_low = 0u;
    b->pi_last_high = 0u;
    gr_log_emit(log,
                "entry-backend: guest-process descriptor bound=%u generation=%lu ready=%u "
                "program_id_known=%u release_known=%u linear_base=0x%08lx type20=0x%08lx:%08lx",
                (unsigned int)b->pi_generation, (unsigned long)b->pi_generation,
                (unsigned int)((b->pi != NULL) ? b->pi->ready : 0u),
                (unsigned int)((b->pi != NULL) ? b->pi->program_id_known : 0u),
                (unsigned int)((b->pi != NULL) ? b->pi->release_known : 0u),
                (unsigned long)((b->pi != NULL) ? b->pi->linear_base : 0u),
                (unsigned long)((b->pi != NULL) ? b->pi->offset_low : 0u),
                (unsigned long)((b->pi != NULL) ? b->pi->offset_high : 0u));
    gr_log_emit(log,
                "entry-backend: startup profile ready owner=%lu bss_epoch=[0x%08lx,0x%08lx)",
                (unsigned long)b->excl_owner, (unsigned long)bss->va,
                (unsigned long)(bss->va + bss->len));
    return GR_OK;
}

gr_status gr_backend_entry_startup_init(void **self, const gr_map *map, const gr_log *log,
                                        char *why, size_t why_len)
{
    if (map == NULL) {
        if (why != NULL && why_len > 0u) {
            set_why(why, why_len, "the startup profile needs a guest map");
        }
        return GR_E_INVALID_ARG;
    }
    return startup_init_common(self, map, log, NULL, why, why_len);
}

gr_status gr_backend_entry_startup_init_with_launch(void **self, const gr_map *map,
                                                    const gr_log *log,
                                                    const gr_entry_launch *launch, char *why,
                                                    size_t why_len)
{
    if (map == NULL) {
        if (why != NULL && why_len > 0u) {
            set_why(why, why_len, "the startup profile needs a guest map");
        }
        return GR_E_INVALID_ARG;
    }
    return startup_init_common(self, map, log, launch, why, why_len);
}

static gr_status entry_startup_ops_init(void **self, const gr_map *map, const gr_log *log,
                                        char *why, size_t why_len)
{
    return gr_backend_entry_startup_init(self, map, log, why, why_len);
}

/* A separate builtin ops identity: the runtime's typed witness guard recognises
 * exactly this pointer before it reads the entry_backend behind it, and the
 * shared bounded step loop is the one every entry profile uses. */
const gr_backend_ops gr_backend_entry_startup_ops = {
    GR_ENTRY_STARTUP_BACKEND_NAME,
    entry_startup_ops_init,
    entry_ops_step,
    gr_backend_entry_fini,
};
