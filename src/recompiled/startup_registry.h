/* Recovered original 0x0012BB74 - native circular intrusive list registration.
 *
 * WHAT THE ORIGINAL DOES (0x0012BB74..0x0012BBFC, ARM, COMPLETE)
 *   int f(void *object, uint32_t word)               r0 = object, r1 = word
 *     r7 = 0x00DBB000; r5 = r7 + 0x1C; lock(r5);     (0x002E4FC8)
 *     [object + 0x0C] = word;                        (stored UNDER the lock)
 *     head = [r7 + 0x18];
 *     if (head != 0) {                               non-empty branch
 *         node->prev       = head;                   (0x0012BBB0)
 *         head->next->prev = node;                   (0x0012BBB8)
 *         node->next       = head->next;             (0x0012BBC0)
 *         head->next       = node;                   (head is UNCHANGED)
 *     } else {                                       empty branch
 *         node->prev = node; node->next = node;       (0x0012BBE8 / 0x0012BBEC)
 *         [r7 + 0x18] = node;
 *     }
 *     r0 = 0; unlock(r5); return r0;                 (0x002E507C)
 *   `node` is object + 4, so node.next is object + 0x04 and node.prev is
 *   object + 0x08.  Nothing else in the object is read or written, and the 0x100
 *   word is stored into object + 0x0C ONLY: it is not a byte size, not a buffer
 *   length and not an element count of anything in this function.
 *
 * OWNERSHIP
 *   The original 0x00DB6C54 object and the 0x00DBB000 list/mutex block are
 *   process-lifetime BSS globals (the raw range 0x00D64BE0..0x00DD7144 is known
 *   BSS, so the initially-zero object and the initially-null head are genuine BSS
 *   content, not a guess).  Here they become real native storage owned by
 *   mhxx_app_state:
 *     - mhxx_app_registry_object  = original 0x00DB6C54 (typed fields only; the
 *                                   rest of that block is never touched by the
 *                                   recovered body, so its extent is not claimed)
 *     - mhxx_app_registry         = original 0x00DBB000 + 0x18 (head.next) and
 *                                   + 0x1C (the list mutex)
 *   The registry frees nothing: the object is caller-owned and its extent is not
 *   proven, so no node is ever released here.
 *
 * MUTEX LIFECYCLE
 *   The original's own 0x00DBB01C mutex was created by an initializer outside the
 *   captured range.  The native replacement therefore creates a REAL kernel mutex
 *   explicitly (mhxx_app_registry_init) and the registration refuses to mutate
 *   anything while no mutex exists.  Order is fixed and is the original's own:
 *     create must have succeeded -> lock -> value store -> head load -> list
 *     mutation -> unlock.
 *   EVERY read of the list head (registry->head_next) and EVERY read or write of
 *   a member pointer (head->next, head->prev, node->next, node->prev) happens
 *   between the granted lock and that unlock; no part of the ring is read before
 *   the lock is granted, so a concurrent registration cannot be seen through a
 *   stale pre-lock head (the original's own 0x0012BB98 head load is inside the
 *   locked region, after the 0x0012BB94 value store).
 *   A failure before the lock performs NO list mutation.  A failure AFTER the
 *   writes (an unlock that the kernel reports as failed) is reported honestly as
 *   a native failure with list_committed == 1 and mutex_release_unproven == 1:
 *   the writes are NOT rolled back, NOT declared unchanged and no 0 result is
 *   invented.  Teardown (mhxx_app_registry_fini) is allowed only for a quiescent
 *   owner: no other thread may be inside the registration, and the object must
 *   still be alive (its pointers are never freed by this module).
 *
 * ERROR DOMAIN
 *   mhxx_native_status is this project's own domain (see svc_platform.h).
 *   `native_error` carries the raw SceKernel code when a kernel call failed - a
 *   NATIVE diagnostic, never a 3DS Result, never a guest handle.
 */
#ifndef MHXX_RECOMPILED_STARTUP_REGISTRY_H
#define MHXX_RECOMPILED_STARTUP_REGISTRY_H

#include <stdint.h>

#include "../platform/vita/native_mutex.h"
#include "svc_platform.h"

/* Original addresses of the three objects involved. */
#define MHXX_APP_REGISTRY_OBJECT_VA 0x00DB6C54u
#define MHXX_APP_REGISTRY_GLOBAL_VA 0x00DBB000u
#define MHXX_APP_REGISTRY_HEAD_OFFSET 0x00000018u
#define MHXX_APP_REGISTRY_MUTEX_OFFSET 0x0000001Cu

/* Original 0x00100064 forms 1 << 8 = 0x100 and 0x00100066 loads 0x00DB6C54, so
 * the recovered 0x0010004C call site is (object 0x00DB6C54, word 0x100).  The
 * word lands in object + 0x0C and has no proven size/count meaning. */
