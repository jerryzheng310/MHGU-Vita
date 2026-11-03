/* Native PS Vita kernel mutex backend (light-weight kernel mutex).
 *
 * This is the only file in the native start-up slice that includes a PSP2
 * header.  The common C (application.c, startup_registry.c) sees only the opaque
 * mhxx_native_mutex handle from native_mutex.h.
 *
 * SDK FACTS TAKEN FROM THE LOCAL HEADERS (not from memory):
 *   /usr/local/vitasdk/arm-vita-eabi/include/psp2/kernel/threadmgr/lw_mutex.h
 *     int sceKernelCreateLwMutex(SceKernelLwMutexWork *pWork, const char *pName,
 *                                unsigned int attr, int initCount,
 *                                const SceKernelLwMutexOptParam *pOptParam);
 *     int sceKernelDeleteLwMutex(SceKernelLwMutexWork *pWork);
 *     int sceKernelLockLwMutex(SceKernelLwMutexWork *pWork, int lockCount,
 *                              unsigned int *pTimeout);
 *     int sceKernelUnlockLwMutex(SceKernelLwMutexWork *pWork, int unlockCount);
 *   /usr/local/vitasdk/arm-vita-eabi/include/psp2common/kernel/threadmgr.h
 *     typedef struct SceKernelLwMutexWork { SceInt64 data[4]; } ...   (0x20 bytes)
 *     typedef struct SceKernelLwMutexOptParam { SceSize size; } ...   (0x04 bytes)
 *     SCE_KERNEL_MUTEX_ATTR_RECURSIVE / SCE_KERNEL_MUTEX_ATTR_CEILING appear in
 *     the generic SceKernelMutexAttribute enum only: the lwmutex API takes a
 *     plain `unsigned int attr` and the headers declare no separate lwmutex
 *     attribute enum.  That absence does NOT prove lwmutex lacks recursive
 *     attribute bits - this header set simply does not document them.  This
 *     bounded leaf never recurses, so it chooses attr 0 (no attribute at all):
 *     no attribute is claimed and none is invented.
 *
 * WHAT THIS BACKEND DOES NOT DO
 *   no spin loop standing in for a wait, no semaphore or event standing in for a
 *   mutex, no copied work structure, no static/global SDK-owned mutex, no direct
 *   kernel SVC, no ignored kernel error and no fabricated success.  A negative
 *   sceKernel* return is surfaced as MHXX_NATIVE_MUTEX_ERR_KERNEL carrying the
 *   raw native code in `platform_error`.
 *
 * STORAGE
 *   SceKernelLwMutexWork is 0x20 bytes of SceInt64 and the kernel fills it in
 *   place, so it must be 8-byte aligned.  The handle is heap allocated (malloc's
 *   result is aligned for any fundamental type) with the work area as the first
 *   member, and the alignment is verified at run time before the kernel is
 *   called.  Exactly one live copy exists per handle; it is never copied.
 */
#include <stddef.h>
#include <stdlib.h>

#include <psp2/kernel/threadmgr/lw_mutex.h>

#include "native_mutex.h"

/* The kernel mutex name is supplied by the owner; attr 0 and initCount 0 create
 * an ordinary UNLOCKED, non-recursive mutex: nothing owns it after create, so the
 * first lock below is a normal first acquisition by the calling thread.  (With
 * initCount 1 the kernel would hand the object out already owned and that first
 * lock would be a recursive re-acquisition instead.)  Lock and unlock each move
 * exactly one count. */
#define MHXX_NATIVE_MUTEX_ATTR_NONE 0u
#define MHXX_NATIVE_MUTEX_INIT_COUNT 0
#define MHXX_NATIVE_MUTEX_LOCK_COUNT 1
#define MHXX_NATIVE_MUTEX_UNLOCK_COUNT 1

struct mhxx_native_mutex {
    /* Must stay first: the kernel fills this in place and it needs 8-byte
     * alignment, which the heap allocation of the whole struct provides. */
    SceKernelLwMutexWork work;
    /* 1 = the kernel object behind `work` is live and may be used/deleted. */
    uint8_t created;
    uint8_t reserved[7];
};

_Static_assert(sizeof(SceKernelLwMutexWork) == 0x20u,
               "the SDK work area must stay the 0x20 bytes the kernel expects");
