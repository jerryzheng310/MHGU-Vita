/* AOT guest memory bridge for the Vita build - the implementation of aot_memory.h.
 *
 * REAL BACKING, NOT A BIAS
 *   Every mapped guest region gets its own sceKernelAllocMemBlock block of
 *   SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, sized page-rounded upward with
 *   SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT + alignment = MHGU_AOT_PAGE_SIZE, and its native address
 *   comes from sceKernelGetMemBlockBase.  A guest address is therefore never a native address, never a
 *   truncated GUEST_BASE sum, and never the same value as another view's address: alias views store the
 *   offset they share inside one backing block and increment that block's reference count.
 *
 * SDK FACTS TAKEN FROM THE LOCAL HEADERS (not from memory)
 *   /usr/local/vitasdk/arm-vita-eabi/include/psp2/kernel/sysmem.h
 *     SceUID sceKernelAllocMemBlock(const char *, SceKernelMemBlockType, SceSize, SceKernelAllocMemBlockOpt *);
 *     int    sceKernelGetMemBlockBase(SceUID, void **);
 *     int    sceKernelFreeMemBlock(SceUID);
 *     int    sceKernelGetFreeMemorySize(SceKernelFreeMemorySizeInfo *);   (info.size = sizeof first)
 *     SceUID sceKernelFindMemBlockByAddr(const void *, SceSize);           (names the block only; it
 *             cannot say which guest address a native pointer came from, so guest lookup uses the view
 *             table below and reports AMBIGUOUS instead of picking a view.)
 *   /usr/local/vitasdk/arm-vita-eabi/include/psp2common/kernel/sysmem.h
 *     SCE_KERNEL_MEMBLOCK_TYPE_USER_RW (0x0C20D060), SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT.
 *   A negative return is never turned into success: it is reported as MHGU_AOT_ERR_KERNEL carrying the raw
 *   code in platform_error, and the kernel ownership it came with is kept so no block is lost.
 *
 * NO INVENTED CAPACITY
 *   sceKernelGetFreeMemorySize is called for real at init (before the bridge becomes READY) and again on
 *   every query_budget.  Its size_user is a snapshot budget only; no device size, no "2.5 GB" and no
 *   available-constant is assumed anywhere, and a map is refused only by the kernel itself.
 *
 * SYNCHRONISATION
 *   One real PSV kernel mutex from src/platform/vita/native_mutex.[ch] guards every table mutation, every
 *   lookup and every copy, so map/unmap cannot move a block under a copy or an atomic.  A borrow additionally
 *   pins its backing so the native pointer it handed out stays valid, and unmap refuses with BUSY while any
 *   pin is held.  No performance is claimed, and nothing is re-entrant: mhgu_aot_init/shutdown belong to the
 *   caller alone with no guest thread running.  A failed unlock is reported (MHGU_AOT_ERR_UNLOCK) and never
 *   presented as a released lock; already-copied bytes and already-applied mutations are never rolled back.
 *
 * THREADS
 *   The borrow list is real C11 thread storage (_Thread_local), not a fake thread id and not a global list:
 *   a borrow is closed by the thread that opened it, and raw G2H/H2G only see the calling thread's spans.
 *   On this target that costs real emutls/pthread/CRT references, which are deliberately left undefined in
 *   the archive rather than faked.
 *
 * OUTLINE OF THIS FILE
 *   small result/lock helpers, then the view/backing lookups, then lifecycle, mapping, bulk copy, borrows,
 *   and finally the width-aware fast paths and the atomics that src/aot/include/cpu.h compiles into the
 *   recompiled game code.  The plain fast paths copy with memcpy, so no unaligned native access happens and
 *   the byte order is the host's (ARMv7-A little-endian, which is what the guest code is lifted for).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/sysmem.h>

#include "aot_memory.h"
#include "native_mutex.h"

#define AOT_MUTEX_NAME "mhgu_aot_mem"
/* A live borrow record, so a stale or already-closed handle is detected instead of acting twice. */
#define AOT_BORROW_LIVE 0x4c1b0000u
#define AOT_BORROW_DEAD 0xdeadbeefu

typedef struct aot_backing {
    uint64_t uid;    /* the SceUID the kernel returned (0 is a valid UID); `used` records ownership */
    void *base;      /* sceKernelGetMemBlockBase result; NULL while the base is unknown */
    uint32_t nbyte;  /* physical bytes actually requested (page-rounded) */
    uint32_t views;  /* live views sharing this block (its reference count) */
    uint32_t pins;   /* live borrows holding it */
    uint8_t used;    /* slot in use */
} aot_backing;

typedef struct aot_view {
    uint32_t guest;  /* guest base of this view */
    uint32_t size;   /* logical bytes of this view */
    uint32_t type;   /* caller's region tag, stored unchanged */
    uint32_t perm;   /* guest permission bits */
    uint32_t offset; /* byte offset of `guest` inside the backing block */
    int32_t backing; /* index into g_backings */
    uint8_t used;
} aot_view;

typedef struct mhgu_aot_borrow {
    uint32_t magic;  /* AOT_BORROW_LIVE while pinned */
    uint32_t guest;
    uint32_t size;
    uint32_t access;
    void *ptr;       /* the native address the caller received: backing base + offset */
    int32_t backing; /* index into g_backings, so close can drop the pin */
    struct mhgu_aot_borrow *next; /* the opening thread's list */
} aot_borrow;

enum aot_state { AOT_DOWN = 0, AOT_PARTIAL = 1, AOT_READY = 2 };

