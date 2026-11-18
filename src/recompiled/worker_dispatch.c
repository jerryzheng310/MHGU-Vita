/* Native bodies for the recovered sFesta worker dispatch/submit/entry bodies.
 * See worker_dispatch.h for the full provenance and scope statement.  This file
 * contains only ordinary native C: no original address is executed, loaded as
 * data, cast to a pointer or used to select code.  The source VAs below are
 * comments and diagnostic provenance words only.
 */
/* stdint.h before the project header: VitaSDK's <stdatomic.h> (pulled in by
 * worker_dispatch.h) needs int_least8_t and does not include <stdint.h> itself,
 * so this TU stays correct regardless of the header's own include order. */
#include <stdint.h>

#include "worker_dispatch.h"

static mhxx_job_worker_dispatch_result mhxx_job_worker_dispatch_complete(void)
{
    mhxx_job_worker_dispatch_result result = {0};

    result.status = MHXX_NATIVE_STATUS_COMPLETE;
    result.has_result = 1u;
    result.word = 0u;
    return result;
}

static mhxx_job_worker_dispatch_result mhxx_job_worker_dispatch_incomplete(
    mhxx_native_status status, uint32_t blocked_original_va)
{
    mhxx_job_worker_dispatch_result result = {0};

    result.status = status;
    result.has_result = 0u;
    result.word = 0u;
    result.blocked_original_va = blocked_original_va;
    return result;
}

static mhxx_job_worker_submit_result mhxx_job_worker_submit_complete(
    uint32_t word_low, uint32_t word_high)
{
    mhxx_job_worker_submit_result result = {0};

    result.status = MHXX_NATIVE_STATUS_COMPLETE;
    result.has_result = 1u;
    result.word_low = word_low;
    result.word_high = word_high;
    return result;
}

static mhxx_job_worker_submit_result mhxx_job_worker_submit_incomplete(
    mhxx_native_status status, uint32_t blocked_original_va)
{
    mhxx_job_worker_submit_result result = {0};

    result.status = status;
    result.has_result = 0u;
    result.word_low = 0u;
    result.word_high = 0u;
    result.blocked_original_va = blocked_original_va;
    return result;
}

/* Two separate 32-bit source word accesses, never one 64-bit atomic. */
static uint32_t mhxx_job_worker_counter_load(const _Atomic uint32_t *word)
{
    return atomic_load_explicit(word, memory_order_acquire);
}

static void mhxx_job_worker_counter_store(_Atomic uint32_t *word,
                                          uint32_t value)
{
    atomic_store_explicit(word, value, memory_order_release);
}

/* Exact source condition: signed byte at manager +0x10 OR signed byte at the
 * live global 0x00D3EDA4.  The two fields are read fresh on every call; this
 * helper is deliberately called again for the independent leave decision. */
static int mhxx_job_worker_lock_requested(
    const mhxx_job_worker_manager *manager,
    const mhxx_job_worker_env *env)
{
    int8_t manager_flag = (int8_t)atomic_load_explicit(
        &manager->owner_guard_flag, memory_order_relaxed);
    int8_t global_flag = (int8_t)atomic_load_explicit(
        env->global_owner_guard_flag, memory_order_relaxed);

    return (manager_flag | global_flag) != 0;
}

