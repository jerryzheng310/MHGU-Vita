/* Native PS Vita pthread wait/wake backend for the existing source Arbiter.
 *
 * WHAT THIS IS
 *   A small, caller-owned platform adapter for the two genuinely unrestored
 *   SVC 0x22 leaves exposed by src/recompiled/worker_sync.h:
 *       wait_if_signed_less(void *domain, _Atomic uint32_t *word,
 *                           int32_t threshold)
 *       wake(void *domain, _Atomic uint32_t *word, int32_t count)
 *   The implementation in native_arbiter.c uses real POSIX pthread mutex and
 *   condition primitives.  On Vita the installed SDK pthread library backs
 *   those objects with native kernel resources; on the host the same source
 *   is portable to the real pthread implementation.  No SDK code is copied
 *   and no source kernel object, handle, SceUID or clock is emulated.
 *
 * SOURCE SEMANTICS BOUND HERE
 *   WAIT checks the signed 32-bit value of *word under a per-cell mutex and
 *   calls pthread_cond_wait exactly ONCE when current < threshold.  It never
 *   loops until the word changes: one SVC return (including a spurious wake)
 *   is the leaf contract, and the recompiled source core owns every re-read.
 *   The original SVC timeout word is ignored; all current call sites pass
 *   zero/infinite, so no finite clock, microsecond budget or timeout is
 *   invented.
 *
 *   WAKE(1) is pthread_cond_signal and WAKE(-1) is pthread_cond_broadcast.
 *   Other counts are outside the current source call domain.  A wake with no
 *   registered native cell, or with a cell whose waiting count is zero under
 *   the same cell mutex, is a genuine completed no-op, not a default success:
 *   it is proven under the registry/cell locks that no native waiter is
 *   registered.  A future wait re-checks the source word under that same cell
 *   mutex before blocking, so this cannot hide a lost wake.  The source word
 *   is never stored, negated, clamped or otherwise modified by this backend;
 *   the per-cell waiting count is native platform bookkeeping only and is not
 *   an engine gate count or a source state rollback mechanism.
 *
 * LIFETIME AND OWNERSHIP
 *   The caller owns one zero-initialised mhxx_vita_arbiter_domain and must
 *   serialise init/destroy.  All worker threads that can reach the binding
 *   must be stopped and joined before destroy; destroy refuses while any
 *   native leaf call is in flight.  The domain, its binding, the compiled ops
 *   table and every watched _Atomic uint32_t must outlive every call and
 *   every queue that can still reach the leaf.  Watched addresses are actual
 *   native pointers used only as pointer keys; they are never converted to
 *   guest/source numeric VAs and are never freed by this unit.
 *
 *   init may succeed only once for a zero-initialised domain.  An already
 *   live domain is refused before any field is reset.  A failed registry
 *   pthread_mutex_init leaves stage INIT_FAILED and no live registry mutex;
 *   the caller may zero that failed domain.  After a successful destroy the
 *   caller may zero the whole domain for a new lifecycle.  Never zero or copy
 *   a live domain.  Cancellation and asynchronous thread termination are
 *   outside this contract; this backend installs no cancellation handlers.
 *
 *   Cells are created lazily by WAIT only, with calloc from the native C
 *   runtime.  This is support-object storage, not a replacement for the
 *   source game allocator, not bootJobAllocator, and not an implicit claim
 *   that a world heap is ready.  A partial pthread mutex/condition init is
 *   published in the owned list with its raw error and any live objects, and
 *   explicit destroy releases exactly those objects.  A partial cell is never
 *   silently re-initialised or rolled back.
 *
 * ERRORS
 *   mhxx_native_status is this project's platform status, not a 3DS Result.
 *   pthread return codes and allocation errno values stay raw in
 *   mhxx_vita_arbiter_result.native_error and mhxx_vita_arbiter_last_error.
 *   They are never translated into a source R0, SceUID, handle or fabricated
 *   zero.  COMPLETE means the actual native operation happened, or the no-op
 *   was proven under the real locks as described above.
 *
 * THREAD RUNTIME
 *   This unit needs a normal SDK C runtime with real pthread TLS support.
 *   The existing core C11 TLS compiled with emutls and the parent's real-SDK
 *   pthread link resolves those weak references, but final Crt
 *   vita_get_tls/pthread_data behaviour is still a partial-REL item.  This is
 *   source only in the current task: it is not built, not linked, not run,
 *   not a final ELF, not per-thread Vita TLS acceptance and not a device
 *   result.  The later host threaded fixture is parent-owned and must link
 *   the real pthread implementation with -lpthread.
 */
