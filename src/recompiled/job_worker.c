/* Native bodies for the three recovered sFesta worker prerequisite bodies.
 * See job_worker.h for the full provenance/scope statement.  This file contains
 * only ordinary native C: no original address is executed, loaded as data,
 * cast to a pointer or used to select code.  The source VAs below are comments
 * and debug provenance words only.
 */
#include "job_worker.h"

/* 0x0012C4F8..0x0012C508:
 *   R0 = R1 + 0xF00 + 0xFF; R0 >>= 12; R0 <<= 12; R1 = R0 + 0x1000.
 * Every step is uint32_t, so the add/mask/add wrap modulo 2^32.  There is no
 * overflow exception, clamp, reject or invented unsupported result.  The
 * source 0x4000 call therefore expands to 0x5000 (20 KiB), not 16 KiB. */
static uint32_t mhxx_job_stack_expanded_size(uint32_t requested_bytes)
{
    return ((requested_bytes + 0xFFFu) & 0xFFFFF000u) + 0x1000u;
}

/* ------------------------------------------------------------------------- */
/* 0x0012C53C..0x0012C550: stack-subobject constructor.                      */
/* ------------------------------------------------------------------------- */
mhxx_native_status mhxx_job_stack_construct(mhxx_job_stack *stack)
{
    if (stack == NULL) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }

    /* 0x0012C540/544: data = NULL FIRST. */
    stack->data = NULL;
    /* 0x0012C548: native identity marker SECOND.  The source literal
     * 0x00CDC7D0 is a vptr and is not stored or cast here. */
    stack->identity = MHXX_JOB_STACK_IDENTITY;
    /* 0x0012C54C: size = 0 THIRD. */
    stack->size = 0u;

    /* Native-only ownership metadata is defined only after the three real
     * source writes.  This constructor does not allocate or lock and does not
     * free/reset any prior data pointer; a caller re-constructing over owned
     * storage retains the old ownership token first. */
    stack->capacity = 0u;
    stack->alignment = 0u;
    stack->owned = 0u;
    stack->reserved0 = 0u;
    stack->reserved1 = 0u;
    stack->reserved2 = 0u;
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* ------------------------------------------------------------------------- */
/* 0x0088052C..0x00880574: worker-state constructor.                          */
/* ------------------------------------------------------------------------- */
mhxx_native_status mhxx_job_worker_construct(mhxx_job_worker *worker)
{
    mhxx_native_status stack_status;

    if (worker == NULL) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }

    /* 0x00880538: logical +0x00 thread ref = ABSENT.  NULL is not source UID 0
     * and not a valid handle. */
    worker->thread = NULL;
    /* 0x0088053C: logical +0x04 byte = 1. */
    worker->byte_004 = 1u;
    /* 0x00880540/544/548/54C: logical +0x0C/+0x10/+0x14/+0x18 = 0.  These are
     * the two source event VALUE pairs, each cleared as state then gate.  This
     * is a genuine two-word clear, not native event creation and not an
     * event-ready/valid flag. */
    atomic_init(&worker->events[0].state_bits, 0u);
    atomic_init(&worker->events[0].gate, 0u);
    atomic_init(&worker->events[1].state_bits, 0u);
    atomic_init(&worker->events[1].gate, 0u);

    /* The source byte at +0x05, the +0x06..+0x0B gap, +0x1C, +0x20, +0x24,
     * +0x28 and the three upper stop-byte bytes are deliberately untouched.
     * There is no memset and no clearing of any unwritten field. */

    /* 0x00880550/554: call the stack constructor at worker +0x2C. */
    stack_status = mhxx_job_stack_construct(&worker->stack);
    if (stack_status != MHXX_NATIVE_STATUS_COMPLETE) {
        return stack_status;
    }

    /* 0x0088055C: STR r4,[r0,#0xC]! with r0 = worker+0x2C stores 0 at
     * logical +0x38 and writes back r0 = worker+0x38; 0x00880564 stores
     * 0xFFFFFFFF at +0x40 and 0x00880568 stores 0 at +0x3C.  The source order
     * is therefore gate 0, depth 0xFFFFFFFF, owner NULL first; the C11 atomics
     * are initialized once in that order.  This freshly owned constructor is
     * quiescent and not concurrently observable, so initializing each atomic
     * once here and then storing the final source values is safe. */
    atomic_init(&worker->atomic_state.word, 0u);
    atomic_init(&worker->atomic_state.depth, UINT32_MAX);
    atomic_init(&worker->atomic_state.owner, NULL);

    /* 0x0088056C: BL 0x002E6034 with r0 = worker+0x38, NOT worker+0x3C.
     * 0x0012DA80 loads R1=1 and LDREX/STREX stores 1 at block+0 = +0x38;
     * 0x002E6044/48 then store 0 at block+4/+8 = +0x3C/+0x40.  The caller's
     * R1 is ignored because the helper loads its own 1; this is an LDREX/STREX
     * store, not a CAS, and no kernel UID/clock is fabricated.  No +0x44 word
     * is written and no OS mutex/readiness object is created.  The final owned
     * guard state is +0x38 = 1, owner +0x3C = NULL, depth +0x40 = 0.  The
     * recursive enter/leave operations are in worker_sync, not here. */
    atomic_store_explicit(&worker->atomic_state.word, 1u,
                          memory_order_relaxed);
    atomic_store_explicit(&worker->atomic_state.owner, NULL,
                          memory_order_relaxed);
    atomic_store_explicit(&worker->atomic_state.depth, 0u,
                          memory_order_relaxed);

    /* 0x00880570/574: MOV r0, r5; POP returns worker (source THIS).  This
     * public status-only boundary does not expose or forge a SourceR0; the
     * caller already holds `worker`, so it can recover the source THIS from
     * that input pointer without an additional SourceResult API. */
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* ------------------------------------------------------------------------- */
/* 0x0012C4F0..0x0012C534: owned stack allocation.                            */
/* ------------------------------------------------------------------------- */
static mhxx_job_stack_alloc_result mhxx_job_stack_alloc_no_result(
    mhxx_native_status status,
    uint32_t blocked_original_va,
    void *pending_storage,
    size_t pending_storage_bytes,
    size_t pending_storage_alignment,
    uint8_t pending_owned)
{
    mhxx_job_stack_alloc_result result = {0};

    result.status = status;
    result.has_result = 0u;
    result.provided = 0u;
    result.pending_owned = pending_owned;
    result.reserved0 = 0u;
    result.blocked_original_va = blocked_original_va;
    result.pending_storage = pending_storage;
    result.pending_storage_bytes = pending_storage_bytes;
    result.pending_storage_alignment = pending_storage_alignment;
    return result;
}