static int g_state = AOT_DOWN;
static mhxx_native_mutex *g_mutex;
static aot_backing g_backings[MHGU_AOT_MAX_BACKINGS];
static aot_view g_views[MHGU_AOT_MAX_VIEWS];
static aot_borrow g_borrows[MHGU_AOT_MAX_BORROWS];
/* Real thread storage: the pins belong to the thread that opened them. */
static _Thread_local aot_borrow *tls_borrows;
/* The raw native code behind the last fast-path failure, printed by mhgu_aot_fatal.  The fast paths return a
 * compact int instead of a Result, so the platform error travels here rather than in the return value. */
static _Thread_local int tls_platform_error;

static mhgu_aot_result aot_res(mhgu_aot_status status, int platform_error)
{
    mhgu_aot_result result;

    result.status = status;
    result.platform_error = platform_error;
    result.bytes_completed = 0u;
    result.detail = 0u;
    return result;
}

/* A failed lock is a sceKernel* failure; a failed release is reported as such and never hidden. */
static int aot_lock(void)
{
    mhxx_native_mutex_result r;

    if (g_mutex == NULL) {
        return -1;
    }
    r = mhxx_native_mutex_lock(g_mutex);
    if (r.status != MHXX_NATIVE_MUTEX_OK) {
        tls_platform_error = r.platform_error;
        return r.platform_error < 0 ? r.platform_error : -1;
    }
    return 0;
}

static int aot_unlock(void)
{
    mhxx_native_mutex_result r;

    if (g_mutex == NULL) {
        return 0; /* never created: there is nothing to release */
    }
    r = mhxx_native_mutex_unlock(g_mutex);
    if (r.status != MHXX_NATIVE_MUTEX_OK) {
        tls_platform_error = r.platform_error;
        return r.platform_error < 0 ? r.platform_error : -1;
    }
    return 0;
}

/* Release the lock, keeping the operation's own outcome.  If only the release failed the Result becomes
 * MHGU_AOT_ERR_UNLOCK: the mutation stays applied, but the caller is told the lock is not confirmed free. */
static mhgu_aot_result aot_finish(mhgu_aot_result result)
{
    int rc = aot_unlock();

    if (rc != 0) {
        if (result.status == MHGU_AOT_OK) {
            result.status = MHGU_AOT_ERR_UNLOCK;
            result.platform_error = rc;
        } else if (result.platform_error == 0) {
            result.platform_error = rc;
        }
    }
    return result;
}

/* Same folding for the compact fast-path code (0 = success, -(status) = failure). */
static int aot_release(int code)
{
    int rc = aot_unlock();

    if (code != 0) {
        if (rc != 0 && tls_platform_error == 0) {
            tls_platform_error = rc;
        }
        return code;
    }
    if (rc != 0) {
        return -(int)MHGU_AOT_ERR_UNLOCK;
    }
    return 0;
}

static mhgu_aot_result aot_check_span(uint32_t guest, uint32_t size)
{
    if (size == 0u) {
        return aot_res(MHGU_AOT_ERR_SIZE, 0);
    }
    if ((uint64_t)guest + (uint64_t)size > MHGU_AOT_GUEST_LIMIT) {
        return aot_res(MHGU_AOT_ERR_OVERFLOW, 0); /* endpoints stay inside the 32-bit guest space, no wrap */
    }
    return aot_res(MHGU_AOT_OK, 0);
}

static int aot_perm_ok(uint32_t perm)
{
    return perm != 0u && (perm & ~MHGU_AOT_PERM_ALL) == 0u;
}

static int aot_width_ok(uint32_t width)
{
    return width == 1u || width == 2u || width == 4u || width == 8u;
}

/* ---- view / backing lookups (call with the lock held) ------------------------------------------- */

static aot_view *view_at(uint32_t guest)
{
    uint32_t i;

    for (i = 0u; i < MHGU_AOT_MAX_VIEWS; i++) {
        aot_view *v = &g_views[i];

        if (v->used != 0u && (uint64_t)guest >= (uint64_t)v->guest &&
            (uint64_t)guest < (uint64_t)v->guest + (uint64_t)v->size) {
            return v;
        }
    }
    return NULL;
}

static aot_backing *backing_of(const aot_view *view)
{
    return &g_backings[view->backing];
}

/* The native address of a guest address inside its own view: base + view offset + view-local offset. */
static void *native_at(const aot_view *view, uint32_t guest)
{
    aot_backing *b = backing_of(view);

    if (b->base == NULL) {
        return NULL; /* allocated block whose base the kernel never gave us: never a fake pointer */
    }
    return (void *)((char *)b->base + (uintptr_t)view->offset + (uintptr_t)(guest - view->guest));
}

static int view_free_slot(void)
{
    uint32_t i;

    for (i = 0u; i < MHGU_AOT_MAX_VIEWS; i++) {
        if (g_views[i].used == 0u) {
            return (int)i;
        }
    }
    return -1;
}

static int backing_free_slot(void)
{
    uint32_t i;

    for (i = 0u; i < MHGU_AOT_MAX_BACKINGS; i++) {
        if (g_backings[i].used == 0u) {
            return (int)i;
        }
    }
    return -1;
}

static aot_borrow *borrow_free_slot(void)
{
    uint32_t i;

    for (i = 0u; i < MHGU_AOT_MAX_BORROWS; i++) {
        if (g_borrows[i].magic == 0u) {
            return &g_borrows[i];
        }
    }
    return NULL;
}

static int aot_overlaps(uint32_t guest, uint32_t size)
{
    uint32_t i;

    for (i = 0u; i < MHGU_AOT_MAX_VIEWS; i++) {
        const aot_view *v = &g_views[i];

        if (v->used != 0u && (uint64_t)guest < (uint64_t)v->guest + (uint64_t)v->size &&
            (uint64_t)v->guest < (uint64_t)guest + (uint64_t)size) {
            return 1;
        }
    }
    return 0;
}

