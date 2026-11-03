/* SVC #0x02 QueryMemory inside the continuous A32 startup stage.
 *
 * WHAT THIS IS
 *   The original caller at 0x0012AB00 really executes `svc #2` through the
 *   twelve-word wrapper at 0x0012B128.  This TU answers that ONE service from
 *   the compat-kernel memory model in memory_query.[ch]; every other user-mode
 *   SVC stays an honest, latched "not implemented" stop in
 *   backend_entry_startup.c.
 *
 * THE ABI (exactly what the original words require)
 *   Input:  R2 = the address to look up.  It must be guest-known.  R0 and R1 are
 *           the guest wrapper's own out-pointers (WriteMemory-style: the wrapper
 *           stores the six results itself), so the kernel must NOT read them and
 *           must NOT require them to be known.
 *   Output: R0 = 3DS Result 0, R1 = base, R2 = size, R3 = permission,
 *           R4 = state, R5 = page flags.
 *   The answer is committed as ONE transaction: the six values and their
 *   knownness bits, then PC += 4 (one semantic slot).  CPSR/NZCV, LR, SP and the
 *   raw r15 slot are not touched, and the SVC itself performs NO guest-memory
 *   write -- the wrapper's five real STRs do that, through gr_map_write_u32().
 *
 * WHICH WORD
 *   The dispatcher decides the A32 condition three-valued BEFORE it routes a
 *   `svc #imm24` here, so this TU never sees a false or an unknown condition: it
 *   matches the low 28 bits (bits 27..24 may carry any TRUE condition, e.g. the
 *   caller's own `svceq #2`) and rejects only the cond=0xF never-encoded form.
 *   The pinned-word check re-reads the guest map and compares it with the ACTUAL
 *   fetched word, i.e. a real code-identity check -- not an AL whitelist and not
 *   a fixed PC.
 *
 * ONE SHOT, ONE CONTRACT
 *   memory_query_answer_ok() is the single acceptance rule: the six-register
 *   write/value masks must both be the full 0x3F, R0 must be Result 0, the six
 *   values must be exactly the prepared answer, and that answer must be one of
 *   the two documented VMAs with its documented permission/state/page flags.
 *   Only such an answer commits.  Nothing here caches a previous success: the
 *   model is revalidated inside the query (prepare) AND again immediately before
 *   the commit, so a map/owner/version change between the two cannot be
 *   papered over with a stale descriptor.
 *
 * A REFUSAL IS ATOMIC
 *   An unknown R2, an unusable/changed model, an answer that does not satisfy the
 *   contract or a failed revalidation writes NOTHING: no register, no knownness
 *   bit, no PC, no guest byte, no ledger record and no reservation change; the
 *   word retires zero slots and the step returns a FAULT (which, unlike an
 *   unsupported encoding, is not latched, so the run can be corrected and
 *   retried).  A refusal never fabricates an error Result for the guest to
 *   "continue" on.  The attempt and the refusal are still counted in the
 *   diagnostics, and a bounded record is appended, exactly like every other SVC
 *   crossing this runtime witnesses.
 *
 * WHAT SUCCESS DOES TO THE MONITOR
 *   A successful SVC consumes the exclusive reservation BINDING (like any real
 *   context switch/kernel entry would) while KEEPING this instance's live owner
 *   id, so a following LDREX can still arm and match on the same run.  The
 *   fini-only entry_startup_reservation_clear() would also zero the owner and is
 *   therefore NOT used here.
 *
 * NOT CLAIMED
 *   No object table entry, no handle (the record marks the handle as NOT
 *   APPLICABLE instead of publishing a fabricated 0 handle), no HLE seam call, no
 *   ControlMemory, no other SVC and no other memory state/permission.
 */
#include "backend_entry_startup_internal.h"

#include <string.h>

/* The two masks this service's single answer must cover: R0..R5. */
#define MEMORY_QUERY_OUT_ALL ((uint32_t)ENTRY_MQ_OUT_ALL)
#define MEMORY_QUERY_OUT_REGS 6u

/* The SVC encoding this TU answers: bits 27..24 = 1111 and imm24 = 2.  The four
 * condition bits are the dispatcher's business: it evaluates them three-valued
 * BEFORE routing an `svc #imm24` here, so only a TRUE condition ever arrives.
 * The comparison is therefore on the low 28 bits (the caller's own
 * `svceq #2` = 0x0F000002 really is the same service), and only the cond=0xF
 * encoding -- "never", not conditional A32 -- is refused here as well. */
