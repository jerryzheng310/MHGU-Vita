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

/* One bounded SVC witness record for ONE recognised compat-service crossing (#0x2D /
 * #0x32), begun exactly once and in exactly one place.
 *
 * WHY HERE: the two service bodies count their OWN attempts (srv_connect_attempts /
 * srv_ipc_attempts) and deliberately never touch the shared ring -- neither one calls
 * entry_svc_record_begin().  The dispatcher is therefore the only site that can see
 * "this word was recognised AND handed to a service", so the begin happens here: never
 * inside the service (a refusal would have to undo it) and never twice for one word.
 * svc_attempts gets the same true, uncapped increment the #0x02 and #0x2b paths use, and
 * the ring still keeps only the newest GR_ENTRY_SVC_WITNESS records with no cap, no hard
 * stop and no grown array.
 *
 * `before` is a real snapshot taken immediately before the adapter ran and `r_after` /
 * `r_known_mask_after` are the registers as it left them -- deliberately reported
 * SEPARATELY from `cpu_unchanged`.  That field keeps the ESTABLISHED pure-stage meaning of
 * the other two services (QueryMemory, GetProcessInfo, backend.h): the adapters export the
 * result of their own CPU+FPSCR bracket, so a LEGAL commit still reports 1 instead of being
 * turned into 0 by construction, and only an attempt that refused BEFORE that bracket ran
 * falls back to a whole-crossing observation of a crossing that committed nothing at all.
 * `committed` is the field that
 * says why.  `out_mask` is the service's DECLARED contract.  The legacy ret-buffer
 * fields stay NOT PRESENT: these services store nothing through a v1 seam buffer, and
 * the command packet is the guest's own TLS slot -- reporting it here would mislabel a
 * TLS reply as the old local uint32 return buffer. */
static void startup_service_record(entry_backend *b, uint32_t svc_number, uint32_t pc_at,
                                   const entry_svc_cpu_snapshot *before, uint32_t out_mask,
                                   int committed, int publishes_handle)
{
    gr_entry_svc_record *rec = entry_svc_record_begin(b);
    entry_svc_cpu_snapshot after;
    uint32_t k;

    rec->svc_number = svc_number;
    rec->pc = pc_at;
    for (k = 0u; k < 4u; ++k) {
        rec->r[k] = before->r[k]; /* the raw inputs as they really were, not assumed zero */
    }
    rec->r_known_mask = before->r_known_mask & 0xFu;
    /* The REAL outcome of this crossing: this TU does implement the service, so an
     * answered word is GR_HLE_HANDLED and a recognised-but-refused one is
     * GR_HLE_FAIL_CLOSED -- never the 0 that would mean "no implementation exists". */
    rec->hle_result = (committed != 0) ? (uint32_t)GR_HLE_HANDLED : (uint32_t)GR_HLE_FAIL_CLOSED;
    rec->ret_before = 0u;
    rec->ret_after = 0u;
    rec->ret_buffer_changed = 0u;
    rec->ret_buffer_present = 0u;
    /* cpu_unchanged is the PURE-STAGE bracket, exactly as for QueryMemory and
     * GetProcessInfo: the adapters export the outcome of their own before/after CPU+FPSCR
     * comparison and the dispatcher clears it at the start of every crossing, so a LEGAL
     * commit -- whose register writes happen after that bracket -- stays 1 and a seam that
     * really moved the CPU is caught.  A whole-crossing comparison here would make every
     * success 0 by construction, which is what this field is not.  An attempt that refused
     * before the bracket ever ran has nothing to export; because it also committed nothing,
     * the honest observation for it is that the WHOLE crossing left the CPU untouched, and
     * that is measured here rather than remembered.  Neither branch can recycle a previous
     * attempt's success bit. */
    if (b->srv_pure_valid != 0u) {
        rec->cpu_unchanged = (b->srv_pure_ok != 0u) ? 1u : 0u;
    } else {
        entry_svc_snapshot_take(b, &after);
        rec->cpu_unchanged = (entry_svc_snapshot_equal(before, &after) != 0) ? 1u : 0u;
    }
    rec->committed = (committed != 0) ? 1u : 0u;
    rec->out_value_mask = out_mask;
    rec->out_write_mask = out_mask;
    for (k = 0u; k < 4u; ++k) {
        rec->r_after[k] = b->r[k];
    }
    rec->r_known_mask_after = b->r_known_mask & 0xFu;
    /* ConnectToPort publishes a real ClientSession handle: it is reported only when this
     * attempt committed AND the bank really issued a non-zero one, so a refusal is never
     * read as a "handle 0".  SendSyncRequest32 publishes no handle at all, so its record
     * says NOT APPLICABLE and the JSON reports null. */
    rec->handle = 0u;
    rec->handle_present = 0u;
    if (publishes_handle != 0 && committed != 0 && b->srv_last_handle != 0u) {
        rec->handle = b->srv_last_handle;
        rec->handle_present = 1u;
    }
    if (b->hle.objects != NULL) {
        rec->kernel_live = gr_kernel_objects_live_count(b->hle.objects);
        rec->kernel_created = gr_kernel_objects_created_count(b->hle.objects);
        rec->kernel_closed = gr_kernel_objects_closed_count(b->hle.objects);
    }
}

