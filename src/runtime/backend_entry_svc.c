/* Explicit kernel-SVC profile: the real user-mode CreateAddressArbiter answer.
 *
 * This TU holds the opt-in SVC #0x21 implementation and the initialisers for the
 * separate kernel-profile backend identity.  The legacy platform-prefix path
 * (gr_hle_invoke_v1 + local canary + unconditional refusal) stays in
 * backend_entry.c untouched; only a caller that explicitly selects
 * gr_backend_entry_kernel_init()/gr_backend_entry_kernel_ops reaches the code
 * below.
 *
 * ONE CREATION = ONE TRANSACTION (prepare -> validate -> commit)
 *   The backend builds a gr_svc_request_v2 carrying THIS run's HLE context and
 *   calls gr_hle_stage_v2(), which PREPARES the creation: it reads that run's own
 *   table (first free slot + the id the commit would issue) and fills an answer,
 *   but allocates nothing, moves no register and does not touch PC.  The output
 *   contract is then checked HERE, and for SVC #0x21 only: the answer must be
 *   the COMPLETE CreateAddressArbiter success pair -- value_mask AND write_mask
 *   both exactly GR_SVC_OUT_ALL, value[0] (the 3DS Result) 0, and value[1] the
 *   non-zero handle the prepared creation will issue.  Only such an answer is
 *   committed: registry creation first, then exactly write_mask's registers as
 *   guest-known, then PC += 4 (the svc is one semantic slot), and the dispatcher
 *   stops honestly at 0x0012b118, where no block exists.
 *
 * WHAT A REFUSAL DOES
 *   Nothing at all: the staged plan is discarded, so no object, no handle id and
 *   no counter ever moved -- a refusal is never "undone" by closing an object,
 *   because nothing was allocated.  PC, every register and its knownness, NZCV,
 *   SP, guest memory (bytes, knownness, write epochs) and the whole object table
 *   stay identical, and the executed count stays 0.  The witness's registry
 *   counters are read from the table itself, never synthesised.
 *
 * WHAT THE WITNESS RECORDS
 *   cpu_unchanged is the seam-bracket comparison, exactly as for v1: a successful
 *   v2 answer is CPU-neutral AT THE SEAM and commits afterwards, so it stays 1.
 *   `committed` is the explicit receipt that the registry creation and the
 *   register writes both really happened.  ret_before/ret_after/
 *   ret_buffer_changed belong to the v1 seam's local uint32 buffer; this seam has
 *   no such buffer, so ret_buffer_present is 0 and those values are N/A (the JSON
 *   report prints them as null instead of a constant canary).
 *
 * NOT IMPLEMENTED HERE (and not claimed): arbitration (svc #0x22), waiting,
 * signalling, the guest CloseHandle SVC, or anything at 0x0012b118 onwards.
 */
#include "backend_entry_internal.h"

#include <string.h>

/* The snapshot type and this sampler live in backend_entry_internal.h so the
 * generated fixture can reproduce the production sequence (snapshot -> real
 * gr_hle_stage_v2() -> snapshot) and then drive the SAME decision. */
void entry_svc_snapshot_take(const entry_backend *b, entry_svc_cpu_snapshot *s)
{
    s->pc = b->pc;
    memcpy(s->r, b->r, sizeof(s->r));
    s->r_known_mask = b->r_known_mask;
    s->cpsr_nzcv = b->cpsr_nzcv;
    s->cpsr_known = b->cpsr_known;
    /* The guest FPSCR is execution state too: without it a seam that moved FPSCR
     * (or a VMSR that leaked into the bracket) would compare as "unchanged". */
    s->fpscr_raw = b->fpscr_raw;
    s->fpscr_known = b->fpscr_known;
    s->thumb = b->thumb;
    s->state_known = b->state_known;
    s->steps = b->steps;
    s->writes = b->writes;
    s->bss_words_known = b->bss_words_known;
    s->stack_words_known = b->stack_words_known;
}

