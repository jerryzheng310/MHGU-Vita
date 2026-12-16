/* SVC #0x32 SendSyncRequest32, answered through the REAL registered handler.
 *
 * WHAT THIS SERVICE ACTUALLY DOES
 *   The original caller at 0x0012AC9C writes its command packet into its OWN
 *   thread-local buffer (`str r0,[r4,#128]!` then `str r0,[r4,#4]`), puts the
 *   ClientSession handle it was given into R0, executes `svc #0x32`, and then
 *   reads the reply back with its own conditional load
 *   (`ldrge r0,[r4,#4]` at 0x0012ACC8).  This service answers that contract and
 *   nothing more: it validates the handle, reads the TWO words the client really
 *   wrote, runs the registered endpoint's handler to build the server-side
 *   packet, binds the caller's owned virtual PID into the session's server record,
 *   and commits the two-word reply back into the same buffer through the map's
 *   atomic kernel-reply transaction.
 *
 * THE PLACEHOLDER AT +8 IS NOT DATA THIS SERVICE READS
 *   The request's LOGICAL extent is 12 bytes, so +8 belongs to the client's
 *   buffer, but this service never touches it: it may legitimately hold the
 *   owner's uninitialized poison (0xC7) or a hostile sentinel, and a test may put
 *   either there.  Reading, requiring, writing or marking it known would claim
 *   something the service does not know.
 *
 * WHY THE REPLY IS A KERNEL REPLY
 *   The two reply words are host-side provenance, so they go through
 *   gr_map_kernel_reply_prepare/revalidate/commit on the SESSION's own ledger:
 *   exactly eight bytes and eight kernel-known bits, exactly two word epochs, the
 *   guest's fine mask and coarse summary untouched, and the other 504 bytes of
 *   the slot untouched.  The ledger — not the map and not this file — accounts for
 *   words, bytes and commits, and its receipt is invalidated by any later guest
 *   overwrite.
 *
 * ORDER: pure prepare -> complete output contract -> real CPU/FPSCR bracket ->
 * full model / handler / bank / process / TLS / plan revalidation -> one
 * failure-free commit (memory, then the server PID bind, then R0 + PC).  Every
 * refusal happens before the first byte moves, so there is no late partial reply
 * and nothing to roll back.
 *
 * NOT CLAIMED
 *   The service's Result is what the ORIGINAL `ldrge` loads from TLS+4 of the
 *   reply, not this function's R0.  R0 is the transport Result only: the mask is
 *   exactly R0, and no other register, NZCV or FPSCR bit moves.  No async reply
 *   buffer, no notification, no command other than the registered command 1.
 */
#include "backend_entry_startup_internal.h"
#include "kernel_objects.h"
#include "srv_endpoint.h"

#include <string.h>

/* The SHAPE of the answer SendSyncRequest32 builds: the transport Result in R0 alone, plus
 * the 4-byte instruction slot and the two-word reply it commits elsewhere.  These are the
 * PROPOSAL's own declared shape; the real protection is the staged proposal/plan
 * comparison below, judged before a reply byte moves.  There is deliberately no
 * "macro == constant" test standing in for it. */
#define SRV_IPC_OUT_MASK 0x1u
#define SRV_IPC_PC_STEP 4u

/* Re-establishes every fact this service depends on, on EVERY call.  Written for
 * the IPC contract specifically: the CLIENT SESSION IS LOOKED UP FROM THE BANK BY
 * THE HANDLE THE GUEST ACTUALLY PASSED IN R0, never from a cached "last handle",
 * and its own record must still name this endpoint, this owned PID and this
 * caller generation. */