static uint32_t aot_count_views(void)
{
    uint32_t i, n = 0u;

    for (i = 0u; i < MHGU_AOT_MAX_VIEWS; i++) {
        n += (g_views[i].used != 0u) ? 1u : 0u;
    }
    return n;
}

static uint32_t aot_count_borrows(void)
{
    uint32_t i, n = 0u;

    for (i = 0u; i < MHGU_AOT_MAX_BORROWS; i++) {
        n += (g_borrows[i].magic == AOT_BORROW_LIVE) ? 1u : 0u;
    }
    return n;
}

/* ---- lifecycle ---------------------------------------------------------------------------------- */

mhgu_aot_result mhgu_aot_init(void)
{
    mhxx_native_mutex_result mr;
    SceKernelFreeMemorySizeInfo info;
    int rc;

    if (g_state != AOT_DOWN) {
        return aot_res(MHGU_AOT_ERR_ALREADY, 0); /* a live or partially live bridge is kept as it is */
    }
    mr = mhxx_native_mutex_create(&g_mutex, AOT_MUTEX_NAME);
    if (mr.status != MHXX_NATIVE_MUTEX_OK) {
        g_mutex = NULL;
        return aot_res(mr.platform_error < 0 ? MHGU_AOT_ERR_KERNEL : MHGU_AOT_ERR_STORAGE, mr.platform_error);
    }
    /* The mutex is live from here on: a later failure leaves it in AOT_PARTIAL for shutdown to release
     * instead of losing a kernel object. */
    g_state = AOT_PARTIAL;
    memset(&info, 0, sizeof(info));
    info.size = (int)sizeof(info); /* the SDK requires the struct size before the call */
    rc = sceKernelGetFreeMemorySize(&info);
    if (rc < 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    g_state = AOT_READY; /* real mutex + real free-memory query: only now is the bridge usable */
    return aot_res(MHGU_AOT_OK, 0);
}

mhgu_aot_result mhgu_aot_shutdown(void)
{
    uint32_t views, borrows, i;
    mhgu_aot_result result;
    int rc;

    if (g_state == AOT_DOWN) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0); /* nothing was ever created */
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    views = aot_count_views();
    borrows = aot_count_borrows();
    if (views != 0u || borrows != 0u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = views; /* bytes_completed stays 0: nothing was released */
        return aot_finish(result);
    }
    result = aot_res(MHGU_AOT_OK, 0);
    for (i = 0u; i < MHGU_AOT_MAX_BACKINGS; i++) {
        aot_backing *b = &g_backings[i];
        int uid;

        if (b->used == 0u) {
            continue; /* uid 0 is a valid SceUID: only `used` says this slot owns a block */
        }
        uid = (int)(int64_t)b->uid;
        rc = sceKernelFreeMemBlock(uid);
        if (rc < 0) {
            /* Ownership is kept (used + uid stay) so the block is never lost: a later shutdown retries. */
            result.status = MHGU_AOT_ERR_KERNEL;
            result.platform_error = rc;
            continue;
        }
        memset(b, 0, sizeof(*b));
    }
    /* The lock goes first: the kernel object must not be deleted while it is held. */
    result = aot_finish(result);
    if (result.status != MHGU_AOT_OK) {
        return result; /* the lock is not confirmed released: keep the state and report it */
    }
    if (g_mutex != NULL) {
        mhxx_native_mutex_result dr = mhxx_native_mutex_delete(g_mutex);

        if (dr.status != MHXX_NATIVE_MUTEX_OK) {
            g_state = AOT_PARTIAL; /* the mutex is still live: the bridge stays half-up for a retry */
            return aot_res(dr.platform_error < 0 ? MHGU_AOT_ERR_KERNEL : MHGU_AOT_ERR_STORAGE,
                           dr.platform_error);
        }
        g_mutex = NULL;
    }
    g_state = AOT_DOWN;
    return result;
}

