/* Native bodies for the recovered sFesta worker guard/gate/event VALUE-pair
 * functions.  See worker_sync.h for the full provenance, memory-model and
 * unrestored-leaf statement.  This file contains only ordinary native C: no
 * original address is executed, loaded as data, cast to a pointer or used to
 * select code.  The source VAs below are comments and diagnostic provenance
 * words only.
 */
/* stdint.h before the project header: VitaSDK's <stdatomic.h> (pulled in by
 * worker_sync.h) spells its lock-free helpers with int_least8_t and does not
 * include <stdint.h> itself, so this TU stays correct regardless of the
 * header's own include order. */
#include <stdint.h>

#include "worker_sync.h"

/* Real per-thread native identity.  Its address is stable for the lifetime of
 * the thread and is the only value stored in guard->owner.  This is not a
 * numeric source id and is not mapped from any source TLS VA. */
static _Thread_local uint8_t mhxx_job_guard_owner_tag;

static void *mhxx_job_guard_self(void)
{
    return &mhxx_job_guard_owner_tag;
}

static mhxx_native_sync_result mhxx_job_sync_complete(void)
{
    mhxx_native_sync_result result = {0};

    result.status = MHXX_NATIVE_STATUS_COMPLETE;
    result.blocked_original_va = 0u;
    return result;
}

static mhxx_native_sync_result mhxx_job_sync_blocked(
    mhxx_native_status status, uint32_t blocked_original_va)
{
    mhxx_native_sync_result result = {0};

    result.status = status;
    result.blocked_original_va = blocked_original_va;
    return result;
}

/* The CURRENT arbiter binding slot is read at each original SVC.  A missing
 * slot/binding/ops table is an unbound leaf, not a default success. */
static const mhxx_native_arbiter *mhxx_job_arbiter_current(
    const mhxx_native_arbiter_env *env)
{
    const mhxx_native_arbiter *binding;

    if (env == NULL || env->slot == NULL) {
        return NULL;
    }
    binding = *env->slot;
    if (binding == NULL || binding->ops == NULL) {
        return NULL;
    }
    return binding;
}

/* One source SVC 0x22 wait.  The caller may loop/re-read at source level; this
 * helper never loops until the word changes. */
static mhxx_native_sync_result mhxx_job_arbiter_wait(
    const mhxx_native_arbiter_env *env,
    _Atomic uint32_t *word,
    int32_t threshold,
    uint32_t blocked_original_va)
{
    const mhxx_native_arbiter *binding = mhxx_job_arbiter_current(env);
    mhxx_native_status status;

    if (binding == NULL || binding->ops->wait_if_signed_less == NULL) {
        return mhxx_job_sync_blocked(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                     blocked_original_va);
    }
    status = binding->ops->wait_if_signed_less(binding->domain, word,
                                               threshold);
    if (status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_job_sync_blocked(status, blocked_original_va);
    }
    return mhxx_job_sync_complete();
}

/* One source SVC 0x22 wake.  COMPLETE means the provider really completed the
 * wake, never a default success. */
static mhxx_native_sync_result mhxx_job_arbiter_wake(
    const mhxx_native_arbiter_env *env,
    _Atomic uint32_t *word,
    int32_t count,
    uint32_t blocked_original_va)
{
    const mhxx_native_arbiter *binding = mhxx_job_arbiter_current(env);
    mhxx_native_status status;

    if (binding == NULL || binding->ops->wake == NULL) {
        return mhxx_job_sync_blocked(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                     blocked_original_va);
    }
    status = binding->ops->wake(binding->domain, word, count);
    if (status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_job_sync_blocked(status, blocked_original_va);
    }
    return mhxx_job_sync_complete();
}

/* 0x0012FAFC..0x0012FBB0: the source slow lock.  The control flow mirrors the
 * four source loops:
 *   12FB08  load; if signed v < 0, CAS v -> v-1 (waiting count) and go wait;
 *   12FB38  load; if signed v <= 0 go back to 12FB08; else CAS v -> 0-v;
 *   12FB64  one source wait; 12FB88 reload;
 *   12FB8C  if signed v > 0 CAS v -> 1-v and return, else wait again.
 * A zero word is a genuine source busy-spin (no yield/budget is fabricated).
 */