static int srv_ipc_current(const entry_backend *b, gr_srv_context **ctx_out,
                           const gr_region **tls_out, char *why, size_t why_len)
{
    gr_srv_context *ctx;
    uint32_t seed = 0u;

    if (ctx_out != NULL) {
        *ctx_out = NULL;
    }
    if (tls_out != NULL) {
        *tls_out = NULL;
    }
    if (b == NULL || b->srv_profile == 0u || b->srv == NULL || b->hle.objects == NULL) {
        set_why(why, why_len, "this run selected no compat service context");
        return 0;
    }
    if (b->pi == NULL || b->pi_generation == 0u) {
        set_why(why, why_len,
                "the compat service has no guest-process descriptor to belong to");
        return 0;
    }
    if (gr_pi_services_current(b->pi, b->map, &seed, why, why_len) == 0) {
        return 0;
    }
    ctx = b->pi->services;
    if (ctx->magic != GR_SRV_CONTEXT_MAGIC || ctx->ready == 0u || ctx->map != b->map ||
        (const struct gr_pi_model *)ctx->owner != b->pi ||
        ctx->owner_generation != b->pi_generation || ctx->init_seed != seed) {
        set_why(why, why_len, "the service context no longer matches this run's pinned process");
        return 0;
    }
    if (ctx->backend_pinned == 0u || ctx->backend_pin != b->excl_owner || b->excl_owner == 0u) {
        set_why(why, why_len, "this backend does not own the service context pin");
        return 0;
    }
    if (ctx->ledger == NULL || !gr_map_kernel_reply_ledger_live(ctx->ledger) ||
        ctx->ledger->map != b->map ||
        (const struct gr_pi_model *)ctx->ledger->owner != b->pi ||
        ctx->ledger->owner_generation != b->pi_generation) {
        set_why(why, why_len, "the kernel-reply ledger is not this session's own live ledger");
        return 0;
    }
    if (gr_srv_find_endpoint(ctx, b->srv_endpoint_id) == NULL ||
        gr_srv_find_endpoint(ctx, b->srv_endpoint_id)->ops != &gr_srv_sm_endpoint_ops) {
        set_why(why, why_len, "the registered srv endpoint or its handler is no longer live");
        return 0;
    }
    {
        const gr_region *tls = entry_tls_unique_region(b->map);

        if (tls == NULL || tls->va != ctx->endpoint_region_va ||
            tls->len != ctx->endpoint_region_len) {
            set_why(why, why_len, "the command packet's TLS region is no longer the pinned one");
            return 0;
        }
        if (tls->kernel_known == NULL || tls->kernel_known != ctx->kernel_mask) {
            set_why(why, why_len, "the TLS kernel-known mask is not the mask this session "
                                  "published");
            return 0;
        }
        if (b->tls_pin_valid != 0u && entry_tls_pin_verify(b, tls, why, why_len) == 0) {
            return 0;
        }
        if ((uint64_t)GR_SRV_TLS_REQUEST_OFF + (uint64_t)GR_SRV_REQUEST_BYTES >
            (uint64_t)tls->len) {
            set_why(why, why_len, "the 12-byte command extent leaves the mapped TLS region");
            return 0;
        }
        if (tls_out != NULL) {
            *tls_out = tls;
        }
    }
    if (ctx_out != NULL) {
        *ctx_out = ctx;
    }
    return 1;
}

void entry_srv_ipc_witness(const entry_backend *b, gr_entry_witness *out)
{
    out->srv_ipc_attempts = b->srv_ipc_attempts;
    out->srv_ipc_ok = b->srv_ipc_ok;
    out->srv_ipc_refused = b->srv_ipc_refused;
    out->srv_ipc_last_valid = b->srv_ipc_last_valid;
    out->srv_call_count = b->srv_call_count;
    out->srv_packet[0] = b->srv_packet[0];
    out->srv_packet[1] = b->srv_packet[1];
    out->srv_packet[2] = b->srv_packet[2];
    out->srv_reply_va = b->srv_reply_va;
    out->srv_reply_word[0] = b->srv_reply_word[0];
    out->srv_reply_word[1] = b->srv_reply_word[1];
    out->srv_reply_committed = b->srv_reply_committed;
    if (b->srv != NULL && b->srv->ledger != NULL) {
        out->srv_kernel_words = gr_map_kernel_reply_words(b->srv->ledger);
        out->srv_kernel_bytes = gr_map_kernel_reply_bytes(b->srv->ledger);
        out->srv_kernel_commits = gr_map_kernel_reply_count(b->srv->ledger);
    }
}

