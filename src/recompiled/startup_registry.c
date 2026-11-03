/* Recovered original 0x0012BB74 - native circular intrusive list registration,
 * plus the explicit native ownership of the list mutex.
 *
 * The instruction-by-instruction reconstruction of the recovered body, the
 * ownership rules and the error contract are documented in startup_registry.h;
 * this file is that body as ordinary native C over typed native data.
 *
 * There is no instruction table, no opcode switch, no PC stepping, no register
 * file, no guest memory helper and no original-VA resolver here.  The one
 * platform dependency - the list mutex - is a REAL kernel mutex from
 * src/platform/vita/native_mutex.c, not a spin loop, a callback, a copied work
 * structure or a global "success" stub.
 */
#include <stddef.h>

#include "startup_registry.h"

static mhxx_app_registry_outcome registry_outcome(mhxx_native_status status, int has_result,
                                                  uint32_t result, int native_error)
{
    mhxx_app_registry_outcome outcome;

    outcome.status = status;
    outcome.has_result = (has_result != 0) ? 1u : 0u;
    outcome.list_committed = 0u;
    outcome.mutex_release_unproven = 0u;
    outcome.reserved0 = 0u;
    outcome.result = result;
    outcome.native_error = native_error;
    return outcome;
}

/* One native mutex operation -> this project's status domain.
 * A kernel failure is "did not complete": there is no recovered ABI word, so
 * has_result stays 0 and the raw SceKernel code travels in `native_error`. */