/* The generic receipt of a SUCCESSFUL guest word load that consumed this run's own
 * kernel reply (the private half of gr_entry_witness' srv_load_* mirror).
 *
 * WHAT IT PROVES  The original caller reads the service's Result back with its own
 * `ldrge r0,[r4,#4]`.  The transport R0 of svc #0x32 already held 0 at that moment, so
 * "R0 == 0 after the svc" proves nothing about the read: the proof has to be about the
 * LOAD itself.  This observer is called by the ISA transfer only after gr_map_read_u32()
 * really returned a word, and records that word's own PC, the VA the map read, the
 * destination register, the value and the word's write epoch -- under this instance's
 * real owner identity.
 *
 * WHY IT IS NOT A GUESS  The trusted reply intent is reconstructed from what THIS
 * backend committed (srv_reply_va / srv_reply_word), never read back out of the guest
 * buffer and never from the +8 request placeholder, which the service never reads and a
 * test may fill with poison.  gr_map_kernel_reply_receipt() then reports it only while
 * it is still CURRENT (live ledger bound to this map, owner and generation unchanged,
 * same region shape and the same host/whost/known/fine/kernel/epoch pointers, both
 * epochs unmoved, the eight bytes unchanged and all eight kernel bits still set), so a
 * guest overwrite of the reply invalidates the receipt instead of leaving a stale proof.
 * The match is on the RECEIPT's own VA + 4 and its own value: there is no PC whitelist,
 * so any load that really consumed the current reply is seen while an unrelated load of
 * an equal value is not.  The TLS identity is the same pinned one the MRC and both
 * services use (entry_tls_pin_verify plus the published kernel-mask pointer), so a
 * swapped or unowned backing cannot produce a receipt.
 *
 * WHAT IT NEVER DOES  It is a diagnostic observer: it changes no register, no PC, no
 * flag, no guest byte, no epoch and no counter, so it cannot veto an otherwise valid
 * load, and it never latches a halt.  A services-off run, an unowned context, a
 * refused/failed read, a byte load, a false-condition word and a load that matches no
 * current receipt all leave the receipt exactly as it was. */
