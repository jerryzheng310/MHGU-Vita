/* 3DS platform-service HLE seam.
 *
 * Requirement from docs/requirements.md: the original `svc` instructions
 * must be taken over in user mode and routed to a 3DS-side HLE implementation.
 * They must never be executed as Vita kernel calls, and a missing 3DS-side
 * implementation must fail closed instead of returning a plausible Result 0.
 *
 * What actually reaches this seam today: ONE user-mode boundary observed by the
 * platform-init backend -- the original SVC #0x21 at 0x0012b114 (the project's
 * own service table tools/mhxx/code_boot.py SERVICES_BY_SVC[0x21] and
 * kernel_3ds.py SVC_CREATE_ADDRESS_ARBITER name it CreateAddressArbiter; SVC
 * 0x21 is NOT SendSyncRequest, which is 0x32).  The legacy ctx-less seams
 * (gr_hle_invoke / gr_hle_invoke_v1) implement nothing and leave the guest state
 * untouched: no arbiter object, no handle, no Result.  The opt-in v2 seam below
 * answers SVC #0x21 with a REAL AddressArbiter, but only as a prepare/commit
 * pair: it reads the run's own table and prepares the creation into caller-owned
 * storage, and the caller that owns the guest CPU commits it only after it has
 * accepted the output contract.
 *
 * This file is NOT evidence that any service was served.  The host model's
 * earlier FS work is a different kind of boundary and must not be described as
 * an SVC: the FS IPC commands (e.g. the fs:USER SetPriority command 0x862) and
 * the CONFIG_MEMORY unit_info read at 0x1FF80014 are an IPC message header and a
 * memory-mapped read respectively -- neither is a CPU `svc`, and neither has
 * ever been answered by this C bridge.  Real SVC handling still has to come
 * here, one service at a time.
 */
/* Relative on purpose: this TU also has to resolve on its own (editor probes compile a
 * single file), and the build passes -I src/runtime anyway. */
#include "../../runtime/backend.h"
#include "kernel_objects.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

static void set_why(char *why, size_t why_len, const char *text)
{
    if (why == NULL || why_len == 0u) {
        return;
    }
    strncpy(why, text, why_len - 1u);
    why[why_len - 1u] = '\0';
}

void gr_svc_request_v1_init(gr_svc_request_v1 *request, uint32_t svc_number)
{
    if (request == NULL) {
        return;
    }
    memset(request, 0, sizeof(*request));
    request->base.svc_number = svc_number;
}

/* The single implementation of the seam.  `describe` is only used for the
 * refusal text; it never changes the answer. */
static gr_hle_result hle_refuse(const gr_svc_request_v1 *request, uint32_t *ret, char *why,
                                size_t why_len)
{
    /* *ret is deliberately NEVER written here.
     *
     * A 3DS Result of 0 is ResultSuccess, so zeroing the caller's register
     * would hand the guest a fabricated "success" for a service that does not
     * exist yet -- exactly what backend.h forbids ("fills *ret only when it
     * genuinely handled the call") and what README.md rules out.  A caller that
     * takes the return value without checking gr_hle_result therefore sees its
     * own untouched register, including the sentinel value, and not success. */
    (void)ret;
    if (request == NULL) {
        set_why(why, why_len, "hle: null svc request");
        return GR_HLE_FAIL_CLOSED;
    }
    if (request->base.svc_number == 0x21u) {
        /* Named, and still refused: implementing CreateAddressArbiter means
         * allocating a real object plus a handle, which is a later batch. */
        set_why(why, why_len,
                "hle: svc 0x21 CreateAddressArbiter has no 3DS implementation (no object, "
                "no handle, guest state unchanged)");
        return GR_HLE_UNIMPLEMENTED;
    }
    set_why(why, why_len, "hle: no 3DS service implementation for this svc number");
    return GR_HLE_UNIMPLEMENTED;
}

gr_hle_result gr_hle_invoke(const gr_svc_request *request, uint32_t *ret, char *why, size_t why_len)
{
    gr_svc_request_v1 v1;

    if (request == NULL) {
        return hle_refuse(NULL, ret, why, why_len);
    }
    /* The historical four-register view: it declares NOTHING extra present, so
     * the extras are never read for a caller that cannot supply them. */
    gr_svc_request_v1_init(&v1, request->svc_number);
    memcpy(v1.base.r, request->r, sizeof(v1.base.r));
    return hle_refuse(&v1, ret, why, why_len);
}

gr_hle_result gr_hle_invoke_v1(const gr_svc_request_v1 *request, uint32_t *ret, char *why,
                               size_t why_len)
{
    return hle_refuse(request, ret, why, why_len);
}