_Static_assert(offsetof(struct mhxx_native_mutex, work) == 0u,
               "the SDK work area must stay the first member for alignment");

static mhxx_native_mutex_result mutex_result(mhxx_native_mutex_status status, int platform_error)
{
    mhxx_native_mutex_result result;

    result.status = status;
    result.platform_error = platform_error;
    return result;
}

/* 8-byte alignment of the SDK work area, checked before any kernel call. */
static int mutex_work_aligned(const mhxx_native_mutex *mutex)
{
    return (((uintptr_t)&mutex->work) & 7u) == 0u;
}

mhxx_native_mutex_result mhxx_native_mutex_create(mhxx_native_mutex **out_mutex,
                                                  const char *name)
{
    mhxx_native_mutex *mutex;
    int kernel_id;

    if (out_mutex == NULL || name == NULL) {
        return mutex_result(MHXX_NATIVE_MUTEX_ERR_PRECONDITION, 0);
    }
    *out_mutex = NULL;

    mutex = (mhxx_native_mutex *)malloc(sizeof(*mutex));
    if (mutex == NULL) {
        return mutex_result(MHXX_NATIVE_MUTEX_ERR_STORAGE, 0);
    }
    mutex->created = 0u;
    if (!mutex_work_aligned(mutex)) {
        free(mutex);
        return mutex_result(MHXX_NATIVE_MUTEX_ERR_STORAGE, 0);
    }

    kernel_id = sceKernelCreateLwMutex(&mutex->work, name,
                                       MHXX_NATIVE_MUTEX_ATTR_NONE,
                                       MHXX_NATIVE_MUTEX_INIT_COUNT,
                                       NULL);
    if (kernel_id < 0) {
        /* No kernel object exists; only the host storage is released. */
        free(mutex);
        return mutex_result(MHXX_NATIVE_MUTEX_ERR_KERNEL, kernel_id);
    }

    mutex->created = 1u;
    *out_mutex = mutex;
    return mutex_result(MHXX_NATIVE_MUTEX_OK, 0);
}

mhxx_native_mutex_result mhxx_native_mutex_lock(mhxx_native_mutex *mutex)
{
    int rc;

    if (mutex == NULL || mutex->created == 0u || !mutex_work_aligned(mutex)) {
        return mutex_result(MHXX_NATIVE_MUTEX_ERR_PRECONDITION, 0);
    }
    /* pTimeout == NULL: the recovered 0x002E4FC8 call site passes no timeout, so
     * the native call waits until the lock is granted instead of inventing one. */
    rc = sceKernelLockLwMutex(&mutex->work, MHXX_NATIVE_MUTEX_LOCK_COUNT, NULL);
    if (rc < 0) {
        return mutex_result(MHXX_NATIVE_MUTEX_ERR_KERNEL, rc);
    }
    return mutex_result(MHXX_NATIVE_MUTEX_OK, 0);
}

mhxx_native_mutex_result mhxx_native_mutex_unlock(mhxx_native_mutex *mutex)
{
    int rc;

    if (mutex == NULL || mutex->created == 0u || !mutex_work_aligned(mutex)) {
        return mutex_result(MHXX_NATIVE_MUTEX_ERR_PRECONDITION, 0);
    }
    rc = sceKernelUnlockLwMutex(&mutex->work, MHXX_NATIVE_MUTEX_UNLOCK_COUNT);
    if (rc < 0) {
        return mutex_result(MHXX_NATIVE_MUTEX_ERR_KERNEL, rc);
    }
    return mutex_result(MHXX_NATIVE_MUTEX_OK, 0);
}

mhxx_native_mutex_result mhxx_native_mutex_delete(mhxx_native_mutex *mutex)
{
    int rc;

    if (mutex == NULL || mutex->created == 0u || !mutex_work_aligned(mutex)) {
        return mutex_result(MHXX_NATIVE_MUTEX_ERR_PRECONDITION, 0);
    }
    rc = sceKernelDeleteLwMutex(&mutex->work);
    if (rc < 0) {
        /* The kernel may still reference `work`, so the handle is NOT freed and
         * stays valid for a retry; the failure is reported natively. */
        return mutex_result(MHXX_NATIVE_MUTEX_ERR_KERNEL, rc);
    }
    mutex->created = 0u;
    free(mutex);
    return mutex_result(MHXX_NATIVE_MUTEX_OK, 0);
}