int entry_svc_snapshot_equal(const entry_svc_cpu_snapshot *a, const entry_svc_cpu_snapshot *b)
{
    if (a->pc != b->pc) return 0;
    if (memcmp(a->r, b->r, sizeof(a->r)) != 0) return 0;
    if (a->r_known_mask != b->r_known_mask) return 0;
    if (a->cpsr_nzcv != b->cpsr_nzcv) return 0;
    if (a->cpsr_known != b->cpsr_known) return 0;
    if (a->fpscr_raw != b->fpscr_raw) return 0;
    if (a->fpscr_known != b->fpscr_known) return 0;
    if (a->thumb != b->thumb) return 0;
    if (a->state_known != b->state_known) return 0;
    if (a->steps != b->steps) return 0;
    if (a->writes != b->writes) return 0;
    if (a->bss_words_known != b->bss_words_known) return 0;
    if (a->stack_words_known != b->stack_words_known) return 0;
    return 1;
}

/* Bounded SVC witness ring.  Returns a ZEROED record slot and counts it: the next
 * free slot while fewer than GR_ENTRY_SVC_WITNESS records exist, otherwise the ring
 * drops its OLDEST entry and reuses the last slot.  svc_attempts stays the exact,
 * uncapped total, so the bounded diagnostics can never block a further crossing (the
 * ninth and later SVCs are still recorded -- the ring simply keeps the newest eight)
 * and the array is never grown.  Every record in the ring is a real observation of
 * its own crossing; only the oldest are forgotten. */
gr_entry_svc_record *entry_svc_record_begin(entry_backend *b)
{
    gr_entry_svc_record *rec;

    if (b->svc_record_count < GR_ENTRY_SVC_WITNESS) {
        rec = &b->svc_records[b->svc_record_count];
        b->svc_record_count += 1u;
    } else {
        memmove(&b->svc_records[0], &b->svc_records[1],
                sizeof(b->svc_records[0]) * (GR_ENTRY_SVC_WITNESS - 1u));
        rec = &b->svc_records[GR_ENTRY_SVC_WITNESS - 1u];
    }
    memset(rec, 0, sizeof(*rec));
    return rec;
}

/* Fills the bounded witness record from real observations only.  `committed` is
 * 1 only when THIS answer's registry creation and register writes both
 * succeeded; cpu_unchanged stays the seam-bracket comparison.  The legacy uint32
 * return buffer belongs to the ctx-less v1 seam, so this seam reports it as NOT
 * PRESENT rather than recycling a constant canary. */
static void record_kernel_svc(entry_backend *b, const entry_svc_cpu_snapshot *before,
                              const entry_svc_cpu_snapshot *after, gr_hle_result hle,
                              uint32_t out_value_mask, uint32_t out_write_mask, uint32_t handle,
                              int committed)
{
    gr_entry_svc_record *rec = entry_svc_record_begin(b);
    uint32_t k;

    rec->svc_number = GR_ENTRY_PLATFORM_SVC_NUMBER;
    rec->pc = before->pc;
    for (k = 0u; k < 4u; ++k) {
        rec->r[k] = before->r[k];
    }
    rec->r_known_mask = before->r_known_mask & 0xFu;
    rec->hle_result = (uint32_t)hle;
    /* No legacy uint32 return buffer exists on this seam: the three ret_* fields
     * stay zero and ret_buffer_present says so, so nobody can read a constant
     * canary comparison as a receipt for the v2 answer. */
    rec->ret_before = 0u;
    rec->ret_after = 0u;
    rec->ret_buffer_changed = 0u;
    rec->ret_buffer_present = 0u;
    rec->cpu_unchanged = entry_svc_snapshot_equal(before, after) ? 1u : 0u;
    rec->committed = (committed != 0) ? 1u : 0u;
    rec->out_value_mask = out_value_mask;
    rec->out_write_mask = out_write_mask;
    for (k = 0u; k < 4u; ++k) {
        rec->r_after[k] = b->r[k];
    }
    rec->r_known_mask_after = b->r_known_mask & 0xFu;
    rec->handle = handle;
    /* This service really publishes a handle, so the record says so.  A record whose
     * `handle` is 0 because NO handle exists (SVC #0x02) leaves this 0 and its handle
     * field must be read as not applicable, never as a fabricated zero handle. */
    rec->handle_present = (handle != GR_KO_HANDLE_INVALID) ? 1u : 0u;
    if (b->hle.objects != NULL) {
        rec->kernel_live = gr_kernel_objects_live_count(b->hle.objects);
        rec->kernel_created = gr_kernel_objects_created_count(b->hle.objects);
        rec->kernel_closed = gr_kernel_objects_closed_count(b->hle.objects);
    }
    /* svc_record_count is advanced by entry_svc_record_begin() only: no second increment here. */
}