#ifndef MHXX_PLATFORM_VITA_NATIVE_ARBITER_H
#define MHXX_PLATFORM_VITA_NATIVE_ARBITER_H

/* stdint.h before stdatomic.h: VitaSDK's <stdatomic.h> needs int_least8_t and
 * does not include <stdint.h> itself (arm-vita-eabi hard error otherwise). */
#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>

#include "../../recompiled/worker_sync.h"

/* Native ownership stages.  These describe the adapter's real pthread
 * resources; they are not a source/engine READY flag. */
#define MHXX_VITA_ARBITER_STAGE_UNINITIALIZED 0u
#define MHXX_VITA_ARBITER_STAGE_LIVE 1u
#define MHXX_VITA_ARBITER_STAGE_INIT_FAILED 2u
#define MHXX_VITA_ARBITER_STAGE_DESTROYING 3u
#define MHXX_VITA_ARBITER_STAGE_DESTROY_FAILED 4u
#define MHXX_VITA_ARBITER_STAGE_DESTROYED 5u

/* One owned linked-list cell; the definition is private to the backend. */
typedef struct mhxx_vita_arbiter_cell mhxx_vita_arbiter_cell;

/* Every field is defined on every return.  native_error is this call's raw
 * native diagnostic (pthread return code or allocation errno), never a 3DS
 * Result and never a source identifier. */
typedef struct mhxx_vita_arbiter_result {
    mhxx_native_status status;
    int native_error;
} mhxx_vita_arbiter_result;

/* Caller-owned, caller-zero-initialised domain.  The fields are owned by the
 * backend after init; callers must not write them or copy a live domain. */
typedef struct mhxx_vita_arbiter_domain {
    /* Real registry mutex, initialised only by mhxx_vita_arbiter_init. */
    pthread_mutex_t registry_mutex;
    /* Owned linked list of lazily-created native wait cells. */
    mhxx_vita_arbiter_cell *cells;
    /* Domain-owned typed binding; ops points at the static compiled table. */
    mhxx_native_arbiter binding;
    /* In-flight leaf calls, protected by registry_mutex. */
    uint32_t active_calls;
    /* Atomic native lifecycle stage (MHXX_VITA_ARBITER_STAGE_*). */
    _Atomic uint32_t stage;
    /* Atomic last raw native failure, accessed through the getter below. */
    _Atomic int native_error;
} mhxx_vita_arbiter_domain;

/* Initialise a zero-initialised domain and publish the real binding.
 * COMPLETE: registry mutex is live and mhxx_vita_arbiter_binding returns the
 * binding.  INVALID_PRECONDITION: NULL or already used domain, checked before
 * any reset.  CALLBACK_INCOMPLETE: pthread_mutex_init failed; native_error is
 * its raw return code, stage is INIT_FAILED and no registry mutex is live. */
mhxx_vita_arbiter_result mhxx_vita_arbiter_init(
    mhxx_vita_arbiter_domain *domain);

/* Borrowed binding getter.  Returns the domain-owned binding only while the
 * real lifecycle is LIVE; otherwise NULL.  The pointer stays valid until
 * destroy begins and must not be freed or copied by the caller. */
const mhxx_native_arbiter *mhxx_vita_arbiter_binding(
    const mhxx_vita_arbiter_domain *domain);

/* Explicit destroy.  Refuses with INVALID_PRECONDITION while active calls or
 * registered waiters exist, preserving every live resource.  On a real
 * pthread destroy/unlock failure it returns CALLBACK_INCOMPLETE with the raw
 * code and preserves the remaining cell, its live objects and a
 * DESTROY_FAILED stage for diagnosis; no live object is freed until both its
 * condition and mutex have been destroyed.  A poisoned cell (unknown mutex
 * ownership after a condition-wait error) also prevents destroy and is
 * reported as CALLBACK_INCOMPLETE, never as quiescent.  COMPLETE means the
 * registry mutex and all owned cells were actually released. */
mhxx_vita_arbiter_result mhxx_vita_arbiter_destroy(
    mhxx_vita_arbiter_domain *domain);

/* Last raw native error recorded since init, or 0 if none.  This is a
 * borrowed atomic snapshot for diagnostics; it is not a status, not a 3DS
 * Result and not a source/Sce error. */
int mhxx_vita_arbiter_last_error(
    const mhxx_vita_arbiter_domain *domain);

#endif /* MHXX_PLATFORM_VITA_NATIVE_ARBITER_H */
