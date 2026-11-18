/* Native control-flow form of the sFesta worker guard and event VALUE-pair
 * bodies:
 *   0x002E4FC8 / 0x002E507C  recursive guard enter / leave
 *   0x0012FAD4 / 0x0012FAFC  gate fast lock / gate slow lock
 *   0x0012EF14               gate wake/release
 *   0x002E3E3C               event VALUE-pair constructor
 *   0x002E5AD8               event wait
 *   0x0012D9C8               event signal
 *   0x0012EEB0               event clear
 *
 * WHAT THIS IS
 *   Ordinary native C over the typed job_worker state.  The source gate word
 *   is a real C11 atomic u32; the source owner/depth words are separate C11
 *   atomics; the two event slots are source VALUE pairs of two u32 words, not
 *   native event handles.  No source VA is loaded at runtime, no vptr or MFP is
 *   decoded, and no guest memory/register/ABI blob exists.
 *
 * THE GENUINELY UNRESTORED LEAF
 *   All blocking/wakeup in these bodies goes through SVC 0x22 (the stub at
 *   0x0012F828, SVC instruction at 0x0012F834).  This slice does NOT provide a
 *   production Vita kernel wait/wake backend.  It exposes two typed, separate
 *   native provider leaves:
 *       wait_if_signed_less(domain, word, threshold)
 *       wake(domain, word, count)
 *   The recovered call sites use wait threshold 0 and wake count 1 or -1 (all
 *   waiters); the SVC timeout argument is zero/infinite, so no finite native
 *   clock is needed.  A missing env/slot/ops/leaf returns native
 *   CALLBACK_INCOMPLETE with the exact source BL site in blocked_original_va,
 *   AFTER earlier source stores and held gates are preserved.  The leaf never
 *   rolls back and never releases a guard on failure.  A provider COMPLETE
 *   means the actual wait/wake operation completed, never a default success.
 *   The binding object and its ops/domain are borrowed and must outlive the
 *   call; the slot is read fresh at each original SVC, not cached for a whole
 *   body.
 *
 * MEMORY-MODEL ADAPTATION (Vita multicore)
 *   The source does not claim a DMB and this slice does not claim one.  To make
 *   the same accesses race-free in C11, owner/depth metadata uses separate
 *   relaxed atomic loads/stores (never fetch-add, never a stronger RMW), the
 *   gate lock CAS acquires and the gate wake negation releases so protected
 *   data is ordered, and event state loads acquire / stores release.  This is a
 *   target memory-model adaptation, not a new source mutex, not a source race
 *   correction, and not an extra owner check/clamp/repair.  The gate word
 *   remains the only source lock; no SceMutex/SceUID/clock is invented.
 *
 * GUARD IDENTITY
 *   The source reads TPIDRURO and compares it with guard+4.  Native identity is
 *   the address of a real _Thread_local tag (stable per thread), not a numeric
 *   fake id and not a mapping of any source TLS VA.  The owner field is an
 *   atomic native pointer.  The source TLS read is performed twice (before the
 *   gate and after acquiring it) exactly as the original does, even though the
 *   native tag address is stable.
 */
#ifndef MHXX_RECOMPILED_WORKER_SYNC_H
#define MHXX_RECOMPILED_WORKER_SYNC_H

/* stdint.h first: VitaSDK's <stdatomic.h> spells its lock-free helpers with
 * int_least8_t and does not include <stdint.h> itself, so the reverse order is a
 * hard compile error under arm-vita-eabi (measured: unknown type name
 * 'int_least8_t').  Order only -- no semantic change. */
#include <stdint.h>
#include <stdatomic.h>

#include "job_worker.h"
#include "svc_platform.h"