static mhxx_native_sync_result mhxx_job_gate_slow_lock(
    _Atomic uint32_t *word,
    const mhxx_native_arbiter_env *env)
{
    for (;;) {
        uint32_t v = atomic_load_explicit(word, memory_order_relaxed);

        if ((int32_t)v < 0) {
            uint32_t want = v - 1u;
            if (!atomic_compare_exchange_weak_explicit(
                    word, &v, want,
                    memory_order_relaxed, memory_order_relaxed)) {
                continue;
            }

            for (;;) {
                mhxx_native_sync_result wait_result =
                    mhxx_job_arbiter_wait(env, word, 0,
                                          MHXX_JOB_GATE_WAIT_CALL_VA);
                if (wait_result.status != MHXX_NATIVE_STATUS_COMPLETE) {
                    return wait_result;
                }

                for (;;) {
                    v = atomic_load_explicit(word, memory_order_relaxed);
                    if ((int32_t)v > 0) {
                        uint32_t want_after_wake = 1u - v;
                        if (atomic_compare_exchange_weak_explicit(
                                word, &v, want_after_wake,
                                memory_order_acquire, memory_order_relaxed)) {
                            return mhxx_job_sync_complete();
                        }
                        continue;
                    }
                    break;
                }
            }
        }

        for (;;) {
            v = atomic_load_explicit(word, memory_order_relaxed);
            if ((int32_t)v <= 0) {
                break;
            }
            {
                uint32_t want = 0u - v;
                if (atomic_compare_exchange_weak_explicit(
                        word, &v, want,
                        memory_order_acquire, memory_order_relaxed)) {
                    return mhxx_job_sync_complete();
                }
            }
        }
    }
}

/* 0x0012FAD4..0x0012FAF0: fast positive CAS v -> -v.  The signed <= 0 decision
 * sends zero and negative words to the full slow path. */
mhxx_native_sync_result mhxx_job_gate_lock(
    _Atomic uint32_t *word,
    const mhxx_native_arbiter_env *env)
{
    if (word == NULL) {
        return mhxx_job_sync_blocked(MHXX_NATIVE_STATUS_INVALID_PRECONDITION,
                                     0u);
    }

    for (;;) {
        uint32_t v = atomic_load_explicit(word, memory_order_relaxed);
        if ((int32_t)v <= 0) {
            return mhxx_job_gate_slow_lock(word, env);
        }
        {
            uint32_t want = 0u - v;
            if (atomic_compare_exchange_weak_explicit(
                    word, &v, want,
                    memory_order_acquire, memory_order_relaxed)) {
                return mhxx_job_sync_complete();
            }
        }
    }
}

/* 0x0012EF14..0x0012EF60: atomically negate the gate word.  The source compares
 * the new signed value with 1 and only wakes one when it is greater than 1. */
mhxx_native_sync_result mhxx_job_gate_wake(
    _Atomic uint32_t *word,
    const mhxx_native_arbiter_env *env)
{
    uint32_t old;
    uint32_t new_value;

    if (word == NULL) {
        return mhxx_job_sync_blocked(MHXX_NATIVE_STATUS_INVALID_PRECONDITION,
                                     0u);
    }

    old = atomic_load_explicit(word, memory_order_relaxed);
    for (;;) {
        new_value = 0u - old;
        if (atomic_compare_exchange_weak_explicit(
                word, &old, new_value,
                memory_order_release, memory_order_relaxed)) {
            break;
        }
    }

    if ((int32_t)new_value > 1) {
        return mhxx_job_arbiter_wake(env, word, 1,
                                     MHXX_JOB_GATE_WAKE_CALL_VA);
    }
    return mhxx_job_sync_complete();
}

/* 0x002E4FC8..0x002E4FFC: recursive guard enter.  The TLS identity is read,
 * compared with the owner, and (only when different) re-read after the gate
 * lock and stored.  Depth is a separate load/add/store with u32 wrap.  No
 * fetch-add, owner clamp/repair or extra check is introduced. */
