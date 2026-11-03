/* SVC #0x2B (GetProcessInfo) inside the continuous A32 startup stage.
 *
 * WHAT THIS IS
 *   The original code at 0x0012BA7C..0x0012BAB4 really executes `svc #0x2B` through
 *   the seven-word wrapper at 0x0012C254:
 *
 *     0x0012C254  e52d0004  str  r0,[sp,#-4]!   (canonical single PUSH of R0)
 *     0x0012C258  ef00002b  svc  #0x2B
 *     0x0012C25C  e59d3000  ldr  r3,[sp]
 *     0x0012C260  e5831000  str  r1,[r3]
 *     0x0012C264  e5832004  str  r2,[r3,#4]
 *     0x0012C268  e28dd004  add  sp,sp,#4
 *     0x0012C26C  e12fff1e  bx   lr
 *
 *   This TU answers that ONE service from the guest-process descriptor in
 *   process_info.[ch].  Every other SVC number keeps the honest latched stop in
 *   backend_entry_startup.c (including #0x21, which is only answered by the older
 *   pinned profiles).
 *
 * THE ABI (exactly what the original words require)
 *   Inputs: R1 = the process handle and R2 = the ProcessInfoType.  BOTH must be
 *           guest-known.  R3 is NOT an input, and R0 is the caller's own OUT
 *           POINTER (the wrapper itself loads it back off the stack and stores the
 *           two words), so the kernel must NOT read R0 and must NOT require it to be
 *           known: an unknown R0 still gets the real answer as long as R1/R2 are
 *           valid.
 *   Output: R0 = 3DS Result 0, R1 = the LOW word of the s64 answer, R2 = the HIGH
 *           word.  Exactly those three registers are committed, with their knownness
 *           bits and PC += 4, as ONE transaction (one retired slot).  R3..R12, LR,
 *           SP, NZCV and the software FPSCR are untouched, and the SVC itself writes
 *           NO guest byte -- the wrapper's two STRs do that, through
 *           gr_map_write_u32().
 *
 * ONE SHOT, ONE CONTRACT
 *   The prepared answer is a REAL transaction snapshot (descriptor pointer, address
 *   space, ownership generation, program id/provenance, release raw/index/offset and
 *   version, derived linear base/FCRAM origin and the two answer words), not just the
 *   low/high pair.  Immediately before the commit the adapter calls the pure
 *   gr_pi_answer_revalidate(), which revalidates the live descriptor and then requires
 *   that the snapshot still equals the init-time logical policy seed AND that the answer
 *   is exactly the zero-extended u32 difference RECOMPUTED from that seed.  So a
 *   map/binding/generation/policy change between prepare and commit, a rewritten plan,
 *   a corrupted low word and a sign-extended high word are all refused instead of being
 *   compared back to the same plan that produced them (no tautology).
 *
 * A REFUSAL IS ATOMIC
 *   An unknown R1/R2, a wrong handle (a thread alias, an arbiter handle, zero), a
 *   wrong type (including 0), an unready/dead/replaced descriptor, or a failed
 *   revalidation writes NOTHING: no register, no knownness bit, no PC, no guest byte
 *   and no reservation change.  The word retires zero slots and the step returns a
 *   FAULT (not latched, so it stays correctable).  A refusal NEVER fabricates an error
 *   Result for the guest to "continue" on, and it is never answered with 0 or with a
 *   default release.
 *
 * WHAT SUCCESS DOES TO THE MONITOR
 *   A successful SVC consumes the exclusive reservation BINDING (like any real kernel
 *   entry would) while KEEPING this instance's live owner id, so a following LDREX on
 *   the same run can still arm and match.  The fini-only
 *   entry_startup_reservation_clear() also zeroes the owner and is therefore NOT used
 *   here.
 *
 * NOT CLAIMED
 *   No handle-table entry, no guest PID, no ControlMemory, no linear range/size/
 *   physical backing, no other ProcessInfoType and no other SVC.
 */
#include "backend_entry_startup_internal.h"
#include "process_info.h"

#include <string.h>

/* The three output registers this service commits: R0 Result, R1 low, R2 high. */
#define PROCESS_INFO_OUT_ALL ((uint32_t)GR_PI_OUT_ALL)
#define PROCESS_INFO_OUT_REGS 3u

/* The SVC encoding this TU answers: bits 27..24 = 1111 and imm24 = 0x2B.  The four
 * condition bits are the dispatcher's business (it decides them three-valued BEFORE
 * routing an `svc #imm24` here), so the comparison is on the low 28 bits and only the
 * cond == 0xF never-encoding is refused here as well. */