/* `svc #0x32`. */
entry_dispatch entry_srv_ipc_svc(entry_backend *b, uint32_t word, int *evaluated, char *why,
                                 size_t why_len)
{
    gr_srv_context *ctx = NULL;
    const gr_region *tls = NULL;
    const gr_ko_object *session = NULL;
    gr_map_kernel_reply_intent intent;
    gr_map_kernel_reply_plan reply;
    uint32_t packet[3];
    uint32_t header = 0u;
    uint32_t descriptor = 0u;
    uint32_t pid = GR_SRV_PID_NONE;
    uint32_t command = 0u;
    uint32_t count = 0u;
    uint32_t request_va;
    gr_status status;
    entry_svc_cpu_snapshot before;
    entry_svc_cpu_snapshot after;
    entry_srv_output_proposal proposal;
    entry_srv_output_plan model;
    uint32_t known_after = 0u;
    uint32_t input_handle = 0u;

    (void)word; /* the imm24 already identified the service at the dispatch site */
    if (evaluated == NULL) {
        return ENTRY_DISPATCH_FAULT;
    }
    *evaluated = 0;
    memset(packet, 0, sizeof(packet));
    /* The CPU/FPSCR bracket OPENS here, BEFORE the first pure call of this service
     * (srv_ipc_current below) instead of after the prepare/proposal accept: `b` and the
     * required output pointer are already proven valid, `before` is sampled exactly once
     * and no later pure read can slip in ahead of it.  Every model/context read, the
     * registered handler, the reply prepare, the proposal accept and the precommit
     * revalidation must leave the guest CPU, FPSCR, step/write counters and the knownness
     * summaries untouched; the commit group below stays OUTSIDE the bracket, so a legal
     * commit keeps cpu_unchanged at its established meaning.  A refusal that returns
     * before the closing capture (the saturated counter just below included) exports no
     * pure-stage outcome -- the dispatcher clears it for every crossing. */
    entry_svc_snapshot_take(b, &before);
    b->srv_ipc_attempts += 1u;
    /* ROOM FOR THE SUCCESS COUNTER, proved before anything is prepared, written or
     * committed: a saturated counter cannot represent one more genuine commit, and
     * wrapping it would silently under-report real successes with no way to repair the
     * number afterwards.  A saturated (or malformed) fixture gets an ordinary refusal
     * that moves nothing, never a late failure after the first state write. */
    if (b->srv_ipc_ok == UINT32_MAX) {
        set_why(why, why_len,
                "the SendSyncRequest32 success counter is saturated; refusing instead of "
                "committing an unrepresentable success");
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    if (!srv_ipc_current(b, &ctx, &tls, why, why_len)) {
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* The answer's shape is NOT checked against itself here.  The staged output proposal
     * built from the REAL prepared reply below is judged against an independent model plan
     * by entry_srv_output_proposal_accept() before the bank binds a PID, before a reply
     * byte moves and before a register or the PC is written. */
    /* R0 is the ONLY input register this service reads. */
    if (!reg_known(b, 0u)) {
        set_why(why, why_len, "SendSyncRequest32's session handle R0 is unknown");
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* The ACTUAL ClientSession handle the guest passed in R0, captured ONCE into a local
     * before any commit: the transport commit below overwrites R0 with the transport
     * Result, so a log or a record that re-read b->r[0] afterwards would name 0 instead of
     * the session it really served.  No magic constant and no cached "last handle". */
    input_handle = b->r[0];
    /* The ACTUAL owned ClientSession: a wrong kind (this run's AddressArbiter is
     * kind 1), a closed or stale handle, zero, a foreign record and an unknown
     * value all refuse here, and none of them is answered with a default Result. */
    status = gr_kernel_objects_lookup(b->hle.objects, input_handle, GR_KO_KIND_CLIENT_SESSION,
                                      &session);
    if (status != GR_OK || session == NULL) {
        set_why(why, why_len, "R0 0x%08lx is not a live ClientSession of this run",
                (unsigned long)input_handle);
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    if (!gr_srv_pid_of(ctx, b->pi_generation, &pid)) {
        set_why(why, why_len, "this process's owned PID is unavailable");
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    if (session->endpoint_id != b->srv_endpoint_id || session->owner_pid != pid ||
        session->owner_generation != b->pi_generation ||
        session->service_context != (const void *)ctx) {
        set_why(why, why_len,
                "the ClientSession named by R0 belongs to another endpoint, process or "
                "lifetime");
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* The TWO client words, read through the map's own knownness rule.  The
     * placeholder at +8 is deliberately NOT read, NOT required and NOT written. */
    request_va = tls->va + GR_SRV_TLS_REQUEST_OFF;
    if (gr_map_read_u32(b->map, request_va + GR_SRV_REQUEST_HEADER_OFF, &header) != GR_OK ||
        gr_map_read_u32(b->map, request_va + GR_SRV_REQUEST_DESCRIPTOR_OFF, &descriptor) !=
            GR_OK) {
        set_why(why, why_len, "the command packet at 0x%08lx is not readable",
                (unsigned long)request_va);
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    if (header != GR_SRV_PACKET_HEADER || descriptor != GR_SRV_PACKET_DESCRIPTOR) {
        set_why(why, why_len,
                "malformed command packet at 0x%08lx: header 0x%08lx descriptor 0x%08lx (want "
                "0x%08lx / 0x%08lx)",
                (unsigned long)request_va, (unsigned long)header, (unsigned long)descriptor,
                (unsigned long)GR_SRV_PACKET_HEADER, (unsigned long)GR_SRV_PACKET_DESCRIPTOR);
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* The registered handler builds the SERVER-side packet.  It is pure: it writes
     * only the caller's packet buffer, so the bracket below must show equality. */
    status = gr_srv_handle_cmd1(ctx, gr_srv_find_endpoint(ctx, b->srv_endpoint_id), header,
                                descriptor, pid, packet, &command);
    if (status != GR_OK || command != GR_SRV_CMD_REGISTER_CLIENT || packet[2] != pid) {
        set_why(why, why_len, "the srv handler refused command 1: %s", gr_status_name(status));
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* The witness packet is NOT published here: `packet` is still only the staged
     * candidate this pure handler built.  It is published inside the success-only commit
     * group below, next to b->srv_call_count, so no refusal can expose a packet that no
     * endpoint ever handled. */
    /* The reply is EXACTLY [0x00010040, 0], two words, at the packet's own address.
     * An invalid protocol never reaches here, and there is no default Result. */
    memset(&intent, 0, sizeof(intent));
    intent.va = request_va;
    intent.value[0] = GR_SRV_REPLY_HEADER;
    intent.value[1] = GR_SRV_REPLY_RESULT;
    status = gr_map_kernel_reply_prepare(b->map, ctx->ledger, &intent, &reply);
    if (status != GR_OK) {
        set_why(why, why_len, "the 8-byte kernel reply at 0x%08lx could not be prepared: %s",
                (unsigned long)request_va, gr_status_name(status));
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* THE STAGED OUTPUT PROPOSAL, built from this REAL prepared reply: the transport R0
     * lane, the reply pair the map's own prepare accepted and that reply's real extent.
     * The plan it is judged against is INDEPENDENT of the proposal: the 3DS answer shape
     * of this service (Result in the reply word, only the transport Result in R0), the
     * packet policy's own two reply words, the required reply size and the packet address.
     * Rejecting here binds no PID, moves no guest byte, writes no register and moves no PC. */
    memset(&proposal, 0, sizeof(proposal));
    proposal.value[0] = 0u; /* the transport Result */
    proposal.value[1] = 0u; /* this service publishes no handle */
    proposal.value_mask = SRV_IPC_OUT_MASK;
    proposal.write_mask = SRV_IPC_OUT_MASK;
    proposal.pc_step = SRV_IPC_PC_STEP;
    proposal.guest_bytes = (uint32_t)sizeof(reply.value); /* the reply's real extent */
    proposal.reply_pair[0] = reply.value[0];
    proposal.reply_pair[1] = reply.value[1];
    proposal.has_reply = 1u;
    proposal.handle_required = 0u;
    memset(&model, 0, sizeof(model));
    model.value[0] = 0u;
    model.value[1] = 0u;
    model.value_mask = GR_SVC_OUT_R0;
    model.write_mask = GR_SVC_OUT_R0;
    model.pc_step = 4u;
    model.guest_bytes = GR_MAP_KERNEL_REPLY_BYTES;
    model.reply_pair[0] = GR_SRV_REPLY_HEADER;
    model.reply_pair[1] = GR_SRV_REPLY_RESULT;
    model.reply_va = request_va;
    model.has_reply = 1u;
    if (reply.prepared == 0u || reply.va != request_va) {
        set_why(why, why_len,
                "the prepared kernel reply names no packet address of this run; nothing "
                "written, no register committed");
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    if (!entry_srv_output_proposal_accept(&proposal, &model, b->r_known_mask, &known_after, why,
                                          why_len)) {
        /* The validator named the exact inconsistency; no byte and no register moved. */
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* The CLOSING half of the CPU/FPSCR bracket: `before` was sampled at the top of this
     * service before the first pure call, so the bracket really covers the model and
     * context read, the pure handler, the reply prepare, the proposal accept and this
     * precommit revalidation -- not the revalidation alone. */
    /* Full precommit revalidation: model, process, context, endpoint, handler,
     * realm PID, TLS region and kernel-mask pointer, ledger authority AND the
     * independent intent + plan (the plan never certifies itself). */
    if (!srv_ipc_current(b, &ctx, &tls, why, why_len) ||
        gr_map_kernel_reply_revalidate(b->map, ctx->ledger, &intent, &reply) != GR_OK ||
        gr_kernel_objects_lookup(b->hle.objects, input_handle, GR_KO_KIND_CLIENT_SESSION,
                                 &session) != GR_OK ||
        session == NULL || session->endpoint_id != b->srv_endpoint_id ||
        session->owner_pid != pid || session->owner_generation != b->pi_generation ||
        !gr_srv_pid_matches(ctx, b->pi_generation, pid)) {
        if (why != NULL && why_len > 0u && why[0] == '\0') {
            set_why(why, why_len, "the reply transaction's state moved before the commit");
        }
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    entry_svc_snapshot_take(b, &after);
    /* Export the REAL pure-stage outcome for this crossing's witness record: the bracket
     * runs from before the FIRST pure call up to this revalidation (the reply commit
     * happens after it), so a legal commit keeps cpu_unchanged at its established meaning.
     * Set from the real before/after CPU + FPSCR comparison, never hard-coded, and cleared
     * by the dispatcher for every crossing. */
    b->srv_pure_valid = 1u;
    b->srv_pure_ok = (entry_svc_snapshot_equal(&before, &after) != 0) ? 1u : 0u;
    if (b->srv_pure_ok == 0u) {
        set_why(why, why_len, "the prepare/revalidation path moved guest CPU or FPSCR state");
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* The failure-free commit, in one ordered group: memory first (the map writes
     * all eight bytes, sets exactly eight kernel-known bits and advances exactly
     * two epochs), then the server-side PID bind on the session record, then the
     * transport register and the PC slot. */
    status = gr_map_kernel_reply_commit(b->map, ctx->ledger, &intent, &reply);
    if (status != GR_OK) {
        set_why(why, why_len, "the kernel reply commit failed: %s", gr_status_name(status));
        b->srv_ipc_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* Infallible by construction: the record was looked up, kind-checked and
     * identity-checked immediately above, and a kernel reply commit cannot fail
     * after its revalidate.  A repeated valid call binds the SAME PID and
     * increments the count. */
    gr_kernel_objects_session_note_call(b->hle.objects, input_handle, pid, packet, &count);
    gr_srv_endpoint_note_call(ctx, b->srv_endpoint_id);
    b->srv_reply_va = request_va;
    b->srv_reply_word[0] = GR_SRV_REPLY_HEADER;
    b->srv_reply_word[1] = GR_SRV_REPLY_RESULT;
    b->srv_reply_committed = 1u;
    /* The witness packet is the COMMITTED, server-translated packet of THIS crossing:
     * header, descriptor and this realm's OWN PID, copied from the SAME local words the
     * session note-call above recorded -- never the client's +8 placeholder.  Publishing it
     * only inside this success-only group means a refusal (e.g. a saturated reply epoch)
     * preserves the PREVIOUS last committed packet, call count, binding, bytes, epochs and
     * CPU instead of leaking a staged, never-handled candidate or resetting that history. */
    b->srv_packet[0] = packet[0];
    b->srv_packet[1] = packet[1];
    b->srv_packet[2] = packet[2];
    b->srv_call_count = count;
    b->srv_ipc_last_valid = 1u;
    ctx->ipc_ok += 1u;
    /* The witness counter of a GENUINE commit: incremented exactly once, here, next to the
     * context's own successful-operation counter and only after the reply really moved.
     * Room for it was proved before the prepare, so it cannot wrap a true count; a refusal
     * never reaches this line. */
    b->srv_ipc_ok += 1u;
    /* Transport only, taken from the ACCEPTED proposal: R0 = the validated transport
     * Result, exactly the registers the validator proved become known, the checked PC
     * slot.  The service's Result is what the original `ldrge r0,[r4,#4]` loads back from
     * the reply -- it is not this register, and this line does not stand in for that load. */
    b->r[0] = proposal.value[0];
    b->r_known_mask = known_after;
    b->pc += proposal.pc_step;
    *evaluated = 1;
    set_why(why, why_len,
            "svc #0x32 handled command %lu for ClientSession 0x%08lx: reply [0x%08lx,0x%08lx] "
            "at 0x%08lx, caller PID %lu bound, %lu handled call(s)",
            (unsigned long)command, (unsigned long)input_handle, (unsigned long)GR_SRV_REPLY_HEADER,
            (unsigned long)GR_SRV_REPLY_RESULT, (unsigned long)request_va, (unsigned long)pid,
            (unsigned long)count);
    return ENTRY_DISPATCH_STEP;
}