/* Provenance only.  Never host pointers, never runtime address loads. */
#define MHXX_JOB_GUARD_ENTER_VA 0x002E4FC8u
#define MHXX_JOB_GUARD_LEAVE_VA 0x002E507Cu
#define MHXX_JOB_GATE_LOCK_FAST_VA 0x0012FAD4u
#define MHXX_JOB_GATE_LOCK_SLOW_VA 0x0012FAFCu
#define MHXX_JOB_GATE_WAKE_VA 0x0012EF14u
#define MHXX_JOB_EVENT_INIT_VA 0x002E3E3Cu
#define MHXX_JOB_EVENT_WAIT_VA 0x002E5AD8u
#define MHXX_JOB_EVENT_SIGNAL_VA 0x0012D9C8u
#define MHXX_JOB_EVENT_CLEAR_VA 0x0012EEB0u

/* The genuine unrestored SVC 0x22 leaf and the exact original BL sites used in
 * blocked_original_va when the native provider is unbound. */
#define MHXX_NATIVE_ARBITER_SVC_VA 0x0012F834u
#define MHXX_JOB_GATE_WAIT_CALL_VA 0x0012FB80u
#define MHXX_JOB_GATE_WAKE_CALL_VA 0x0012EF58u
#define MHXX_JOB_EVENT_WAIT_MANUAL_CALL_VA 0x002E5B30u
#define MHXX_JOB_EVENT_WAIT_CALL_VA 0x002E5B8Cu
#define MHXX_JOB_EVENT_SIGNAL_ONE_CALL_VA 0x0012DA70u
#define MHXX_JOB_EVENT_SIGNAL_ALL_CALL_VA 0x0012DA30u

/* Source state-bit values.  These are 32-bit bit patterns: -1 is 0xFFFFFFFF
 * and -2 is 0xFFFFFFFE; 0 is one-shot set, 1 is manual/sticky set. */
#define MHXX_JOB_EVENT_STATE_ONESHOT_SET 0x00000000u
#define MHXX_JOB_EVENT_STATE_MANUAL_SET 0x00000001u
#define MHXX_JOB_EVENT_STATE_MANUAL_CLEAR 0xFFFFFFFEu
#define MHXX_JOB_EVENT_STATE_ONESHOT_CLEAR 0xFFFFFFFFu

/* Two separate native provider leaves.  They are the only unrestored platform
 * operations in this module; both return native status only (never a source
 * R0, handle or clock value).  domain is opaque native platform context. */
typedef mhxx_native_status (*mhxx_native_wait_if_signed_less_fn)(
    void *domain, _Atomic uint32_t *word, int32_t threshold);
typedef mhxx_native_status (*mhxx_native_wake_fn)(
    void *domain, _Atomic uint32_t *word, int32_t count);

typedef struct mhxx_native_arbiter_ops {
    mhxx_native_wait_if_signed_less_fn wait_if_signed_less;
    mhxx_native_wake_fn wake;
} mhxx_native_arbiter_ops;

/* One typed native platform binding.  The binding, its ops table and domain
 * are borrowed and must outlive every call that can reach the leaf. */
typedef struct mhxx_native_arbiter {
    const mhxx_native_arbiter_ops *ops;
    void *domain;
} mhxx_native_arbiter;

/* The caller-owned slot is read freshly at each original SVC.  The caller may
 * update it between provider calls on the same thread, but must not replace it
 * concurrently during a call; the binding it selects must outlive the call. */
typedef struct mhxx_native_arbiter_env {
    const mhxx_native_arbiter *const *slot;
} mhxx_native_arbiter_env;

/* Every field is defined on every return.  blocked_original_va is the exact
 * source BL site that could not be completed, or 0 for a native precondition
 * refusal outside the original input domain. */
typedef struct mhxx_native_sync_result {
    mhxx_native_status status;
    uint32_t blocked_original_va;
} mhxx_native_sync_result;

/* Recovered 0x002E4FC8.  Reads the native thread identity, compares it with
 * guard->owner, and only when different calls the full gate lock, re-reads the
 * thread identity and stores it.  It then loads guard->depth, adds one with
 * u32 wrap and stores it as a separate relaxed operation (no fetch-add).  It
 * never clamps, repairs or checks owner/depth. */
mhxx_native_sync_result mhxx_job_guard_enter(
    mhxx_job_worker_atomic_block *guard,
    const mhxx_native_arbiter_env *env);