#define PROCESS_INFO_SVC_LOW_MASK 0x0FFFFFFFu
#define PROCESS_INFO_SVC_LOW_WORD ((uint32_t)(GR_PI_SVC_WORD) & PROCESS_INFO_SVC_LOW_MASK)
#define PROCESS_INFO_COND_MASK 0xF0000000u
#define PROCESS_INFO_COND_NEVER 0xF0000000u

/* Appends one bounded witness record (the ring of the newest eight; svc_attempts
 * stays the true total and is never capped) from real observations.  `hle` is the real
 * outcome of this crossing: GR_HLE_HANDLED for a committed answer and
 * GR_HLE_FAIL_CLOSED for every recognised-but-refused `svc #0x2B`. */
static void process_info_record(entry_backend *b, uint32_t pc_at, const uint32_t inputs[4],
                                uint32_t in_known, gr_hle_result hle, int committed,
                                uint32_t out_mask, int cpu_unchanged)
{
    gr_entry_svc_record *rec = entry_svc_record_begin(b);
    uint32_t k;

    rec->svc_number = GR_PI_SVC_NUMBER;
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
    /* Real bracket of the pure prepare/contract/revalidate stage; the three-register
     * commit happens AFTER it, so this stays an observation of that stage. */
    rec->cpu_unchanged = (cpu_unchanged != 0) ? 1u : 0u;
    rec->committed = (committed != 0) ? 1u : 0u;
    rec->out_value_mask = out_mask;
    rec->out_write_mask = out_mask;
    for (k = 0u; k < 4u; ++k) {
        rec->r_after[k] = b->r[k];
    }
    rec->r_known_mask_after = b->r_known_mask & 0xFu;
    /* NO handle is published, so the handle is marked NOT APPLICABLE instead of being
     * reported as a real (zero) handle. */
    rec->handle = 0u;
    rec->handle_present = 0u;
    if (b->hle.objects != NULL) {
        rec->kernel_live = gr_kernel_objects_live_count(b->hle.objects);
        rec->kernel_created = gr_kernel_objects_created_count(b->hle.objects);
        rec->kernel_closed = gr_kernel_objects_closed_count(b->hle.objects);
    }
}