mhxx_native_sync_result mhxx_job_guard_enter(
    mhxx_job_worker_atomic_block *guard,
    const mhxx_native_arbiter_env *env)
{
    void *self;
    uint32_t depth;
    mhxx_native_sync_result result;

    if (guard == NULL) {
        return mhxx_job_sync_blocked(MHXX_NATIVE_STATUS_INVALID_PRECONDITION,
                                     0u);
    }

    self = mhxx_job_guard_self();
    if (atomic_load_explicit(&guard->owner, memory_order_relaxed) != self) {
        result = mhxx_job_gate_lock(&guard->word, env);
        if (result.status != MHXX_NATIVE_STATUS_COMPLETE) {
            return result;
        }
        atomic_store_explicit(&guard->owner, mhxx_job_guard_self(),
                              memory_order_relaxed);
    }

    depth = atomic_load_explicit(&guard->depth, memory_order_relaxed);
    atomic_store_explicit(&guard->depth, depth + 1u, memory_order_relaxed);
    return mhxx_job_sync_complete();
}

/* 0x002E507C..0x002E5098: recursive guard leave.  The source subtracts one and
 * stores it, then only at zero clears owner and calls the gate release.  There
 * is deliberately no owner check, underflow clamp/repair, rollback or cleanup
 * on a failed release. */
mhxx_native_sync_result mhxx_job_guard_leave(
    mhxx_job_worker_atomic_block *guard,
    const mhxx_native_arbiter_env *env)
{
    uint32_t depth;

    if (guard == NULL) {
        return mhxx_job_sync_blocked(MHXX_NATIVE_STATUS_INVALID_PRECONDITION,
                                     0u);
    }

    depth = atomic_load_explicit(&guard->depth, memory_order_relaxed);
    depth = depth - 1u;
    atomic_store_explicit(&guard->depth, depth, memory_order_relaxed);
    if (depth != 0u) {
        return mhxx_job_sync_complete();
    }

    atomic_store_explicit(&guard->owner, NULL, memory_order_relaxed);
    return mhxx_job_gate_wake(&guard->word, env);
}

/* 0x002E3E3C..0x002E3E6C: gate 1 first, then the state bit pattern. */
mhxx_native_status mhxx_job_event_construct(
    mhxx_job_worker_event_slot *event, int flag)
{
    if (event == NULL) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }

    atomic_store_explicit(&event->gate, 1u, memory_order_relaxed);
    atomic_store_explicit(&event->state_bits,
                          (flag != 0)
                              ? MHXX_JOB_EVENT_STATE_MANUAL_CLEAR
                              : MHXX_JOB_EVENT_STATE_ONESHOT_CLEAR,
                          memory_order_release);
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x002E5AD8..0x002E5B9C: event wait.  Each source-level wait is one provider
 * call; the outer loop is the source state re-read, not a backend loop. */
mhxx_native_sync_result mhxx_job_event_wait(
    mhxx_job_worker_event_slot *event,
    const mhxx_native_arbiter_env *env)
{
    if (event == NULL) {
        return mhxx_job_sync_blocked(MHXX_NATIVE_STATUS_INVALID_PRECONDITION,
                                     0u);
    }

    for (;;) {
        uint32_t state = atomic_load_explicit(&event->state_bits,
                                              memory_order_acquire);

        if (state == MHXX_JOB_EVENT_STATE_MANUAL_CLEAR) {
            /* -2: one wait, then return without rechecking/consuming. */
            return mhxx_job_arbiter_wait(env, &event->state_bits, 0,
                                         MHXX_JOB_EVENT_WAIT_MANUAL_CALL_VA);
        }
        if (state == MHXX_JOB_EVENT_STATE_ONESHOT_CLEAR) {
            /* -1: one wait, then re-read. */
            mhxx_native_sync_result result =
                mhxx_job_arbiter_wait(env, &event->state_bits, 0,
                                      MHXX_JOB_EVENT_WAIT_CALL_VA);
            if (result.status != MHXX_NATIVE_STATUS_COMPLETE) {
                return result;
            }
            continue;
        }
        if (state == MHXX_JOB_EVENT_STATE_ONESHOT_SET) {
            /* 0: CAS 0 -> -1.  The source CAS retry loops on the state word
             * only; a nonzero observed value becomes the wait path. */
            uint32_t expected = MHXX_JOB_EVENT_STATE_ONESHOT_SET;
            for (;;) {
                if (atomic_compare_exchange_weak_explicit(
                        &event->state_bits, &expected,
                        MHXX_JOB_EVENT_STATE_ONESHOT_CLEAR,
                        memory_order_acquire, memory_order_acquire)) {
                    return mhxx_job_sync_complete();
                }
                if (expected != MHXX_JOB_EVENT_STATE_ONESHOT_SET) {
                    break;
                }
            }
            {
                mhxx_native_sync_result result =
                    mhxx_job_arbiter_wait(env, &event->state_bits, 0,
                                          MHXX_JOB_EVENT_WAIT_CALL_VA);
                if (result.status != MHXX_NATIVE_STATUS_COMPLETE) {
                    return result;
                }
            }
            continue;
        }
        if (state == MHXX_JOB_EVENT_STATE_MANUAL_SET) {
            return mhxx_job_sync_complete();
        }
        /* Any other bit pattern: one wait, then re-read. */
        {
            mhxx_native_sync_result result =
                mhxx_job_arbiter_wait(env, &event->state_bits, 0,
                                      MHXX_JOB_EVENT_WAIT_CALL_VA);
            if (result.status != MHXX_NATIVE_STATUS_COMPLETE) {
                return result;
            }
        }
        continue;
    }
}

