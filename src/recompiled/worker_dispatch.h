/* Native control-flow form of the sFesta worker dispatch family:
 *   0x008808D0..0x008809FC  worker task dispatch loop
 *   0x00880A44..0x00880AC4  task submit/publish
 *   0x008813DC..0x0088140C  worker entry thunk
 *
 * WHAT THIS IS
 *   A borrowed native VIEW over the actual manager fields the three bodies
 *   touch, plus the typed source task and its ahead-of-time compiled binding.
 *   It is NOT a reconstruction of the whole Main class, not a vptr table, not
 *   an MFP/VA decoder, not a raw 0x44-byte object and not a source-address
 *   function pointer.  No source VA is loaded at runtime and no source vptr is
 *   dispatched.
 *
 * MANAGER VIEW
 *   Only the proven fields are present:
 *     guard (logical source +0x04), owner_guard_flag (+0x10, signed byte),
 *     published (+0x90 low / +0x94 high), consumed (+0x98 low / +0x9C high),
 *     pending embedded task (+0xAC).
 *   `owner_identity` is a native-only actual self pointer replacing the source
 *   object's first identity word (0x00881FF8 stores the source vptr there); it
 *   is never dispatched and never a source VA.  The same actual manager pointer
 *   is passed to 0x008815A0 and roots the JobOwner at 0x00882250 in the
 *   creator; the recovered count clamp is <=1, so no N=4 overlap, array stride
 *   or whole-Main state is introduced here.  No DTI/class-ready marker exists.
 *
 * COUNTERS
 *   Each 64-bit source counter is two separate _Atomic uint32_t words (low,
 *   high).  Increments are explicit 32-bit add-with-carry and stores; compare is
 *   unsigned 64-bit made from the two 32-bit words.  There is no _Atomic uint64_t,
 *   no libatomic wide operation, no host-wide cast and no fabricated atomicity
 *   stronger than the two source word accesses.
 *
 * TASK AND AOT BINDING
 *   The source logical task is 16 bytes: self/receiver, member-call binding,
 *   raw 32-bit argument.  Native stores self in an atomic native pointer,
 *   binding in an atomic pointer to an immutable compiled binding, and arg in
 *   an atomic u32, preserving the source's individual reads/stores while
 *   avoiding C11 data races.  NULL binding = ABSENT (the source null MFP).  A
 *   present binding whose `invoke` is NULL means the compiled callee is missing
 *   (MISSING, not ABSENT): the task may be consumed first and the native call
 *   then reports INCOMPLETE.  A binding must be created ahead of time with the
 *   actual native receiver subobject and typed function; no source MFP
 *   address/adjust/vflag word is decoded at runtime or serialized.  A relative
 *   source self root may be projected by the adapter closure held in the
 *   binding environment; it is never stored as receiver+original-byte-offset.
 *   The binding is borrowed until consumed (in-process static compiled bindings
 *   are preferred).  This generic binding boundary is only for the source
 *   dynamic member-call task; it does not wrap 0x008808D0, 0x008813DC or
 *   0x00880A44 themselves.  Target 0x001CC4A0 is NOT compiled in this batch, so
 *   no production binding and no fake Main are supplied here; a caller-owned
 *   fixture may later provide a synthetic compiled binding.
 *
 * SCOPE LIMITS
 *   0x008815A0 (thread-manager/OS-ready), 0x0012C74C (thread create), the full
 *   0x00881FF8 Main constructor, concrete task 0x001CC4A0 and any production
 *   quit/stop setter are NOT ported or claimed.  The caller fixture owns the
 *   actual stop-byte storage and may write it directly.  No thread creation,
 *   kernel object, clock, frame/iteration budget, cancel token or dummy Main is
 *   added.
 */
#ifndef MHXX_RECOMPILED_WORKER_DISPATCH_H
#define MHXX_RECOMPILED_WORKER_DISPATCH_H

/* stdint.h before stdatomic.h: VitaSDK's <stdatomic.h> needs int_least8_t and
 * does not include <stdint.h> itself (arm-vita-eabi hard error otherwise). */
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>

#include "job_worker.h"
#include "svc_platform.h"
#include "worker_sync.h"

/* Provenance only.  Never host pointers, never runtime address loads. */
#define MHXX_JOB_WORKER_DISPATCH_VA 0x008808D0u
#define MHXX_JOB_WORKER_SUBMIT_VA 0x00880A44u
#define MHXX_JOB_WORKER_ENTRY_VA 0x008813DCu
#define MHXX_JOB_WORKER_DISPATCH_GLOBAL_FLAG_VA 0x00880930u
#define MHXX_JOB_WORKER_DISPATCH_LEAVE_FLAG_VA 0x00880970u
#define MHXX_JOB_WORKER_DISPATCH_CALL_VA 0x008809C8u
#define MHXX_JOB_WORKER_SUBMIT_GLOBAL_FLAG_VA 0x00880A64u
#define MHXX_JOB_WORKER_SUBMIT_LEAVE_FLAG_VA 0x00880AA0u
#define MHXX_JOB_WORKER_ENTRY_OWNER_LOAD_VA 0x008813F8u
#define MHXX_JOB_WORKER_ENTRY_OWNER_DEREF_VA 0x008813FCu