/* The SVC #0x21 output contract, checked BEFORE anything is committed.  This
 * service has exactly one well-formed answer: the complete
 * CreateAddressArbiter success pair, i.e. both masks exactly GR_SVC_OUT_ALL, the
 * 3DS Result 0, and r1 the non-zero handle the prepared creation will issue.
 * A one-register answer (R0-only or R1-only), a full value_mask with a partial
 * write_mask, a non-zero Result or a different handle would create a real
 * object while handing the guest half an answer, so it is refused here -- while
 * the creation is still only a plan -- instead of after the commit.
 * `*violation` names the exact cause on failure. */
static int output_contract_ok(const gr_svc_staged_v2 *staged, const char **violation)
{
    *violation = NULL;
    if (staged->plan == NULL) {
        *violation = "v2 seam returned HANDLED with an inconsistent output contract: "
                     "no prepared creation to check the answer against; "
                     "nothing committed, no object allocated";
        return 0;
    }
    if (staged->response.value_mask != GR_SVC_OUT_ALL) {
        *violation = "v2 seam returned HANDLED with an inconsistent output contract: "
                     "value_mask is not GR_SVC_OUT_ALL (the full Result+handle pair is "
                     "required); nothing committed, no object allocated";
        return 0;
    }
    if (staged->response.write_mask != GR_SVC_OUT_ALL) {
        *violation = "v2 seam returned HANDLED with an inconsistent output contract: "
                     "write_mask does not commit both r0 and r1; "
                     "nothing committed, no object allocated";
        return 0;
    }
    if (staged->response.value[0] != 0u) {
        *violation = "v2 seam returned HANDLED with an inconsistent output contract: "
                     "value[0] (Result) is not 0; nothing committed, no object allocated";
        return 0;
    }
    if (staged->response.value[1] != staged->plan->handle ||
        staged->response.value[1] == GR_KO_HANDLE_INVALID) {
        *violation = "v2 seam returned HANDLED with an inconsistent output contract: "
                     "value[1] is not the non-zero handle the prepared creation would "
                     "issue; nothing committed, no object allocated";
        return 0;
    }
    return 1;
}

/* THE DECISION.  One staged answer is either committed in full -- registry
 * creation first, then the registers it named and the 4-byte PC slot -- or
 * refused with nothing changed at all: the staged plan is discarded before
 * returning, so a refused answer can never leave an allocated object, a consumed
 * handle id or a live handle behind. */