/* 0x008808D0..0x008809FC: full source dispatch loop. */
mhxx_job_worker_dispatch_result mhxx_job_worker_dispatch(
    mhxx_job_worker_manager *manager,
    mhxx_job_worker *worker,
    const mhxx_job_worker_env *env)
{
    const mhxx_native_arbiter_env *arbiter;
    mhxx_native_sync_result sync;

    if (manager == NULL || worker == NULL) {
        return mhxx_job_worker_dispatch_incomplete(
            MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0u);
    }
    arbiter = (env != NULL) ? env->arbiter : NULL;

    /* 0x0088DC/0x0088E0: signal events[1] FIRST, then read the stop byte. */
    sync = mhxx_job_event_signal(&worker->events[1], arbiter);
    if (sync.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_job_worker_dispatch_incomplete(
            sync.status, sync.blocked_original_va);
    }
    if (atomic_load_explicit(&worker->stop_byte, memory_order_acquire) != 0u) {
        return mhxx_job_worker_dispatch_complete();
    }

    for (;;) {
        /* 0x0088FC/0x008904: wait events[0], then clear events[0]. */
        sync = mhxx_job_event_wait(&worker->events[0], arbiter);
        if (sync.status != MHXX_NATIVE_STATUS_COMPLETE) {
            return mhxx_job_worker_dispatch_incomplete(
                sync.status, sync.blocked_original_va);
        }
        sync = mhxx_job_event_clear(&worker->events[0], arbiter);
        if (sync.status != MHXX_NATIVE_STATUS_COMPLETE) {
            return mhxx_job_worker_dispatch_incomplete(
                sync.status, sync.blocked_original_va);
        }

        for (;;) {
            uint32_t published_low;
            uint32_t published_high;
            uint32_t consumed_low;
            uint32_t consumed_high;
            mhxx_job_worker_task *selected;
            const mhxx_job_worker_task_binding *binding_snapshot;
            void *receiver;
            uint32_t arg;
            mhxx_native_status call_status;
            int requested;
            int leave_requested;

            /* 0x008910..0x008928: source load order is published low, then
             * published high, consumed low, consumed high; compare both 32-bit
             * halves with XOR exactly as the source does. */
            published_low =
                mhxx_job_worker_counter_load(&manager->published.low);
            published_high =
                mhxx_job_worker_counter_load(&manager->published.high);
            consumed_low =
                mhxx_job_worker_counter_load(&manager->consumed.low);
            consumed_high =
                mhxx_job_worker_counter_load(&manager->consumed.high);
            if (((consumed_low ^ published_low) |
                 (published_high ^ consumed_high)) == 0u) {
                break;
            }

            /* 0x00892C..0x00893C: read both conditions, enter only if OR is
             * nonzero.  A missing global view blocks at the global load. */
            if (env == NULL || env->global_owner_guard_flag == NULL) {
                return mhxx_job_worker_dispatch_incomplete(
                    MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                    MHXX_JOB_WORKER_DISPATCH_GLOBAL_FLAG_VA);
            }
            requested = mhxx_job_worker_lock_requested(manager, env);
            if (requested) {
                sync = mhxx_job_guard_enter(&manager->guard, arbiter);
                if (sync.status != MHXX_NATIVE_STATUS_COMPLETE) {
                    return mhxx_job_worker_dispatch_incomplete(
                        sync.status, sync.blocked_original_va);
                }
            }

            /* 0x008940..0x008968: source load order is consumed low/high, then
             * published low/high; increment consumed with 32-bit add/carry
             * only when consumed < published as an unsigned 64-bit pair. */
            consumed_low =
                mhxx_job_worker_counter_load(&manager->consumed.low);
            consumed_high =
                mhxx_job_worker_counter_load(&manager->consumed.high);
            published_low =
                mhxx_job_worker_counter_load(&manager->published.low);
            published_high =
                mhxx_job_worker_counter_load(&manager->published.high);

            selected = NULL;
            if ((consumed_high < published_high) ||
                (consumed_high == published_high &&
                 consumed_low < published_low)) {
                uint32_t next_low = consumed_low + 1u;
                uint32_t next_high =
                    consumed_high + ((next_low < consumed_low) ? 1u : 0u);

                mhxx_job_worker_counter_store(&manager->consumed.low,
                                              next_low);
                mhxx_job_worker_counter_store(&manager->consumed.high,
                                              next_high);
                selected = &manager->pending;
            }

            /* 0x00896C..0x00897C: independent re-read of the same two source
             * conditions for the leave; never a cached decision. */
            if (env == NULL || env->global_owner_guard_flag == NULL) {
                return mhxx_job_worker_dispatch_incomplete(
                    MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                    MHXX_JOB_WORKER_DISPATCH_LEAVE_FLAG_VA);
            }
            leave_requested = mhxx_job_worker_lock_requested(manager, env);
            if (leave_requested) {
                sync = mhxx_job_guard_leave(&manager->guard, arbiter);
                if (sync.status != MHXX_NATIVE_STATUS_COMPLETE) {
                    return mhxx_job_worker_dispatch_incomplete(
                        sync.status, sync.blocked_original_va);
                }
            }

            if (selected == NULL) {
                break;
            }

            /* 0x00898C..0x0089A0: snapshot the source binding pair, then clear
             * the task binding to ABSENT BEFORE invocation.  The native
             * binding is one immutable AOT pointer, not a source MFP pair. */
            binding_snapshot = atomic_load_explicit(
                &selected->binding, memory_order_acquire);
            atomic_store_explicit(&selected->binding, NULL,
                                  memory_order_release);
            if (binding_snapshot == NULL) {
                /* Source null member-call binding: skip call, clear self. */
                atomic_store_explicit(&selected->self, NULL,
                                      memory_order_release);
                continue;
            }

            /* 0x0089AC..0x0089C4: source reloads self and arg at the actual
             * call point, after the binding snapshot was taken. */
            receiver = atomic_load_explicit(&selected->self,
                                            memory_order_acquire);
            arg = atomic_load_explicit(&selected->arg, memory_order_acquire);

            if (binding_snapshot->invoke == NULL) {
                /* Present binding, missing compiled callee: consume happened,
                 * self is deliberately not cleared and nothing is rolled back. */
                return mhxx_job_worker_dispatch_incomplete(
                    MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                    MHXX_JOB_WORKER_DISPATCH_CALL_VA);
            }

            call_status = binding_snapshot->invoke(
                receiver, arg, binding_snapshot->environment);
            if (call_status != MHXX_NATIVE_STATUS_COMPLETE) {
                /* Native status propagates without rollback and without a fake
                 * source return; the source call did not complete. */
                return mhxx_job_worker_dispatch_incomplete(
                    call_status, MHXX_JOB_WORKER_DISPATCH_CALL_VA);
            }

            /* 0x0089CC: clear self unconditionally after a successful call,
             * even if the callback changed it. */
            atomic_store_explicit(&selected->self, NULL,
                                  memory_order_release);
        }

        /* 0x0089D4..0x0089E4: signal events[1] again, then re-read stop; a
         * zero stop loops to wait events[0], nonzero exits with source 0. */
        sync = mhxx_job_event_signal(&worker->events[1], arbiter);
        if (sync.status != MHXX_NATIVE_STATUS_COMPLETE) {
            return mhxx_job_worker_dispatch_incomplete(
                sync.status, sync.blocked_original_va);
        }
        if (atomic_load_explicit(&worker->stop_byte,
                                 memory_order_acquire) != 0u) {
            return mhxx_job_worker_dispatch_complete();
        }
    }
}