/* Immutable ahead-of-time compiled task binding.  `invoke` is the actual typed
 * native function; `environment` is the creator-owned typed binding context
 * (which may contain the preprojected actual native receiver subobject).  A
 * NULL `invoke` is a present binding with a missing compiled callee, not an
 * absent binding.  The struct and environment are borrowed until the task is
 * consumed. */
typedef struct mhxx_job_worker_task_binding mhxx_job_worker_task_binding;

typedef struct mhxx_job_worker_task {
    _Atomic(void *) self;                          /* actual native receiver */
    _Atomic(const mhxx_job_worker_task_binding *) binding; /* NULL = ABSENT */
    _Atomic uint32_t arg;                          /* raw source 32-bit word */
} mhxx_job_worker_task;

struct mhxx_job_worker_task_binding {
    mhxx_native_status (*invoke)(void *receiver, uint32_t source_arg,
                                 void *binding_environment);
    void *environment;
};

/* Two separate source counter words.  No 64-bit atomic object exists. */
typedef struct mhxx_job_worker_counter {
    _Atomic uint32_t low;  /* source low word  */
    _Atomic uint32_t high; /* source high word */
} mhxx_job_worker_counter;

/* Borrowed native view over the actual manager fields used by the three
 * recovered bodies.  The caller owns this storage and initializes every atomic
 * before use; this module performs no whole-Main construction. */
typedef struct mhxx_job_worker_manager {
    struct mhxx_job_worker_manager *owner_identity; /* native-only actual self */
    mhxx_job_worker_atomic_block guard;             /* logical source +0x04  */
    _Atomic uint8_t owner_guard_flag;               /* logical source +0x10  */
    mhxx_job_worker_counter published;              /* logical +0x90/+0x94    */
    mhxx_job_worker_counter consumed;               /* logical +0x98/+0x9C    */
    mhxx_job_worker_task pending;                   /* logical +0xAC          */
} mhxx_job_worker_manager;

/* Borrowed native environment for the recovered globals and providers:
 *   arbiter                       - the SVC 0x22 wait/wake binding slot;
 *   global_owner_guard_flag       - the current signed byte at 0x00D3EDA4;
 *   owner_slot                    - the current owner pointer slot at
 *                                   0x00D3EDB8 (the writer is 0x0088205C;
 *                                   there is no extra 0x00D3EDA8 dereference).
 * The referenced storage must outlive the call.  A missing view blocks at the
 * corresponding source access, not before earlier mutations. */
typedef struct mhxx_job_worker_env {
    const mhxx_native_arbiter_env *arbiter;
    const _Atomic uint8_t *global_owner_guard_flag;
    _Atomic(mhxx_job_worker_manager *) *owner_slot;
} mhxx_job_worker_env;

/* Every field is defined on every return.  On COMPLETE, has_result is 1 and
 * `word` is the source exit R0 (the recovered 0x008808D0 body exits with 0);
 * on INCOMPLETE, has_result is 0 and `word` is 0, with blocked_original_va
 * naming the exact source BL/dereference point.  `word` is source return data,
 * never a 3DS Rc. */
typedef struct mhxx_job_worker_dispatch_result {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
    uint32_t word;
    uint32_t blocked_original_va;
} mhxx_job_worker_dispatch_result;

/* Every field is defined on every return.  On COMPLETE, has_result is 1 and
 * word_low/word_high are the old published counter pair returned in source
 * R0/R1; on INCOMPLETE, has_result is 0 and the two words are 0.  The pair is
 * source return data, never a 3DS Rc; native status is separate. */
typedef struct mhxx_job_worker_submit_result {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
    uint32_t word_low;
    uint32_t word_high;
    uint32_t blocked_original_va;
} mhxx_job_worker_submit_result;

_Static_assert(sizeof(_Atomic(void *)) == sizeof(void *),
               "the task self must keep the actual native pointer width");
_Static_assert(sizeof(_Atomic(const mhxx_job_worker_task_binding *)) ==
                   sizeof(void *),
               "the task binding must keep the actual native pointer width");
_Static_assert(offsetof(mhxx_job_worker_task, binding) >=
                   offsetof(mhxx_job_worker_task, self) +
                       sizeof(_Atomic(void *)),
               "the native task binding follows the native self");
_Static_assert(offsetof(mhxx_job_worker_task, arg) >=
                   offsetof(mhxx_job_worker_task, binding) +
                       sizeof(_Atomic(const mhxx_job_worker_task_binding *)),
               "the raw task argument follows the native binding");