void entry_startup_note_reply_load(entry_backend *b, uint32_t pc_at, uint32_t va, uint32_t rd,
                                   uint32_t value)
{
    const gr_srv_context *ctx;
    const gr_region *tls;
    gr_map_kernel_reply_intent intent;
    const gr_map_kernel_receipt *receipt = NULL;
    uint32_t epoch = 0u;
    uint32_t seed = 0u;

    if (b == NULL || b->srv_profile == 0u || b->srv == NULL || b->pi == NULL ||
        b->pi_generation == 0u || b->excl_owner == 0u || b->srv_reply_committed == 0u) {
        return; /* no compat service on this run, or no reply this run ever committed */
    }
    ctx = b->srv;
    if (ctx->magic != GR_SRV_CONTEXT_MAGIC || ctx->ready == 0u || ctx->map != b->map ||
        (const struct gr_pi_model *)ctx->owner != b->pi ||
        ctx->owner_generation != b->pi_generation || ctx->backend_pinned == 0u ||
        ctx->backend_pin != b->excl_owner) {
        return; /* not THIS run's context, or not this backend's own pin */
    }
    /* THE CURRENT PROCESS MODEL, not only this run's own bookkeeping: the descriptor must
     * still be live and ready, still be bound to this same map and generation, and must
     * still name this very service context and init seed.  gr_pi_services_current()
     * re-derives all of that from the model itself, so a dead, replaced or re-created
     * process model invalidates the CURRENT receipt even while the reply's bytes and
     * epochs still look untouched -- this observer must not then claim a new valid read
     * proof.  The load facts recorded for an EARLIER load stay as they were: they are a
     * historical record of a load that really happened, and this check deliberately does
     * not rewrite them. */
    if (gr_pi_services_current(b->pi, b->map, &seed, NULL, 0) == 0) {
        return; /* no live, ready, map-bound process model: no CURRENT receipt */
    }
    if (ctx->init_seed != seed || ctx->owner_generation != b->pi_generation) {
        return; /* the published context is not the one the model now names */
    }
    if (ctx->ledger == NULL || !gr_map_kernel_reply_ledger_live(ctx->ledger) ||
        ctx->ledger->map != b->map ||
        (const struct gr_pi_model *)ctx->ledger->owner != b->pi ||
        ctx->ledger->owner_generation != b->pi_generation) {
        return; /* the reply ledger is not this session's own live ledger */
    }
    tls = entry_tls_unique_region(b->map);
    if (tls == NULL || tls->va != ctx->endpoint_region_va || tls->len != ctx->endpoint_region_len) {
        return; /* the packet's TLS region is no longer the frozen one */
    }
    if (tls->kernel_known == NULL || tls->kernel_known != ctx->kernel_mask) {
        return; /* the mask this session published is not the live region's mask */
    }
    if (b->tls_pin_valid != 0u && entry_tls_pin_verify(b, tls, NULL, 0u) == 0) {
        return; /* a replaced descriptor identity is a different owner: no proof */
    }
    memset(&intent, 0, sizeof(intent));
    intent.va = b->srv_reply_va;
    intent.value[0] = b->srv_reply_word[0];
    intent.value[1] = b->srv_reply_word[1];
    if (gr_map_kernel_reply_receipt(b->map, ctx->ledger, &intent, &receipt) == 0 ||
        receipt == NULL) {
        return; /* no CURRENT reply: this load consumed nothing this run owns */
    }
    if (va != receipt->va + 4u || value != receipt->value[1]) {
        return; /* not the reply's own Result word and value */
    }
    if (gr_map_word_epoch(b->map, va, &epoch) != GR_OK) {
        return; /* no write identity for the consumed word: report nothing, veto nothing */
    }
    b->srv_load_valid = 1u;
    b->srv_load_pc = pc_at;
    b->srv_load_va = va;
    b->srv_load_rd = rd;
    b->srv_load_value = value;
    b->srv_load_epoch = epoch;
}

/* THE PURE ACCEPTANCE DECISION of one staged register-output proposal.
 *
 * Both sides are plain values, so this is the SAME production decision a test can drive
 * with a deliberately malformed proposal -- no fault-injection switch, no callback, no
 * test-only branch and no per-PC special case is added to either service.
 *
 * The plan is the INDEPENDENT side: it is built from the model's own facts (the handle the
 * bank's plan will issue, the reply pair the packet policy requires, the reply's real
 * extent, the slot an A32 svc consumes).  The proposal is what the service is about to
 * commit.  Comparing a macro with the constant it was defined as proves nothing; these
 * comparisons are between two SEPARATELY DERIVED descriptions of the same answer, and a
 * refusal here happens before the first allocation, reply byte, PID bind and register
 * write, so there is never a partial state to roll back. */
