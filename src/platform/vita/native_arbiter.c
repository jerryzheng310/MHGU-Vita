/* Native pthread wait/wake backend for the existing source Arbiter.
 *
 * This is the implementation of src/platform/vita/native_arbiter.h.  It binds
 * the two real SVC 0x22 provider leaves of worker_sync.h to actual POSIX
 * pthread mutex/condition objects.  On Vita those pthread objects are the
 * installed SDK's native kernel-backed resources; on the host the same code
 * is the ordinary pthread implementation.  No source kernel object, SceUID,
 * fake handle, clock, timeout or source R0 is created here.
 *
 * WAIT is deliberately one pthread_cond_wait call, under a per-word cell
 * mutex, after an acquire load of the actual source atomic word.  The source
 * core owns the re-read loop; a spurious wake is a complete SVC return.  The
 * condition is checked and the wait is entered under the same cell mutex used
 * by wake, so a wake between the check and the wait cannot be lost.
 *
 * WAKE holds the same cell mutex while reading the native waiting count and
 * calling pthread_cond_signal (count 1) or pthread_cond_broadcast (count -1).
 * The source word is never stored or modified.  A wake with no cell, or with a
 * cell whose waiting count is zero under that mutex, proves that no native
 * waiter is registered and is therefore a genuine completed no-op; it is not
 * an unconditional success path.  A later wait re-checks the source word under
 * the same mutex before blocking, so no lost wake can result.
 *
 * The implementation is intentionally a small caller-owned adapter, not a
 * general runtime framework.  It creates no threads and installs no
 * cancellation handlers.  Callers must serialise init/destroy, stop and join
 * worker threads before destroy, and keep the domain, binding, ops table and
 * every watched atomic word alive for the whole queue/call lifetime.
 */
/* stdint.h before the project header: VitaSDK's <stdatomic.h> (pulled in by
 * native_arbiter.h) needs int_least8_t and does not include <stdint.h> itself,
 * so this TU stays correct regardless of the header's own include order. */
#include <stdint.h>

#include "native_arbiter.h"

#include <errno.h>
#include <stdlib.h>

_Static_assert(MHXX_VITA_ARBITER_STAGE_UNINITIALIZED == 0u,
               "a zero-initialised domain must start at the fresh stage");
_Static_assert(sizeof(_Atomic(uint32_t) *) == sizeof(void *),
               "watched-word keys are native pointers, never truncated guest VAs");

/* One lazily-created word cell.  mutex_initialized/cond_initialized are set
 * only after the corresponding real pthread init returned 0.  waiting is
 * protected by mutex; poison_error is atomic because a condition-wait error
 * leaves ownership unknown and must not be followed by a guessed unlock. */
struct mhxx_vita_arbiter_cell {
    _Atomic uint32_t *word;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    uint32_t waiting;
    int init_error;
    _Atomic int poison_error;
    uint8_t mutex_initialized;
    uint8_t cond_initialized;
    struct mhxx_vita_arbiter_cell *next;
};

static mhxx_native_status vita_arbiter_op_wait(void *opaque,
                                                _Atomic uint32_t *word,
                                                int32_t threshold);
static mhxx_native_status vita_arbiter_op_wake(void *opaque,
                                                _Atomic uint32_t *word,
                                                int32_t count);

/* Static compiled ops table: the only global object is read-only.  Every
 * domain owns its own binding, so there is no shared mutable ready flag. */
static const mhxx_native_arbiter_ops vita_arbiter_native_ops = {
    .wait_if_signed_less = vita_arbiter_op_wait,
    .wake = vita_arbiter_op_wake
};

static mhxx_vita_arbiter_result vita_arbiter_result(mhxx_native_status status,
                                                     int native_error)
{
    mhxx_vita_arbiter_result result;

    result.status = status;
    result.native_error = native_error;
    return result;
}

static void vita_arbiter_error_store(mhxx_vita_arbiter_domain *domain,
                                     int error)
{
    atomic_store_explicit(&domain->native_error, error, memory_order_release);
}

static int vita_arbiter_error_load(const mhxx_vita_arbiter_domain *domain)
{
    return atomic_load_explicit(&domain->native_error, memory_order_acquire);
}