entry_dispatch entry_process_info_svc(entry_backend *b, uint32_t word, int *evaluated, char *why,
                                      size_t why_len)
{
    gr_pi_answer plan;
    entry_svc_cpu_snapshot snap_before;
    entry_svc_cpu_snapshot snap_after;
    uint32_t inputs[4];
    uint32_t values[PROCESS_INFO_OUT_REGS];
    uint32_t in_known;
    uint32_t pc_at;
    uint32_t handle;
    uint32_t type;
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
                "svc #0x2b is only answered inside the active continuous startup stage; "
                "nothing executed");
        return ENTRY_DISPATCH_FAULT;
    }
    pc_at = b->pc;
    if ((word & PROCESS_INFO_COND_MASK) == PROCESS_INFO_COND_NEVER) {
        set_why(why, why_len,
                "word 0x%08lx at 0x%08lx carries the never-conditional field 0xF; svc #0x2b "
                "is not accepted under it",
                (unsigned long)word, (unsigned long)pc_at);
        return ENTRY_DISPATCH_FAULT;
    }
    if ((word & PROCESS_INFO_SVC_LOW_MASK) != PROCESS_INFO_SVC_LOW_WORD) {
        set_why(why, why_len,
                "word 0x%08lx at 0x%08lx is not svc #0x2b (the condition was already decided "
                "by the dispatcher); nothing executed",
                (unsigned long)word, (unsigned long)pc_at);
        return ENTRY_DISPATCH_FAULT;
    }
    /* Code-identity check against the ACTUAL fetched word: re-read it through the
     * guest map, so a map that changed behind the dispatcher's fetch cannot be answered
     * with a stale descriptor.  No fixed PC and no AL pin is involved. */
    if (!verify_word(b, pc_at, word, why, why_len)) {
        return ENTRY_DISPATCH_FAULT;
    }
    for (k = 0u; k < 4u; ++k) {
        inputs[k] = b->r[k];
    }
    in_known = b->r_known_mask & 0xFu;
    handle = b->r[1];
    type = b->r[2];
    /* Diagnostics only: an attempt is counted even when the request is refused. */
    b->svc_attempts += 1u;
    b->pi_attempts += 1u;
    memset(values, 0, sizeof(values));
    memset(&plan, 0, sizeof(plan));
    /* Real bracket around the PURE prepare/contract/revalidate stage: none of those
     * calls may move the CPU.  The three-register commit is deliberately OUTSIDE this
     * bracket, so cpu_unchanged keeps its meaning instead of becoming a
     * whole-postcommit comparison that could never be true. */
    entry_svc_snapshot_take(b, &snap_before);

    if (b->pi == NULL || b->pi_generation == 0u) {
        set_why(why, why_len,
                "this run has no pinned guest-process descriptor, so the kernel cannot name "
                "the current process; nothing committed, no slot");
    } else if (!reg_known(b, 1u) || !reg_known(b, 2u)) {
        set_why(why, why_len,
                "svc #0x2b needs guest-known R1 (process handle) and R2 (ProcessInfoType); "
                "the guest's own R0 out-pointer is not read by the kernel. Nothing committed, "
                "no slot");
    } else if (gr_pi_prepare_type20(b->pi, b->map, b->pi_generation, handle, type, &plan, why,
                                    why_len) != GR_OK) {
        /* gr_pi_prepare_type20 already wrote the exact reason (wrong handle, wrong type,
         * dead/unready/replaced descriptor or a changed address space). */
    } else {
        values[0] = 0u; /* 3DS Result: success here means "this is a real answer" */
        values[1] = plan.low;
        values[2] = plan.high;
        out_mask = PROCESS_INFO_OUT_ALL;
        /* The answer must be EXACTLY the prepared logical snapshot recomputed from the
         * init-time policy seed, and the live descriptor/binding must still hold every
         * fact that snapshot names.  This is the real pre-commit comparison: it reads the
         * model's independent seed (not the plan) and the live map binding, so it is not a
         * comparison of the plan against itself.  On refusal nothing is committed. */
        if (gr_pi_answer_revalidate(b->pi, b->map, b->pi_generation, &plan, why, why_len) !=
            GR_OK) {
            out_mask = 0u;
        }
    }

    /* End of the PURE stage: a real before/after comparison of the execution state,
     * recorded for a commit AND for every refusal. */
    entry_svc_snapshot_take(b, &snap_after);
    cpu_unchanged = entry_svc_snapshot_equal(&snap_before, &snap_after);

    if (out_mask == PROCESS_INFO_OUT_ALL) {
        if (!cpu_unchanged) {
            set_why(why, why_len,
                    "the prepare/contract/revalidate stage changed the CPU execution state; "
                    "refusing instead of committing a stale answer");
            out_mask = 0u;
        } else {
            for (k = 0u; k < PROCESS_INFO_OUT_REGS; ++k) {
                b->r[k] = values[k];
                b->r_known_mask |= (1u << k);
            }
            b->pc = pc_at + 4u; /* the svc consumed exactly one semantic slot */
            *evaluated = 1;
            committed = 1;
            hle = GR_HLE_HANDLED;
            /* Success consumes the reservation BINDING only: the live owner stays, so a
             * following LDREX on this run still matches. */
            entry_startup_reservation_release(b);
            b->pi_last_valid = 1u;
            b->pi_last_handle = handle;
            b->pi_last_type = type;
            b->pi_last_low = plan.low;
            b->pi_last_high = plan.high;
        }
    }

    if (!committed) {
        b->pi_refused += 1u;
        b->pi_last_valid = 0u;
    }
    process_info_record(b, pc_at, inputs, in_known, hle, committed, out_mask, cpu_unchanged);
    return committed ? ENTRY_DISPATCH_STEP : ENTRY_DISPATCH_FAULT;
}

void entry_process_info_witness(const entry_backend *b, gr_entry_witness *out)
{
    out->pi_bound = (b->pi != NULL) ? 1u : 0u;
    out->pi_generation = b->pi_generation;
    out->pi_ready = (b->pi != NULL) ? b->pi->ready : 0u;
    out->pi_program_id_known = (b->pi != NULL) ? b->pi->program_id_known : 0u;
    out->pi_program_id = (b->pi != NULL) ? b->pi->program_id : 0u;
    out->pi_release_known = (b->pi != NULL) ? b->pi->release_known : 0u;
    out->pi_release_raw = (b->pi != NULL) ? b->pi->release_raw : 0u;
    out->pi_release_off = (b->pi != NULL) ? b->pi->release_off : 0u;
    out->pi_kernel_version = (b->pi != NULL) ? b->pi->kernel_version : 0u;
    out->pi_linear_base = (b->pi != NULL) ? b->pi->linear_base : 0u;
    out->pi_offset_low = (b->pi != NULL) ? b->pi->offset_low : 0u;
    out->pi_offset_high = (b->pi != NULL) ? b->pi->offset_high : 0u;
    out->pi_attempts = b->pi_attempts;
    out->pi_refused = b->pi_refused;
    out->pi_last_valid = b->pi_last_valid;
    out->pi_last_handle = b->pi_last_handle;
    out->pi_last_type = b->pi_last_type;
    out->pi_last_low = b->pi_last_low;
    out->pi_last_high = b->pi_last_high;
}