/* 0x00880A44..0x00880AC4: full source submit/publish. */
mhxx_job_worker_submit_result mhxx_job_worker_submit(
    mhxx_job_worker_manager *manager,
    mhxx_job_worker *worker,
    const mhxx_job_worker_task_binding *binding,
    uint32_t arg,
    const mhxx_job_worker_env *env)
{
    uint32_t old_low;
    uint32_t old_high;
    uint32_t new_low;
    uint32_t new_high;
    int requested;
    mhxx_native_sync_result sync;

    if (manager == NULL || worker == NULL) {
        return mhxx_job_worker_submit_incomplete(
            MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0u);
    }

    /* 0x008A60/0x008A64: read both source conditions BEFORE the guard. */
    if (env == NULL || env->global_owner_guard_flag == NULL) {
        return mhxx_job_worker_submit_incomplete(
            MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
            MHXX_JOB_WORKER_SUBMIT_GLOBAL_FLAG_VA);
    }
    requested = mhxx_job_worker_lock_requested(manager, env);
    if (requested) {
        sync = mhxx_job_guard_enter(&manager->guard, env->arbiter);
        if (sync.status != MHXX_NATIVE_STATUS_COMPLETE) {
            return mhxx_job_worker_submit_incomplete(
                sync.status, sync.blocked_original_va);
        }
    }

    /* 0x008A78/0x008A80: load the old published pair. */
    old_low = mhxx_job_worker_counter_load(&manager->published.low);
    old_high = mhxx_job_worker_counter_load(&manager->published.high);

    /* 0x008A84: store self FIRST. */
    atomic_store_explicit(&manager->pending.self, worker,
                          memory_order_release);

    /* 0x008A88/0x008A90: increment published 64-bit low/high with carry BEFORE
     * the binding pair is stored. */
    new_low = old_low + 1u;
    new_high = old_high + ((new_low < old_low) ? 1u : 0u);
    mhxx_job_worker_counter_store(&manager->published.low, new_low);
    mhxx_job_worker_counter_store(&manager->published.high, new_high);

    /* 0x008A94/0x008A98: store the source binding pair (native AOT pointer)
     * and the raw 32-bit arg; no preflight of target/binding. */
    atomic_store_explicit(&manager->pending.binding, binding,
                          memory_order_release);
    atomic_store_explicit(&manager->pending.arg, arg, memory_order_release);

    /* 0x008A9C/0x008AA8: independent re-read for leave.  If a source condition
     * changed, the guard is left held or released exactly as re-read; no
     * cleanup-finally and no imbalance correction is added. */
    if (env == NULL || env->global_owner_guard_flag == NULL) {
        return mhxx_job_worker_submit_incomplete(
            MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
            MHXX_JOB_WORKER_SUBMIT_LEAVE_FLAG_VA);
    }
    requested = mhxx_job_worker_lock_requested(manager, env);
    if (requested) {
        sync = mhxx_job_guard_leave(&manager->guard, env->arbiter);
        if (sync.status != MHXX_NATIVE_STATUS_COMPLETE) {
            return mhxx_job_worker_submit_incomplete(
                sync.status, sync.blocked_original_va);
        }
    }

    /* 0x008AB4/0x008AB8: source returns the old published pair in R0/R1. */
    return mhxx_job_worker_submit_complete(old_low, old_high);
}