int entry_srv_output_proposal_accept(const entry_srv_output_proposal *proposal,
                                     const entry_srv_output_plan *plan, uint32_t known_before,
                                     uint32_t *known_after_out, char *why, size_t why_len)
{
    const uint32_t all_lanes = GR_SVC_OUT_R0 | GR_SVC_OUT_R1;
    uint32_t known_after;
    uint32_t lane;

    if (proposal == NULL || plan == NULL || known_after_out == NULL) {
        set_why(why, why_len,
                "an output proposal can only be judged against a model plan and a knownness "
                "slot; nothing allocated, nothing written");
        return 0;
    }
    if (plan->write_mask == 0u || (plan->write_mask & ~all_lanes) != 0u ||
        (plan->value_mask & ~all_lanes) != 0u || (plan->write_mask & ~plan->value_mask) != 0u) {
        set_why(why, why_len,
                "the model plan is not itself a well-formed 3DS answer (value lanes "
                "0x%08lx / write mask 0x%08lx); nothing allocated, nothing written",
                (unsigned long)plan->value_mask, (unsigned long)plan->write_mask);
        return 0;
    }
    if (proposal->value_mask != plan->value_mask) {
        set_why(why, why_len,
                "the staged proposal carries value lanes 0x%08lx while the model plan needs "
                "0x%08lx; nothing allocated, nothing written",
                (unsigned long)proposal->value_mask, (unsigned long)plan->value_mask);
        return 0;
    }
    if (proposal->write_mask != plan->write_mask) {
        set_why(why, why_len,
                "the staged proposal writes registers 0x%08lx while the model plan requires "
                "0x%08lx; nothing allocated, nothing written",
                (unsigned long)proposal->write_mask, (unsigned long)plan->write_mask);
        return 0;
    }
    if (proposal->pc_step != plan->pc_step) {
        set_why(why, why_len,
                "the staged proposal consumes %lu byte(s) of PC while the model plan requires "
                "%lu; nothing allocated, nothing written",
                (unsigned long)proposal->pc_step, (unsigned long)plan->pc_step);
        return 0;
    }
    if (proposal->guest_bytes != plan->guest_bytes) {
        set_why(why, why_len,
                "the staged proposal commits %lu guest byte(s) while the model plan requires "
                "%lu; nothing allocated, nothing written",
                (unsigned long)proposal->guest_bytes, (unsigned long)plan->guest_bytes);
        return 0;
    }
    if (proposal->has_reply != plan->has_reply) {
        set_why(why, why_len,
                "the staged proposal %s a reply while the model plan %s one; nothing "
                "allocated, nothing written",
                (proposal->has_reply != 0u) ? "commits" : "commits no",
                (plan->has_reply != 0u) ? "requires" : "requires no");
        return 0;
    }
    for (lane = 0u; lane < 2u; ++lane) {
        if ((plan->value_mask & (1u << lane)) == 0u) {
            continue;
        }
        if (proposal->value[lane] != plan->value[lane]) {
            set_why(why, why_len,
                    "the staged proposal puts 0x%08lx in R%lu while the model plan requires "
                    "0x%08lx; nothing allocated, nothing written",
                    (unsigned long)proposal->value[lane], (unsigned long)lane,
                    (unsigned long)plan->value[lane]);
            return 0;
        }
    }
    if (plan->has_reply != 0u &&
        (plan->reply_va == 0u || proposal->reply_pair[0] != plan->reply_pair[0] ||
         proposal->reply_pair[1] != plan->reply_pair[1])) {
        set_why(why, why_len,
                "the staged proposal commits reply [0x%08lx,0x%08lx] while the model plan "
                "requires [0x%08lx,0x%08lx] at 0x%08lx; no byte written",
                (unsigned long)proposal->reply_pair[0], (unsigned long)proposal->reply_pair[1],
                (unsigned long)plan->reply_pair[0], (unsigned long)plan->reply_pair[1],
                (unsigned long)plan->reply_va);
        return 0;
    }
    if (proposal->handle_required != 0u) {
        if (plan->value[1] == GR_KO_HANDLE_INVALID ||
            (plan->value_mask & GR_SVC_OUT_R1) == 0u ||
            (plan->write_mask & GR_SVC_OUT_R1) == 0u) {
            set_why(why, why_len,
                    "the staged proposal requires a real handle while the model plan names "
                    "none; nothing allocated, nothing written");
            return 0;
        }
    } else if ((plan->write_mask & GR_SVC_OUT_R1) != 0u) {
        set_why(why, why_len,
                "the model plan writes R1 without the proposal requiring the handle it must "
                "carry; nothing allocated, nothing written");
        return 0;
    }
    /* The knownness consequence of the accepted answer: exactly the registers the plan
     * writes become known on top of what was already known.  Returned so the commit uses
     * THIS computed mask instead of re-deriving one. */
    known_after = known_before;
    for (lane = 0u; lane < 2u; ++lane) {
        if ((plan->write_mask & (1u << lane)) != 0u) {
            known_after |= (1u << lane);
        }
    }
    *known_after_out = known_after;
    return 1;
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
                 * still an ordinary retired slot.  FOUR numbers can be answered:
                 * #0x02 QueryMemory, from the compat-kernel memory model
                 * (backend_entry_memory_query.c), which only needs R2 to be known and
                 * commits the six-register answer as one transaction; #0x2B
                 * GetProcessInfo, from the pinned process descriptor; and -- ONLY while
                 * this run's compat-service profile is ON -- #0x2D ConnectToPort and
                 * #0x32 SendSyncRequest32, through the two existing adapters.  Every
                 * other number -- including the CreateAddressArbiter #0x21 -- keeps the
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
                if ((word & 0x00FFFFFFu) == ENTRY_SRV_CONNECT_SVC_NUMBER &&
                    b->srv_profile != 0u) {
                    entry_svc_cpu_snapshot before;

                    /* SVC #0x2D ConnectToPort, routed to the EXISTING adapter (no
                     * duplicated name resolution, no second object-table path).  Reaching
                     * this line already means the condition was proven TRUE, so a false
                     * condition retired its slot above without a service attempt or a ring
                     * record and an unknown needed flag was the atomic FAULT that named no
                     * service.  With the compat profile OFF the word falls through to the
                     * unchanged unsupported stop below: zero slots, latched, exactly the
                     * behaviour every earlier profile had.  The adapter advanced the PC and
                     * set *evaluated itself, so the answer leaves through the SHARED tail
                     * below -- the one place that retires a slot -- and a refusal comes back
                     * as FAULT with nothing moved. */
                    b->svc_attempts += 1u;
                    /* The pure-stage receipt belongs to ONE crossing: it is cleared here,
                     * BEFORE the adapter runs, so the witness record below can never report
                     * a previous attempt's bracket outcome.  The adapter sets it from its own
                     * real snapshot comparison; nothing is hard-coded. */
                    b->srv_pure_valid = 0u;
                    b->srv_pure_ok = 0u;
                    entry_svc_snapshot_take(b, &before);
                    result = entry_srv_connect_svc(b, word, evaluated, why, why_len);
                    startup_service_record(b, ENTRY_SRV_CONNECT_SVC_NUMBER, pc_at, &before,
                                           ENTRY_SRV_CONNECT_OUT_MASK,
                                           (result == ENTRY_DISPATCH_STEP) ? 1 : 0, 1);
                    break;
                }
                if ((word & 0x00FFFFFFu) == ENTRY_SRV_IPC_SVC_NUMBER && b->srv_profile != 0u) {
                    entry_svc_cpu_snapshot before;

                    /* SVC #0x32 SendSyncRequest32, same discipline as the connect above.
                     * Its transport answer is R0 ONLY; the service's Result is the word
                     * the guest's own conditional LDR reads back from the reply, which no
                     * register write here stands in for. */
                    b->svc_attempts += 1u;
                    /* Cleared per crossing, exactly as for the connect above: the IPC
                     * record reports THIS attempt's pure bracket or, if it refused before
                     * the bracket ran, a measured whole-crossing observation. */
                    b->srv_pure_valid = 0u;
                    b->srv_pure_ok = 0u;
                    entry_svc_snapshot_take(b, &before);
                    result = entry_srv_ipc_svc(b, word, evaluated, why, why_len);
                    startup_service_record(b, ENTRY_SRV_IPC_SVC_NUMBER, pc_at, &before,
                                           ENTRY_SRV_IPC_OUT_MASK,
                                           (result == ENTRY_DISPATCH_STEP) ? 1 : 0, 0);
                    break;
                }
                if (b->srv_profile != 0u) {
                    set_why(why, why_len,
                            "unsupported SVC #0x%06lx at PC 0x%08lx is not implemented by the "
                            "continuous stage (it answers #0x02 QueryMemory, #0x2b "
                            "GetProcessInfo, #0x2d ConnectToPort and #0x32 SendSyncRequest32 "
                            "only)",
                            (unsigned long)(word & 0x00FFFFFFu), (unsigned long)pc_at);
                } else {
                    /* Byte for byte the old refusal: a services-off run -- every earlier
                     * profile, and every startup open that published no service context --
                     * reports exactly what it reported before these two numbers existed. */
                    set_why(why, why_len,
                            "unsupported SVC #0x%06lx at PC 0x%08lx is not implemented by the "
                            "continuous stage (only #0x02 QueryMemory and #0x2b GetProcessInfo "
                            "are answered)",
                            (unsigned long)(word & 0x00FFFFFFu), (unsigned long)pc_at);
                }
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
    /* Host-only compat-service receipts.  The connect half reports the profile, the
     * endpoint registration, the owned PID and its generation, the connect
     * attempts/commits/refusals, the most recent handle and the name VA; the IPC half
     * reports the transport counts, the command packet the handler really built, the two
     * committed reply words, the handled-call count and the reply ledger's own
     * word/byte/commit accounting.  Both are the ONLY writers of the public srv_* fields,
     * so before this call those 28 fields could never be non-zero from here, and a run
     * that really attempted a service no longer reports "nothing happened".  A run that
     * stayed services-off still reports exactly that: the memset in
     * gr_backend_entry_witness() zeroed the witness and both functions only copy this
     * instance's own counters, which are zero when nothing ran. */
    entry_srv_connect_witness(b, out);
    entry_srv_ipc_witness(b, out);
    /* The generic load receipt, mirrored EXACTLY as the load left it.  The witness
     * deliberately does NOT re-read the word (the data-word field above does that on
     * purpose, because that report is about memory as it stands): this one is about the
     * instruction that executed, and a later guest store must not rewrite it.  Zero for a
     * reply no receipt-matched load ever consumed. */
    out->srv_load_valid = b->srv_load_valid;
    out->srv_load_pc = b->srv_load_pc;
    out->srv_load_va = b->srv_load_va;
    out->srv_load_rd = b->srv_load_rd;
    out->srv_load_value = b->srv_load_value;
    out->srv_load_epoch = b->srv_load_epoch;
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
    /* The compat services of THIS run, opened ONCE per session: register the "srv:"
     * endpoint, pin this process's owned PID and freeze the TLS packet identity.  The
     * order is the one the services need and is not negotiable: the object bank exists
     * (the TLS initialiser created it), this instance's owner id was just assigned, and
     * the process descriptor plus its generation were pinned immediately above -- and
     * this runs before any SVC can be dispatched, so a connect can never resolve a name
     * against an endpoint that is not registered yet.  Once per session and never per
     * slice: a second set-up would hand two instances the same session's handles and PID
     * (the context refuses a second pin for exactly that reason).  Nothing is registered
     * and no profile is forced when the session publishes no service context: the run
     * simply stays services-off, both SVCs keep their honest previous refusal, and the
     * older profiles are untouched.  A context that IS present but unusable is refused
     * with a readable reason in `why` rather than answered with an invented handle, and
     * that refusal is not an init failure -- the stage still runs, it just has no
     * services.  The endpoint and this pin are dropped by the one backend fini, which the
     * session runs before it releases the descriptor or frees the TLS backing. */
    entry_srv_setup(b, why, why_len);
    gr_log_emit(log,
                "entry-backend: compat service profile=%u endpoint=%lu pid=%lu pid_generation=%lu",
                (unsigned int)b->srv_profile, (unsigned long)b->srv_endpoint_id,
                (unsigned long)b->srv_pid, (unsigned long)b->srv_pid_generation);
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