#define MEMORY_QUERY_SVC_LOW_MASK 0x0FFFFFFFu
#define MEMORY_QUERY_SVC_LOW_WORD ((uint32_t)(ENTRY_MQ_SVC_WORD) & MEMORY_QUERY_SVC_LOW_MASK)
#define MEMORY_QUERY_COND_MASK 0xF0000000u
#define MEMORY_QUERY_COND_NEVER 0xF0000000u

/* THE ACCEPTANCE RULE for one prepared answer (see the file comment).  Returns 1
 * only for the complete, documented six-register answer. */
static int memory_query_answer_ok(const gr_mq_answer *answer, const uint32_t values[MEMORY_QUERY_OUT_REGS],
                                  char *why, size_t why_len)
{
    if (answer == NULL) {
        set_why(why, why_len, "the memory model prepared no answer; nothing committed");
        return 0;
    }
    if (answer->size == 0u) {
        set_why(why, why_len, "the prepared answer has size 0; nothing committed");
        return 0;
    }
    if ((answer->base % GR_MQ_PAGE) != 0u || (answer->size % GR_MQ_PAGE) != 0u) {
        set_why(why, why_len,
                "the prepared answer [0x%08lx,0x%08lx) is not page shaped; nothing committed",
                (unsigned long)answer->base,
                (unsigned long)((uint64_t)answer->base + answer->size));
        return 0;
    }
    if ((uint64_t)answer->base + (uint64_t)answer->size > 0x100000000ull) {
        set_why(why, why_len, "the prepared answer wraps the 32-bit address space; nothing committed");
        return 0;
    }
    if (answer->page_flags != 0u) {
        set_why(why, why_len,
                "the prepared answer carries page flags 0x%08lx, which this model does not "
                "capture; nothing committed",
                (unsigned long)answer->page_flags);
        return 0;
    }
    if (values[0] != 0u) {
        set_why(why, why_len, "the answer's Result register is not 0; nothing committed");
        return 0;
    }
    if (values[1] != answer->base || values[2] != answer->size || values[3] != answer->perm ||
        values[4] != answer->state || values[5] != answer->page_flags) {
        set_why(why, why_len,
                "the six-register answer is not exactly the prepared plan; nothing committed");
        return 0;
    }
    if (answer->vma == GR_MQ_VMA_STACK) {
        if (answer->perm != GR_MQ_PERM_RW || answer->state != GR_MQ_STATE_LOCKED) {
            set_why(why, why_len,
                    "the stack VMA answered perm %lu state %lu instead of the documented RW/"
                    "Locked pair; nothing committed",
                    (unsigned long)answer->perm, (unsigned long)answer->state);
            return 0;
        }
        return 1;
    }
    if (answer->vma == GR_MQ_VMA_FREE) {
        if (answer->perm != GR_MQ_PERM_NONE || answer->state != GR_MQ_STATE_FREE) {
            set_why(why, why_len,
                    "the Free VMA answered perm %lu state %lu instead of the documented "
                    "NONE/Free registration state; nothing committed",
                    (unsigned long)answer->perm, (unsigned long)answer->state);
            return 0;
        }
        return 1;
    }
    set_why(why, why_len,
            "the prepared answer names no VMA of the managed domain; nothing committed");
    return 0;
}

/* Appends one bounded witness record (the ring of the newest eight; svc_attempts
 * is the true total and is never capped) and fills it from real observations.
 * `hle` is the REAL outcome of this crossing: GR_HLE_HANDLED for the committed
 * six-register answer and GR_HLE_FAIL_CLOSED for every recognised-but-refused
 * svc #2.  GR_HLE_UNIMPLEMENTED (0) is never written here, because this TU does
 * implement the service and a 0 next to `committed = 1` would contradict the
 * enum in backend.h.  `cpu_unchanged` is the real prepare/contract/revalidate
 * bracket, not a whole-postcommit comparison. */