mhgu_aot_result mhgu_aot_query_budget(mhgu_aot_budget *out)
{
    SceKernelFreeMemorySizeInfo info;
    uint32_t i;
    int rc;

    if (out == NULL) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    memset(&info, 0, sizeof(info));
    info.size = (int)sizeof(info);
    rc = sceKernelGetFreeMemorySize(&info); /* a fresh snapshot on every call, never a cached capacity */
    if (rc < 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    memset(out, 0, sizeof(*out));
    out->user_rw = (uint64_t)(int64_t)info.size_user;
    out->user_cdram = (uint64_t)(int64_t)info.size_cdram;
    out->user_phycont = (uint64_t)(int64_t)info.size_phycont;
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    for (i = 0u; i < MHGU_AOT_MAX_BACKINGS; i++) {
        if (g_backings[i].used != 0u) {
            out->live_backings++;
            out->backing_bytes += (uint64_t)g_backings[i].nbyte; /* uid 0 still owns real bytes */
        }
    }
    out->live_views = aot_count_views();
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

/* ---- mapping ------------------------------------------------------------------------------------ */

mhgu_aot_result mhgu_aot_map(uint32_t guest, uint32_t size, uint32_t type, uint32_t perm)
{
    char name[24];
    SceKernelAllocMemBlockOpt opt;
    aot_backing *backing;
    aot_view *view;
    mhgu_aot_result result;
    uint64_t physical;
    uint32_t nbyte;
    void *base = NULL;
    SceUID uid;
    int bslot, vslot, rc;

    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    result = aot_check_span(guest, size);
    if (result.status != MHGU_AOT_OK) {
        return result;
    }
    if (!aot_perm_ok(perm)) {
        return aot_res(MHGU_AOT_ERR_PERM, 0);
    }
    /* The physical block is page-rounded and that rounding is checked for overflow before it is used. */
    physical = (uint64_t)size + (uint64_t)(MHGU_AOT_PAGE_SIZE - 1u);
    if (physical > (uint64_t)UINT32_MAX) {
        return aot_res(MHGU_AOT_ERR_OVERFLOW, 0);
    }
    nbyte = (uint32_t)(physical & ~(uint64_t)(MHGU_AOT_PAGE_SIZE - 1u));

    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    if (aot_overlaps(guest, size) != 0) {
        return aot_finish(aot_res(MHGU_AOT_ERR_OVERLAP, 0));
    }
    bslot = backing_free_slot();
    vslot = view_free_slot();
    if (bslot < 0 || vslot < 0) {
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0)); /* a full table is not a kernel failure */
    }
    backing = &g_backings[bslot];
    view = &g_views[vslot];

    (void)snprintf(name, sizeof(name), "mhgu_aot_b%03d", bslot);
    memset(&opt, 0, sizeof(opt));
    opt.size = (SceSize)sizeof(opt);
    opt.attr = SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT;
    opt.alignment = (SceSize)MHGU_AOT_PAGE_SIZE;
    uid = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (SceSize)nbyte, &opt);
    if (uid < 0) {
        return aot_finish(aot_res(MHGU_AOT_ERR_KERNEL, (int)uid));
    }
    /* Record the ownership before anything else can fail: a block whose base is unknown must still be
     * released by shutdown, so it is never dropped and never reported as a mapped region. */
    memset(backing, 0, sizeof(*backing));
    backing->used = 1u;
    backing->uid = (uint64_t)(int64_t)uid;
    backing->nbyte = nbyte;
    rc = sceKernelGetMemBlockBase(uid, &base);
    if (rc < 0) {
        return aot_finish(aot_res(MHGU_AOT_ERR_KERNEL, rc)); /* the raw kernel code, never invented */
    }
    if (base == NULL) {
        /* Success with no native base: the backing is unusable, but the allocated block is already
         * owned (used + uid are kept) and shutdown frees it.  This is not a kernel return of -1. */
        return aot_finish(aot_res(MHGU_AOT_ERR_STORAGE, 0));
    }
    /* The real owned block is cleared once, before the view is published.  Alias views never clear the
     * shared data again. */
    memset(base, 0, (size_t)nbyte);
    backing->base = base;
    backing->views = 1u;
    memset(view, 0, sizeof(*view));
    view->used = 1u;
    view->guest = guest;
    view->size = size;
    view->type = type;
    view->perm = perm;
    view->offset = 0u;
    view->backing = (int32_t)bslot;
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

mhgu_aot_result mhgu_aot_alias(uint32_t dst, uint32_t src, uint32_t size, uint32_t type, uint32_t perm)
{
    aot_backing *backing;
    const aot_view *source;
    aot_view *view;
    mhgu_aot_result result;
    uint64_t off;
    int vslot, rc;

    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    result = aot_check_span(dst, size);
    if (result.status != MHGU_AOT_OK) {
        return result;
    }
    result = aot_check_span(src, size);
    if (result.status != MHGU_AOT_OK) {
        return result;
    }
    if (!aot_perm_ok(perm)) {
        return aot_res(MHGU_AOT_ERR_PERM, 0);
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    if (aot_overlaps(dst, size) != 0) {
        return aot_finish(aot_res(MHGU_AOT_ERR_OVERLAP, 0));
    }
    /* The source span must sit inside ONE live view, i.e. inside one contiguous backing, and inside the
     * physical bytes that backing really has; a span crossing views gets no alias. */
    source = view_at(src);
    if (source == NULL ||
        (uint64_t)src + (uint64_t)size > (uint64_t)source->guest + (uint64_t)source->size) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
    }
    backing = backing_of(source);
    off = (uint64_t)source->offset + ((uint64_t)src - (uint64_t)source->guest);
    if (off + (uint64_t)size > (uint64_t)backing->nbyte) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
    }
    if (backing->base == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_KERNEL, 0));
    }
    vslot = view_free_slot();
    if (vslot < 0) {
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0));
    }
    view = &g_views[vslot];
    memset(view, 0, sizeof(*view));
    view->used = 1u;
    view->guest = dst;
    view->size = size;
    view->type = type;
    view->perm = perm;
    view->offset = (uint32_t)off;
    view->backing = source->backing;
    backing->views++; /* shared backing, one more reference; no new block, no clearing */
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

mhgu_aot_result mhgu_aot_unmap(uint32_t guest)
{
    aot_backing *backing;
    aot_view *view;
    mhgu_aot_result result;
    int uid, rc;

    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    view = view_at(guest);
    if (view == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
    }
    if (view->guest != guest) {
        result = aot_res(MHGU_AOT_ERR_RANGE, 0);
        result.detail = view->guest; /* only a view base names that view */
        return aot_finish(result);
    }
    backing = backing_of(view);
    if (backing->pins != 0u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = backing->pins;
        return aot_finish(result); /* nothing changes while a borrow hands out pointers into the block */
    }
    memset(view, 0, sizeof(*view));
    backing->views--;
    if (backing->views != 0u) {
        return aot_finish(aot_res(MHGU_AOT_OK, 0)); /* alias views still hold the block */
    }
    /* 0 is a valid SceUID, so a used backing is always freed by the uid the kernel returned. */
    uid = (int)(int64_t)backing->uid;
    rc = sceKernelFreeMemBlock(uid);
    if (rc < 0) {
        /* The last reference is gone but the kernel kept the block: ownership stays recorded (uid, base)
         * for shutdown to retry, and the failure is reported instead of pretending success. */
        return aot_finish(aot_res(MHGU_AOT_ERR_KERNEL, rc));
    }
    memset(backing, 0, sizeof(*backing));
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

mhgu_aot_result mhgu_aot_query(uint32_t guest, mhgu_aot_region_info *out)
{
    const aot_view *view;
    const aot_backing *backing;
    int rc;

    if (out == NULL) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    memset(out, 0, sizeof(*out));
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    view = view_at(guest);
    if (view == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0)); /* only real mappings are reported */
    }
    backing = backing_of(view);
    out->guest = view->guest;
    out->size = view->size;
    out->type = view->type;
    out->perm = view->perm;
    out->backing = (uint32_t)view->backing;
    out->offset = view->offset;
    out->views = backing->views;
    out->pins = backing->pins;
    out->native_uid = backing->uid;
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