/* ---- v2: the answer-carrying seam ---------------------------------------- */

void gr_svc_request_v2_init(gr_svc_request_v2 *request, uint32_t svc_number,
                            struct gr_hle_context *ctx)
{
    if (request == NULL) {
        return;
    }
    memset(request, 0, sizeof(*request));
    request->base.base.svc_number = svc_number;
    request->ctx = ctx;
}

void gr_svc_response_v1_init(gr_svc_response_v1 *response)
{
    if (response == NULL) {
        return;
    }
    memset(response, 0, sizeof(*response));
}

/* ---- staged v2 answer: prepare, then commit ------------------------------ */

void gr_svc_staged_v2_init(gr_svc_staged_v2 *staged, struct gr_ko_arbiter_plan *plan)
{
    if (staged == NULL) {
        return;
    }
    memset(staged, 0, sizeof(*staged));
    staged->plan = plan;
}

/* Prepares SVC #0x21 in the request's own per-run table WITHOUT allocating it.
 * The table is only read (first free slot + the id the next commit would issue)
 * and the answer is packed into `staged`.  Every refusal below returns before
 * the response is written and leaves the table byte-identical, so a caller that
 * rejects the answer has nothing to undo. */
static gr_hle_result hle_stage_v2(const gr_svc_request_v2 *request, gr_svc_staged_v2 *staged,
                                  char *why, size_t why_len)
{
    gr_status status;
    uint32_t create_pc = 0u;
    int create_pc_known = 0;

    if (request == NULL) {
        set_why(why, why_len, "hle v2: null svc request");
        return GR_HLE_FAIL_CLOSED;
    }
    if (request->base.base.svc_number != 0x21u) {
        /* Same fail-closed answer as v1: no service implementation exists for
         * any other number, and an unknown svc never touches the table. */
        set_why(why, why_len, "hle v2: no 3DS service implementation for this svc number");
        return GR_HLE_UNIMPLEMENTED;
    }
    if (staged == NULL || staged->plan == NULL) {
        set_why(why, why_len, "hle v2: no output contract supplied; refusing to answer");
        return GR_HLE_FAIL_CLOSED;
    }
    if (request->ctx == NULL || request->ctx->magic != GR_HLE_CONTEXT_MAGIC ||
        request->ctx->objects == NULL) {
        /* No context means no run-owned object table to prepare into.  The seam
         * refuses instead of inventing a handle or a global table. */
        set_why(why, why_len,
                "hle v2: svc 0x21 CreateAddressArbiter needs a live per-run HLE context; "
                "none supplied, nothing allocated");
        return GR_HLE_FAIL_CLOSED;
    }
    if ((request->base.have & GR_SVC_HAVE_PC) != 0u) {
        create_pc = request->base.pc;
        create_pc_known = 1;
    }
    status = gr_kernel_objects_prepare_arbiter(request->ctx->objects, create_pc, create_pc_known,
                                              staged->plan);
    if (status != GR_OK) {
        /* set_why() COPIES its text; it is not a printf-style helper.  The
         * status name is therefore formatted into a bounded local buffer and
         * handed over as text: an extra argument would be silently dropped,
         * and making set_why() variadic would turn every existing copied text
         * (including caller-supplied strings) into a format string. */
        char text[192];

        (void)snprintf(text, sizeof(text),
                       "hle v2: AddressArbiter creation refused (%s); no object, no handle, "
                       "guest state unchanged", gr_status_name(status));
        set_why(why, why_len, text);
        return GR_HLE_FAIL_CLOSED;
    }
    /* The answer names the handle the commit will actually issue -- published
     * only after that commit succeeds, never fabricated here. */
    staged->response.value[0] = 0u;
    staged->response.value[1] = staged->plan->handle;
    staged->response.value_mask = GR_SVC_OUT_ALL;
    staged->response.write_mask = GR_SVC_OUT_ALL;
    staged->ctx = request->ctx;
    staged->prepared = 1u;
    staged->committed = 0u;
    set_why(why, why_len, "hle v2: AddressArbiter creation prepared (not yet committed)");
    return GR_HLE_HANDLED;
}

gr_hle_result gr_hle_stage_v2(const gr_svc_request_v2 *request, gr_svc_staged_v2 *staged,
                              char *why, size_t why_len)
{
    return hle_stage_v2(request, staged, why, why_len);
}