static void memory_query_record(entry_backend *b, uint32_t pc_at, const uint32_t inputs[4],
                                uint32_t in_known, gr_hle_result hle, int committed,
                                uint32_t out_mask, int cpu_unchanged)
{
    gr_entry_svc_record *rec = entry_svc_record_begin(b);
    uint32_t k;

    rec->svc_number = 2u;
    rec->pc = pc_at;
    for (k = 0u; k < 4u; ++k) {
        rec->r[k] = inputs[k]; /* the raw inputs as they really were, not assumed zero */
    }
    rec->r_known_mask = in_known & 0xFu;
    rec->hle_result = (uint32_t)hle;
    rec->ret_before = 0u;
    rec->ret_after = 0u;
    rec->ret_buffer_changed = 0u;
    rec->ret_buffer_present = 0u;
    /* Real bracket of the prepare/contract/revalidate stage (see the caller): the
     * six-register commit happens AFTER it, so this stays an observation of the
     * pure stage instead of a constant or a whole-postcommit comparison. */
    rec->cpu_unchanged = (cpu_unchanged != 0) ? 1u : 0u;
    rec->committed = (committed != 0) ? 1u : 0u;
    rec->out_value_mask = out_mask;
    rec->out_write_mask = out_mask;
    for (k = 0u; k < 4u; ++k) {
        rec->r_after[k] = b->r[k];
    }
    rec->r_known_mask_after = b->r_known_mask & 0xFu;
    /* NO handle is published, so the handle is marked NOT APPLICABLE rather than
     * reported as a real (zero) handle. */
    rec->handle = 0u;
    rec->handle_present = 0u;
    if (b->hle.objects != NULL) {
        rec->kernel_live = gr_kernel_objects_live_count(b->hle.objects);
        rec->kernel_created = gr_kernel_objects_created_count(b->hle.objects);
        rec->kernel_closed = gr_kernel_objects_closed_count(b->hle.objects);
    }
}