mhgu_aot_result mhgu_aot_protect_view(uint32_t guest, uint32_t size, uint32_t perm)
{
    aot_view *view;
    aot_backing *backing;
    mhgu_aot_result result;
    int rc;

    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    result = aot_check_span(guest, size);
    if (result.status != MHGU_AOT_OK) {
        return result;
    }
    if (!aot_perm_ok(perm)) {
        return aot_res(MHGU_AOT_ERR_PERM, 0);
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    view = view_at(guest);
    if (view == NULL || view->guest != guest || view->size != size) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0)); /* exactly one live view, never a subrange */
    }
    backing = backing_of(view);
    if (backing->pins != 0u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = backing->pins;
        return aot_finish(result); /* nothing changes while a borrow hands out pointers */
    }
    view->perm = perm;
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

/* ---- bulk copy, one fragment per view ---------------------------------------------------------------- */

/* Copy between a guest span and a caller buffer.  `dst` non-NULL copies out of the guest, `src` non-NULL
 * copies in.  Each fragment goes through the view that actually owns those guest bytes, so regions that are
 * adjacent in the guest space but not in memory are still copied correctly, and the copy stops at the first
 * unmapped / forbidden byte with bytes_completed saying what happened. */
static mhgu_aot_result aot_take_locked(uint32_t guest, uint32_t size, void *dst, const void *src,
                                       uint32_t need)
{
    mhgu_aot_result result = aot_res(MHGU_AOT_OK, 0);
    uint32_t done = 0u;

    while (done < size) {
        uint32_t at = guest + done; /* guest + size was checked against 2^32 by the caller */
        uint64_t room;
        uint32_t chunk;
        aot_view *view;
        void *nat;

        view = view_at(at);
        if (view == NULL) {
            result.status = MHGU_AOT_ERR_RANGE;
            break;
        }
        if ((view->perm & need) != need) {
            result.status = MHGU_AOT_ERR_PERM;
            result.detail = view->perm;
            break;
        }
        room = (uint64_t)view->guest + (uint64_t)view->size - (uint64_t)at;
        chunk = room > (uint64_t)(size - done) ? (uint32_t)(size - done) : (uint32_t)room;
        nat = native_at(view, at);
        if (nat == NULL) {
            result.status = MHGU_AOT_ERR_KERNEL;
            break;
        }
        if (dst != NULL) {
            memcpy((char *)dst + (size_t)done, nat, (size_t)chunk);
        } else {
            memcpy(nat, (const char *)src + (size_t)done, (size_t)chunk);
        }
        done += chunk;
    }
    result.bytes_completed = done;
    return result;
}

mhgu_aot_result mhgu_aot_read(uint32_t guest, uint32_t size, void *dst)
{
    mhgu_aot_result result;
    int rc;

    if (dst == NULL) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    result = aot_check_span(guest, size);
    if (result.status != MHGU_AOT_OK) {
        return result;
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    return aot_finish(aot_take_locked(guest, size, dst, NULL, MHGU_AOT_PERM_R));
}

mhgu_aot_result mhgu_aot_write(uint32_t guest, uint32_t size, const void *src)
{
    mhgu_aot_result result;
    int rc;

    if (src == NULL) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    result = aot_check_span(guest, size);
    if (result.status != MHGU_AOT_OK) {
        return result;
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    return aot_finish(aot_take_locked(guest, size, NULL, src, MHGU_AOT_PERM_W));
}

/* ---- borrows (pins) ------------------------------------------------------------------------------ */

mhgu_aot_result mhgu_aot_borrow_open(uint32_t guest, uint32_t size, uint32_t access,
                                     mhgu_aot_borrow **out_borrow, void **out_ptr)
{
    aot_backing *backing;
    aot_borrow *borrow;
    aot_view *view;
    mhgu_aot_result result;
    void *nat;
    int rc;

    if (out_borrow == NULL || out_ptr == NULL) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    *out_borrow = NULL;
    *out_ptr = NULL;
    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    result = aot_check_span(guest, size);
    if (result.status != MHGU_AOT_OK) {
        return result;
    }
    if (!aot_perm_ok(access)) {
        return aot_res(MHGU_AOT_ERR_PERM, 0);
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    view = view_at(guest); /* one view only: a pin never spans two regions */
    if (view == NULL ||
        (uint64_t)guest + (uint64_t)size > (uint64_t)view->guest + (uint64_t)view->size) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
    }
    if ((view->perm & access) != access) {
        result = aot_res(MHGU_AOT_ERR_PERM, 0);
        result.detail = view->perm;
        return aot_finish(result);
    }
    backing = backing_of(view);
    nat = native_at(view, guest);
    if (nat == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_KERNEL, 0));
    }
    borrow = borrow_free_slot();
    if (borrow == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0));
    }
    memset(borrow, 0, sizeof(*borrow));
    borrow->magic = AOT_BORROW_LIVE;
    borrow->guest = guest;
    borrow->size = size;
    borrow->access = access;
    borrow->ptr = nat;
    borrow->backing = view->backing;
    borrow->next = tls_borrows;
    tls_borrows = borrow; /* the opening thread owns this record */
    backing->pins++;      /* the backing cannot be freed while the caller holds the pointer */
    *out_borrow = borrow;
    *out_ptr = nat;
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