/* 0x0012D9C8..0x0012DA40: two source state reads, then the exact signal path. */
mhxx_native_sync_result mhxx_job_event_signal(
    mhxx_job_worker_event_slot *event,
    const mhxx_native_arbiter_env *env)
{
    uint32_t state;

    if (event == NULL) {
        return mhxx_job_sync_blocked(MHXX_NATIVE_STATUS_INVALID_PRECONDITION,
                                     0u);
    }

    state = atomic_load_explicit(&event->state_bits, memory_order_acquire);
    if (state == MHXX_JOB_EVENT_STATE_ONESHOT_CLEAR) {
        atomic_store_explicit(&event->state_bits,
                              MHXX_JOB_EVENT_STATE_ONESHOT_SET,
                              memory_order_release);
        return mhxx_job_arbiter_wake(env, &event->state_bits, 1,
                                     MHXX_JOB_EVENT_SIGNAL_ONE_CALL_VA);
    }

    state = atomic_load_explicit(&event->state_bits, memory_order_acquire);
    if (state == MHXX_JOB_EVENT_STATE_MANUAL_CLEAR) {
        mhxx_native_sync_result result;

        result = mhxx_job_gate_lock(&event->gate, env);
        if (result.status != MHXX_NATIVE_STATUS_COMPLETE) {
            return result;
        }
        atomic_store_explicit(&event->state_bits,
                              MHXX_JOB_EVENT_STATE_MANUAL_SET,
                              memory_order_release);
        result = mhxx_job_arbiter_wake(env, &event->state_bits, -1,
                                       MHXX_JOB_EVENT_SIGNAL_ALL_CALL_VA);
        if (result.status != MHXX_NATIVE_STATUS_COMPLETE) {
            /* Source would not reach the gate release; keep it held. */
            return result;
        }
        return mhxx_job_gate_wake(&event->gate, env);
    }

    return mhxx_job_sync_complete();
}

/* 0x0012EEB0..0x0012EF10: two source state reads, then the exact clear path. */
mhxx_native_sync_result mhxx_job_event_clear(
    mhxx_job_worker_event_slot *event,
    const mhxx_native_arbiter_env *env)
{
    uint32_t state;

    if (event == NULL) {
        return mhxx_job_sync_blocked(MHXX_NATIVE_STATUS_INVALID_PRECONDITION,
                                     0u);
    }

    state = atomic_load_explicit(&event->state_bits, memory_order_acquire);
    if (state == MHXX_JOB_EVENT_STATE_MANUAL_SET) {
        mhxx_native_sync_result result;

        result = mhxx_job_gate_lock(&event->gate, env);
        if (result.status != MHXX_NATIVE_STATUS_COMPLETE) {
            return result;
        }
        atomic_store_explicit(&event->state_bits,
                              MHXX_JOB_EVENT_STATE_MANUAL_CLEAR,
                              memory_order_release);
        return mhxx_job_gate_wake(&event->gate, env);
    }

    state = atomic_load_explicit(&event->state_bits, memory_order_acquire);
    if (state == MHXX_JOB_EVENT_STATE_ONESHOT_SET) {
        atomic_store_explicit(&event->state_bits,
                              MHXX_JOB_EVENT_STATE_ONESHOT_CLEAR,
                              memory_order_release);
    }
    return mhxx_job_sync_complete();
}