entry_dispatch entry_memory_query_svc(entry_backend *b, uint32_t word, int *evaluated, char *why,
                                      size_t why_len)
{
    gr_mq_answer plan;
    entry_svc_cpu_snapshot snap_before;
    entry_svc_cpu_snapshot snap_after;
    uint32_t inputs[4];
    uint32_t values[MEMORY_QUERY_OUT_REGS];
    uint32_t in_known;
    uint32_t pc_at;
    uint32_t out_mask = 0u;
    uint32_t k;
    int cpu_unchanged = 0;
    int committed = 0;
    gr_hle_result hle = GR_HLE_FAIL_CLOSED;

    if (evaluated == NULL) {
        return ENTRY_DISPATCH_FAULT;
    }
    *evaluated = 0;
    if (b == NULL || b->startup_profile == 0u || b->startup_active == 0u) {
        set_why(why, why_len,
                "svc #2 is only answered inside the active continuous startup stage; nothing "
                "executed");
        return ENTRY_DISPATCH_FAULT;
    }
    pc_at = b->pc;
    if ((word & MEMORY_QUERY_COND_MASK) == MEMORY_QUERY_COND_NEVER) {
        set_why(why, why_len,
                "word 0x%08lx at 0x%08lx carries the never-conditional field 0xF; svc #2 is "
                "not accepted under it",
                (unsigned long)word, (unsigned long)pc_at);
        return ENTRY_DISPATCH_FAULT;
    }
    if ((word & MEMORY_QUERY_SVC_LOW_MASK) != MEMORY_QUERY_SVC_LOW_WORD) {
        set_why(why, why_len,
                "word 0x%08lx at 0x%08lx is not svc #2 (the condition was already decided by "
                "the dispatcher); nothing executed",
                (unsigned long)word, (unsigned long)pc_at);
        return ENTRY_DISPATCH_FAULT;
    }
    /* Code-identity check against the ACTUAL fetched word: re-read it through the
     * guest map, so a map that changed behind the dispatcher's fetch cannot be
     * answered with a stale descriptor.  This is not an AL pin: the compared value
     * is the very word the dispatcher handed over (condition bits included) and no
     * fixed PC is required. */
    if (!verify_word(b, pc_at, word, why, why_len)) {
        return ENTRY_DISPATCH_FAULT;
    }
    for (k = 0u; k < 4u; ++k) {
        inputs[k] = b->r[k];
    }
    in_known = b->r_known_mask & 0xFu;
    /* Diagnostics only: an attempt is counted even when the request is refused. */
    b->svc_attempts += 1u;
    b->mq_attempts += 1u;
    memset(values, 0, sizeof(values));
    memset(&plan, 0, sizeof(plan));
    /* Real bracket around the PURE prepare/contract/revalidate stage: none of those
     * calls may move the CPU.  The later six-register commit is deliberately OUTSIDE
     * this bracket, so cpu_unchanged keeps its v2 meaning instead of becoming a
     * whole-postcommit comparison that could never be true. */
    entry_svc_snapshot_take(b, &snap_before);

    if (!reg_known(b, 2u)) {
        set_why(why, why_len,
                "svc #2 needs a guest-known R2 (the queried address); the guest's own R0/R1 "
                "out-pointers are not read by the kernel. Nothing committed, no slot");
    } else if (gr_mq_query(&b->mq, b->map, b->excl_owner, b->r[2], &plan, why, why_len) != GR_OK) {
        /* gr_mq_query already wrote the exact reason (unknown model, changed map or
         * an address outside the two managed VMAs). */
    } else {
        /* Build the six-register plan from the model answer, then accept it only if
         * it is the complete documented contract. */
        values[0] = 0u; /* 3DS Result: success means "this is a real answer" */
        values[1] = plan.base;
        values[2] = plan.size;
        values[3] = plan.perm;
        values[4] = plan.state;
        values[5] = plan.page_flags;
        out_mask = MEMORY_QUERY_OUT_ALL;
        if (!memory_query_answer_ok(&plan, values, why, why_len)) {
            out_mask = 0u;
        } else if (!gr_mq_revalidate(&b->mq, b->map, b->excl_owner, why, why_len)) {
            /* The map/owner/version changed between prepare and commit: refuse
             * instead of committing a descriptor that no longer describes it. */
            out_mask = 0u;
        }
    }

    /* End of the PURE stage: a real before/after comparison of the execution state,
     * recorded for a commit AND for every refusal.  If the stage did move the CPU,
     * the only honest answer is a refusal -- an unknown side effect is not
     * pretend-rolled-back. */
    entry_svc_snapshot_take(b, &snap_after);
    cpu_unchanged = entry_svc_snapshot_equal(&snap_before, &snap_after);

    if (out_mask == MEMORY_QUERY_OUT_ALL) {
        if (!cpu_unchanged) {
            set_why(why, why_len,
                    "the prepare/contract/revalidate stage changed the CPU execution state; "
                    "refusing instead of committing a stale answer");
            out_mask = 0u;
        } else {
            for (k = 0u; k < MEMORY_QUERY_OUT_REGS; ++k) {
                b->r[k] = values[k];
                b->r_known_mask |= (1u << k);
            }
            b->pc = pc_at + 4u; /* the svc consumed exactly one semantic slot */
            *evaluated = 1;
            committed = 1;
            hle = GR_HLE_HANDLED;
            /* Success consumes the reservation BINDING only: the live owner stays, so
             * a following LDREX on this run still matches. */
            entry_startup_reservation_release(b);
            b->mq_last_valid = 1u;
            b->mq_last_vma = (uint8_t)plan.vma;
            b->mq_last_addr = inputs[2];
            b->mq_last_base = plan.base;
            b->mq_last_size = plan.size;
            b->mq_last_perm = plan.perm;
            b->mq_last_state = plan.state;
            b->mq_last_flags = plan.page_flags;
            b->mq_last_r4 = values[4];
            b->mq_last_r5 = values[5];
        }
    }

    if (!committed) {
        b->mq_refused += 1u;
        b->mq_last_valid = 0u;
    }
    memory_query_record(b, pc_at, inputs, in_known, hle, committed, out_mask, cpu_unchanged);
    return committed ? ENTRY_DISPATCH_STEP : ENTRY_DISPATCH_FAULT;
}

void entry_memory_query_witness(const entry_backend *b, gr_entry_witness *out)
{
    out->mq_model_usable = b->mq.usable;
    out->mq_attempts = b->mq_attempts;
    out->mq_refused = b->mq_refused;
    out->mq_last_valid = b->mq_last_valid;
    out->mq_last_vma = b->mq_last_vma;
    out->mq_last_addr = b->mq_last_addr;
    out->mq_last_base = b->mq_last_base;
    out->mq_last_size = b->mq_last_size;
    out->mq_last_perm = b->mq_last_perm;
    out->mq_last_state = b->mq_last_state;
    out->mq_last_flags = b->mq_last_flags;
    out->mq_r4 = b->mq_last_r4;
    out->mq_r5 = b->mq_last_r5;
}