mhgu_aot_result mhgu_aot_borrow_close(mhgu_aot_borrow **borrow)
{
    aot_borrow **link, *record;
    int rc;

    if (borrow == NULL || *borrow == NULL) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    if (g_state == AOT_DOWN) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    record = *borrow;
    if (record->magic != AOT_BORROW_LIVE) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0); /* already closed, or not a bridge record */
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    /* The record must hang on the CALLING thread's list: another thread cannot close it, and its pin stays. */
    for (link = &tls_borrows; *link != NULL; link = &(*link)->next) {
        if (*link == record) {
            break;
        }
    }
    if (*link == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_THREAD, 0));
    }
    *link = record->next;
    if (g_backings[record->backing].pins != 0u) {
        g_backings[record->backing].pins--;
    }
    memset(record, 0, sizeof(*record)); /* the slot is free again; a retry sees a dead magic */
    /* The unlink, pin drop and slot retirement are already committed, so the caller's handle is cleared
     * before the unlock: a failed unlock is returned as ERR_UNLOCK, never as a still-live handle. */
    *borrow = NULL;
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

mhgu_aot_result mhgu_aot_borrow_ptr(const mhgu_aot_borrow *borrow, uint32_t guest, void **out_ptr)
{
    const aot_borrow *record;
    mhgu_aot_result result;

    if (borrow == NULL || out_ptr == NULL) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    *out_ptr = NULL;
    result = aot_check_span(guest, 1u);
    if (result.status != MHGU_AOT_OK) {
        return result;
    }
    record = borrow;
    if (record->magic != AOT_BORROW_LIVE) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    if ((uint64_t)guest < (uint64_t)record->guest ||
        (uint64_t)guest >= (uint64_t)record->guest + (uint64_t)record->size) {
        return aot_res(MHGU_AOT_ERR_RANGE, 0);
    }
    /* The pin keeps the backing alive, so the pointer stays valid without taking the lock. */
    *out_ptr = (void *)((char *)record->ptr + (uintptr_t)(guest - record->guest));
    return aot_res(MHGU_AOT_OK, 0);
}

mhgu_aot_result mhgu_aot_borrow_h2g(const mhgu_aot_borrow *borrow, const void *p, uint32_t *out_guest)
{
    const aot_borrow *record;
    uintptr_t lo, x;

    if (borrow == NULL || p == NULL || out_guest == NULL) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    *out_guest = 0u;
    record = borrow;
    if (record->magic != AOT_BORROW_LIVE) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    lo = (uintptr_t)record->ptr;
    x = (uintptr_t)p;
    if (x < lo || x >= lo + (uintptr_t)record->size) {
        return aot_res(MHGU_AOT_ERR_RANGE, 0);
    }
    /* The borrow names its view, so an alias of the same backing resolves to THIS view's guest address. */
    *out_guest = record->guest + (uint32_t)(x - lo);
    return aot_res(MHGU_AOT_OK, 0);
}

mhgu_aot_result mhgu_aot_h2g(const void *p, uint32_t *out_guest)
{
    mhgu_aot_result result;
    uint32_t hits = 0u, i;
    uintptr_t x;
    int rc;

    if (p == NULL || out_guest == NULL) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    *out_guest = 0u;
    x = (uintptr_t)p;
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    for (i = 0u; i < MHGU_AOT_MAX_VIEWS; i++) {
        const aot_view *view = &g_views[i];
        void *nat;
        uintptr_t lo;

        if (view->used == 0u) {
            continue;
        }
        nat = native_at(view, view->guest);
        if (nat == NULL) {
            continue;
        }
        lo = (uintptr_t)nat;
        if (x >= lo && x < lo + (uintptr_t)view->size) {
            hits++;
            *out_guest = view->guest + (uint32_t)(x - lo);
        }
    }
    if (hits == 0u) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
    }
    if (hits > 1u) {
        result = aot_res(MHGU_AOT_ERR_AMBIGUOUS, 0);
        result.detail = hits;
        *out_guest = 0u; /* no owner and no bias is silently picked; use a borrow to disambiguate */
        return aot_finish(result);
    }
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

/* ---- fast paths for the recompiled game code ------------------------------------------------------- */

/* Plain access: 0 on success, -(status) on failure, with the platform error (if any) left in
 * tls_platform_error for mhgu_aot_fatal. */
static int aot_copy(uint32_t guest, uint32_t width, void *dst, const void *src, uint32_t need)
{
    mhgu_aot_result result;
    int rc;

    if (g_state != AOT_READY) {
        return -(int)MHGU_AOT_ERR_NOT_INIT;
    }
    if (!aot_width_ok(width)) {
        return -(int)MHGU_AOT_ERR_SIZE;
    }
    if (aot_check_span(guest, width).status != MHGU_AOT_OK) {
        return -(int)MHGU_AOT_ERR_OVERFLOW;
    }
    tls_platform_error = 0;
    rc = aot_lock();
    if (rc != 0) {
        return -(int)MHGU_AOT_ERR_KERNEL;
    }
    result = aot_take_locked(guest, width, dst, src, need);
    return aot_release(result.status == MHGU_AOT_OK ? 0 : -(int)result.status);
}