static mhxx_job_stack_alloc_result mhxx_job_stack_alloc_complete(
    uint8_t provided)
{
    mhxx_job_stack_alloc_result result = {0};

    result.status = MHXX_NATIVE_STATUS_COMPLETE;
    result.has_result = 1u;
    result.provided = provided;
    return result;
}

mhxx_job_stack_alloc_result mhxx_job_stack_allocate(
    mhxx_job_stack *stack,
    uint32_t requested_bytes,
    const mhxx_job_stack_alloc_env *env)
{
    const mhxx_job_stack_allocator *allocator;
    mhxx_job_stack_alloc_request request;
    mhxx_job_stack_alloc_reply reply;
    uint32_t expanded_bytes;

    /* Native invalid-self guard is a native domain refusal, not a claim about
     * any original readiness flag.  It runs before the source's first write. */
    if (stack == NULL || stack->identity != MHXX_JOB_STACK_IDENTITY) {
        return mhxx_job_stack_alloc_no_result(
            MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0u, NULL, 0u, 0u, 0u);
    }

    expanded_bytes = mhxx_job_stack_expanded_size(requested_bytes);
    /* 0x0012C510: store the expanded size at stack +0x08 BEFORE the allocator
     * slot at 0x00D858FC+0x14 is read.  No earlier stack.data access or
     * ownership preflight happens here. */
    stack->size = expanded_bytes;

    /* 0x0012C514: the live fixed slot 5 is missing.  The computed size stays
     * stored and the earlier stack.data pointer is untouched. */
    if (env == NULL || env->fixed_slot_5 == NULL) {
        return mhxx_job_stack_alloc_no_result(
            MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
            MHXX_JOB_STACK_ALLOC_SLOT_LOAD_VA, NULL, 0u, 0u, 0u);
    }
    allocator = env->fixed_slot_5;

    /* 0x0012C518: the live slot has no ops identity. */
    if (allocator->ops == NULL) {
        return mhxx_job_stack_alloc_no_result(
            MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
            MHXX_JOB_STACK_ALLOC_OPS_LOAD_VA, NULL, 0u, 0u, 0u);
    }
    /* 0x0012C51C: the ops table has no ALLOCATE leaf.  No dummy function or
     * zero-argument fallback is substituted. */
    if (allocator->ops->allocate == NULL) {
        return mhxx_job_stack_alloc_no_result(
            MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
            MHXX_JOB_STACK_ALLOC_ALLOC_LOAD_VA, NULL, 0u, 0u, 0u);
    }

    /* Source call: ALLOCATE(allocator, expanded_bytes, 4096), no type id.  The
     * request keeps both the original source words and the actual raw-byte
     * native capacity/alignment.  This is stack storage, not sizeof(worker). */
    request = (mhxx_job_stack_alloc_request){0};
    request.requested_bytes = requested_bytes;
    request.expanded_bytes = expanded_bytes;
    request.original_alignment = MHXX_JOB_STACK_ALIGNMENT;
    request.native_capacity = (size_t)expanded_bytes;
    request.native_alignment = (size_t)MHXX_JOB_STACK_ALIGNMENT;

    reply = allocator->ops->allocate(allocator->environment, &request);

    /* Native status and has_result are checked BEFORE any NULL/storage access.
     * A non-COMPLETE provider status is preserved, and any provided ownership
     * metadata remains pending; it is never auto-freed or assigned to the
     * stack. */
    if (reply.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_job_stack_alloc_no_result(
            reply.status, MHXX_JOB_STACK_ALLOC_CALL_VA, reply.storage,
            reply.storage_bytes, reply.storage_alignment,
            reply.ownership_proven);
    }
    if (reply.has_result == 0u) {
        return mhxx_job_stack_alloc_no_result(
            MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
            MHXX_JOB_STACK_ALLOC_RESULT_VA, reply.storage,
            reply.storage_bytes, reply.storage_alignment,
            reply.ownership_proven);
    }

    /* 0x0012C528/52C: the source stores R0 at stack +0x04 and returns
     * R0 != NULL.  A NULL reply is the legitimate source bool 0 (including an
     * expanded size of 0); no NULL dereference exists at 0x0012C4F0. */
    if (reply.storage == NULL) {
        stack->data = NULL;
        stack->capacity = 0u;
        stack->alignment = 0u;
        stack->owned = 0u;
        return mhxx_job_stack_alloc_complete(0u);
    }

    /* A non-NULL source store is committed only after the ownership proof,
     * capacity and real 4096 alignment are all present.  Otherwise return an
     * INCOMPLETE with the provider's pending ownership metadata, never a fake
     * source bool 0 or 1 and never an assignment to stack.data. */
    if (reply.ownership_proven == 0u ||
        reply.storage_bytes < (size_t)expanded_bytes ||
        reply.storage_alignment < (size_t)MHXX_JOB_STACK_ALIGNMENT ||
        ((uintptr_t)reply.storage % (uintptr_t)MHXX_JOB_STACK_ALIGNMENT) != 0u) {
        return mhxx_job_stack_alloc_no_result(
            MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
            MHXX_JOB_STACK_ALLOC_RESULT_VA, reply.storage,
            reply.storage_bytes, reply.storage_alignment,
            reply.ownership_proven);
    }

    /* 0x0012C52C/530: store the actual non-NULL pointer, then the source bool
     * is 1.  The stack now owns the raw bytes; capacity/alignment are the
     * provider's actual native metadata. */
    stack->data = (uint8_t *)reply.storage;
    stack->capacity = reply.storage_bytes;
    stack->alignment = reply.storage_alignment;
    stack->owned = 1u;
    return mhxx_job_stack_alloc_complete(1u);
}