/* Recovered 0x002E507C.  Subtracts one from guard->depth with u32 wrap and
 * stores it; when the result is nonzero it is done.  Otherwise it stores NULL
 * owner and calls the full gate wake/release.  There is deliberately no owner
 * check, clamp, repair or cleanup on failure. */
mhxx_native_sync_result mhxx_job_guard_leave(
    mhxx_job_worker_atomic_block *guard,
    const mhxx_native_arbiter_env *env);

/* Recovered 0x0012FAD4 + 0x0012FAFC.  Full signed-state gate lock:
 *   - the fast path CASes a positive word v to 0-v and acquires on success;
 *   - the slow path keeps the exact source loops: a negative word has one
 *     subtracted and is then waited on, and after each wake a positive word is
 *     CASed to 1-v (not the fast 0-v), otherwise it waits again.  A zero word
 *     is a source busy-spin with no fabricated yield or budget.
 * The gate word itself is the lock; no OS mutex is created. */
mhxx_native_sync_result mhxx_job_gate_lock(
    _Atomic uint32_t *word,
    const mhxx_native_arbiter_env *env);

/* Recovered 0x0012EF14.  Atomically negates the gate word (the source release),
 * and iff the new signed value is greater than 1 calls wake(domain, word, 1).
 * The negation is committed even when the provider leaf is unbound; in that
 * case the result is INCOMPLETE at the exact source BL site and no rollback or
 * second release is performed. */
mhxx_native_sync_result mhxx_job_gate_wake(
    _Atomic uint32_t *word,
    const mhxx_native_arbiter_env *env);

/* Recovered 0x002E3E3C.  Writes the per-event gate 1 FIRST and then the state
 * bit pattern SECOND: flag != 0 selects -2 (0xFFFFFFFE, manual/sticky clear),
 * flag == 0 selects -1 (0xFFFFFFFF, one-shot clear).  It is a VALUE-pair
 * initialization, not native event creation and not eventReady.  The slot must
 * already be an initialized C11-atomic pair (the worker constructor does that).
 */
mhxx_native_status mhxx_job_event_construct(
    mhxx_job_worker_event_slot *event, int flag);

/* Recovered 0x002E5AD8.  Reads the state and branches on the exact bit pattern:
 *   -2 (manual clear)  wait once with threshold 0 and return without recheck;
 *   -1 (one-shot clear) wait once with threshold 0 and re-read;
 *    0 (one-shot set)  CAS 0 to -1; success returns, failure waits and re-reads;
 *    1 (manual set)    return;
 *   other              wait once with threshold 0 and re-read.
 * A wait is one provider wait; it is never a backend loop until the value
 * changes.  A missing provider returns INCOMPLETE at the matching source BL
 * site, preserving all earlier state. */
mhxx_native_sync_result mhxx_job_event_wait(
    mhxx_job_worker_event_slot *event,
    const mhxx_native_arbiter_env *env);

/* Recovered 0x0012D9C8.  Reads the state twice exactly as the source does:
 *   first load -1 -> ordinary atomic store 0, then wake count 1;
 *   second load -2 -> lock the event gate, store state 1, wake ALL (count -1),
 *                     then release/wake the event gate;
 *   any other value -> return.
 * The gate is not released when the wake-all leaf is unbound; that stop is at
 * the source point after the state store and preserves the held gate. */
mhxx_native_sync_result mhxx_job_event_signal(
    mhxx_job_worker_event_slot *event,
    const mhxx_native_arbiter_env *env);

/* Recovered 0x0012EEB0.  Reads the state twice exactly as the source does:
 *   first load 1 -> lock the event gate, ordinary atomic store -2, release;
 *   second load 0 -> ordinary atomic store -1 (no CAS/expected-value check);
 *   any other value -> return.
 * The state store and gate release are separate source effects; a missing
 * release leaf stops after the store and does not invent a second release. */
mhxx_native_sync_result mhxx_job_event_clear(
    mhxx_job_worker_event_slot *event,
    const mhxx_native_arbiter_env *env);

#endif /* MHXX_RECOMPILED_WORKER_SYNC_H */
