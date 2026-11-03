/* Native PS Vita kernel mutex primitive - portable declaration surface.
 *
 * WHY THIS FILE EXISTS
 *   The recovered original function 0x0012BB74 takes a real mutex around its
 *   list mutation: 0x0012BB88..0x0012BB8C locks 0x00DBB000 + 0x1C and
 *   0x0012BBCC..0x0012BBD0 unlocks the same word.  That lock is a real
 *   synchronisation object of the original platform, not a no-op.  The native
 *   replacement must therefore be a real kernel mutex too - not a spin loop, not
 *   a copied work structure, not a fake handle and not a global "success" stub.
 *
 * BACKEND
 *   src/platform/vita/native_mutex.c uses the local VitaSDK light-weight kernel
 *   mutex API (sceKernelCreateLwMutex / sceKernelLockLwMutex /
 *   sceKernelUnlockLwMutex / sceKernelDeleteLwMutex) with the SDK's own
 *   SceKernelLwMutexWork storage.  The SDK work structure is never copied: the
 *   kernel writes it in place and exactly one live copy exists for the lifetime
 *   of one handle.
 *
 * PORTABILITY
 *   This header includes no PSP2 header and declares no PSP2 type, so the common
 *   (host-compilable) C - application.c, startup_registry.c - can include it and
 *   compile on the host without any PSV symbol and without linking the backend.
 *   Only native_mutex.c depends on psp2/kernel/threadmgr/lw_mutex.h.
 *
 * ERROR DOMAIN
 *   mhxx_native_mutex_status is this project's own native status.  It is NOT a
 *   3DS Result code, NOT a 3DS error code and NOT a guest handle.  When a
 *   sceKernel* call itself fails, the real native return code is carried in
 *   `platform_error` as a diagnostic only; it is never turned into a 3DS Result
 *   and never into an invented success.
 */
#ifndef MHXX_PLATFORM_VITA_NATIVE_MUTEX_H
#define MHXX_PLATFORM_VITA_NATIVE_MUTEX_H

#include <stdint.h>

/* One native kernel mutex.  Opaque on purpose: the SDK work storage lives in the
 * backend's translation unit, so no portable file can copy, snapshot or fake it
 * and no PSP2 header leaks into the common build. */
typedef struct mhxx_native_mutex mhxx_native_mutex;

typedef enum mhxx_native_mutex_status {
    /* Zero-initialised result: nothing was attempted.  Kept as the zero value so
     * a forgotten result can never read as success. */
    MHXX_NATIVE_MUTEX_NOT_STARTED = 0,
    /* The native kernel call completed (returned >= 0). */
    MHXX_NATIVE_MUTEX_OK = 1,
    /* Caller-side precondition outside the defined input domain; the kernel was
     * not called and no state was changed. */
    MHXX_NATIVE_MUTEX_ERR_PRECONDITION = 2,
    /* Host storage for the SDK work area could not be provided/aligned; the
     * kernel was not called. */
    MHXX_NATIVE_MUTEX_ERR_STORAGE = 3,
    /* A sceKernel* call returned a negative code; see `platform_error`. */
    MHXX_NATIVE_MUTEX_ERR_KERNEL = 4
} mhxx_native_mutex_status;

/* Result of one native mutex operation. */
typedef struct mhxx_native_mutex_result {
    mhxx_native_mutex_status status;
    /* Raw native SceKernel return code when status == MHXX_NATIVE_MUTEX_ERR_KERNEL
     * (0 otherwise).  A NATIVE diagnostic: it is not a 3DS Result, it is never
     * stored into recovered original data and it is never treated as success. */
    int platform_error;
} mhxx_native_mutex_result;

/* Create one native mutex.  On MHXX_NATIVE_MUTEX_OK `*out_mutex` is a live
 * handle; on every failure it is set to NULL and nothing is leaked.
 *
 * Lifecycle contract: the handle is owned by the caller that called create and
 * must be released exactly once with mhxx_native_mutex_delete.  The mutex is a
 * real kernel object; it is not a value that may be copied, zeroed, memcpy'd or
 * carried across a state_clear while live. */
mhxx_native_mutex_result mhxx_native_mutex_create(mhxx_native_mutex **out_mutex,
                                                  const char *name);

/* Blocking acquire of the live mutex (one lock count, no timeout - the recovered
 * 0x002E4FC8 call site carries no timeout word, so none is invented here).
 * Returns MHXX_NATIVE_MUTEX_OK only when the kernel granted the lock. */
mhxx_native_mutex_result mhxx_native_mutex_lock(mhxx_native_mutex *mutex);

/* Release one lock count (the recovered 0x002E507C site releases exactly once).
 * A failed unlock is reported as a native failure: the caller must NOT assume
 * the mutex is free. */
mhxx_native_mutex_result mhxx_native_mutex_unlock(mhxx_native_mutex *mutex);

/* Destroy the live mutex and free the host handle storage.  On failure the
 * handle is NOT freed and stays valid, so no freed work storage can remain
 * referenced by a kernel object; the caller keeps the handle and the failure is
 * reported natively. */
mhxx_native_mutex_result mhxx_native_mutex_delete(mhxx_native_mutex *mutex);

#endif /* MHXX_PLATFORM_VITA_NATIVE_MUTEX_H */