#define MHXX_APP_REGISTRY_FIELD_WORD_00C 0x00000100u

/* Native kernel mutex name created by mhxx_app_registry_init. */
#define MHXX_APP_REGISTRY_MUTEX_NAME "mhxx_app_registry"

/* The intrusive list node.  Original object + 0x04 = next, + 0x08 = prev; the
 * native struct keeps typed native pointers instead of original 32-bit words, so
 * the host offsets may differ from the original field offsets (documented above,
 * not forced). */
typedef struct mhxx_app_registry_node {
    struct mhxx_app_registry_node *next;
    struct mhxx_app_registry_node *prev;
} mhxx_app_registry_node;

/* The node's owner, i.e. the original 0x00DB6C54 block.  Only the fields the
 * recovered body actually touches are modelled. */
typedef struct mhxx_app_registry_object {
    uint32_t word_000;           /* original +0x00: no recovered function here  */
                                 /* reads or writes it                        */
    mhxx_app_registry_node node; /* original +0x04 (next) / +0x08 (prev)       */
    uint32_t field_word_00c;     /* original +0x0C: the caller's word (0x100 at */
                                 /* 0x0010006A).  NOT a byte size, NOT a count */
} mhxx_app_registry_object;

_Static_assert(sizeof(mhxx_app_registry_node) == 2u * sizeof(void *),
               "a registry node is exactly two native pointers");

/* The list head plus its lock, i.e. original 0x00DBB000 + 0x18 / + 0x1C.  Only
 * head.next is used by 0x0012BB74: the original never reads or writes a previous
 * pointer of the head, so none is modelled. */
typedef struct mhxx_app_registry {
    mhxx_app_registry_node *head_next; /* original 0x00DBB018; read only under
                                        * the registry mutex, never before it */
    mhxx_native_mutex *mutex;          /* original 0x00DBB01C (NULL = not created) */
} mhxx_app_registry;

/* Result of one registry operation.
 *   has_result        1 only when `result` is the recovered ABI word (R0 of
 *                     0x0012BB74).  The native platform set-up/teardown calls
 *                     are not original functions, so they report 0.
 *   list_committed    1 when the ring mutation was applied to the native object.
 *   mutex_release_unproven 1 when the native lock was NOT proven released (the
 *                     unlock call failed): the list is committed while the lock
 *                     state is unknown - no rollback, no fake unchanged state.
 *   native_error      raw SceKernel code of the failing native call, 0 if none. */
typedef struct mhxx_app_registry_outcome {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t list_committed;
    uint8_t mutex_release_unproven;
    uint8_t reserved0;
    uint32_t result;
    int native_error;
} mhxx_app_registry_outcome;

/* Explicit native set-up: create the REAL kernel mutex for one registry instance.
 * Must be called (and must report MHXX_NATIVE_STATUS_COMPLETE) before the first
 * registration; the recovered start path does exactly that.  Idempotent: when a
 * mutex already exists nothing is created, no second kernel object is made and
 * COMPLETE is reported.  On failure `registry->mutex` stays NULL. */
mhxx_app_registry_outcome mhxx_app_registry_init(mhxx_app_registry *registry,
                                                 const char *mutex_name);

/* Recovered 0x0012BB74..0x0012BBFC - the real native registration body.
 * Preconditions:
 *   - Refused natively, before the lock and before any list access: registry and
 *     object non-NULL, and registry->mutex != NULL (so a missing mutex reference
 *     performs NO list mutation and refuses no legal call).
 *   - CALLER precondition of this native C interface, NOT checked here: the ring
 *     is valid - empty, or non-empty with every node alive and mutually linked.
 *     This body does not claim to detect or refuse arbitrary malformed list
 *     shapes; a broken ring is a caller contract violation exactly like a bad
 *     pointer handed to any other native typed interface, not something this
 *     body can report as a native error.
 * On success the original's own R0 (0, produced after the real mutation and the
 * real unlock) is returned with has_result == 1. */
mhxx_app_registry_outcome mhxx_app_register_object(mhxx_app_registry *registry,
                                                   mhxx_app_registry_object *object,
                                                   uint32_t field_word);

/* Quiescent teardown: delete the real kernel mutex and forget the handle.
 * Requires a live mutex (a second call is a precondition violation, not a fake
 * success) and a quiescent owner - no thread may be registering and the object
 * must still be alive, because the registry never frees caller storage.  The list
 * itself is left as the object owners left it; nothing is freed here. */
mhxx_app_registry_outcome mhxx_app_registry_fini(mhxx_app_registry *registry);

#endif /* MHXX_RECOMPILED_STARTUP_REGISTRY_H */