int mhgu_aot_ld(uint32_t guest, void *out, uint32_t width)
{
    if (out == NULL) {
        return -(int)MHGU_AOT_ERR_PRECONDITION;
    }
    return aot_copy(guest, width, out, NULL, MHGU_AOT_PERM_R);
}

int mhgu_aot_st(uint32_t guest, const void *in, uint32_t width)
{
    if (in == NULL) {
        return -(int)MHGU_AOT_ERR_PRECONDITION;
    }
    return aot_copy(guest, width, NULL, in, MHGU_AOT_PERM_W);
}

/* Pin a span for one atomic operation: it must lie inside one view, the guest permission must allow the
 * access, and BOTH the guest and the native address must be multiples of the width, so the operation is one
 * aligned access of that width and never an unaligned wide native load.  The pin is held by the caller across
 * the __atomic operation and released before the lock is. */
static int aot_pin(uint32_t guest, uint32_t width, uint32_t need, void **out_nat, aot_backing **out_backing)
{
    aot_backing *backing;
    aot_view *view;
    void *nat;

    view = view_at(guest);
    if (view == NULL ||
        (uint64_t)guest + (uint64_t)width > (uint64_t)view->guest + (uint64_t)view->size) {
        return -(int)MHGU_AOT_ERR_RANGE;
    }
    if ((view->perm & need) != need) {
        return -(int)MHGU_AOT_ERR_PERM;
    }
    nat = native_at(view, guest);
    if (nat == NULL) {
        return -(int)MHGU_AOT_ERR_KERNEL;
    }
    if ((guest % width) != 0u || ((uintptr_t)nat % (uintptr_t)width) != 0u) {
        return -(int)MHGU_AOT_ERR_PRECONDITION;
    }
    backing = backing_of(view);
    backing->pins++;
    *out_nat = nat;
    *out_backing = backing;
    return 0;
}

#define AOT_ATOMIC_LOAD_CASE(T, W)                                    \
    case W: {                                                         \
        T x = __atomic_load_n((T *)nat, __ATOMIC_ACQUIRE);            \
        memcpy(out, &x, sizeof(x));                                   \
        break;                                                        \
    }

int mhgu_aot_atomic_load(uint32_t guest, uint32_t width, void *out)
{
    aot_backing *backing = NULL;
    void *nat = NULL;
    int code, rc;

    if (out == NULL) {
        return -(int)MHGU_AOT_ERR_PRECONDITION;
    }
    if (g_state != AOT_READY) {
        return -(int)MHGU_AOT_ERR_NOT_INIT;
    }
    if (!aot_width_ok(width)) {
        return -(int)MHGU_AOT_ERR_SIZE;
    }
    tls_platform_error = 0;
    rc = aot_lock();
    if (rc != 0) {
        return -(int)MHGU_AOT_ERR_KERNEL;
    }
    code = aot_pin(guest, width, MHGU_AOT_PERM_R, &nat, &backing);
    if (code == 0) {
        switch (width) {
            AOT_ATOMIC_LOAD_CASE(uint8_t, 1u)
            AOT_ATOMIC_LOAD_CASE(uint16_t, 2u)
            AOT_ATOMIC_LOAD_CASE(uint32_t, 4u)
            AOT_ATOMIC_LOAD_CASE(uint64_t, 8u)
        default:
            code = -(int)MHGU_AOT_ERR_SIZE;
            break;
        }
        backing->pins--;
    }
    return aot_release(code);
}

#define AOT_ATOMIC_STORE_CASE(T, W)                                   \
    case W: {                                                         \
        T x;                                                          \
        memcpy(&x, val, sizeof(x));                                   \
        __atomic_store_n((T *)nat, x, __ATOMIC_RELEASE);              \
        break;                                                        \
    }

int mhgu_aot_atomic_store(uint32_t guest, uint32_t width, const void *val)
{
    aot_backing *backing = NULL;
    void *nat = NULL;
    int code, rc;

    if (val == NULL) {
        return -(int)MHGU_AOT_ERR_PRECONDITION;
    }
    if (g_state != AOT_READY) {
        return -(int)MHGU_AOT_ERR_NOT_INIT;
    }
    if (!aot_width_ok(width)) {
        return -(int)MHGU_AOT_ERR_SIZE;
    }
    tls_platform_error = 0;
    rc = aot_lock();
    if (rc != 0) {
        return -(int)MHGU_AOT_ERR_KERNEL;
    }
    code = aot_pin(guest, width, MHGU_AOT_PERM_W, &nat, &backing);
    if (code == 0) {
        switch (width) {
            AOT_ATOMIC_STORE_CASE(uint8_t, 1u)
            AOT_ATOMIC_STORE_CASE(uint16_t, 2u)
            AOT_ATOMIC_STORE_CASE(uint32_t, 4u)
            AOT_ATOMIC_STORE_CASE(uint64_t, 8u)
        default:
            code = -(int)MHGU_AOT_ERR_SIZE;
            break;
        }
        backing->pins--;
    }
    return aot_release(code);
}

/* 0: swapped, 1: not swapped (the value actually observed is left in *expected and is never invented),
 * <0: -(status).  seq_cst on both sides, exactly as the exclusive-store template in cpu.h had it. */
#define AOT_ATOMIC_CAS_CASE(T, W)                                                            \
    case W: {                                                                                \
        T expected_value, desired_value;                                                     \
        int swapped;                                                                         \
        memcpy(&expected_value, expected, sizeof(expected_value));                           \
        memcpy(&desired_value, desired, sizeof(desired_value));                              \
        swapped = __atomic_compare_exchange_n((T *)nat, &expected_value, desired_value, 0,   \
                                             __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);            \
        memcpy(expected, &expected_value, sizeof(expected_value));                           \
        code = swapped ? 0 : 1;                                                              \
        break;                                                                               \
    }