static uint32_t vita_arbiter_stage_load(
    const mhxx_vita_arbiter_domain *domain)
{
    return atomic_load_explicit(&domain->stage, memory_order_acquire);
}

static void vita_arbiter_stage_store(mhxx_vita_arbiter_domain *domain,
                                     uint32_t stage)
{
    atomic_store_explicit(&domain->stage, stage, memory_order_release);
}

/* Record an unrecoverable native error and make the lifecycle non-live.  The
 * actual cells/resources are deliberately not touched here. */
static void vita_arbiter_mark_failed(mhxx_vita_arbiter_domain *domain,
                                     int error)
{
    uint32_t stage;

    vita_arbiter_error_store(domain, error);
    stage = vita_arbiter_stage_load(domain);
    if (stage != MHXX_VITA_ARBITER_STAGE_UNINITIALIZED &&
        stage != MHXX_VITA_ARBITER_STAGE_INIT_FAILED &&
        stage != MHXX_VITA_ARBITER_STAGE_DESTROYED) {
        vita_arbiter_stage_store(domain,
                                 MHXX_VITA_ARBITER_STAGE_DESTROY_FAILED);
    }
}

/* Safe signed comparison of the source's 32-bit pattern: no out-of-range
 * int32_t cast and no signed overflow.  The word remains an atomic object;
 * this helper only interprets its value. */
static int64_t vita_arbiter_signed_word(uint32_t raw)
{
    if ((raw & 0x80000000u) != 0u) {
        return (int64_t)raw - 0x100000000LL;
    }
    return (int64_t)raw;
}

static int vita_arbiter_cell_ready(const mhxx_vita_arbiter_cell *cell)
{
    return cell->mutex_initialized != 0u && cell->cond_initialized != 0u;
}

static int vita_arbiter_cell_poison_value(
    const mhxx_vita_arbiter_cell *cell)
{
    return atomic_load_explicit(&cell->poison_error, memory_order_acquire);
}

/* Keep the first unrecoverable error.  poison_error == 0 means not poisoned;
 * real pthread return codes are non-zero. */
static void vita_arbiter_cell_poison(mhxx_vita_arbiter_cell *cell, int error)
{
    int expected = 0;

    (void)atomic_compare_exchange_strong_explicit(
        &cell->poison_error, &expected, error,
        memory_order_acq_rel, memory_order_acquire);
}

/* Registry locked.  Pointer identity is the native key; it is never converted
 * to a guest/source numeric VA. */
static mhxx_vita_arbiter_cell *vita_arbiter_cell_find(
    mhxx_vita_arbiter_domain *domain, _Atomic uint32_t *word)
{
    mhxx_vita_arbiter_cell *cell;

    for (cell = domain->cells; cell != NULL; cell = cell->next) {
        if (cell->word == word) {
            return cell;
        }
    }
    return NULL;
}

/* Registry locked.  Allocate and publish one cell.  A partial pthread init is
 * intentionally published too: it retains any live mutex/condition and its raw
 * error for explicit destroy.  It is never re-initialised automatically. */