/* 0x008813DC..0x0088140C: direct source entry thunk. */
mhxx_job_worker_dispatch_result mhxx_job_worker_entry(
    mhxx_job_worker *worker,
    const mhxx_job_worker_env *env)
{
    const mhxx_native_arbiter_env *arbiter;
    mhxx_native_sync_result sync;
    mhxx_job_worker_manager *manager;

    if (worker == NULL) {
        return mhxx_job_worker_dispatch_incomplete(
            MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0u);
    }
    arbiter = (env != NULL) ? env->arbiter : NULL;

    /* 0x008813E4..0x008813F0: enter and leave worker +0x38 guard.  These run
     * BEFORE the owner-slot load, so a later missing owner keeps the earlier
     * guard effects exactly as the source order does. */
    sync = mhxx_job_guard_enter(&worker->atomic_state, arbiter);
    if (sync.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_job_worker_dispatch_incomplete(
            sync.status, sync.blocked_original_va);
    }
    sync = mhxx_job_guard_leave(&worker->atomic_state, arbiter);
    if (sync.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_job_worker_dispatch_incomplete(
            sync.status, sync.blocked_original_va);
    }

    /* 0x008813F4/0x008813F8: reload the current owner pointer from the
     * 0x00D3EDB8 slot (the native env borrows that slot directly; there is no
     * extra 0x00D3EDA8 dereference). */
    if (env == NULL || env->owner_slot == NULL) {
        return mhxx_job_worker_dispatch_incomplete(
            MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
            MHXX_JOB_WORKER_ENTRY_OWNER_LOAD_VA);
    }
    manager = atomic_load_explicit(env->owner_slot, memory_order_acquire);
    if (manager == NULL) {
        /* A NULL owner value is a native invalid view, not a source vtable
         * lookup; the earlier guard writes are preserved. */
        return mhxx_job_worker_dispatch_incomplete(
            MHXX_NATIVE_STATUS_INVALID_PRECONDITION,
            MHXX_JOB_WORKER_ENTRY_OWNER_DEREF_VA);
    }

    /* 0x00881400..0x0088140C: the two owner classes both prove virtual +0x44
     * is the known 0x008808D0 body.  Call that compiled body directly; no
     * source vtable load, no typed whole-known-body callback. */
    return mhxx_job_worker_dispatch(manager, worker, env);
}