int mhgu_aot_atomic_cas(uint32_t guest, uint32_t width, void *expected, const void *desired)
{
    aot_backing *backing = NULL;
    void *nat = NULL;
    int code, rc;

    if (expected == NULL || desired == NULL) {
        return -(int)MHGU_AOT_ERR_PRECONDITION;
    }
    if (g_state != AOT_READY) {
        return -(int)MHGU_AOT_ERR_NOT_INIT;
    }
    if (!aot_width_ok(width)) {
        return -(int)MHGU_AOT_ERR_SIZE;
    }
    tls_platform_error = 0;
    rc = aot_lock();
    if (rc != 0) {
        return -(int)MHGU_AOT_ERR_KERNEL;
    }
    /* A CAS both reads and writes the old value, so it needs a view that allows both. */
    code = aot_pin(guest, width, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W, &nat, &backing);
    if (code == 0) {
        switch (width) {
            AOT_ATOMIC_CAS_CASE(uint8_t, 1u)
            AOT_ATOMIC_CAS_CASE(uint16_t, 2u)
            AOT_ATOMIC_CAS_CASE(uint32_t, 4u)
            AOT_ATOMIC_CAS_CASE(uint64_t, 8u)
        default:
            code = -(int)MHGU_AOT_ERR_SIZE;
            break;
        }
        backing->pins--;
    }
    return aot_release(code);
}

#define AOT_ATOMIC_XCHG_CASE(T, W)                                    \
    case W: {                                                         \
        T desired_value, old_value;                                   \
        memcpy(&desired_value, desired, sizeof(desired_value));       \
        old_value = __atomic_exchange_n((T *)nat, desired_value, __ATOMIC_SEQ_CST); \
        memcpy(out_old, &old_value, sizeof(old_value));               \
        break;                                                        \
    }

int mhgu_aot_atomic_exchange(uint32_t guest, uint32_t width, const void *desired, void *out_old)
{
    aot_backing *backing = NULL;
    void *nat = NULL;
    int code, rc;

    if (desired == NULL || out_old == NULL) {
        return -(int)MHGU_AOT_ERR_PRECONDITION;
    }
    if (g_state != AOT_READY) {
        return -(int)MHGU_AOT_ERR_NOT_INIT;
    }
    if (!aot_width_ok(width)) {
        return -(int)MHGU_AOT_ERR_SIZE;
    }
    tls_platform_error = 0;
    rc = aot_lock();
    if (rc != 0) {
        return -(int)MHGU_AOT_ERR_KERNEL;
    }
    code = aot_pin(guest, width, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W, &nat, &backing);
    if (code == 0) {
        switch (width) {
            AOT_ATOMIC_XCHG_CASE(uint8_t, 1u)
            AOT_ATOMIC_XCHG_CASE(uint16_t, 2u)
            AOT_ATOMIC_XCHG_CASE(uint32_t, 4u)
            AOT_ATOMIC_XCHG_CASE(uint64_t, 8u)
        default:
            code = -(int)MHGU_AOT_ERR_SIZE;
            break;
        }
        backing->pins--;
    }
    return aot_release(code);
}

/* ---- raw address translation and the fatal reporter -------------------------------------------------- */

/* Only the spans this thread explicitly borrowed, in the order they were opened: no automatic one-byte
 * borrow, no global bias, so a raw address that was never pinned is a fatal bridge error rather than a
 * pointer that dangles as soon as the block is freed. */
void *mhgu_aot_g2h(uint32_t guest)
{
    const aot_borrow *b;

    for (b = tls_borrows; b != NULL; b = b->next) {
        if (b->magic == AOT_BORROW_LIVE && (uint64_t)guest >= (uint64_t)b->guest &&
            (uint64_t)guest < (uint64_t)b->guest + (uint64_t)b->size) {
            return (void *)((char *)b->ptr + (uintptr_t)(guest - b->guest));
        }
    }
    mhgu_aot_fatal(guest, 0u, -(int)MHGU_AOT_ERR_NO_BORROW, "g2h");
}

uint32_t mhgu_aot_h2g_raw(const void *p)
{
    const aot_borrow *b;
    uintptr_t x = (uintptr_t)p;
    uint32_t guest = 0u;
    int found = 0;

    for (b = tls_borrows; b != NULL; b = b->next) {
        uintptr_t lo;

        if (b->magic != AOT_BORROW_LIVE) {
            continue;
        }
        lo = (uintptr_t)b->ptr;
        if (x < lo || x >= lo + (uintptr_t)b->size) {
            continue;
        }
        {
            uint32_t g = b->guest + (uint32_t)(x - lo);

            if (found != 0 && g != guest) {
                mhgu_aot_fatal(guest, 0u, -(int)MHGU_AOT_ERR_AMBIGUOUS, "h2g");
            }
            guest = g;
            found = 1;
        }
    }
    if (found == 0) {
        mhgu_aot_fatal(0u, 0u, -(int)MHGU_AOT_ERR_NO_BORROW, "h2g");
    }
    return guest;
}

_Noreturn void mhgu_aot_fatal(uint32_t guest, uint32_t width, int code, const char *op)
{
    (void)fprintf(stderr, "mhgu_aot: %s failed at guest 0x%08x width %u code %d native %d\n",
                  op != NULL ? op : "?", (unsigned)guest, (unsigned)width, code, tls_platform_error);
    (void)fflush(stderr);
    abort(); /* never return a zero or NULL to the game and let it run on */
}