_Static_assert(sizeof(mhxx_job_worker_counter) == 8u,
               "a source counter pair must stay two four-byte native words");
_Static_assert(offsetof(mhxx_job_worker_counter, high) >=
                   offsetof(mhxx_job_worker_counter, low) +
                       sizeof(_Atomic uint32_t),
               "the source high counter word follows the low word");
_Static_assert(offsetof(mhxx_job_worker_manager, guard) >= sizeof(void *),
               "the manager guard follows the native owner identity");
_Static_assert(offsetof(mhxx_job_worker_manager, owner_guard_flag) >=
                   offsetof(mhxx_job_worker_manager, guard) +
                       sizeof(mhxx_job_worker_atomic_block),
               "the owner-guard byte follows the manager guard");
_Static_assert(offsetof(mhxx_job_worker_manager, published) >
                   offsetof(mhxx_job_worker_manager, owner_guard_flag),
               "the published counter follows the owner-guard byte");
_Static_assert(offsetof(mhxx_job_worker_manager, consumed) >=
                   offsetof(mhxx_job_worker_manager, published) +
                       sizeof(mhxx_job_worker_counter),
               "the consumed counter follows the published counter");
_Static_assert(offsetof(mhxx_job_worker_manager, pending) >=
                   offsetof(mhxx_job_worker_manager, consumed) +
                       sizeof(mhxx_job_worker_counter),
               "the pending task follows the consumed counter");

/* Recovered 0x008808D0..0x008809FC.  The loop:
 *   - signals worker.events[1] FIRST, then reads the stop byte; nonzero stops
 *     with COMPLETE and source word 0;
 *   - otherwise waits/clears worker.events[0], compares published and consumed
 *     before taking the guard; equal re-signals events[1] and rechecks stop;
 *   - a mismatch conditionally enters the manager guard (manager flag OR the
 *     live global signed byte), re-reads consumed/published, increments
 *     consumed by one with carry only when consumed < published (unsigned),
 *     selects the embedded pending task, and independently re-reads the same
 *     two conditions for unlock (no cached condition, no cleanup-finally);
 *   - a chosen task snapshots the binding, clears the task binding to ABSENT
 *     BEFORE invocation, reloads self/arg at the source call point, skips an
 *     ABSENT binding, reports INCOMPLETE at 0x008809C8 for a present binding
 *     with a missing compiled callee, propagates a non-COMPLETE native call
 *     without rollback, and clears self unconditionally only after a successful
 *     call or an ABSENT binding.
 * No frame/iteration budget, cancel token, dummy Main or quit setter exists. */
mhxx_job_worker_dispatch_result mhxx_job_worker_dispatch(
    mhxx_job_worker_manager *manager,
    mhxx_job_worker *worker,
    const mhxx_job_worker_env *env);

/* Recovered 0x00880A44..0x00880AC4.  Reads the OR of the manager owner-guard
 * byte and the live global signed byte BEFORE the guard, enters only if
 * nonzero, then publishes in exact source order: load old published pair,
 * store self FIRST, increment published 64-bit low/high with carry, store the
 * binding pair (native binding pointer) and the raw 32-bit arg.  It re-reads
 * BOTH condition sources independently for the leave and preserves any source
 * imbalance (no fix, no new check, no cleanup-finally).  It never preflights
 * binding->invoke or the target receiver; actual-data validity guards are
 * native-only.  On COMPLETE the old published low/high pair is returned in
 * word_low/word_high; a non-COMPLETE guard/leaf returns has_result 0 with the
 * earlier stores preserved. */
mhxx_job_worker_submit_result mhxx_job_worker_submit(
    mhxx_job_worker_manager *manager,
    mhxx_job_worker *worker,
    const mhxx_job_worker_task_binding *binding,
    uint32_t arg,
    const mhxx_job_worker_env *env);

/* Recovered 0x008813DC..0x0088140C.  Directly enters and leaves the worker's
 * own guard, then reloads the current owner pointer from the 0x00D3EDB8 slot
 * and directly calls the actual compiled 0x008808D0 dispatch with that manager
 * and this worker.  There is no source vptr lookup and no typed whole-known-body
 * callback.  A missing owner is refused AFTER the earlier guard writes (the
 * guard is not rolled back); a missing env/slot blocks at 0x008813F8 and a NULL
 * owner value at 0x008813FC.  The same actual manager view is borrowed; no fake
 * Main is constructed.  No thread creation, start or SDK-ready claim is made. */
mhxx_job_worker_dispatch_result mhxx_job_worker_entry(
    mhxx_job_worker *worker,
    const mhxx_job_worker_env *env);

#endif /* MHXX_RECOMPILED_WORKER_DISPATCH_H */