static mhxx_native_status vita_arbiter_cell_create(
    mhxx_vita_arbiter_domain *domain,
    _Atomic uint32_t *word,
    mhxx_vita_arbiter_cell **out_cell)
{
    mhxx_vita_arbiter_cell *cell;
    int rc;

    *out_cell = NULL;
    errno = 0;
    cell = (mhxx_vita_arbiter_cell *)calloc(1u, sizeof(*cell));
    if (cell == NULL) {
        vita_arbiter_error_store(domain, errno);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
    cell->word = word;
    cell->next = domain->cells;
    atomic_init(&cell->poison_error, 0);

    rc = pthread_mutex_init(&cell->mutex, NULL);
    if (rc != 0) {
        cell->init_error = rc;
        domain->cells = cell;
        vita_arbiter_error_store(domain, rc);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
    cell->mutex_initialized = 1u;

    rc = pthread_cond_init(&cell->cond, NULL);
    if (rc != 0) {
        cell->init_error = rc;
        domain->cells = cell;
        vita_arbiter_error_store(domain, rc);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
    cell->cond_initialized = 1u;
    cell->init_error = 0;
    domain->cells = cell;
    *out_cell = cell;
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* These helpers own the registry mutex only for the short bookkeeping region;
 * no per-cell condition wait is ever performed while it is held. */
static int vita_arbiter_registry_lock(mhxx_vita_arbiter_domain *domain)
{
    int rc = pthread_mutex_lock(&domain->registry_mutex);

    if (rc != 0) {
        vita_arbiter_mark_failed(domain, rc);
    }
    return rc;
}

static int vita_arbiter_registry_unlock(mhxx_vita_arbiter_domain *domain)
{
    int rc = pthread_mutex_unlock(&domain->registry_mutex);

    if (rc != 0) {
        vita_arbiter_mark_failed(domain, rc);
    }
    return rc;
}

static int vita_arbiter_active_leave(mhxx_vita_arbiter_domain *domain)
{
    int rc = vita_arbiter_registry_lock(domain);

    if (rc != 0) {
        return rc;
    }
    if (domain->active_calls != 0u) {
        domain->active_calls -= 1u;
    }
    return vita_arbiter_registry_unlock(domain);
}

/* Registry locked.  A cell that never completed its mutex init cannot have a
 * waiter.  Otherwise read waiting under the real cell mutex; a lock/unlock
 * failure poisons the cell because ownership is no longer safely known. */
static mhxx_native_status vita_arbiter_cell_check_no_waiters(
    mhxx_vita_arbiter_domain *domain, mhxx_vita_arbiter_cell *cell)
{
    int rc;

    if (cell->mutex_initialized == 0u) {
        return MHXX_NATIVE_STATUS_COMPLETE;
    }
    rc = pthread_mutex_lock(&cell->mutex);
    if (rc != 0) {
        vita_arbiter_cell_poison(cell, rc);
        vita_arbiter_error_store(domain, rc);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
    if (cell->waiting != 0u) {
        rc = pthread_mutex_unlock(&cell->mutex);
        if (rc != 0) {
            vita_arbiter_cell_poison(cell, rc);
            vita_arbiter_error_store(domain, rc);
            return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
        }
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }
    rc = pthread_mutex_unlock(&cell->mutex);
    if (rc != 0) {
        vita_arbiter_cell_poison(cell, rc);
        vita_arbiter_error_store(domain, rc);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* Registry locked.  Preserve every remaining actual resource and the failed
 * stage; only the registry mutex itself is released here. */
static mhxx_vita_arbiter_result vita_arbiter_destroy_failed_locked(
    mhxx_vita_arbiter_domain *domain, int error)
{
    int unlock_rc;

    vita_arbiter_error_store(domain, error);
    vita_arbiter_stage_store(domain,
                             MHXX_VITA_ARBITER_STAGE_DESTROY_FAILED);
    unlock_rc = vita_arbiter_registry_unlock(domain);
    if (unlock_rc != 0) {
        return vita_arbiter_result(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                   unlock_rc);
    }
    return vita_arbiter_result(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, error);
}

mhxx_vita_arbiter_result mhxx_vita_arbiter_init(
    mhxx_vita_arbiter_domain *domain)
{
    int rc;

    if (domain == NULL) {
        return vita_arbiter_result(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0);
    }
    /* Refuse an already-used domain BEFORE any reset. */
    if (vita_arbiter_stage_load(domain) !=
        MHXX_VITA_ARBITER_STAGE_UNINITIALIZED) {
        return vita_arbiter_result(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0);
    }

    domain->cells = NULL;
    domain->active_calls = 0u;
    domain->binding.ops = NULL;
    domain->binding.domain = NULL;
    atomic_init(&domain->stage, MHXX_VITA_ARBITER_STAGE_UNINITIALIZED);
    atomic_init(&domain->native_error, 0);

    rc = pthread_mutex_init(&domain->registry_mutex, NULL);
    if (rc != 0) {
        vita_arbiter_error_store(domain, rc);
        vita_arbiter_stage_store(domain, MHXX_VITA_ARBITER_STAGE_INIT_FAILED);
        return vita_arbiter_result(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, rc);
    }

    domain->binding.ops = &vita_arbiter_native_ops;
    domain->binding.domain = domain;
    vita_arbiter_stage_store(domain, MHXX_VITA_ARBITER_STAGE_LIVE);
    return vita_arbiter_result(MHXX_NATIVE_STATUS_COMPLETE, 0);
}

const mhxx_native_arbiter *mhxx_vita_arbiter_binding(
    const mhxx_vita_arbiter_domain *domain)
{
    if (domain == NULL) {
        return NULL;
    }
    if (vita_arbiter_stage_load(domain) != MHXX_VITA_ARBITER_STAGE_LIVE) {
        return NULL;
    }
    if (domain->binding.ops == NULL || domain->binding.domain == NULL) {
        return NULL;
    }
    return &domain->binding;
}

int mhxx_vita_arbiter_last_error(const mhxx_vita_arbiter_domain *domain)
{
    if (domain == NULL) {
        return 0;
    }
    return vita_arbiter_error_load(domain);
}

mhxx_vita_arbiter_result mhxx_vita_arbiter_destroy(
    mhxx_vita_arbiter_domain *domain)
{
    mhxx_vita_arbiter_cell **link;
    mhxx_vita_arbiter_cell *cell;
    mhxx_native_status status;
    uint32_t stage;
    int poison;
    int rc;

    if (domain == NULL) {
        return vita_arbiter_result(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0);
    }
    stage = vita_arbiter_stage_load(domain);
    if (stage != MHXX_VITA_ARBITER_STAGE_LIVE &&
        stage != MHXX_VITA_ARBITER_STAGE_DESTROYING &&
        stage != MHXX_VITA_ARBITER_STAGE_DESTROY_FAILED) {
        return vita_arbiter_result(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0);
    }

    rc = pthread_mutex_lock(&domain->registry_mutex);
    if (rc != 0) {
        vita_arbiter_mark_failed(domain, rc);
        return vita_arbiter_result(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                   rc);
    }
    stage = vita_arbiter_stage_load(domain);
    if (stage != MHXX_VITA_ARBITER_STAGE_LIVE &&
        stage != MHXX_VITA_ARBITER_STAGE_DESTROYING &&
        stage != MHXX_VITA_ARBITER_STAGE_DESTROY_FAILED) {
        rc = vita_arbiter_registry_unlock(domain);
        if (rc != 0) {
            return vita_arbiter_result(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                       rc);
        }
        return vita_arbiter_result(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0);
    }

    /* No resource may be deleted while a leaf call or waiter is live. */
    if (domain->active_calls != 0u) {
        rc = vita_arbiter_registry_unlock(domain);
        if (rc != 0) {
            return vita_arbiter_result(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                       rc);
        }
        return vita_arbiter_result(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0);
    }

    /* Validate every cell before destroying any of them, so a busy/poisoned
     * cell cannot leave an earlier cell half-destroyed on this attempt. */
    for (cell = domain->cells; cell != NULL; cell = cell->next) {
        poison = vita_arbiter_cell_poison_value(cell);
        if (poison != 0) {
            return vita_arbiter_destroy_failed_locked(domain, poison);
        }
        status = vita_arbiter_cell_check_no_waiters(domain, cell);
        if (status == MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE) {
            return vita_arbiter_destroy_failed_locked(
                domain, vita_arbiter_error_load(domain));
        }
        if (status != MHXX_NATIVE_STATUS_COMPLETE) {
            rc = vita_arbiter_registry_unlock(domain);
            if (rc != 0) {
                return vita_arbiter_result(
                    MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, rc);
            }
            return vita_arbiter_result(
                MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0);
        }
    }

    /* Stop new leaves before touching any cell.  No active call can observe
     * this transition because active_calls was checked under the registry. */
    vita_arbiter_stage_store(domain, MHXX_VITA_ARBITER_STAGE_DESTROYING);

    link = &domain->cells;
    while (*link != NULL) {
        cell = *link;
        if (cell->cond_initialized != 0u) {
            rc = pthread_cond_destroy(&cell->cond);
            if (rc != 0) {
                return vita_arbiter_destroy_failed_locked(domain, rc);
            }
            cell->cond_initialized = 0u;
        }
        if (cell->mutex_initialized != 0u) {
            rc = pthread_mutex_destroy(&cell->mutex);
            if (rc != 0) {
                return vita_arbiter_destroy_failed_locked(domain, rc);
            }
            cell->mutex_initialized = 0u;
        }
        *link = cell->next;
        free(cell);
    }

    rc = vita_arbiter_registry_unlock(domain);
    if (rc != 0) {
        return vita_arbiter_result(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, rc);
    }

    /* Registry mutex is destroyed last, only after it is unlocked and every
     * cell (including partial cells) has released its real objects. */
    rc = pthread_mutex_destroy(&domain->registry_mutex);
    if (rc != 0) {
        vita_arbiter_mark_failed(domain, rc);
        return vita_arbiter_result(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                   rc);
    }

    domain->cells = NULL;
    domain->active_calls = 0u;
    domain->binding.ops = NULL;
    domain->binding.domain = NULL;
    vita_arbiter_error_store(domain, 0);
    vita_arbiter_stage_store(domain, MHXX_VITA_ARBITER_STAGE_DESTROYED);
    return vita_arbiter_result(MHXX_NATIVE_STATUS_COMPLETE, 0);
}

static mhxx_native_status vita_arbiter_op_wait(void *opaque,
                                                _Atomic uint32_t *word,
                                                int32_t threshold)
{
    mhxx_vita_arbiter_domain *domain = (mhxx_vita_arbiter_domain *)opaque;
    mhxx_vita_arbiter_cell *cell;
    mhxx_native_status create_status;
    int64_t signed_value;
    uint32_t raw;
    int poison;
    int rc;

    if (domain == NULL || word == NULL) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }
    if (vita_arbiter_stage_load(domain) != MHXX_VITA_ARBITER_STAGE_LIVE) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }

    rc = vita_arbiter_registry_lock(domain);
    if (rc != 0) {
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
    if (vita_arbiter_stage_load(domain) != MHXX_VITA_ARBITER_STAGE_LIVE) {
        rc = vita_arbiter_registry_unlock(domain);
        if (rc != 0) {
            return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
        }
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }

    domain->active_calls += 1u;
    cell = vita_arbiter_cell_find(domain, word);
    if (cell == NULL) {
        create_status = vita_arbiter_cell_create(domain, word, &cell);
        if (create_status != MHXX_NATIVE_STATUS_COMPLETE) {
            domain->active_calls -= 1u;
            rc = vita_arbiter_registry_unlock(domain);
            if (rc != 0) {
                return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
            }
            return create_status;
        }
    }

    poison = vita_arbiter_cell_poison_value(cell);
    if (poison != 0) {
        vita_arbiter_error_store(domain, poison);
        domain->active_calls -= 1u;
        (void)vita_arbiter_registry_unlock(domain);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
    if (!vita_arbiter_cell_ready(cell)) {
        vita_arbiter_error_store(domain, cell->init_error);
        domain->active_calls -= 1u;
        (void)vita_arbiter_registry_unlock(domain);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }

    /* Release the registry before taking the per-cell mutex / blocking. */
    rc = vita_arbiter_registry_unlock(domain);
    if (rc != 0) {
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }

    rc = pthread_mutex_lock(&cell->mutex);
    if (rc != 0) {
        vita_arbiter_cell_poison(cell, rc);
        vita_arbiter_error_store(domain, rc);
        (void)vita_arbiter_active_leave(domain);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }

    raw = atomic_load_explicit(word, memory_order_acquire);
    signed_value = vita_arbiter_signed_word(raw);
    if (signed_value < (int64_t)threshold) {
        cell->waiting += 1u;
        rc = pthread_cond_wait(&cell->cond, &cell->mutex);
        if (rc != 0) {
            /* POSIX reacquire on an error is not assumed.  Keep waiting and
             * the mutex/resource state untouched, poison the cell, and never
             * report the domain quiescent. */
            vita_arbiter_cell_poison(cell, rc);
            vita_arbiter_error_store(domain, rc);
            (void)vita_arbiter_active_leave(domain);
            return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
        }
        cell->waiting -= 1u;
    }

    rc = pthread_mutex_unlock(&cell->mutex);
    if (rc != 0) {
        vita_arbiter_cell_poison(cell, rc);
        vita_arbiter_error_store(domain, rc);
        (void)vita_arbiter_active_leave(domain);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }

    rc = vita_arbiter_active_leave(domain);
    if (rc != 0) {
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
    return MHXX_NATIVE_STATUS_COMPLETE;
}

static mhxx_native_status vita_arbiter_op_wake(void *opaque,
                                                _Atomic uint32_t *word,
                                                int32_t count)
{
    mhxx_vita_arbiter_domain *domain = (mhxx_vita_arbiter_domain *)opaque;
    mhxx_vita_arbiter_cell *cell;
    int poison;
    int rc;

    if (domain == NULL || word == NULL) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }
    if (vita_arbiter_stage_load(domain) != MHXX_VITA_ARBITER_STAGE_LIVE) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }
    if (count != 1 && count != -1) {
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }

    rc = vita_arbiter_registry_lock(domain);
    if (rc != 0) {
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
    if (vita_arbiter_stage_load(domain) != MHXX_VITA_ARBITER_STAGE_LIVE) {
        rc = vita_arbiter_registry_unlock(domain);
        if (rc != 0) {
            return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
        }
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }

    domain->active_calls += 1u;
    cell = vita_arbiter_cell_find(domain, word);
    if (cell == NULL) {
        /* Proven under the registry mutex: this backend never created a cell
         * for this actual native word, so no native waiter is registered. */
        domain->active_calls -= 1u;
        rc = vita_arbiter_registry_unlock(domain);
        if (rc != 0) {
            return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
        }
        return MHXX_NATIVE_STATUS_COMPLETE;
    }

    poison = vita_arbiter_cell_poison_value(cell);
    if (poison != 0) {
        vita_arbiter_error_store(domain, poison);
        domain->active_calls -= 1u;
        (void)vita_arbiter_registry_unlock(domain);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
    if (!vita_arbiter_cell_ready(cell)) {
        vita_arbiter_error_store(domain, cell->init_error);
        domain->active_calls -= 1u;
        (void)vita_arbiter_registry_unlock(domain);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }

    rc = vita_arbiter_registry_unlock(domain);
    if (rc != 0) {
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }

    rc = pthread_mutex_lock(&cell->mutex);
    if (rc != 0) {
        vita_arbiter_cell_poison(cell, rc);
        vita_arbiter_error_store(domain, rc);
        (void)vita_arbiter_active_leave(domain);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }

    if (cell->waiting == 0u) {
        /* Proven under the same cell mutex: no registered native waiter. */
        rc = pthread_mutex_unlock(&cell->mutex);
        if (rc != 0) {
            vita_arbiter_cell_poison(cell, rc);
            vita_arbiter_error_store(domain, rc);
            (void)vita_arbiter_active_leave(domain);
            return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
        }
        rc = vita_arbiter_active_leave(domain);
        if (rc != 0) {
            return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
        }
        return MHXX_NATIVE_STATUS_COMPLETE;
    }

    if (count == 1) {
        rc = pthread_cond_signal(&cell->cond);
    } else {
        rc = pthread_cond_broadcast(&cell->cond);
    }
    if (rc != 0) {
        int signal_error = rc;

        vita_arbiter_error_store(domain, signal_error);
        rc = pthread_mutex_unlock(&cell->mutex);
        if (rc != 0) {
            vita_arbiter_cell_poison(cell, rc);
            vita_arbiter_error_store(domain, rc);
            (void)vita_arbiter_active_leave(domain);
            return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
        }
        (void)vita_arbiter_active_leave(domain);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }

    rc = pthread_mutex_unlock(&cell->mutex);
    if (rc != 0) {
        vita_arbiter_cell_poison(cell, rc);
        vita_arbiter_error_store(domain, rc);
        (void)vita_arbiter_active_leave(domain);
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }

    rc = vita_arbiter_active_leave(domain);
    if (rc != 0) {
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
    return MHXX_NATIVE_STATUS_COMPLETE;
}