void gr_hle_discard_v2(gr_svc_staged_v2 *staged)
{
    if (staged == NULL) {
        return;
    }
    /* Nothing was allocated, so dropping the plan IS the rollback: no close, no
     * free, no table write, nothing to restore. */
    staged->prepared = 0u;
    staged->committed = 0u;
    staged->ctx = NULL;
    if (staged->plan != NULL) {
        gr_ko_arbiter_plan_init(staged->plan);
    }
}

/* The SVC #0x21 output contract, re-checked by the commit itself.  This service
 * has exactly one well-formed answer: the complete CreateAddressArbiter success
 * pair, i.e. both masks exactly GR_SVC_OUT_ALL, the 3DS Result 0 and r1 the
 * non-zero handle the prepared creation will issue.  A one-register answer
 * (R0-only/R1-only), a full value_mask with a partial write_mask, a non-zero
 * Result or a different handle would allocate a real object while publishing
 * half an answer.  Returns the exact cause, or NULL when the answer is complete. */
static const char *answer_contract_violation(const gr_svc_staged_v2 *staged)
{
    if (staged->response.value_mask != GR_SVC_OUT_ALL) {
        return "hle v2: answer value_mask is not GR_SVC_OUT_ALL (the full Result+handle "
               "pair is required); nothing allocated";
    }
    if (staged->response.write_mask != GR_SVC_OUT_ALL) {
        return "hle v2: answer write_mask does not commit both r0 and r1; nothing allocated";
    }
    if (staged->response.value[0] != 0u) {
        return "hle v2: answer value[0] (Result) is not 0; nothing allocated";
    }
    if (staged->response.value[1] != staged->plan->handle ||
        staged->response.value[1] == GR_KO_HANDLE_INVALID) {
        return "hle v2: answer names a different handle than the prepared creation "
               "(value[1] is not the non-zero handle it will issue); nothing allocated";
    }
    return NULL;
}

gr_status gr_hle_commit_v2(gr_svc_staged_v2 *staged, char *why, size_t why_len)
{
    gr_status status;
    uint32_t handle = GR_KO_HANDLE_INVALID;

    if (staged == NULL || staged->prepared == 0u || staged->plan == NULL ||
        staged->ctx == NULL || staged->ctx->magic != GR_HLE_CONTEXT_MAGIC ||
        staged->ctx->objects == NULL) {
        set_why(why, why_len, "hle v2: commit without a prepared answer; nothing allocated");
        return GR_E_INVALID_ARG;
    }
    {
        const char *violation = answer_contract_violation(staged);

        if (violation != NULL) {
            /* Checked BEFORE the first table write: this answer would create a
             * real object while publishing something other than the complete
             * Result-0 + non-zero-handle pair, so the plan is dropped instead.
             * A caller that skipped its own contract check therefore still
             * cannot leave an object behind. */
            gr_hle_discard_v2(staged);
            set_why(why, why_len, violation);
            return GR_E_INVALID_ARG;
        }
    }
    /* Owner-bound and atomic: the plan carries the table it was prepared on and
     * the commit revalidates slot + id before the first write. */
    status = gr_kernel_objects_commit_arbiter(staged->ctx->objects, staged->plan, &handle);
    if (status != GR_OK) {
        /* Same reason as in hle_stage_v2(): bounded local snprintf, then the
         * plain-text set_why() copy.  The rollback and the returned status are
         * unchanged. */
        char text[192];

        gr_hle_discard_v2(staged);
        (void)snprintf(text, sizeof(text),
                       "hle v2: prepared AddressArbiter could not be committed (%s); "
                       "nothing allocated", gr_status_name(status));
        set_why(why, why_len, text);
        return status;
    }
    staged->prepared = 0u;
    staged->committed = 1u;
    set_why(why, why_len, "hle v2: AddressArbiter handle allocated");
    return GR_OK;
}

gr_hle_result gr_hle_invoke_v2(const gr_svc_request_v2 *request, gr_svc_response_v1 *response,
                               char *why, size_t why_len)
{
    gr_ko_arbiter_plan plan;
    gr_svc_staged_v2 staged;
    gr_hle_result hle;

    gr_svc_staged_v2_init(&staged, &plan);
    /* A NULL response is the historical "no output contract" refusal; it must
     * not touch the caller's buffer either. */
    hle = hle_stage_v2(request, (response != NULL) ? &staged : NULL, why, why_len);
    if (hle != GR_HLE_HANDLED) {
        return hle;
    }
    if (gr_hle_commit_v2(&staged, why, why_len) != GR_OK) {
        return GR_HLE_FAIL_CLOSED;
    }
    /* One-shot callers get the same well-formed answer as before; it is written
     * only after the creation it names has really been committed. */
    *response = staged.response;
    return GR_HLE_HANDLED;
}