static mhxx_native_status registry_status_from_mutex(mhxx_native_mutex_status status)
{
    switch (status) {
    case MHXX_NATIVE_MUTEX_OK:
        return MHXX_NATIVE_STATUS_COMPLETE;
    case MHXX_NATIVE_MUTEX_ERR_PRECONDITION:
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    case MHXX_NATIVE_MUTEX_ERR_STORAGE:
    case MHXX_NATIVE_MUTEX_ERR_KERNEL:
    case MHXX_NATIVE_MUTEX_NOT_STARTED:
    default:
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
}

mhxx_app_registry_outcome mhxx_app_registry_init(mhxx_app_registry *registry,
                                                 const char *mutex_name)
{
    mhxx_native_mutex_result created;
    mhxx_native_status status;

    if (registry == NULL || mutex_name == NULL) {
        return registry_outcome(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0, 0u, 0);
    }
    if (registry->mutex != NULL) {
        /* Already set up: no second kernel object, nothing to do. */
        return registry_outcome(MHXX_NATIVE_STATUS_COMPLETE, 0, 0u, 0);
    }

    created = mhxx_native_mutex_create(&registry->mutex, mutex_name);
    status = registry_status_from_mutex(created.status);
    if (status != MHXX_NATIVE_STATUS_COMPLETE) {
        /* No kernel object exists; the list stays untouched. */
        registry->mutex = NULL;
        return registry_outcome(status, 0, 0u, created.platform_error);
    }
    return registry_outcome(MHXX_NATIVE_STATUS_COMPLETE, 0, 0u, 0);
}

mhxx_app_registry_outcome mhxx_app_register_object(mhxx_app_registry *registry,
                                                   mhxx_app_registry_object *object,
                                                   uint32_t field_word)
{
    mhxx_native_mutex_result locked;
    mhxx_native_mutex_result unlocked;
    mhxx_app_registry_node *head;
    mhxx_app_registry_node *node;
    mhxx_app_registry_outcome outcome;

    /* Native preconditions.  None of them can be reached from this function's own
     * writes; they are refused out of band instead of faulting like the original
     * would on a null pointer. */
    if (registry == NULL || object == NULL) {
        return registry_outcome(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0, 0u, 0);
    }
    if (registry->mutex == NULL) {
        /* Native absence BEFORE locking: no list mutation is performed. */
        return registry_outcome(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0, 0u, 0);
    }
    /* NOTHING of the ring is read here: registry->head_next, head->next and
     * head->prev are read ONLY below, after the kernel lock was granted, so no
     * stale pre-lock head can be used.  A well-formed ring (empty, or non-empty
     * with every node alive and mutually linked) is an explicit CALLER
     * precondition of this native C interface - like the other native typed
     * interfaces here - and not a memory sandbox: arbitrary malformed list
     * shapes are not validated by this body. */

    /* 0x0012BB88..0x0012BB8C: lock(0x00DBB000 + 0x1C) via 0x002E4FC8.  The real
     * kernel lock must be granted before anything is written or read. */
    locked = mhxx_native_mutex_lock(registry->mutex);
    if (locked.status != MHXX_NATIVE_MUTEX_OK) {
        return registry_outcome(registry_status_from_mutex(locked.status), 0, 0u,
                               locked.platform_error);
    }

    /* 0x0012BB94: [object + 0x0C] = word - under the lock, before the head test.
     * The word is opaque data here: it is not a size, a length or a count. */
    object->field_word_00c = field_word;
    /* 0x0012BB98: ldr r0, [r7 + 0x18] - the head is loaded ONLY here, under the
     * granted lock and AFTER the value store, in the original's own order, so a
     * concurrent registration is never missed through a stale pre-lock head. */
    head = registry->head_next;
    node = &object->node;

    if (head != NULL) {
        /* Non-empty: insert at the front.  The head pointer itself is unchanged. */
        node->prev = head;         /* 0x0012BBB0: [node + 4] = head            */
        head->next->prev = node;   /* 0x0012BBB4/0x0012BBB8: [head->next + 4]   */
        node->next = head->next;   /* 0x0012BBBC/0x0012BBC0: [node] = head->next */
        head->next = node;         /* 0x0012BBC4: [head] = node                 */
    } else {
        /* Empty: the node becomes a one-element ring and the head's only used
         * field is set to it. */
        node->prev = node;         /* 0x0012BBE8: [object + 8] = node           */
        node->next = node;         /* 0x0012BBEC: [object + 4] = node           */
        registry->head_next = node;/* 0x0012BBF8: [0x00DBB018] = node           */
    }

    /* 0x0012BBC8/0x0012BBD0: unlock the same mutex, then return the original's
     * own R0, which is 0 on both branches AFTER the real mutation. */
    unlocked = mhxx_native_mutex_unlock(registry->mutex);
    if (unlocked.status != MHXX_NATIVE_MUTEX_OK) {
        /* The writes above are committed and cannot be rolled back honestly, and
         * the lock is not proven released: report the native failure and the
         * partial state instead of an unchanged list or a fabricated 0 result. */
        outcome = registry_outcome(registry_status_from_mutex(unlocked.status), 0, 0u,
                                   unlocked.platform_error);
        outcome.list_committed = 1u;
        outcome.mutex_release_unproven = 1u;
        return outcome;
    }

    outcome = registry_outcome(MHXX_NATIVE_STATUS_COMPLETE, 1, 0u, 0);
    outcome.list_committed = 1u;
    return outcome;
}

mhxx_app_registry_outcome mhxx_app_registry_fini(mhxx_app_registry *registry)
{
    mhxx_native_mutex_result deleted;

    if (registry == NULL) {
        return registry_outcome(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0, 0u, 0);
    }
    if (registry->mutex == NULL) {
        /* Nothing was created (or it was already released): a second teardown is
         * a precondition violation, not a fake success. */
        return registry_outcome(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0, 0u, 0);
    }

    deleted = mhxx_native_mutex_delete(registry->mutex);
    if (deleted.status != MHXX_NATIVE_MUTEX_OK) {
        /* The handle stays valid and stays owned by the caller. */
        return registry_outcome(registry_status_from_mutex(deleted.status), 0, 0u,
                                deleted.platform_error);
    }
    registry->mutex = NULL;
    return registry_outcome(MHXX_NATIVE_STATUS_COMPLETE, 0, 0u, 0);
}
