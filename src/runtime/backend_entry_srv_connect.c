/* SVC #0x2D ConnectToPort, answered from the REAL registered "srv:" endpoint.
 *
 * WHY THIS FILE EXISTS
 *   Until now a port name had nothing to resolve to, so the only way to answer
 *   `svc #0x2D` was to hand back a number.  This TU answers it from state that
 *   actually exists at the moment of the call: a compiled endpoint handler that
 *   was registered during backend init (before a connect could ever succeed), a
 *   ClientSession allocated in the SAME typed per-run object bank that already
 *   holds this run's real AddressArbiter (so its handle is the allocator's NEXT
 *   id, not a chosen one), and the session's own virtual PID realm.
 *
 * INPUT / OUTPUT DISCIPLINE
 *   R1 is the ONLY input this service reads: the address of the port-name string.
 *   R0 is the caller's own out slot and is never dereferenced here — the original
 *   wrapper at 0x0012DF00..0x0012DF04 reads it back and stores the handle itself,
 *   through the guest map, as an ordinary guest store.  The answer is R0 = Result
 *   0 and R1 = the real handle: value mask and write mask are exactly those two
 *   registers, and no HLE-side store touches guest memory.
 *
 * TWO-PHASE, NO ROLLBACK
 *   Pure prepare (reads the bank, writes nothing) -> revalidation of every
 *   identity the answer depends on (live process binding, service context, realm
 *   PID, endpoint record, output contract) -> one atomic commit -> the endpoint's
 *   own active-session count -> then, and only then, the two registers and the
 *   4-byte PC slot.  A refusal moves nothing at all and retires zero slots, so
 *   there is never an allocated object to un-allocate or a register to repair.
 *
 * NOT CLAIMED
 *   Not the Service Manager, not a handle table, not CloseHandle (that SVC stays
 *   unsupported), not async or Two-way sessions.
 */
#include "backend_entry_startup_internal.h"
#include "kernel_objects.h"
#include "srv_endpoint.h"

#include <string.h>

/* The SHAPE of the answer ConnectToPort builds: R0 = Result and R1 = the handle, plus the
 * 4-byte instruction slot.  These are the PROPOSAL's own declared shape; the real
 * protection is the staged proposal/plan comparison in the service body below, which
 * carries the bank's real candidate handle and is judged before anything is allocated.
 * There is deliberately no "macro == constant" test standing in for that decision. */
#define SRV_CONNECT_OUT_MASK 0x3u
#define SRV_CONNECT_PC_STEP 4u

/* The bank's release callback.  It receives the endpoint id and the opaque
 * service context stored IN the record, so closing (or destroying) a live
 * ClientSession decrements exactly the endpoint that owns it -- no test resets a
 * counter and no numeric handle has to be decoded. */
static void entry_srv_session_released(void *user, uint32_t endpoint_id, uint32_t handle)
{
    gr_srv_context *ctx = (gr_srv_context *)user;

    (void)handle;
    if (ctx == NULL) {
        return;
    }
    gr_srv_endpoint_note_release(ctx, endpoint_id);
}

/* Every fact the answer depends on, re-checked on EVERY call rather than trusted
 * from init.  Returns 1 with *ctx_out set only while all of them still hold: a
 * released process descriptor, a service context that was swapped out, a ledger
 * that stopped being live, a moved TLS region or a retired endpoint all make this
 * return 0, so a stale run can never complete a connect from cached state. */