entry_dispatch entry_svc_kernel_apply(entry_backend *b, gr_svc_staged_v2 *staged,
                                      gr_hle_result hle,
                                      const entry_svc_cpu_snapshot *before,
                                      const entry_svc_cpu_snapshot *after, int *evaluated,
                                      char *why, size_t why_len)
{
    uint32_t handle = GR_KO_HANDLE_INVALID;
    uint32_t out_value_mask = 0u;
    uint32_t out_write_mask = 0u;
    const char *violation = NULL;
    uint32_t k;
    int committed = 0;

    *evaluated = 0;
    b->svc_attempts += 1u;
    if (hle == GR_HLE_HANDLED) {
        if (staged == NULL || staged->prepared == 0u) {
            set_why(why, why_len,
                    "v2 seam returned HANDLED without a prepared answer; nothing committed");
        } else if (!output_contract_ok(staged, &violation)) {
            /* Judged BEFORE the table is touched: the plan is still only a
             * plan, so this refusal has nothing to roll back. */
            set_why(why, why_len, violation);
        } else if (gr_hle_commit_v2(staged, why, why_len) != GR_OK) {
            /* gr_hle_commit_v2 already recorded why and left the table intact. */
        } else {
            for (k = 0u; k < 2u; ++k) {
                if ((staged->response.write_mask & (1u << k)) != 0u) {
                    b->r[k] = staged->response.value[k];
                    b->r_known_mask |= (1u << k);
                }
            }
            if ((staged->response.write_mask & GR_SVC_OUT_R1) != 0u) {
                handle = staged->response.value[1];
            }
            out_value_mask = staged->response.value_mask;
            out_write_mask = staged->response.write_mask;
            b->kernel_last_handle = handle;
            b->pc += 4u; /* the svc consumed exactly one semantic slot */
            *evaluated = 1;
            committed = 1;
        }
        if (!committed) {
            /* Nothing to close: the plan was never applied. */
            gr_hle_discard_v2(staged);
        }
    }
    record_kernel_svc(b, before, after, hle, out_value_mask, out_write_mask, handle, committed);
    /* Cached terminal stop: a repeated step must not re-dispatch the SVC, so it
     * can never allocate a second object. */
    b->svc_terminal = 1u;
    return committed ? ENTRY_DISPATCH_STEP : ENTRY_DISPATCH_SVC_REFUSED;
}

entry_dispatch entry_svc_kernel(entry_backend *b, int *evaluated, char *why, size_t why_len)
{
    gr_svc_request_v2 req;
    gr_ko_arbiter_plan plan;
    gr_svc_staged_v2 staged;
    gr_hle_result hle;
    entry_svc_cpu_snapshot snap_before;
    entry_svc_cpu_snapshot snap_after;
    uint32_t k;

    *evaluated = 0; /* a refusal is not a semantic step; a handled svc is one */

    if (!verify_word(b, b->pc, 0xef000021u, why, why_len)) {
        return ENTRY_DISPATCH_FAULT;
    }
    if (b->hle.magic != GR_HLE_CONTEXT_MAGIC || b->hle.objects == NULL) {
        /* The profile owns a context for its whole lifetime; a missing one is a
         * fail-closed fault, never a silent "no objects, pretend success". */
        set_why(why, why_len, "kernel SVC profile has no live per-run HLE context");
        return ENTRY_DISPATCH_FAULT;
    }

    gr_svc_request_v2_init(&req, GR_ENTRY_PLATFORM_SVC_NUMBER, &b->hle);
    for (k = 0u; k < 4u; ++k) {
        req.base.base.r[k] = b->r[k]; /* raw bits, not assumed zero */
    }
    req.base.pc = b->pc;
    req.base.r_known_mask = b->r_known_mask & 0xFu;
    req.base.have = GR_SVC_HAVE_PC | GR_SVC_HAVE_RMASK;
    gr_svc_staged_v2_init(&staged, &plan);

    /* The seam PREPARES only: no register, no table byte and no PC changes
     * between these two snapshots.  The commit happens below, after the output
     * contract has been accepted. */
    entry_svc_snapshot_take(b, &snap_before);
    hle = gr_hle_stage_v2(&req, &staged, why, why_len);
    entry_svc_snapshot_take(b, &snap_after);
    return entry_svc_kernel_apply(b, &staged, hle, &snap_before, &snap_after, evaluated, why,
                                  why_len);
}

/* Explicit opt-in initialisers.  They share the pinned prefix/stack validation
 * with the platform backend but request the per-run kernel object table; the
 * plain platform initialisers keep passing kernel == 0. */
gr_status gr_backend_entry_kernel_init(void **self, const gr_map *map, const gr_log *log,
                                       char *why, size_t why_len)
{
    return entry_init_common(self, map, log, NULL, ENTRY_MODE_PLATFORM_SVC_PREFIX, 1, why,
                             why_len);
}

gr_status gr_backend_entry_kernel_init_with_launch(void **self, const gr_map *map,
                                                   const gr_log *log,
                                                   const gr_entry_launch *launch, char *why,
                                                   size_t why_len)
{
    return entry_init_common(self, map, log, launch, ENTRY_MODE_PLATFORM_SVC_PREFIX, 1, why,
                             why_len);
}