static int srv_current(const entry_backend *b, gr_srv_context **ctx_out, char *why,
                       size_t why_len)
{
    gr_srv_context *ctx;
    uint32_t seed = 0u;

    if (ctx_out != NULL) {
        *ctx_out = NULL;
    }
    if (b == NULL || b->srv_profile == 0u || b->srv == NULL) {
        set_why(why, why_len, "this run selected no compat service context");
        return 0;
    }
    if (b->pi == NULL || b->pi_generation == 0u) {
        set_why(why, why_len,
                "the compat service has no guest-process descriptor to belong to; refusing "
                "instead of naming a process");
        return 0;
    }
    if (gr_pi_services_current(b->pi, b->map, &seed, why, why_len) == 0) {
        return 0;
    }
    ctx = b->srv;
    if (ctx->magic != GR_SRV_CONTEXT_MAGIC || ctx->ready == 0u || ctx->map != b->map ||
        (const struct gr_pi_model *)ctx->owner != b->pi ||
        ctx->owner_generation != b->pi_generation || ctx->init_seed != seed) {
        set_why(why, why_len,
                "the service context no longer matches this run's pinned process "
                "(generation %lu / seed 0x%08lx); refusing",
                (unsigned long)b->pi_generation, (unsigned long)seed);
        return 0;
    }
    if (ctx->ledger == NULL || !gr_map_kernel_reply_ledger_live(ctx->ledger)) {
        set_why(why, why_len, "the session's kernel-reply ledger is not live; a reply could not "
                              "be accounted for");
        return 0;
    }
    /* The ledger must be THIS process's own authority, not merely a live ledger:
     * it accounts for this address space, for this descriptor and for the
     * generation this backend pinned. */
    if (ctx->ledger->map != b->map ||
        (const struct gr_pi_model *)ctx->ledger->owner != b->pi ||
        ctx->ledger->owner_generation != b->pi_generation) {
        set_why(why, why_len, "the kernel-reply ledger is bound to another owner or generation");
        return 0;
    }
    /* THIS instance owns the context: the pin is the real per-run owner id, so a
     * second backend cannot answer through the first one's registration. */
    if (ctx->backend_pinned == 0u || ctx->backend_pin != b->excl_owner ||
        b->excl_owner == 0u) {
        set_why(why, why_len,
                "this backend does not own the service context pin (pin %lu, owner %lu)",
                (unsigned long)ctx->backend_pin, (unsigned long)b->excl_owner);
        return 0;
    }
    if (b->srv_endpoint_id == GR_SRV_ENDPOINT_INVALID ||
        gr_srv_find_endpoint(ctx, b->srv_endpoint_id) == NULL) {
        set_why(why, why_len, "the registered srv endpoint is no longer live");
        return 0;
    }
    /* The handler is the compiled object that was registered, by IDENTITY: a
     * record whose ops pointer was replaced answers for nothing. */
    if (gr_srv_find_endpoint(ctx, b->srv_endpoint_id)->ops != &gr_srv_sm_endpoint_ops) {
        set_why(why, why_len, "the registered endpoint's handler is not this binary's srv ops");
        return 0;
    }
    /* The command packet lives in the TLS region THIS run pinned, and the kernel
     * reply needs the session's own kernel-known mask: both pointers are checked
     * now, so no commit can reach a replaced grid or a borrowed mask. */
    {
        const gr_region *tls = entry_tls_unique_region(b->map);

        if (tls == NULL || tls->va != ctx->endpoint_region_va ||
            tls->len != ctx->endpoint_region_len) {
            set_why(why, why_len, "the TLS region the command packet was addressed against is "
                                  "no longer the pinned one");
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
    }
    if (ctx_out != NULL) {
        *ctx_out = ctx;
    }
    return 1;
}

/* Registers this run's endpoint on the session's service context and pins the
 * context to THIS backend instance.  Called once, from the startup initialiser,
 * after the process descriptor was pinned and before any SVC can be dispatched,
 * so a connect can never resolve a name against an unregistered table.
 *
 * A session that publishes no service context (every older open, and every
 * session opened without the services profile) is NOT an error: this run simply
 * stays services-off and `svc #0x2D` keeps its honest latched refusal.  A context
 * that is present but not usable is reported through `why` and also leaves the
 * run services-off — refusing a service is correct, answering it from guesses is
 * not. */
void entry_srv_setup(entry_backend *b, char *why, size_t why_len)
{
    gr_srv_context *ctx;
    const gr_region *tls;
    uint32_t pid = GR_SRV_PID_NONE;
    uint32_t seed = 0u;
    uint32_t endpoint_id = GR_SRV_ENDPOINT_INVALID;
    gr_status status;

    if (b == NULL) {
        return;
    }
    b->srv = NULL;
    b->srv_profile = 0u;
    b->srv_endpoint_id = GR_SRV_ENDPOINT_INVALID;
    b->srv_session_handle = GR_KO_HANDLE_INVALID;
    b->srv_pid = GR_SRV_PID_NONE;
    if (b->pi == NULL || b->pi->services == NULL) {
        return; /* no service context published: this run stays services-off */
    }
    if (gr_pi_services_current(b->pi, b->map, &seed, why, why_len) == 0) {
        if (why != NULL && why_len > 0u && why[0] != '\0') {
            why[0] = '\0'; /* a missing context is not an error to report as one */
        }
        return;
    }
    ctx = b->pi->services;
    if (ctx->magic != GR_SRV_CONTEXT_MAGIC || ctx->map != b->map ||
        (const struct gr_pi_model *)ctx->owner != b->pi ||
        ctx->owner_generation != b->pi_generation || ctx->init_seed != seed) {
        set_why(why, why_len, "the published service context is not this run's own");
        return;
    }
    if (ctx->ready == 0u || ctx->ledger == NULL || !gr_map_kernel_reply_ledger_live(ctx->ledger) ||
        ctx->kernel_mask == NULL) {
        set_why(why, why_len, "the service context is not ready: no live reply ledger or kernel "
                              "mask");
        return;
    }
    if (ctx->backend_pinned != 0u) {
        /* One backend per session owns the endpoint.  A second pin would give two
         * instances the same session's handles and PID. */
        set_why(why, why_len, "this session's service context is already pinned by another "
                              "backend instance");
        return;
    }
    /* Freeze the TLS identity the command packet is addressed against.  The
     * packet offset is relative to the region this session really owns, so the
     * region must exist and be usable NOW; its CONTENTS are never read here. */
    tls = entry_tls_unique_region(b->map);
    if (tls == NULL || !entry_tls_region_usable(tls, why, why_len)) {
        if (why != NULL && why_len > 0u && why[0] != '\0') {
            why[0] = '\0';
        }
        set_why(why, why_len, "no usable mapped TLS region exists for the service command "
                              "packet");
        return;
    }
    if ((uint64_t)GR_SRV_TLS_REQUEST_OFF + (uint64_t)GR_SRV_REQUEST_BYTES > (uint64_t)tls->len) {
        set_why(why, why_len, "the 12-byte command extent does not fit the mapped TLS region");
        return;
    }
    if (!gr_srv_pid_of(ctx, b->pi_generation, &pid)) {
        set_why(why, why_len, "this process's PID realm has no PID; refusing to guess one");
        return;
    }
    status = gr_srv_register_endpoint(ctx, &gr_srv_sm_endpoint_ops, &endpoint_id);
    if (status != GR_OK) {
        set_why(why, why_len, "the srv endpoint could not be registered: %s",
                gr_status_name(status));
        return;
    }
    ctx->backend_pinned = 1u;
    ctx->backend_pin = b->excl_owner;
    ctx->endpoint_region_va = tls->va;
    ctx->endpoint_region_len = tls->len;
    /* The bank, not a test, releases the endpoint's active-session count: every
     * ClientSession record carries this context as its opaque service binding, and
     * the bank calls back on a real close AND on destroy-with-live-records, so the
     * endpoint can never be left holding a count for a session that no longer
     * exists.  The callback finds its endpoint from the record's own endpoint id,
     * never from a numeric handle alone. */
    gr_kernel_objects_set_session_observer(b->hle.objects, entry_srv_session_released, ctx);
    b->srv = ctx;
    b->srv_endpoint_id = endpoint_id;
    b->srv_pid = pid;
    b->srv_pid_generation = b->pi_generation;
    b->srv_init_seed = seed;
    b->srv_profile = 1u;
    gr_log_emit(b->log,
                "entry-backend: compat services ON endpoint=%lu pid=%lu pid_generation=%lu "
                "tls=[0x%08lx,0x%08lx)",
                (unsigned long)endpoint_id, (unsigned long)pid,
                (unsigned long)b->pi_generation, (unsigned long)tls->va,
                (unsigned long)(tls->va + tls->len));
}

/* Drops this instance's ownership of the service context: retire the endpoint
 * first (a live session still names it), then the pin.  Called from the single
 * backend fini, which the session runs BEFORE it releases the process descriptor
 * or frees the TLS backing, so nothing here can outlive the state it names. */
void entry_srv_release(entry_backend *b)
{
    gr_srv_context *ctx;

    if (b == NULL || b->srv == NULL) {
        return;
    }
    ctx = b->srv;
    if (ctx->magic == GR_SRV_CONTEXT_MAGIC) {
        if (b->srv_endpoint_id != GR_SRV_ENDPOINT_INVALID) {
            (void)gr_srv_unregister_endpoint(ctx, b->srv_endpoint_id);
        }
        if (ctx->backend_pinned != 0u && ctx->backend_pin == b->excl_owner) {
            ctx->backend_pinned = 0u;
            ctx->backend_pin = 0u;
        }
    }
    /* Drop the observer with the owner that installed it, so a later bank call on
     * this table can never reach a context this instance no longer owns. */
    if (b->hle.objects != NULL) {
        gr_kernel_objects_set_session_observer(b->hle.objects, NULL, NULL);
    }
    b->srv_endpoint_id = GR_SRV_ENDPOINT_INVALID;
    b->srv_profile = 0u;
    b->srv = NULL;
}

void entry_srv_connect_witness(const entry_backend *b, gr_entry_witness *out)
{
    out->srv_profile = b->srv_profile;
    out->srv_model_ready = (b->srv != NULL) ? 1u : 0u;
    out->srv_endpoint_registered = (b->srv_endpoint_id != GR_SRV_ENDPOINT_INVALID) ? 1u : 0u;
    out->srv_endpoint_id = b->srv_endpoint_id;
    out->srv_pid = b->srv_pid;
    out->srv_pid_owner_generation = b->srv_pid_generation;
    out->srv_session_handle = b->srv_session_handle;
    out->srv_session_live = (b->srv_connected != 0u) ? 1u : 0u;
    out->srv_connect_attempts = b->srv_connect_attempts;
    out->srv_connect_ok = b->srv_connect_ok;
    out->srv_connect_refused = b->srv_connect_refused;
    out->srv_last_handle = b->srv_last_handle;
    out->srv_name_va = b->srv_name_va;
}

/* `svc #0x2D`.  Refusals are atomic (zero slots, nothing moved, NOT latched) so a
 * later call with corrected state is still possible; only a service this stage
 * does not implement at all latches a stop, and that decision stays with the
 * caller in backend_entry_startup.c. */
entry_dispatch entry_srv_connect_svc(entry_backend *b, uint32_t word, int *evaluated, char *why,
                                     size_t why_len)
{
    gr_srv_context *ctx = NULL;
    gr_srv_context *ctx2 = NULL;
    gr_ko_session_plan plan;
    const gr_srv_endpoint *endpoint;
    uint8_t bytes[GR_SRV_NAME_BYTES];
    uint8_t matched = 0u;
    uint32_t pid = GR_SRV_PID_NONE;
    uint32_t pid2 = GR_SRV_PID_NONE;
    uint32_t handle = GR_KO_HANDLE_INVALID;
    entry_svc_cpu_snapshot before;
    entry_svc_cpu_snapshot after;
    entry_srv_output_proposal proposal;
    entry_srv_output_plan model;
    uint32_t known_after = 0u;
    gr_status status;

    (void)word; /* the imm24 already identified the service at the dispatch site */
    if (evaluated == NULL) {
        return ENTRY_DISPATCH_FAULT;
    }
    *evaluated = 0;
    if (b == NULL || b->hle.objects == NULL) {
        set_why(why, why_len, "ConnectToPort needs this run's kernel object table");
        return ENTRY_DISPATCH_FAULT;
    }
    /* The CPU/FPSCR bracket OPENS here, BEFORE the first pure/model/handler/plan call of
     * this service (srv_current and gr_srv_read_port_name below): `b` and the required
     * output pointer are already proven valid, so the sample can be taken safely, and it is
     * taken exactly ONCE and never overwritten.  Everything up to the closing capture must
     * leave the guest CPU, FPSCR, step/write counters and the knownness summaries untouched;
     * the commit group stays OUTSIDE the bracket.  A refusal that happens before the
     * closing capture (the saturated counter just below included) simply exports no
     * pure-stage outcome -- the dispatcher clears it for every crossing. */
    entry_svc_snapshot_take(b, &before);
    b->srv_connect_attempts += 1u;
    /* ROOM FOR THE SUCCESS COUNTER, proved before anything is allocated, replied to or
     * committed.  A saturated counter cannot represent one more genuine commit, and
     * wrapping it would silently under-report real successes with no way to repair the
     * number afterwards; a malformed or saturated host fixture therefore gets an ordinary
     * refusal that moves nothing, never a late failure after the first state write. */
    if (b->srv_connect_ok == UINT32_MAX) {
        set_why(why, why_len,
                "the ConnectToPort success counter is saturated; refusing instead of "
                "committing an unrepresentable success");
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    if (!srv_current(b, &ctx, why, why_len)) {
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* One endpoint serves MANY sessions: a second connect to "srv:" is legal and
     * gets the bank's NEXT handle.  `srv_connected` below is only a diagnostic
     * "at least one session exists" flag; it never gates an answer, and the IPC
     * service resolves the ACTUAL R0 record instead of trusting this field. */
    if (!reg_known(b, 1u)) {
        set_why(why, why_len, "ConnectToPort's port-name pointer R1 is unknown");
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* Only R1 is read.  R0 (the caller's out slot) is deliberately untouched: the
     * original wrapper stores the handle itself. */
    status = gr_srv_read_port_name(b->map, b->r[1], bytes, &matched);
    b->srv_name_va = b->r[1];
    if (status != GR_OK) {
        set_why(why, why_len, "the port name at 0x%08lx could not be read: %s",
                (unsigned long)b->r[1], gr_status_name(status));
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    if (matched == 0u) {
        set_why(why, why_len,
                "the name at 0x%08lx is %02x %02x %02x %02x %02x, not the exact 5 bytes of "
                "\"srv:\"; no port is inferred",
                (unsigned long)b->r[1], (unsigned int)bytes[0], (unsigned int)bytes[1],
                (unsigned int)bytes[2], (unsigned int)bytes[3], (unsigned int)bytes[4]);
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    endpoint = gr_srv_endpoint_by_name(ctx, GR_SRV_NAME);
    if (endpoint == NULL || endpoint->id != b->srv_endpoint_id) {
        set_why(why, why_len, "\"srv:\" resolved to no live registered endpoint");
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    if (!gr_srv_pid_of(ctx, b->pi_generation, &pid) ||
        !gr_srv_pid_matches(ctx, b->pi_generation, b->srv_pid) || pid != b->srv_pid) {
        set_why(why, why_len, "this process's owned PID is no longer the one pinned at init");
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    if (!gr_srv_endpoint_can_bind(ctx, endpoint->id)) {
        set_why(why, why_len, "endpoint %lu cannot accept a session right now",
                (unsigned long)endpoint->id);
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* The answer's shape is NOT checked against itself here.  The staged output proposal
     * built from the REAL prepare below is judged against an independent model plan by
     * entry_srv_output_proposal_accept() before the bank allocates anything, before a PID
     * is bound and before a register or the PC moves; that is the run-time protection,
     * and a macro/constant comparison is not. */
    /* PURE prepare: the bank's next free slot and next handle id, nothing written.
     * The ClientSession goes into the SAME bank that already holds this run's real
     * AddressArbiter, so its handle is that allocator's next id, and the record
     * carries the endpoint id, the caller's owned PID, the caller's opaque
     * lifetime generation and this service context as its owner binding. */
    status = gr_kernel_objects_prepare_session(b->hle.objects, endpoint->id, pid,
                                               b->pi_generation, ctx, b->pc, 1, &plan);
    if (status != GR_OK) {
        set_why(why, why_len, "ConnectToPort could not prepare a ClientSession: %s",
                gr_status_name(status));
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* THE STAGED OUTPUT PROPOSAL, built from this REAL prepare: the handle lane is the
     * candidate handle the bank just offered (not a constant), the Result is the 3DS
     * Result this service really returns, and the slot is the one A32 svc slot.  The plan
     * it is judged against is INDEPENDENT of the proposal: the 3DS ConnectToPort answer
     * shape, the prepared plan's own identity, and the knownness that writing exactly
     * those registers produces on THIS run.  Rejecting here allocates nothing, binds no
     * PID, writes no register and moves no PC, so there is nothing to roll back. */
    memset(&proposal, 0, sizeof(proposal));
    proposal.value[0] = 0u;
    proposal.value[1] = plan.handle;
    proposal.value_mask = SRV_CONNECT_OUT_MASK;
    proposal.write_mask = SRV_CONNECT_OUT_MASK;
    proposal.pc_step = SRV_CONNECT_PC_STEP;
    proposal.guest_bytes = 0u; /* no HLE-side guest byte: the wrapper stores the handle */
    proposal.has_reply = 0u;
    proposal.handle_required = 1u;
    memset(&model, 0, sizeof(model));
    model.value[0] = 0u;
    model.value[1] = plan.handle;
    model.value_mask = GR_SVC_OUT_ALL;
    model.write_mask = GR_SVC_OUT_ALL;
    model.pc_step = 4u;
    model.guest_bytes = 0u;
    model.has_reply = 0u;
    model.reply_va = 0u;
    if (plan.prepared == 0u || plan.owner != b->hle.objects ||
        plan.handle == GR_KO_HANDLE_INVALID) {
        set_why(why, why_len,
                "the prepared ClientSession plan names no real handle for this bank; nothing "
                "allocated, no register written");
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    if (!entry_srv_output_proposal_accept(&proposal, &model, b->r_known_mask, &known_after, why,
                                          why_len)) {
        /* The validator named the exact inconsistency; the bank was never touched. */
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* The CLOSING half of the CPU/FPSCR bracket: `before` was sampled at the top of this
     * service before the first pure call, so a prepare or validation path that quietly
     * touched a register, a flag, the FPSCR, the write counter or a knownness summary is
     * caught here instead of being committed invisibly. */
    /* Revalidation of EVERY fact the answer depends on, immediately before the
     * commit, so the commit itself has nothing left that can fail: the plan still
     * names this bank, this endpoint, this owned PID and this generation; and the
     * service model, process descriptor, context, endpoint record, compiled
     * handler, realm PID, endpoint capacity and TLS/kernel-mask identity still all
     * hold (srv_current re-runs the model/process/TLS/pin checks in full). */
    if (plan.owner != b->hle.objects || plan.owner_generation != b->pi_generation ||
        plan.endpoint_id != endpoint->id || plan.owner_pid != pid ||
        plan.service_context != (const void *)ctx) {
        set_why(why, why_len, "the prepared session plan no longer matches this run");
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    if (!srv_current(b, &ctx2, why, why_len) || ctx2 != ctx ||
        !gr_srv_pid_of(ctx, b->pi_generation, &pid2) || pid2 != pid ||
        !gr_srv_endpoint_can_bind(ctx, endpoint->id) ||
        gr_srv_endpoint_by_name(ctx, GR_SRV_NAME) != endpoint) {
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    entry_svc_snapshot_take(b, &after);
    /* Export the REAL pure-stage outcome for this crossing's witness record: the two
     * snapshots now bracket EVERYTHING from before the first pure call up to this
     * revalidation, and the commit below happens after them, so a legal commit keeps
     * cpu_unchanged at its established meaning instead of being dragged to 0 by a
     * whole-crossing comparison.  Set from the real before/after CPU + FPSCR comparison,
     * never hard-coded, and cleared by the dispatcher for every crossing. */
    b->srv_pure_valid = 1u;
    b->srv_pure_ok = (entry_svc_snapshot_equal(&before, &after) != 0) ? 1u : 0u;
    if (b->srv_pure_ok == 0u) {
        set_why(why, why_len, "the prepare/revalidation path moved guest CPU or FPSCR state; "
                              "refusing instead of committing over it");
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    status = gr_kernel_objects_commit_session(b->hle.objects, &plan, &handle);
    if (status != GR_OK || handle == GR_KO_HANDLE_INVALID) {
        set_why(why, why_len, "ConnectToPort's ClientSession commit failed: %s",
                gr_status_name(status));
        b->srv_connect_refused += 1u;
        return ENTRY_DISPATCH_FAULT;
    }
    /* Nothing below can fail: the endpoint was capacity-checked and the record
     * exists because the commit just created it. */
    gr_srv_endpoint_note_bound(ctx, endpoint->id);
    b->srv_session_handle = handle; /* diagnostic: the MOST RECENT handle only */
    b->srv_last_handle = handle;
    b->srv_connected = 1u;
    ctx->connect_ok += 1u;
    /* The witness counter of a GENUINE commit: incremented exactly once, here, next to the
     * context's own successful-operation counter and only after the real ClientSession
     * exists.  Room for it was proved before the prepare, so it cannot wrap a true count
     * and cannot fail after the first state write; a refusal never reaches this line. */
    b->srv_connect_ok += 1u;
    /* The commit of the answer, taken from the ACCEPTED proposal rather than from a
     * constant: R0 the validated Result, R1 the handle the validated proposal named (the
     * id the bank's own plan issued), exactly the registers the validator proved become
     * known, the PC slot the validator checked.  Nothing after this can fail. */
    b->r[0] = proposal.value[0];
    b->r[1] = proposal.value[1];
    b->r_known_mask = known_after;
    b->pc += proposal.pc_step;
    *evaluated = 1;
    set_why(why, why_len,
            "svc #0x2D connected \"srv:\": R0 Result 0, R1 ClientSession handle %lu from the "
            "same bank as this run's AddressArbiter",
            (unsigned long)handle);
    return ENTRY_DISPATCH_STEP;
}
