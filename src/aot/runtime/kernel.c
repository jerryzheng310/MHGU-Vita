// A small Horizon kernel for an AArch32 process: handles, threads, synchronization, memory, and the SVC
// dispatcher. Register usage follows the 32-bit SVC ABI (the SDK's svc stubs: 64-bit values in register pairs,
// fifth and later arguments in r4+).
#include <errno.h>
#include <limits.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// The real Vita SDK thread-affinity APIs live here only: kernel.h, cpu.h and gamelib headers stay SDK-free.
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/threadmgr/thread.h>

#include "aot_memory.h"
#include "kernel.h"
#include "ipc.h"
#include "platform.h"
#include "trace.h"  // bounded diagnostic: the last SVCs and owner queries before a crash (ux0:data/mhxx/trace.log)

#define PSEUDO_THREAD 0xFFFF8000u
#define PSEUDO_PROCESS 0xFFFF8001u
#define WAITERS_BIT 0x40000000u

#define TITLE_ID 0x0100770008DD8000ull

// Native pthread stack policy for this AOT runtime: a named software bound, not a device capacity
// conclusion.  Guest stacks are separate bridge views; this is only the host C recursion stack.
#define MHGU_HOST_STACK_SIZE (1u << 20)

pthread_mutex_t g_klock = PTHREAD_MUTEX_INITIALIZER;
static unsigned g_block_trace;  // bounded count of the wait diagnostics below
static unsigned g_svc_result_trace;  // bounded count of the SVC result diagnostics below
// Bounded counts for the wait/signal naming diagnostics below: which handle or key a thread parked on,
// who is waiting and who signalled.  Plain, lock-free counters like g_block_trace: a raced extra line is
// harmless, an unbounded flood under g_klock is not.  To remove with the rest of the stall probe.
static unsigned g_syncwait_trace;    // [syncwait]/[syncwait-out] pairs: one budget per real park
static unsigned g_condwait_trace;    // [condwait] entries
static unsigned g_condsignal_trace;  // [condsignal] completions
static unsigned g_arb_lock_trace;    // [arblock] entries
static unsigned g_arb_unlock_trace;  // [arbunlock] entries
static __thread KThread *t_cur;

// ------------------------------------------------------------------ handle table
#define MAX_HANDLES 4096
static KObject *handles[MAX_HANDLES];

static uint32_t handle_alloc(KObject *o) {
    for (int i = 1; i < MAX_HANDLES; i++) {
        if (!handles[i]) {
            handles[i] = o;
            o->refs++;
            return 0x100 + i;
        }
    }
    FATAL("out of handles\n");
}

/* Caller holds g_klock.  Non-fatal publication used by the native shared-memory factory and the
 * response-held export: a full table returns false and leaves refs/table untouched.  Ordinary
 * kernel_new_handle/thread/session creation keeps its existing FATAL contract. */
static bool handle_try_alloc_locked(KObject *o, uint32_t *out) {
    for (int i = 1; i < MAX_HANDLES; i++) {
        if (!handles[i]) {
            handles[i] = o;
            o->refs++;
            *out = 0x100u + (uint32_t)i;
            return true;
        }
    }
    return false;
}

KObject *handle_get(uint32_t h) {
    if (h == PSEUDO_THREAD) return t_cur ? &t_cur->obj : NULL;
    if (h < 0x101 || h >= 0x100 + MAX_HANDLES) return NULL;
    return handles[h - 0x100];
}

uint32_t kernel_new_handle(KObject *o) {
    pthread_mutex_lock(&g_klock);
    uint32_t h = handle_alloc(o);
    pthread_mutex_unlock(&g_klock);
    return h;
}

/* Copy a guest handle for the IPC copy-descriptor path: the guest gets its own reference to a
 * native shared-memory template.  Lookup, empty-slot precheck, refs++ and publication are one
 * g_klock critical section, and no callback or bridge call runs under the lock.  Only KOBJ_SHMEM is
 * supported here; a THREAD/SESSION/EVENT source is refused, never silently shared.  The source slot
 * stays occupied, so the new numeric handle cannot equal src.  A full table is R_OUT_OF_RESOURCE,
 * not kernel_new_handle's FATAL, and every failure leaves refs and the table untouched (*out is 0). */
uint32_t kernel_duplicate_handle(uint32_t src, uint32_t *out) {
    KObject *o;
    uint32_t h = 0;
    if (out == NULL) return R_INVALID_ADDRESS;
    *out = 0;
    pthread_mutex_lock(&g_klock);
    o = handle_get(src);
    if (!o) {
        pthread_mutex_unlock(&g_klock);
        return R_INVALID_HANDLE;
    }
    if (o->type != KOBJ_SHMEM) {
        pthread_mutex_unlock(&g_klock);
        return R_INVALID_STATE;
    }
    for (int i = 1; i < MAX_HANDLES; i++) {
        if (!handles[i]) {
            o->refs++;
            handles[i] = o;
            h = 0x100u + (uint32_t)i;
            break;
        }
    }
    pthread_mutex_unlock(&g_klock);
    if (h == 0u) return R_OUT_OF_RESOURCE;
    *out = h;
    return R_OK_;
}

KObject *kernel_session_acquire(uint32_t h) {
    KObject *o;
    pthread_mutex_lock(&g_klock);
    o = handle_get(h);
    if (!o || o->type != KOBJ_SESSION) {
        pthread_mutex_unlock(&g_klock);
        return NULL;
    }
    o->holds++;
    pthread_mutex_unlock(&g_klock);
    return o;
}

void kernel_session_release(KObject *o) {
    bool orphan = false;
    if (o == NULL) return;
    pthread_mutex_lock(&g_klock);
    if (o->type != KOBJ_SESSION || o->holds <= 0) {
        pthread_mutex_unlock(&g_klock);
        FATAL("kernel_session_release: not a held session\n");
    }
    o->holds--;
    if (o->refs == 0 && o->holds == 0) orphan = true;
    pthread_mutex_unlock(&g_klock);
    if (orphan) ipc_session_release(o);
}

static void wake_syncwaiters_locked(void);
static int thread_finalize_locked(KThread *t);

/* Caller holds g_klock.  A close removes the table entry and, for a thread or an event, wakes waiting
 * WaitSynchronization callers so they re-read the table instead of sleeping on a dead handle.  Only
 * the unified finalize condition may free the KThread.  A SESSION is handed back as orphan only when
 * its last guest handle and every request hold are gone; ipc_session_release runs after this unlock.  An
 * EVENT follows the same rule with the native producer's hold in place of a request hold, so a Native
 * producer that still owns the event keeps it alive while the Guest handle is merely closed. */
static bool handle_close(uint32_t h, KObject **orphan) {
    KObject *o;
    *orphan = NULL;
    o = handle_get(h);
    if (!o || h == PSEUDO_THREAD) return false;
    handles[h - 0x100] = NULL;
    o->refs--;
    if (o->type == KOBJ_THREAD) {
        KThread *t = (KThread *)o;
        if (t->handle == h) t->handle = 0u;
        wake_syncwaiters_locked();
        thread_finalize_locked(t); /* may free t: nothing below touches it */
    } else if (o->type == KOBJ_EVENT) {
        /* WaitSynchronization holds no object pointer across its sleep (it looks the handle up again on
         * every wake), so waking the waiters here is enough: they re-read the table and get
         * R_INVALID_HANDLE.  The object is only orphaned once the native producer hold is gone too, and
         * kernel_orphan_release frees it after this unlock. */
        wake_syncwaiters_locked();
        if (o->refs == 0 && o->holds == 0) *orphan = o;
    } else if ((o->type == KOBJ_SESSION || o->type == KOBJ_SHMEM || o->type == KOBJ_TMEM) &&
               o->refs == 0 && o->holds == 0) {
        *orphan = o;
    }
    return true;
}

static mhgu_aot_result kernel_shmem_destroy(KSharedMem *s);
static void kernel_shmem_park(KSharedMem *s);

/* Orphaned shared-memory objects whose lease drop could not commit are kept rooted here (never freed
 * while their lease token is live) until a safe cleanup exists or the process exits. */
static KSharedMem *g_shmem_pending;

/* Release an object whose last guest handle and every in-flight hold are gone.  The bridge drop runs
 * after g_klock: no g_klock -> bridge lock order and no callback under the kernel lock. */
static void kernel_orphan_release(KObject *o) {
    if (!o) return;
    if (o->type == KOBJ_SESSION) ipc_session_release(o);
    else if (o->type == KOBJ_SHMEM) (void)kernel_shmem_destroy((KSharedMem *)o);
    else if (o->type == KOBJ_EVENT || o->type == KOBJ_TMEM) {
        free(o);  /* plain objects: no callback, no bridge, no lock held */
    }
}

/* IPC response cleanup: close a handle that this request created.  Detachment happens under g_klock;
 * an orphaned session or shared-memory object is released only after the unlock, so its callbacks
 * cannot deadlock. */
bool kernel_close_handle(uint32_t h) {
    KObject *orphan = NULL;
    bool closed;
    pthread_mutex_lock(&g_klock);
    closed = handle_close(h, &orphan);
    pthread_mutex_unlock(&g_klock);
    if (orphan) kernel_orphan_release(orphan);
    return closed;
}

// Threads blocked in WaitSynchronization; object signals wake only these (caller holds g_klock).
static KThread *g_syncwaiters;

static void wake(KThread *t) { pthread_cond_signal(&t->cond); }

static void wake_syncwaiters_locked(void) {
    for (KThread *t = g_syncwaiters; t; t = t->snext) wake(t);
}

void kernel_signal(KObject *o) {
    o->signaled = true;
    wake_syncwaiters_locked();
}

// ------------------------------------------------------------------ time
uint64_t rt_ticks(void) {  // 19.2 MHz system tick
    uint64_t ns = plat_now_ns();  // one clock read: exact floor(ns*192/10000) for every u64 ns
    return (ns / 10000) * 192 + ((ns % 10000) * 192) / 10000;
}

static void deadline(struct timespec *ts, int64_t timeout_ns) {
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec += timeout_ns / 1000000000;
    ts->tv_nsec += timeout_ns % 1000000000;
    if (ts->tv_nsec >= 1000000000) { ts->tv_sec++; ts->tv_nsec -= 1000000000; }
}

static pthread_cond_t g_nothread_cond = PTHREAD_COND_INITIALIZER;
__thread uint64_t g_blocked_ns;  // time this thread spent blocked in the kernel (frame pacing)

// The native pthread rc, unchanged: 0 = woken (possibly spurious), ETIMEDOUT = the deadline passed, any
// other non-zero is a real pthread error.  The callers turn ETIMEDOUT into R_TIMEOUT and every other
// error into R_INVALID_STATE; a raw errno is never a guest Result.  The deadline stays on CLOCK_REALTIME,
// which is the clock the Vita SDK's own timed waits fold to.
static int kwait(int64_t timeout_ns, const struct timespec *ts) {
    pthread_cond_t *cv = t_cur ? &t_cur->cond : &g_nothread_cond;
    uint64_t t0 = plat_now_ns();
    int r;
    if (timeout_ns < 0) r = pthread_cond_wait(cv, &g_klock);
    else r = pthread_cond_timedwait(cv, &g_klock, ts);
    g_blocked_ns += plat_now_ns() - t0;
    return r;
}

// ------------------------------------------------------------------ memory map
static uint32_t heap_size;
/* 2048 guest TLS slots of 0x200 bytes fill TLS_SIZE exactly: one bitmap bit per slot, all allocation
 * and release under g_klock. */
#define TLS_SLOT_SIZE 0x200u
#define TLS_SLOT_COUNT (TLS_SIZE / TLS_SLOT_SIZE)
#define TLS_SLOT_WORDS ((TLS_SLOT_COUNT + 31u) / 32u)
static uint32_t tls_used[TLS_SLOT_WORDS];

static bool tls_alloc_locked(uint32_t *out) {
    uint32_t i;
    for (i = 0u; i < TLS_SLOT_COUNT; i++) {
        uint32_t bit = 1u << (i & 31u);
        if ((tls_used[i >> 5] & bit) == 0u) {
            uint64_t addr = (uint64_t)TLS_BASE + (uint64_t)i * (uint64_t)TLS_SLOT_SIZE;
            if (addr + (uint64_t)TLS_SLOT_SIZE > (uint64_t)TLS_BASE + (uint64_t)TLS_SIZE)
                return false; /* 64-bit endpoint check: never wrap the guest TLS block */
            tls_used[i >> 5] |= bit;
            *out = (uint32_t)addr;
            return true;
        }
    }
    return false;
}

static void tls_free_locked(uint32_t tls) {
    uint64_t off;
    uint32_t slot;
    if ((uint64_t)tls < (uint64_t)TLS_BASE) return; /* 0 is the never-allocated failure record */
    off = (uint64_t)tls - (uint64_t)TLS_BASE;
    if (off >= (uint64_t)TLS_SIZE || (off % (uint64_t)TLS_SLOT_SIZE) != 0u) return;
    slot = (uint32_t)(off / (uint64_t)TLS_SLOT_SIZE);
    tls_used[slot >> 5] &= ~(1u << (slot & 31u));
}
uint32_t kernel_heap_size(void) { return heap_size; }

static uint32_t kernel_result(mhgu_aot_status status) {
    switch (status) {
    case MHGU_AOT_OK:
        return R_OK_;
    case MHGU_AOT_ERR_NOT_INIT:
    case MHGU_AOT_ERR_ALREADY:
    case MHGU_AOT_ERR_BUSY:
    case MHGU_AOT_ERR_OVERLAP:
    case MHGU_AOT_ERR_PERM:
    case MHGU_AOT_ERR_UNLOCK:
    case MHGU_AOT_ERR_NO_BORROW:
    case MHGU_AOT_ERR_THREAD:
        return R_INVALID_STATE;
    case MHGU_AOT_ERR_FULL:
    case MHGU_AOT_ERR_STORAGE:
    case MHGU_AOT_ERR_KERNEL:
        return R_OUT_OF_RESOURCE;
    case MHGU_AOT_ERR_PRECONDITION:
    case MHGU_AOT_ERR_SIZE:
    case MHGU_AOT_ERR_OVERFLOW:
    case MHGU_AOT_ERR_RANGE:
    case MHGU_AOT_ERR_AMBIGUOUS:
    default:
        return R_INVALID_ADDRESS;
    }
}

static uint32_t kernel_from_int(int code) {
    return code >= 0 ? R_OK_ : kernel_result((mhgu_aot_status)(-code));
}

bool kernel_mapped(uint64_t addr, uint32_t size) {
    mhgu_aot_region_info info;
    uint64_t end;
    if (addr >= MHGU_AOT_GUEST_LIMIT) return false;
    end = addr + (uint64_t)size;
    if (end < addr || end > MHGU_AOT_GUEST_LIMIT) return false;
    if (mhgu_aot_query((uint32_t)addr, &info).status != MHGU_AOT_OK) return false;
    return end <= (uint64_t)info.guest + (uint64_t)info.size;
}

// MemoryInfo: u64 addr, u64 size, u32 type, attr, perm, ipc_refs, device_refs, pad (0x28 bytes)
static uint32_t query_memory(uint32_t addr, uint32_t out) {
    mhgu_aot_region_info info;
    uint32_t gap_base = 0;
    uint64_t gap_size = 0;
    uint8_t mem[0x28];
    uint64_t base, size;
    uint32_t type, perm;
    int have = mhgu_aot_query_map(addr, &info, &gap_base, &gap_size);
    mhgu_aot_result wr;
    if (have < 0) return kernel_result((mhgu_aot_status)(-have));
    memset(mem, 0, sizeof mem);
    if (have == 1) {
        base = info.guest;
        size = info.size;
        type = info.type;
        perm = info.perm;
    } else {
        base = gap_base;
        size = gap_size;
        type = 0;
        perm = 0;
    }
    memcpy(mem, &base, 8);
    memcpy(mem + 8, &size, 8);
    memcpy(mem + 16, &type, 4);
    memcpy(mem + 24, &perm, 4);
    wr = mhgu_aot_write(out, 0x28u, mem);
    return wr.status == MHGU_AOT_OK ? R_OK_ : kernel_result(wr.status);
}

// What part of the committable budget the guest heap may take, and what is kept back for the port.  Both
// numbers come from the first measured boot (docs/memory.md section 3), not from a guess: the
// game asked for a 192 MiB heap -- a hard-coded Switch figure like its 850/500/64 MiB pools -- that one
// request left 491,520 bytes of user memory free, and the next nn::os block request was refused with nothing
// grantable.  Three quarters leaves the heap the bigger share (it is the arena the game allocates from,
// while the pools measured near-zero at startup) and still leaves a quarter for those pools.
#define KERNEL_HEAP_KEEP_BACK 0x02000000u  // 32 MiB: the same keep-back os_mem.c holds for bridge and stacks
#define KERNEL_HEAP_SHARE_NUM 3u
#define KERNEL_HEAP_SHARE_DEN 4u

// The heap is a sequence of real bridge views.  Growth appends one view at the current top after a
// real free-memory check; shrink removes whole tail views and/or shrinks the last view's logical size.
// A shrunken view keeps its page-rounded physical block, so backing_bytes never pretends it was freed.
//
// Growth can be shorter than the request.  Horizon's SetHeapSize gives the size it was asked for or fails,
// so the game records the requested size whatever we do: the bytes above the committed top stay unmapped,
// and a write that reaches them is reported by the bridge as a failed access at its own address instead of
// landing in whatever view happens to sit above the heap.  That address is the measurement of how much of
// the 192 MiB the game really uses, which is the number this cap has to be retuned on.
static uint32_t heap_grow(uint32_t new_size) {
    uint64_t delta = (uint64_t)new_size - (uint64_t)heap_size;
    uint64_t need;
    mhgu_aot_budget budget;
    mhgu_aot_result r;
    if ((uint64_t)HEAP_BASE + (uint64_t)new_size > MHGU_AOT_GUEST_LIMIT)
        return R_INVALID_ADDRESS;
    r = mhgu_aot_query_budget(&budget);
    if (r.status != MHGU_AOT_OK) return kernel_result(r.status);
    /* The cap comes FIRST, before any "does it fit" test: asking for more than the machine has is the normal
       case here (the game's own figures are Switch-sized), and refusing on that test is exactly what this
       file must stop doing.  The share is rounded down to a page so it stays a ceiling.  Zero share is the
       last safety net, the same role the one-page floor plays in os_mem.c: it says the machine has nothing
       left for the heap at all. */
    {
        uint64_t room = (budget.user_rw > KERNEL_HEAP_KEEP_BACK) ? budget.user_rw - KERNEL_HEAP_KEEP_BACK
                                                                 : 0ull;
        uint64_t share = room * KERNEL_HEAP_SHARE_NUM / KERNEL_HEAP_SHARE_DEN;
        share &= ~(uint64_t)(MHGU_AOT_PAGE_SIZE - 1u);
        if (share == 0ull) {
            LOG("[kernel] SetHeapSize refused (last safety net): %llu more bytes asked, %llu free, %llu kept "
                "back, so nothing is grantable to the heap\n", (unsigned long long)delta,
                (unsigned long long)budget.user_rw, (unsigned long long)KERNEL_HEAP_KEEP_BACK);
            return R_OUT_OF_RESOURCE;
        }
        if (delta > share) {
            uint64_t asked = delta;
            new_size = heap_size + (uint32_t)share;
            delta = share;
            LOG("[kernel] SetHeapSize SHORT GROWTH: %llu more bytes asked, %llu committed (heap becomes %u "
                "bytes, while the game records %u).  The bytes above stay unmapped on purpose: a write that "
                "reaches them is reported with its own address.\n", (unsigned long long)asked,
                (unsigned long long)share, new_size, heap_size + (uint32_t)asked);
        }
    }
    need = (delta + (uint64_t)(MHGU_AOT_PAGE_SIZE - 1u)) & ~(uint64_t)(MHGU_AOT_PAGE_SIZE - 1u);
    if (need > budget.user_rw) return R_OUT_OF_RESOURCE;  /* kept as a real bound, not as the main test */
    if (heap_size != 0u) {
        mhgu_aot_region_info top;
        r = mhgu_aot_query(HEAP_BASE + heap_size - 1u, &top);
        if (r.status != MHGU_AOT_OK) return R_INVALID_STATE;
        if ((uint64_t)top.guest + (uint64_t)top.size != (uint64_t)HEAP_BASE + (uint64_t)heap_size)
            return R_INVALID_STATE;
    }
    r = mhgu_aot_map(HEAP_BASE + heap_size, (uint32_t)delta, 5u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W);
    if (r.status == MHGU_AOT_OK || r.status == MHGU_AOT_ERR_UNLOCK) {
        heap_size = new_size;
        return r.status == MHGU_AOT_OK ? R_OK_ : R_INVALID_STATE;
    }
    return kernel_result(r.status);
}

static uint32_t heap_shrink(uint32_t new_size) {
    uint64_t target = (uint64_t)HEAP_BASE + (uint64_t)new_size;
    while (heap_size > new_size) {
        mhgu_aot_region_info top;
        mhgu_aot_result r;
        uint32_t top_end = HEAP_BASE + heap_size;
        r = mhgu_aot_query(top_end - 1u, &top);
        if (r.status != MHGU_AOT_OK) return R_INVALID_STATE;
        if ((uint64_t)top.guest + (uint64_t)top.size != (uint64_t)top_end) return R_INVALID_STATE;
        if ((uint64_t)top.guest >= target) {
            if (top.pins != 0u) return R_INVALID_STATE;
            r = mhgu_aot_unmap(top.guest);
            /* unmap reports the logical guest bytes whose view metadata really committed in
             * bytes_completed (0 before any commit, kept when the last block free or the final
             * unlock then fails).  Never advance the heap from an ERR_KERNEL class alone. */
            if (r.bytes_completed != 0u) heap_size = top.guest - HEAP_BASE;
            if (r.status != MHGU_AOT_OK) return kernel_result(r.status);
        } else {
            uint32_t keep = (uint32_t)(target - (uint64_t)top.guest);
            if (top.pins != 0u) return R_INVALID_STATE;
            r = mhgu_aot_shrink_view(top.guest, keep);
            /* shrink_view applies the logical truncation before aot_finish, so ERR_UNLOCK still
             * reports a committed shrink; this is the same explicit rule, not an error-class guess. */
            if (r.status == MHGU_AOT_OK || r.status == MHGU_AOT_ERR_UNLOCK) heap_size = new_size;
            if (r.status != MHGU_AOT_OK) return kernel_result(r.status);
        }
    }
    return R_OK_;
}

// ------------------------------------------------------------------ threads
static uint64_t next_thread_id = 0x50;
volatile int g_rt_unwind;
static KThread *g_threads;
static KThread *g_reap_pending;  /* cond destroy failures waiting for a later real retry */

static void waitlist_remove(KThread *t);  /* defined with the mutex wait code below */

void rt_unwind_point(void) {
    if (__builtin_expect(g_rt_unwind, 0) && t_cur) longjmp(t_cur->unwind, 1);
}

static void thread_unlink_locked(KThread *t) {
    for (KThread **p = &g_threads; *p != NULL; p = &(*p)->anext) {
        if (*p == t) {
            *p = t->anext;
            t->anext = NULL;
            return;
        }
    }
}

static void syncwaiters_remove(KThread *t) {
    for (KThread **p = &g_syncwaiters; *p != NULL; p = &(*p)->snext) {
        if (*p == t) {
            *p = t->snext;
            t->snext = NULL;
            return;
        }
    }
}

/* A real pthread_cond_destroy failure is not turned into success: the KThread is already off every
 * queue and g_threads, and this list is the one place that still owns it until a later destroy
 * really succeeds.  Caller holds g_klock. */
static void thread_reap_pending_locked(void) {
    KThread **p = &g_reap_pending;

    while (*p != NULL) {
        KThread *t = *p;

        if (pthread_cond_destroy(&t->cond) != 0) {
            p = &t->rnext;
            continue;
        }
        *p = t->rnext;
        tls_free_locked(t->tls);
        free(t);
    }
}

/* Release a never-published object or keep it on the retry list when its condvar cannot be destroyed
 * yet.  Caller holds g_klock; no one can hold a pointer to a never-published KThread. */
static void thread_discard_locked(KThread *t) {
    if (pthread_cond_destroy(&t->cond) == 0) {
        tls_free_locked(t->tls);
        free(t);
        return;
    }
    t->reap_pending = true;
    t->rnext = g_reap_pending;
    g_reap_pending = t;
}

/* The one place that may destroy a KThread: no guest handles, the native thread is finished or was
 * never started, a creation is not still publishing it, and it is in neither wait queue.  The TLS
 * slot is reused only after the real condvar teardown succeeds; on a real destroy failure the object
 * stays on g_reap_pending instead of being lost or reported as released.  Caller holds g_klock. */
static int thread_finalize_locked(KThread *t) {
    int rc;
    if (t->reap_pending || t->constructing || t->obj.refs != 0 || t->obj.holds != 0 ||
        !(t->finished || !t->started) || t->in_sync_wait || t->wait_kind != WAIT_NONE)
        return 0;
    thread_reap_pending_locked();
    waitlist_remove(t);
    syncwaiters_remove(t);
    thread_unlink_locked(t);
    rc = pthread_cond_destroy(&t->cond);
    if (rc != 0) {
        t->reap_pending = true;
        t->rnext = g_reap_pending;
        g_reap_pending = t;
        return rc;
    }
    tls_free_locked(t->tls);
    free(t);
    return 0;
}

static mhgu_aot_result main_owner_result(mhgu_aot_status status, int platform_error) {
    mhgu_aot_result r = {0};
    r.status = status;
    r.platform_error = platform_error;
    return r;
}

mhgu_aot_result kernel_main_owner_finished(const KThread *owner, bool *out_finished) {
    int rc;
    if (owner == NULL || out_finished == NULL)
        return main_owner_result(MHGU_AOT_ERR_PRECONDITION, 0);
    *out_finished = false;
    rc = pthread_mutex_lock(&g_klock);
    if (rc != 0) FATAL("kernel_main_owner_finished: g_klock lock failed (%d)\n", rc);
    if (!owner->native_main_owner) {
        rc = pthread_mutex_unlock(&g_klock);
        if (rc != 0) FATAL("kernel_main_owner_finished: g_klock unlock failed (%d)\n", rc);
        return main_owner_result(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    *out_finished = owner->finished;
    rc = pthread_mutex_unlock(&g_klock);
    if (rc != 0) FATAL("kernel_main_owner_finished: g_klock unlock failed (%d)\n", rc);
    return main_owner_result(MHGU_AOT_OK, 0);
}

mhgu_aot_result kernel_main_owner_release(KThread **owner) {
    KThread *t;
    int rc;
    int frc;
    if (owner == NULL || *owner == NULL)
        return main_owner_result(MHGU_AOT_ERR_PRECONDITION, 0);
    t = *owner;
    rc = pthread_mutex_lock(&g_klock);
    if (rc != 0) FATAL("kernel_main_owner_release: g_klock lock failed (%d)\n", rc);
    if (!t->native_main_owner) {
        rc = pthread_mutex_unlock(&g_klock);
        if (rc != 0) FATAL("kernel_main_owner_release: g_klock unlock failed (%d)\n", rc);
        return main_owner_result(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    if (!t->finished) {
        rc = pthread_mutex_unlock(&g_klock);
        if (rc != 0) FATAL("kernel_main_owner_release: g_klock unlock failed (%d)\n", rc);
        return main_owner_result(MHGU_AOT_ERR_BUSY, 0);
    }
    t->native_main_owner = false;
    t->obj.holds--;
    *owner = NULL;
    frc = thread_finalize_locked(t);
    rc = pthread_mutex_unlock(&g_klock);
    if (rc != 0) FATAL("kernel_main_owner_release: g_klock unlock failed (%d)\n", rc);
    if (frc != 0) return main_owner_result(MHGU_AOT_ERR_KERNEL, frc);
    return main_owner_result(MHGU_AOT_OK, 0);
}

// The only affinity this adapter can really represent: one guest logical core 0..2 and the Vita user core
// of the same number.  A fourth core, the system core, an empty or multi-core mask, the high 32 bits or a
// negative special core has no proven equivalent here: it is refused with a non-zero result, never clamped
// and never remembered as a preference that was "applied".
static int native_affinity_mask(int core) {
    switch (core) {
    case 0: return SCE_KERNEL_CPU_MASK_USER_0;
    case 1: return SCE_KERNEL_CPU_MASK_USER_1;
    case 2: return SCE_KERNEL_CPU_MASK_USER_2;
    /* The Switch has four cores and this game asks for the fourth: its first guest thread (svc 08, the
       reservoir worker, entry 0x24a1f3c, arg inside the 500 MB pool) was refused here and the game
       answered that refusal with its own assertion -- the abort that ended every run since v51.  The
       Vita hands user code three cores, so the fourth Switch core folds onto the third Vita one and
       the scheduler shares it.  The nn SDK's negative ideal-core ids ("no preference"/"default") mean
       any user core: the read-back's bit-wise inverse answers USER_ALL as the {0,1,2} guest mask, so
       the old single-core fold of -1/-2 was only a read-back workaround and is gone.  Anything else
       stays refused, and that refusal is now logged with the value. */
    case 3: return SCE_KERNEL_CPU_MASK_USER_2;
    case -1: return SCE_KERNEL_CPU_MASK_USER_ALL;
    case -2: return SCE_KERNEL_CPU_MASK_USER_ALL;
    default: return -1;
    }
}

// g_klock with the real code on failure, for the affinity paths only: a kernel lock that cannot be taken
// or released is not something the affinity policy can paper over, and no other lock site is changed.
static void affinity_gk_lock(const char *where) {
    int rc = pthread_mutex_lock(&g_klock);

    if (rc != 0) FATAL("%s: g_klock lock failed (%d)\n", where, rc);
}

static void affinity_gk_unlock(const char *where) {
    int rc = pthread_mutex_unlock(&g_klock);

    if (rc != 0) FATAL("%s: g_klock unlock failed (%d)\n", where, rc);
}

static void *thread_main(void *arg) {
    KThread *t = arg;
    int uid, core, mask, nrc;

    uid = sceKernelGetThreadId();  // only the running thread can name its own UID: no pthread_t cast
    affinity_gk_lock("thread_main");
    core = t->core;  // read once under g_klock: the reports below never re-read t after the unlock
    if (uid < 0) {
        t->native_affinity_rc = uid;  // the real Native code; a negative UID is never handed to the SDK
        affinity_gk_unlock("thread_main");
        FATAL("thread core %d got native uid %d: no affinity call, no guest entry\n", core, uid);
    }
    /* A SetThreadCoreMask before StartThread left a translated native mask (possibly multi-core: the
       Vita API accepts OR'd user-core bits); with none recorded the creation-time core decides,
       folded onto one Vita core exactly as before. */
    mask = t->native_affinity_mask != 0 ? t->native_affinity_mask : native_affinity_mask(core);
    if (mask < 0) {
        affinity_gk_unlock("thread_main");  // no Native call happened, so no raw return code is invented
        FATAL("thread core %d has no Vita user core: no native call, no guest entry\n", core);
    }
    t->native_uid = uid;  // the real UID is recorded, but it only owns the thread once the set returned 0
    // The real call answers the PREVIOUS mask on success (a positive USER_n bit) and a negative code on
    // failure, so only a negative value is a failure: 0x00010000 means core 0 was already set.
    nrc = sceKernelChangeThreadCpuAffinityMask(uid, mask);  // this thread's own UID, so no UID can be reused
    t->native_affinity_rc = nrc;
    if (nrc >= 0) {
        t->native_uid_valid = true;  // UID 0 is legal: this flag, not the value, says who owns the thread
        t->applied_core = core;
        t->native_affinity_mask = mask;
    }
    affinity_gk_unlock("thread_main");
    if (nrc < 0) FATAL("thread core %d native affinity failed (%d): no guest entry\n", core, nrc);
    t_cur = t;
    if (!setjmp(t->unwind)) guest_call(&t->cpu, t->entry);
    t_cur = NULL;  /* no self-use remains: a finalize from here may really free t */
    affinity_gk_lock("thread_main exit");
    t->native_uid_valid = false;  // the UID dies here: a finished UID is never applied to another thread
    t->cpu.thread = NULL;  /* the Cpu self pointer is dead after the guest call */
    kernel_signal(&t->obj);
    t->finished = true;
    thread_finalize_locked(t);
    affinity_gk_unlock("thread_main exit");  // nothing reads t below: the finalize above may have freed it
    return NULL;  /* the native pthread is detached; the SDK reclaims its stack and TCB */
}

static KThread *thread_new(uint32_t entry, uint32_t arg, uint32_t stack_top, int prio, int core) {
    static const uint8_t zeros[0x200];
    KThread *t = calloc(1, sizeof *t);
    mhgu_aot_result wr;

    if (t == NULL) return NULL;
    if (pthread_cond_init(&t->cond, NULL) != 0) { free(t); return NULL; }
    t->obj.type = KOBJ_THREAD;
    t->entry = entry;
    t->prio = prio;
    t->core = core;          // the request as the guest named it (caller validates; no silent clamp)
    t->applied_core = -1;    // nothing is applied before the Native SDK accepts it or a real Get reads it back
    t->native_uid = 0;
    t->native_uid_valid = false;  // no native pthread yet: SVC 0x0E/0x0F must refuse, not store and answer OK
    t->native_affinity_mask = 0;
    t->native_affinity_rc = 0;
    t->cpu.r[0] = arg;
    t->cpu.r[13] = stack_top & ~7u;
    t->cpu.excl_addr = ~0u;
    pthread_mutex_lock(&g_klock);
    thread_reap_pending_locked();
    if (!tls_alloc_locked(&t->tls)) {
        thread_discard_locked(t);
        pthread_mutex_unlock(&g_klock);
        return NULL;
    }
    t->id = next_thread_id++;
    t->constructing = true;  /* held until thread_publish_locked publishes the handle */
    t->anext = g_threads;
    g_threads = t;
    pthread_mutex_unlock(&g_klock);
    wr = mhgu_aot_write(t->tls, 0x200u, zeros);
    if (wr.status != MHGU_AOT_OK)
        FATAL("thread TLS zero failed: status %d platform %d\n", (int)wr.status, wr.platform_error);
    t->cpu.tpidruro = t->tls;
    t->cpu.thread = t;
    return t;
}

/* Publish the one real handle and end the creation hold in the same g_klock section: a refs==0 object
 * can never be mistaken for reclaimable before its handle exists. */
static uint32_t thread_publish_locked(KThread *t) {
    uint32_t h = handle_alloc(&t->obj);

    t->handle = h;
    t->constructing = false;
    return h;
}

static int thread_start_locked(KThread *t) {
    pthread_attr_t attr;
    int rc, drc, created = 0;

    if (t->started || t->finished) {
        return -1; /* one native pthread per KThread; a live or finished one is never started twice */
    }
    rc = pthread_attr_init(&attr);
    if (rc != 0) return rc;
    rc = pthread_attr_setstacksize(&attr, MHGU_HOST_STACK_SIZE);
    if (rc == 0) rc = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (rc == 0) {
        rc = pthread_create(&t->host, &attr, thread_main, t);
        if (rc == 0) {
            t->started = true;
            created = 1;
        }
    }
    drc = pthread_attr_destroy(&attr);
    if (!created && rc == 0) rc = drc; /* no native thread exists here, so a destroy failure is real */
    return rc;
}

KThread *kernel_create_main_thread(uint32_t entry, uint32_t stack_size, int prio) {
    mhgu_aot_result mr;
    KThread *t;
    if (stack_size == 0u || stack_size > STACK_SIZE)
        FATAL("main thread stack 0x%x is outside the guest stack 0x%x\n", stack_size, STACK_SIZE);
    stack_size = (stack_size + 0xFFFFu) & ~0xFFFFu;
    uint32_t stack = STACK_BASE + STACK_SIZE - stack_size;
    mr = mhgu_aot_map(stack, stack_size, 0xB, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W);
    if (mr.status != MHGU_AOT_OK)
        FATAL("main thread stack map %08x+%x failed: status %d platform %d\n", stack, stack_size,
              (int)mr.status, mr.platform_error);
    t = thread_new(entry, 0, stack + stack_size, prio, 0);
    if (t == NULL) FATAL("main thread object creation failed\n");
    int rc = pthread_mutex_lock(&g_klock);
    if (rc != 0) FATAL("kernel_create_main_thread: g_klock lock failed (%d)\n", rc);
    t->native_main_owner = true;
    t->obj.holds++;
    (void)thread_publish_locked(t);
    rc = pthread_mutex_unlock(&g_klock);
    if (rc != 0) FATAL("kernel_create_main_thread: g_klock unlock failed (%d)\n", rc);
    return t;
}

void kernel_run_main(KThread *t, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    int rc;
    if (t == NULL) FATAL("kernel_run_main: no thread\n");
    t->cpu.r[0] = r0; t->cpu.r[1] = r1; t->cpu.r[2] = r2; t->cpu.r[3] = r3;
    pthread_mutex_lock(&g_klock);
    rc = thread_start_locked(t);
    pthread_mutex_unlock(&g_klock);
    if (rc != 0) FATAL("main thread create failed: %d\n", rc);
}

uint32_t kernel_current_thread_handle(void) { return t_cur ? t_cur->handle : 0; }
Cpu *kernel_current_cpu(void) { return t_cur ? &t_cur->cpu : NULL; }
KThread *kernel_current_thread(void) { return t_cur; }

/* The faulting thread's register state, for the memory bridge's fatal record.  The bridge documents that it
 * never pulls the guest runtime headers into itself, so it asks for the four values it prints by number
 * instead of taking the register layout: regs = { pc, sp, lr, tpidruro }.  false: this host thread has no
 * guest context (a port thread), and the caller prints no register line. */
bool kernel_current_cpu_regs(uint32_t regs[4]) {
    if (t_cur == NULL) return false;
    regs[0] = t_cur->cpu.pc;
    regs[1] = t_cur->cpu.r[13];
    regs[2] = t_cur->cpu.r[14];
    regs[3] = t_cur->cpu.tpidruro;
    return true;
}

// ------------------------------------------------------------------ mutex / condvar (Horizon semantics)
// Mutex word: owner handle | WAITERS_BIT. Waiting threads are handed ownership directly.
static int k_load32(uint32_t a, uint32_t *v) { return mhgu_aot_atomic_load(a, 4u, v); }
static int k_store32(uint32_t a, uint32_t v) { return mhgu_aot_atomic_store(a, 4u, &v); }
static int k_cas32(uint32_t a, uint32_t expected, uint32_t desired, bool *swapped) {
    uint32_t e = expected, d = desired;
    int rc = mhgu_aot_atomic_cas(a, 4u, &e, &d);
    if (rc < 0) return rc;
    *swapped = (rc == 0);
    return 0;
}

static int mutex_acquire_or_mark(uint32_t m, uint32_t tag) {
    for (;;) {
        uint32_t v;
        bool swapped;
        int rc = k_load32(m, &v);
        if (rc < 0) return rc;
        if (v == 0) {
            rc = k_cas32(m, 0u, tag, &swapped);
            if (rc < 0) return rc;
            if (swapped) return 1;
        } else {
            if ((v & WAITERS_BIT) != 0u) return 0;
            rc = k_cas32(m, v, v | WAITERS_BIT, &swapped);
            if (rc < 0) return rc;
            if (swapped) return 0;
        }
    }
}

KThread *g_waitlist;

static int mutex_release(uint32_t addr) {
    KThread *next = NULL;
    int count = 0;
    for (KThread *t = g_waitlist; t; t = t->wnext) {
        if (t->wait_kind == WAIT_MUTEX && t->wait_addr == addr) {
            if (!next || t->prio < next->prio) next = t;
            count++;
        }
    }
    if (!next) return k_store32(addr, 0u);
    int rc = k_store32(addr, next->wait_tag | (count > 1 ? WAITERS_BIT : 0u));
    if (rc < 0) return rc;
    next->wait_kind = WAIT_NONE;
    next->wait_result = R_OK_;
    wake(next);
    return 0;
}

static void waitlist_add(KThread *t) { t->wnext = g_waitlist; g_waitlist = t; }
static void waitlist_remove(KThread *t) {
    for (KThread **p = &g_waitlist; *p; p = &(*p)->wnext)
        if (*p == t) { *p = t->wnext; return; }
}

static uint32_t block_current(int64_t timeout_ns) {
    KThread *t = t_cur;
    struct timespec ts;
    if (t == NULL) return R_INVALID_STATE;
    // Diagnostic only, bounded: the first blocks name the wait a hang sits in.  No control flow, no
    // lock and no wait state is changed here; later blocks are not written.
    if (g_block_trace < 128u) {
        g_block_trace++;
        trace_event("block kind=%d addr=%08x timeout=%lld", (int)t->wait_kind, (unsigned)t->wait_addr,
                    (long long)timeout_ns);
    }
    if (timeout_ns >= 0) deadline(&ts, timeout_ns);
    waitlist_add(t);
    while (t->wait_kind != WAIT_NONE) {
        if (g_rt_unwind) { t->wait_kind = WAIT_NONE; t->wait_result = R_CANCELLED; break; }
        if (t->cancel) { t->cancel = false; t->wait_kind = WAIT_NONE; t->wait_result = R_CANCELLED; break; }
        int rc = kwait(timeout_ns, &ts);
        if (rc != 0) {
            t->wait_kind = WAIT_NONE;
            t->wait_result = rc == ETIMEDOUT ? R_TIMEOUT : R_INVALID_STATE;
            break;
        }
    }
    waitlist_remove(t);
    return t->wait_result;
}

static uint32_t svc_arbitrate_lock(uint32_t owner, uint32_t addr, uint32_t tag) {
    uint32_t v;
    int rc;
    // Diagnostic only, bounded: an address-arbiter park is a different stall class from a handle or key
    // wait, so name the address and the expected tag before anything is touched.  No state changes.
    if (g_arb_lock_trace < 128u) {
        g_arb_lock_trace++;
        LOG("[arblock] t%08x addr=%08x tag=%08x\n", (unsigned)kernel_current_thread_handle(),
            (unsigned)addr, (unsigned)tag);
    }
    pthread_mutex_lock(&g_klock);
    rc = k_load32(addr, &v);
    if (rc < 0) {
        pthread_mutex_unlock(&g_klock);
        return kernel_from_int(rc);
    }
    if (v != (owner | WAITERS_BIT)) {
        pthread_mutex_unlock(&g_klock);
        return R_OK_;
    }
    KThread *t = t_cur;
    if (t == NULL) {
        pthread_mutex_unlock(&g_klock);
        return R_INVALID_STATE;
    }
    t->wait_kind = WAIT_MUTEX;
    t->wait_addr = addr;
    t->wait_tag = tag;
    uint32_t r = block_current(-1);
    pthread_mutex_unlock(&g_klock);
    return r == R_CANCELLED ? R_OK_ : r;
}

static uint32_t svc_arbitrate_unlock(uint32_t addr) {
    int rc;
    // Diagnostic only, bounded: the matching release names who unblocked an address wait.
    if (g_arb_unlock_trace < 128u) {
        g_arb_unlock_trace++;
        LOG("[arbunlock] addr=%08x\n", (unsigned)addr);
    }
    pthread_mutex_lock(&g_klock);
    rc = mutex_release(addr);
    pthread_mutex_unlock(&g_klock);
    return rc == 0 ? R_OK_ : kernel_from_int(rc);
}

static uint32_t svc_wait_process_wide_key(uint32_t mutex, uint32_t key, uint32_t tag, int64_t timeout) {
    int rc;
    // Diagnostic only, bounded: the key this thread parks on, the mutex it hands over and the timeout it
    // asked for, as the lo,hi word pair (a %lld of a 64-bit value printed wrong values in this build).
    if (g_condwait_trace < 256u) {
        g_condwait_trace++;
        LOG("[condwait] t%08x key=%08x mutex=%08x timeout=%08x,%08x\n",
            (unsigned)kernel_current_thread_handle(), (unsigned)key, (unsigned)mutex,
            (unsigned)(uint32_t)timeout, (unsigned)(uint32_t)((uint64_t)timeout >> 32));
    }
    pthread_mutex_lock(&g_klock);
    KThread *t = t_cur;
    if (t == NULL) { pthread_mutex_unlock(&g_klock); return R_INVALID_STATE; }
    rc = mutex_release(mutex);
    if (rc < 0) { pthread_mutex_unlock(&g_klock); return kernel_from_int(rc); }
    t->wait_kind = WAIT_CONDVAR;
    t->wait_addr = key;
    t->wait_mutex = mutex;
    t->wait_tag = tag;
    rc = k_store32(key, 1u);
    if (rc < 0) { pthread_mutex_unlock(&g_klock); return kernel_from_int(rc); }
    uint32_t r = block_current(timeout);
    // Timed out: return without the mutex, as Horizon does (nn::os then takes it itself: re-taking it here left the
    // thread waiting on a mutex it owned). Cancelled: hand it back, the caller assumes it holds it.
    if (r != R_OK_ && r != R_TIMEOUT) {
        int acq = mutex_acquire_or_mark(mutex, tag);
        if (acq < 0) { pthread_mutex_unlock(&g_klock); return kernel_from_int(acq); }
        if (acq == 0) {
            t->wait_kind = WAIT_MUTEX;
            t->wait_addr = mutex;
            block_current(-1);
        }
    }
    pthread_mutex_unlock(&g_klock);
    return r;
}

static uint32_t svc_signal_process_wide_key(uint32_t key, int32_t count) {
    pthread_mutex_lock(&g_klock);
    int woken = 0;
    bool any_left = false;
    for (;;) {
        if (count > 0 && woken >= count) break;
        KThread *best = NULL;
        for (KThread *t = g_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_CONDVAR && t->wait_addr == key && (!best || t->prio < best->prio)) best = t;
        if (!best) break;
        woken++;
        uint32_t m = best->wait_mutex;
        best->wait_result = R_OK_;
        int acq = mutex_acquire_or_mark(m, best->wait_tag);
        if (acq < 0) { pthread_mutex_unlock(&g_klock); return kernel_from_int(acq); }
        if (acq > 0) {
            best->wait_kind = WAIT_NONE;
            wake(best);
        } else {
            best->wait_kind = WAIT_MUTEX;
            best->wait_addr = m;
        }
    }
    for (KThread *t = g_waitlist; t; t = t->wnext)
        if (t->wait_kind == WAIT_CONDVAR && t->wait_addr == key) any_left = true;
    if (!any_left) {
        int rc = k_store32(key, 0u);
        if (rc < 0) { pthread_mutex_unlock(&g_klock); return kernel_from_int(rc); }
    }
    // Diagnostic only, bounded: who signalled this key, how many waiters it was asked to move and how
    // many it really moved.  count>0 with woken==0 means no waiter was parked on that key at all.
    if (g_condsignal_trace < 256u) {
        g_condsignal_trace++;
        LOG("[condsignal] key=%08x count=%d woken=%d\n", (unsigned)key, (int)count, woken);
    }
    pthread_mutex_unlock(&g_klock);
    return R_OK_;
}

// ------------------------------------------------------------------ address arbiter
enum { ARB_WAIT_LESS = 0, ARB_DEC_WAIT_LESS = 1, ARB_WAIT_EQ = 2 };
enum { ARB_SIGNAL = 0, ARB_SIGNAL_INC_EQ = 1, ARB_SIGNAL_MOD_EQ = 2 };

static uint32_t svc_wait_for_address(uint32_t addr, uint32_t type, int32_t value, int64_t timeout) {
    uint32_t cur32;
    int rc;
    pthread_mutex_lock(&g_klock);
    KThread *t = t_cur;
    if (t == NULL) { pthread_mutex_unlock(&g_klock); return R_INVALID_STATE; }
    rc = k_load32(addr, &cur32);
    if (rc < 0) { pthread_mutex_unlock(&g_klock); return kernel_from_int(rc); }
    int32_t cur = (int32_t)cur32;
    bool wait;
    if (type == ARB_WAIT_LESS) wait = cur < value;
    else if (type == ARB_DEC_WAIT_LESS) {
        wait = cur < value;
        if (wait) {
            rc = k_store32(addr, (uint32_t)(cur - 1));
            if (rc < 0) { pthread_mutex_unlock(&g_klock); return kernel_from_int(rc); }
        }
    } else if (type == ARB_WAIT_EQ) wait = cur == value;
    else { pthread_mutex_unlock(&g_klock); return R_INVALID_ENUM; }
    if (!wait) { pthread_mutex_unlock(&g_klock); return R_INVALID_STATE; }
    if (timeout == 0) { pthread_mutex_unlock(&g_klock); return R_TIMEOUT; }
    t->wait_kind = WAIT_ARBITER;
    t->wait_addr = addr;
    uint32_t r = block_current(timeout);
    pthread_mutex_unlock(&g_klock);
    return r;
}

static int arbiter_wake(uint32_t addr, int32_t count) {
    int woken = 0;
    for (KThread *t = g_waitlist; t; t = t->wnext) {
        if (count > 0 && woken >= count) break;
        if (t->wait_kind == WAIT_ARBITER && t->wait_addr == addr) {
            t->wait_kind = WAIT_NONE;
            t->wait_result = R_OK_;
            wake(t);
            woken++;
        }
    }
    return woken;
}

static uint32_t svc_signal_to_address(uint32_t addr, uint32_t type, int32_t value, int32_t count) {
    uint32_t cur32;
    int rc;
    pthread_mutex_lock(&g_klock);
    rc = k_load32(addr, &cur32);
    if (rc < 0) { pthread_mutex_unlock(&g_klock); return kernel_from_int(rc); }
    int32_t cur = (int32_t)cur32;
    uint32_t r = R_OK_;
    if (type == ARB_SIGNAL) {
        arbiter_wake(addr, count);
    } else if (type == ARB_SIGNAL_INC_EQ) {
        if (cur != value) r = R_INVALID_STATE;
        else {
            rc = k_store32(addr, (uint32_t)(cur + 1));
            if (rc < 0) { pthread_mutex_unlock(&g_klock); return kernel_from_int(rc); }
            arbiter_wake(addr, count);
        }
    } else if (type == ARB_SIGNAL_MOD_EQ) {
        int waiting = 0;
        for (KThread *t = g_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_ARBITER && t->wait_addr == addr) waiting++;
        int32_t nv;
        if (count <= 0) nv = waiting > 0 ? value - 2 : value + 1;
        else nv = waiting == 0 ? value + 1 : (waiting <= count ? value - 1 : value);
        if (cur != value) r = R_INVALID_STATE;
        else {
            rc = k_store32(addr, (uint32_t)nv);
            if (rc < 0) { pthread_mutex_unlock(&g_klock); return kernel_from_int(rc); }
            arbiter_wake(addr, count);
        }
    } else {
        r = R_INVALID_ENUM;
    }
    pthread_mutex_unlock(&g_klock);
    return r;
}

// ------------------------------------------------------------------ wait synchronization
static uint32_t svc_wait_synchronization(uint32_t handles_ptr, int32_t count, int64_t timeout, int32_t *index) {
    pthread_mutex_lock(&g_klock);
    struct timespec ts;
    KThread *t = t_cur;
    uint32_t r;
    bool park_logged = false;  // set with the [syncwait] line so its result line always has a pair
    if (t == NULL) { pthread_mutex_unlock(&g_klock); return R_INVALID_STATE; }
    if (count <= 0) { pthread_mutex_unlock(&g_klock); return R_INVALID_ENUM; }
    if ((uint64_t)handles_ptr + (uint64_t)(uint32_t)count * 4u > MHGU_AOT_GUEST_LIMIT) {
        pthread_mutex_unlock(&g_klock);
        return R_INVALID_ADDRESS;
    }
    if (timeout > 0) deadline(&ts, timeout);
    t->sync_handles = handles_ptr;
    t->sync_count = (uint32_t)count;
    for (;;) {
        for (int i = 0; i < count; i++) {
            uint32_t hv;
            int lr = mhgu_aot_ld(handles_ptr + (uint32_t)i * 4u, &hv, 4u);
            if (lr != 0) { r = kernel_from_int(lr); goto out; }
            KObject *o = handle_get(hv);
            if (!o) { r = R_INVALID_HANDLE; goto out; }
            if (o->signaled) { *index = i; r = R_OK_; goto out; }
        }
        if (t->cancel) { t->cancel = false; r = R_CANCELLED; goto out; }
        if (g_rt_unwind) { r = R_CANCELLED; goto out; }
        if (timeout == 0) { r = R_TIMEOUT; goto out; }
        // Diagnostic only, bounded, and written on the real park alone: a scan that finds a signaled
        // handle returns above and never reaches here, so every line names a handle set this thread
        // actually went to sleep on.  h0/h1 are the first two handle VALUES read through the bridge (a
        // failed read is ffffffff); the timeout is the lo,hi word pair, never a %lld of a 64-bit value.
        if (g_syncwait_trace < 256u) {
            uint32_t h0 = 0xFFFFFFFFu, h1 = 0xFFFFFFFFu, hv;
            g_syncwait_trace++;
            park_logged = true;
            if (mhgu_aot_ld(handles_ptr, &hv, 4u) == 0) h0 = hv;
            if (count > 1 && mhgu_aot_ld(handles_ptr + 4u, &hv, 4u) == 0) h1 = hv;
            LOG("[syncwait] t%08x handles=%08x count=%d timeout=%08x,%08x h0=%08x h1=%08x\n",
                (unsigned)kernel_current_thread_handle(), (unsigned)handles_ptr, (int)count,
                (unsigned)(uint32_t)timeout, (unsigned)(uint32_t)((uint64_t)timeout >> 32),
                (unsigned)h0, (unsigned)h1);
        }
        t->in_sync_wait = true;
        t->snext = g_syncwaiters;
        g_syncwaiters = t;
        int rc = kwait(timeout < 0 ? -1 : timeout, &ts);
        for (KThread **p = &g_syncwaiters; *p; p = &(*p)->snext)
            if (*p == t) { *p = t->snext; break; }
        t->in_sync_wait = false;
        // The waiter chain and flag always come down before the result is classified: ETIMEDOUT is the
        // only timeout, any other pthread rc is a real native error mapped to R_INVALID_STATE.
        if (rc != 0) { r = rc == ETIMEDOUT ? R_TIMEOUT : R_INVALID_STATE; goto out; }
    }
out:
    // The other half of the pair: a [syncwait] with no [syncwait-out] is the parked thread the black
    // screen is waiting on, and this names who came back with which result and handle index.
    if (park_logged) {
        LOG("[syncwait-out] t%08x r=%08x index=%d\n", (unsigned)kernel_current_thread_handle(),
            (unsigned)r, (int)*index);
    }
    pthread_mutex_unlock(&g_klock);
    return r;
}

// ------------------------------------------------------------------ SVC dispatch
static uint32_t debug_string(uint32_t p, uint32_t len) {
    char buf[129];
    uint64_t cursor = (uint64_t)p;
    uint64_t end = cursor + (uint64_t)len;
    char last = 0;
    if (end > MHGU_AOT_GUEST_LIMIT) {
        LOG("[kernel] debug output %08x+%x overflows the guest space\n", p, len);
        return R_INVALID_ADDRESS;
    }
    while (cursor < end) {
        uint32_t n = 0;
        while (n < (uint32_t)sizeof(buf) - 1u && cursor < end) {
            uint8_t ch;
            int rc = mhgu_aot_ld((uint32_t)cursor, &ch, 1u);
            if (rc != 0) {
                if (n != 0u) fwrite(buf, 1, n, stderr);
                LOG("\n[kernel] debug output read failed at %08x (code %d)\n", (uint32_t)cursor, rc);
                return R_INVALID_ADDRESS;
            }
            buf[n++] = (char)ch;
            last = (char)ch;
            cursor++;
        }
        fwrite(buf, 1, n, stderr);
    }
    if (len != 0u && last != '\n') fputc('\n', stderr);
    return R_OK_;
}

static uint64_t get_info(uint32_t id0, uint32_t handle, uint64_t id1, uint32_t *res) {
    mhgu_aot_budget budget;
    mhgu_aot_result q;
    (void)handle;
    *res = R_OK_;
    switch (id0) {
    case 0: return 0xF;                                  // allowed cores
    case 1: return 0xFFFFFFFFFFFFFFFFull;                // allowed priorities
    case 2: return ALIAS_BASE;
    case 3: return ALIAS_SIZE;
    case 4: return HEAP_BASE;
    case 5: return HEAP_MAX;  // guest logical heap extent, never a physical capacity claim
    case 6: case 21:
        // Application total: the real free user_rw snapshot plus every physical backing this bridge owns.
        q = mhgu_aot_query_budget(&budget);
        if (q.status != MHGU_AOT_OK) { *res = kernel_result(q.status); return 0; }
        return budget.user_rw + budget.backing_bytes;
    case 7: case 22:
        // Application used: every owned physical backing, including a block whose base is still pending.
        q = mhgu_aot_query_budget(&budget);
        if (q.status != MHGU_AOT_OK) { *res = kernel_result(q.status); return 0; }
        return budget.backing_bytes;
    case 8: return 0;                                    // debugger attached: real virtual state
    case 9: case 10:
        // No resource-limit / idle-tick backend exists here: report unsupported, never a fake 0.
        *res = R_INVALID_ENUM;
        LOG("[kernel] GetInfo id %u/%llu unsupported (no backend)\n", id0, (unsigned long long)id1);
        return 0;
    case 11: {
        uint64_t random;
        if (plat_random(&random, sizeof random) != 0) { *res = R_INVALID_STATE; return 0; }
        return random;
    }
    case 12: return MAIN_BASE;                           // address space
    case 13: return GUEST_SPACE - MAIN_BASE;
    case 14: return STACK_BASE;
    case 15: return STACK_SIZE;
    case 16: case 17: return 0;
    case 18: return TITLE_ID;
    case 20: return 0;
    default:
        *res = R_INVALID_ENUM;
        LOG("[kernel] GetInfo unknown id %u/%llu\n", id0, (unsigned long long)id1);
        return 0;
    }
}

// The game's calls that led here, guessed from the stack: words from sp up that point just past a BL / BLX in the
// game's code (a heuristic backtrace; stale words can show up too).  Every word is a checked width read, so an
// unmapped stack or candidate instruction stops the scan instead of faulting inside a diagnostic.
int kernel_stack_callers(uint32_t sp, char *line, size_t size) {
    int n = 0, k = 0;
    uint64_t end;
    if (line == NULL || size == 0u) return 0;
    line[0] = 0;
    end = (uint64_t)sp + 0x600u;
    if (end > MHGU_AOT_GUEST_LIMIT) end = MHGU_AOT_GUEST_LIMIT;
    for (uint64_t a = (uint64_t)sp; a + 4u <= end && k < 10 && (size_t)n + 12u < size; a += 4u) {
        uint32_t v, ins;
        if (mhgu_aot_ld((uint32_t)a, &v, 4u) != 0) break;
        if (v < MAIN_BASE + 4u || v >= SDK_BASE + 0x400000u || (v & 3u) != 0u) continue;
        if (mhgu_aot_ld(v - 4u, &ins, 4u) != 0) continue;
        if ((ins & 0x0F000000u) != 0x0B000000u && (ins & 0xFE000000u) != 0xFA000000u &&
            (ins & 0x0FFFFFF0u) != 0x012FFF30u)
            continue;
        n += snprintf(line + (size_t)n, size - (size_t)n, " %x", v);
        k++;
    }
    return k;
}

// Where the game is: its last return address (with the symbol it is in, when known) and its callers.
// The symbol uses rt.h's real caller-buffer signature and its bool result, never a pointer into a
// borrow that has already closed.
void kernel_log_guest_stack(const char *tag, const Cpu *c) {
    char line[400];
    char sym[96];
    uint32_t off = 0;
    bool found = loader_symbol_at(c->r[14], &off, sym, sizeof sym);
    kernel_stack_callers(c->r[13], line, sizeof line);
    LOG("%s: lr %x (%s+%x), callers:%s\n", tag, c->r[14], found ? sym : "?", off, line);
}

// Read a NUL-terminated guest string into a native buffer with checked width reads.  A missing NUL or
// an inaccessible byte is a real failure, never a truncated or invented name.
static bool guest_string(uint32_t addr, char *out, size_t cap) {
    uint64_t cursor = (uint64_t)addr;
    size_t i;
    if (out == NULL || cap == 0u) return false;
    for (i = 0u; i + 1u < cap; i++) {
        uint8_t ch;
        if (cursor >= MHGU_AOT_GUEST_LIMIT) return false;
        if (mhgu_aot_ld((uint32_t)cursor, &ch, 1u) != 0) return false;
        out[i] = (char)ch;
        cursor++;
        if (ch == 0u) return true;
    }
    out[cap - 1u] = 0;
    return false;
}

/* 0x13 MapSharedMemory(handle, addr, size, perm): reserve an exact map record under g_klock, run the
 * real bridge lease map without g_klock, then publish the record and notify on_map under the API hold.
 * A bridge mutation is considered committed when bytes_completed == size, even if the final unlock
 * failed; the record is then real and is never rolled back. */
static uint32_t svc_map_shared(uint32_t handle, uint32_t addr, uint32_t size, uint32_t perm) {
    KObject *o;
    KSharedMem *s;
    mhgu_aot_result mr;
    uint32_t slot = MHGU_AOT_MAX_SHARED_MAPS, i;
    bool committed, orphan;

    if (size == 0u || (addr & (MHGU_AOT_PAGE_SIZE - 1u)) != 0u ||
        (size & (MHGU_AOT_PAGE_SIZE - 1u)) != 0u ||
        (uint64_t)addr + (uint64_t)size > MHGU_AOT_GUEST_LIMIT)
        return R_INVALID_ADDRESS;
    if (perm != MHGU_AOT_PERM_R && perm != (MHGU_AOT_PERM_R | MHGU_AOT_PERM_W))
        return R_INVALID_STATE;
    pthread_mutex_lock(&g_klock);
    o = handle_get(handle);
    if (o == NULL || o->type != KOBJ_SHMEM) {
        pthread_mutex_unlock(&g_klock);
        return R_INVALID_HANDLE;
    }
    s = (KSharedMem *)o;
    if (s->inflight || size != s->size || (perm & ~s->guest_max_perm) != 0u) {
        pthread_mutex_unlock(&g_klock);
        return R_INVALID_STATE;
    }
    for (i = 0u; i < MHGU_AOT_MAX_SHARED_MAPS; i++) {
        if (!s->maps[i].used && !s->maps[i].reserved && !s->maps[i].unmapping) {
            slot = i;
            break;
        }
    }
    if (slot == MHGU_AOT_MAX_SHARED_MAPS) {
        pthread_mutex_unlock(&g_klock);
        return R_OUT_OF_RESOURCE;
    }
    memset(&s->maps[slot], 0, sizeof(s->maps[slot]));
    s->maps[slot].reserved = 1u;
    s->maps[slot].guest = addr;
    s->maps[slot].size = size;
    s->maps[slot].perm = perm;
    s->inflight = true;
    s->obj.holds++; /* the reservation keeps the object alive across the bridge call and callback */
    pthread_mutex_unlock(&g_klock);

    mr = mhgu_aot_lease_map(s->lease, addr, size, 6u, perm); /* 6: the baseline 0x13 region_add type */
    committed = (mr.bytes_completed == size);
    if (!committed) {
        pthread_mutex_lock(&g_klock);
        memset(&s->maps[slot], 0, sizeof(s->maps[slot]));
        s->inflight = false;
        s->obj.holds--;
        orphan = (s->obj.refs == 0 && s->obj.holds == 0);
        pthread_mutex_unlock(&g_klock);
        if (orphan) {
            if (mr.status == MHGU_AOT_ERR_UNLOCK) kernel_shmem_park(s);
            else (void)kernel_shmem_destroy(s);
        }
        return kernel_result(mr.status);
    }
    pthread_mutex_lock(&g_klock);
    s->maps[slot].reserved = 0u;
    s->maps[slot].used = 1u;
    s->guest_addr = addr;
    s->obj.refs++; /* one mapping reference, independent of every guest handle */
    pthread_mutex_unlock(&g_klock);

    /* A committed record stays real even when the final bridge unlock failed, but a poisoned bridge
     * must not be re-entered from the mapping callback. */
    if (s->on_map != NULL && mr.status != MHGU_AOT_ERR_UNLOCK) s->on_map(s);

    pthread_mutex_lock(&g_klock);
    s->inflight = false;
    s->obj.holds--;
    orphan = (s->obj.refs == 0 && s->obj.holds == 0);
    pthread_mutex_unlock(&g_klock);
    if (orphan) {
        if (mr.status == MHGU_AOT_ERR_UNLOCK) kernel_shmem_park(s);
        else (void)kernel_shmem_destroy(s);
    }
    return mr.status == MHGU_AOT_OK ? R_OK_ : R_INVALID_STATE;
}

/* 0x14 UnmapSharedMemory(handle, addr, size): the supplied handle, the exact guest address and the
 * exact size must all name a committed record.  A closed handle or an address alone never unmaps. */
static uint32_t svc_unmap_shared(uint32_t handle, uint32_t addr, uint32_t size) {
    KObject *o;
    KSharedMem *s;
    mhgu_aot_result mr;
    uint32_t slot = MHGU_AOT_MAX_SHARED_MAPS, i, perm;
    bool committed, orphan;

    pthread_mutex_lock(&g_klock);
    o = handle_get(handle);
    if (o == NULL || o->type != KOBJ_SHMEM) {
        pthread_mutex_unlock(&g_klock);
        return R_INVALID_HANDLE;
    }
    s = (KSharedMem *)o;
    if (s->inflight) {
        pthread_mutex_unlock(&g_klock);
        return R_INVALID_STATE;
    }
    for (i = 0u; i < MHGU_AOT_MAX_SHARED_MAPS; i++) {
        if (s->maps[i].used && s->maps[i].guest == addr && s->maps[i].size == size) {
            slot = i;
            break;
        }
    }
    if (slot == MHGU_AOT_MAX_SHARED_MAPS) {
        pthread_mutex_unlock(&g_klock);
        return R_INVALID_ADDRESS; /* exact handle+address+size record only: no addr-only unmap */
    }
    perm = s->maps[slot].perm;
    s->maps[slot].unmapping = 1u;
    s->inflight = true;
    s->obj.holds++;
    pthread_mutex_unlock(&g_klock);

    mr = mhgu_aot_lease_unmap_exact(s->lease, addr, size, perm);
    committed = (mr.bytes_completed == size);
    if (!committed) {
        pthread_mutex_lock(&g_klock);
        s->maps[slot].unmapping = 0u;
        s->inflight = false;
        s->obj.holds--;
        orphan = (s->obj.refs == 0 && s->obj.holds == 0);
        pthread_mutex_unlock(&g_klock);
        if (orphan) {
            if (mr.status == MHGU_AOT_ERR_UNLOCK) kernel_shmem_park(s);
            else (void)kernel_shmem_destroy(s);
        }
        return kernel_result(mr.status);
    }
    pthread_mutex_lock(&g_klock);
    memset(&s->maps[slot], 0, sizeof(s->maps[slot]));
    s->obj.refs--; /* the mapping reference this exact record held */
    s->inflight = false;
    s->obj.holds--;
    orphan = (s->obj.refs == 0 && s->obj.holds == 0);
    pthread_mutex_unlock(&g_klock);
    if (orphan) {
        if (mr.status == MHGU_AOT_ERR_UNLOCK) {
            kernel_shmem_park(s); /* committed removal; keep the object/lease rooted, no re-entry */
        } else {
            mhgu_aot_result dr = kernel_shmem_destroy(s);
            if (mr.status == MHGU_AOT_OK && dr.status != MHGU_AOT_OK)
                return kernel_result(dr.status);
        }
    }
    return mr.status == MHGU_AOT_OK ? R_OK_ : R_INVALID_STATE;
}

// MHGU_TRACE_SVC switch, resolved once.  (Named svc_log_env, not trace_svc: trace_svc is the bounded
// file-trace hook of trace.h, called by svc_impl below.)
static int svc_log_env = -1;
static void svc_impl(Cpu *c, uint32_t imm, uint32_t pc);

void rt_svc(Cpu *c, uint32_t imm, uint32_t pc) {
    bool trace_result = g_svc_result_trace < 1024u;  // read before dispatch, logged after it

    rt_unwind_point();
    if (svc_log_env < 0) svc_log_env = getenv("MHGU_TRACE_SVC") != NULL;
    if (!svc_log_env) {
        svc_impl(c, imm, pc);
    } else {
        uint32_t in[5] = {c->r[0], c->r[1], c->r[2], c->r[3], c->r[4]};
        svc_impl(c, imm, pc);
        LOG("[svc] %02x(%x, %x, %x, %x, %x) -> %x %x %x  @%x lr=%x\n", imm, in[0], in[1], in[2], in[3], in[4],
            c->r[0], c->r[1], c->r[2], pc, c->r[14]);
    }
    // Diagnostic only, bounded: the result of the first SVCs, so a guest that aborts right after a call
    // shows which result it saw.  The value is read after the handler ran; nothing here changes it.
    if (trace_result) {
        g_svc_result_trace++;
        trace_event("svc %02x -> %08x", imm, c->r[0]);
    }
    rt_unwind_point();
}

static void svc_impl(Cpu *c, uint32_t imm, uint32_t pc) {
    uint32_t *r = c->r;
    trace_svc(imm, r[0], r[1], r[2], r[3]);  // trace only: the last SVCs and their arguments, before the switch
    switch (imm) {
    case 0x01: {  // SetHeapSize(size r1) -> r1 address
        uint32_t size = r[1];
        if (size > HEAP_MAX) { r[0] = R_OUT_OF_RESOURCE; break; }
        if (size > heap_size) {
            r[0] = heap_grow(size);
        } else if (size < heap_size) {
            r[0] = heap_shrink(size);
        } else {
            r[0] = R_OK_;  // unchanged size is a real no-op
        }
        if (r[0] == R_OK_) {
            r[1] = HEAP_BASE;
            LOG("[kernel] SetHeapSize %#x -> heap %#x\n", size, heap_size);
        }
        break;
    }
    case 0x02:  // SetMemoryPermission(addr r0, size r1, perm r2): range metadata only
        r[0] = kernel_result(mhgu_aot_protect_range(r[0], r[1], r[2]).status);
        break;
    case 0x03: {  // SetMemoryAttribute(addr r0, size r1, attr r2, mask r3)
        if (r[2] == 0u && r[3] == 0u) {
            r[0] = R_OK_;  // a genuine 0/0 request changes nothing
        } else {
            LOG("[kernel] SetMemoryAttribute %08x+%x attr %x mask %x unsupported (no native backend)\n",
                r[0], r[1], r[2], r[3]);
            r[0] = R_INVALID_ENUM;
        }
        break;
    }
    case 0x04: {  // MapMemory(dst r0, src r1, size r2): a real alias, never a copy
        mhgu_aot_result m = mhgu_aot_map_memory(r[0], r[1], r[2]);
        /* TEMP(svc04-probe): the worker-thread alias stacks all fail their first MapMemory here and the guest
         * then asserts (CreateAliasStackUnsafe -> 0). The bounded status/detail line names the bridge reason;
         * remove with the fix. */
        static unsigned map_probe_count;
        if (map_probe_count < 32u) {
            map_probe_count++;
            LOG("[kernel] MapMemory %08x <- %08x +%x: status %u detail %u\n", r[0], r[1], r[2], m.status,
                m.detail);
        }
        r[0] = kernel_result(m.status);
        break;
    }
    case 0x05:  // UnmapMemory(dst r0, src r1, size r2): the exact pair restores the source permission
        r[0] = kernel_result(mhgu_aot_unmap_memory(r[0], r[1], r[2]).status);
        break;
    case 0x06:  // QueryMemory(info r0, _, addr r2) -> r1 page info
        r[0] = query_memory(r[2], r[0]);
        r[1] = 0;
        break;
    case 0x07:
        kernel_log_guest_stack("ExitProcess (the game quit)", c);
        plat_exit(0);
        break;
    case 0x08: {  // CreateThread(prio r0, entry r1, arg r2, stack_top r3, core r4) -> r1 handle
        KThread *t;
        uint32_t handle;
        if (native_affinity_mask((int)r[4]) < 0) {
            LOG("[kernel] CreateThread refused: ideal core %d (entry %x) has no Vita user core mapping\n",
                (int)r[4], r[1]);
            r[0] = R_INVALID_ENUM;  // no Vita user core for that ideal core: refused before any allocation
            r[1] = 0;
            break;
        }
        t = thread_new(r[1], r[2], r[3], (int)r[0], (int)r[4]);
        if (t == NULL) {
            r[0] = R_OUT_OF_RESOURCE;  // calloc/condvar/TLS room failed: no handle is published
            r[1] = 0;
            break;
        }
        pthread_mutex_lock(&g_klock);
        handle = thread_publish_locked(t);
        pthread_mutex_unlock(&g_klock);
        /* t may already be finalized by a concurrent CloseHandle after the unlock; only the value
         * captured under g_klock is used. */
        LOG("[kernel] CreateThread entry=%x arg=%x stack=%x prio=%d core=%d -> %x\n", r[1], r[2], r[3], (int)r[0],
            (int)r[4], handle);
        r[0] = R_OK_;
        r[1] = handle;
        break;
    }
    case 0x09: {  // StartThread(handle)
        KObject *o;
        int src;

        pthread_mutex_lock(&g_klock);
        o = handle_get(r[0]);
        if (!o || o->type != KOBJ_THREAD) {
            pthread_mutex_unlock(&g_klock);
            r[0] = R_INVALID_HANDLE;
            break;
        }
        src = thread_start_locked((KThread *)o);
        pthread_mutex_unlock(&g_klock);
        if (src == 0) r[0] = R_OK_;
        else if (src == -1) r[0] = R_INVALID_STATE; /* already started or already finished */
        else r[0] = R_OUT_OF_RESOURCE;
        break;
    }
    case 0x0A:  // ExitThread
        if (t_cur != NULL) longjmp(t_cur->unwind, 1);
        FATAL("svcExitThread outside a guest thread\n");
    case 0x0B: {  // SleepThread(ns r0:r1)
        int64_t ns = (int64_t)(((uint64_t)r[1] << 32) | r[0]);
        if (ns <= 0) { sched_yield(); break; }
        uint64_t now = plat_now_ns();
        plat_sleep_until_ns(now + (uint64_t)ns);
        g_blocked_ns += plat_now_ns() - now;
        break;
    }
    case 0x0C: {  // GetThreadPriority(_, handle r1) -> r1
        KObject *o;
        uint32_t prio = 0u;
        bool ok;

        pthread_mutex_lock(&g_klock);
        o = handle_get(r[1]);
        ok = o != NULL && o->type == KOBJ_THREAD;
        if (ok) prio = (uint32_t)((KThread *)o)->prio;
        pthread_mutex_unlock(&g_klock);
        if (!ok) {
            r[0] = R_INVALID_HANDLE;
            r[1] = 0;
            break;
        }
        r[0] = R_OK_;
        r[1] = prio;
        break;
    }
    case 0x0D: {  // SetThreadPriority(handle, prio)
        KObject *o;
        bool ok;

        pthread_mutex_lock(&g_klock);
        o = handle_get(r[0]);
        ok = o != NULL && o->type == KOBJ_THREAD;
        if (ok) ((KThread *)o)->prio = (int)r[1];
        pthread_mutex_unlock(&g_klock);
        r[0] = ok ? R_OK_ : R_INVALID_HANDLE;
        break;
    }
    case 0x0E: {  // GetThreadCoreMask(core out r0, mask out r1, handle r2) -> r1 core, r2:r3 mask
        KObject *o;
        KThread *t;
        int gmask, core;

        affinity_gk_lock("svc GetThreadCoreMask");
        o = handle_get(r[2]);
        if (o == NULL || o->type != KOBJ_THREAD) {
            affinity_gk_unlock("svc GetThreadCoreMask");
            r[0] = R_INVALID_HANDLE;
            r[1] = 0;
            r[2] = 0;
            r[3] = 0;
            break;
        }
        t = (KThread *)o;
        if (!t->started || t->finished || !t->native_uid_valid) {
            affinity_gk_unlock("svc GetThreadCoreMask");
            r[0] = R_INVALID_STATE;  // no live native thread behind the handle: nothing to read back
            r[1] = 0;
            r[2] = 0;
            r[3] = 0;
            break;
        }
        gmask = sceKernelGetThreadCpuAffinityMask(t->native_uid);  // the real Native answer, never a stored wish
        t->native_affinity_rc = gmask;  // raw return code: a positive mask is a good answer, not an error
        if (gmask < 0) {
            affinity_gk_unlock("svc GetThreadCoreMask");  // the last known mask is kept exactly as it was
            r[0] = R_INVALID_STATE;
            r[1] = 0;
            r[2] = 0;
            r[3] = 0;
            break;
        }
        t->native_affinity_mask = gmask;  // only a non-negative answer is a mask the Native SDK really has
        /* The bit-wise inverse answers the real multi-bit native state: each USER_n bit maps back to
           the guest core n bit.  The fourth Switch core folded onto the third Vita one reads back as
           that bit -- the fold is lossy exactly there and nowhere else.  A native answer outside the
           user cores (DEFAULT 0, the system core, an unknown bit) has no guest translation. */
        {
            uint32_t guest_mask = 0u;

            if (gmask & SCE_KERNEL_CPU_MASK_USER_0) guest_mask |= 1u << 0;
            if (gmask & SCE_KERNEL_CPU_MASK_USER_1) guest_mask |= 1u << 1;
            if (gmask & SCE_KERNEL_CPU_MASK_USER_2) guest_mask |= 1u << 2;
            if (guest_mask == 0u ||
                (gmask & ~(SCE_KERNEL_CPU_MASK_USER_0 | SCE_KERNEL_CPU_MASK_USER_1 |
                           SCE_KERNEL_CPU_MASK_USER_2)) != 0) {
                t->applied_core = -1;  // DEFAULT 0, the system core or an unknown bit: no translation
                affinity_gk_unlock("svc GetThreadCoreMask");
                r[0] = R_INVALID_ENUM;
                r[1] = 0;
                r[2] = 0;
                r[3] = 0;
                break;
            }
            /* The preferred core the Switch kernel would remember: the recorded applied core when it
               still names a bit of the real mask, otherwise the mask's lowest bit (the Switch rule
               that a preferred core is one of the affinity cores). */
            core = t->applied_core;
            if (core < 0 || core > 2 || ((guest_mask >> (unsigned)core) & 1u) == 0u) {
                core = (guest_mask & 1u) != 0u ? 0 : ((guest_mask & 2u) != 0u ? 1 : 2);
            }
            t->applied_core = core;  // what the port applied; t->core (the request) is untouched
            affinity_gk_unlock("svc GetThreadCoreMask");
            r[0] = R_OK_;
            r[1] = (uint32_t)core;
            r[2] = guest_mask;
            r[3] = 0;
        }
        break;
    }
    case 0x0F: {  // SetThreadCoreMask(handle r0, core r1, mask lo r2, mask hi r3): the real Native SDK set
        KObject *o;
        KThread *t;
        uint64_t mask;
        int nmask, nrc;

        affinity_gk_lock("svc SetThreadCoreMask");
        o = handle_get(r[0]);
        if (o == NULL || o->type != KOBJ_THREAD) {
            affinity_gk_unlock("svc SetThreadCoreMask");
            r[0] = R_INVALID_HANDLE;  // a bad handle keeps its own result, whatever the mask asked for
            break;
        }
        t = (KThread *)o;
        mask = ((uint64_t)r[3] << 32) | (uint64_t)r[2];  // the full 64-bit mask the guest asked for
        nmask = native_affinity_mask((int)r[1]);
        {
            /* The guest may name several Switch cores in one request (the render/present worker
               asks for preferred core 1 with affinity {1,2}).  Every set bit must be a core this
               port can honor -- bits 0..3 all map (the fourth Switch core folds onto the third
               Vita one) -- the mask must be non-empty, and a non-negative preferred core must be
               one of the named cores, exactly the Switch kernel's own rule. */
            int ok = nmask >= 0 && mask != 0 && (mask >> 4) == 0;
            if (ok && (int)r[1] >= 0 && (int)r[1] < 64) ok = ((mask >> (unsigned)(int)r[1]) & 1u) != 0u;
            if (!ok) {
                affinity_gk_unlock("svc SetThreadCoreMask");
                r[0] = R_INVALID_ENUM;  // empty, a bit past the fold, the high half or an unusable core
                break;
            }
        }
        /* Faithful translation: the applied native mask is the OR of every named core's Vita core.
           sceKernelChangeThreadCpuAffinityMask takes multi-bit user masks, so {1,2} really runs on
           either Vita core 1 or 2; the fold makes {2,3} the single USER_2 bit.  The preferred core
           stays recorded for the read-back, exactly as the Switch kernel remembers it. */
        nmask = 0;
        {
            unsigned b;

            for (b = 0u; b < 4u; b++) {
                if ((mask >> b) & 1u) nmask |= native_affinity_mask((int)b);
            }
        }
        if (!t->started && !t->finished) {
            /* A set before StartThread is legal on the Switch and is this game's own pattern: it creates
               the thread, pins the mask, then starts it.  There is no native thread to talk to yet and
               none is needed -- thread_main applies the translated mask recorded here at entry, so
               recording the request is the whole application.  Answering InvalidState here is
               what ended the v52 run: the game checks the result and its own check aborted. */
            t->core = (int)r[1];
            t->native_affinity_mask = nmask;  // pending: thread_main applies this translated mask at entry
            affinity_gk_unlock("svc SetThreadCoreMask");
            r[0] = R_OK_;
            break;
        }
        if (t->finished || !t->native_uid_valid) {
            LOG("[kernel] SetThreadCoreMask refused: started=%d finished=%d uid_valid=%d uid=%d core=%d mask=%08x%08x\n",
                (int)t->started, (int)t->finished, (int)t->native_uid_valid, (int)t->native_uid,
                (int)t->core, (unsigned)r[3], (unsigned)r[2]);
            affinity_gk_unlock("svc SetThreadCoreMask");
            r[0] = R_INVALID_STATE;  // mid-startup (no live UID yet) or finished: the setting is not applied
            break;
        }
        // Success is any non-negative answer: the SDK returns the PREVIOUS mask (a USER_n bit such as
        // 0x00010000 for core 0) and only a negative value is a real error.
        nrc = sceKernelChangeThreadCpuAffinityMask(t->native_uid, nmask);
        t->native_affinity_rc = nrc;
        if (nrc >= 0) {
            t->core = (int)r[1];
            t->applied_core = (int)r[1];
            t->native_affinity_mask = nmask;
            r[0] = R_OK_;
        } else {
            LOG("[kernel] SetThreadCoreMask: native affinity call failed rc=%d uid=%d core=%d\n", nrc,
                (int)t->native_uid, (int)r[1]);
            r[0] = R_INVALID_STATE;  // the known state is kept; the Native code is never the guest result
        }
        affinity_gk_unlock("svc SetThreadCoreMask");
        break;
    }
    case 0x10: {  // GetCurrentProcessorNumber: the real Vita user core, never a stored preference
        int cpu = sceKernelGetCpuId();
        if (cpu < 0 || cpu > 2)
            FATAL("sceKernelGetCpuId returned %d: outside this adapter's 0..2 user cores\n", cpu);
        r[0] = (uint32_t)cpu;  // the SDK documents no return domain: 0..2 is this adapter's own policy
        break;
    }
    case 0x11: case 0x12: case 0x17: {  // SignalEvent / ClearEvent / ResetSignal
        pthread_mutex_lock(&g_klock);
        KObject *o = handle_get(r[0]);
        if (!o || o->type != KOBJ_EVENT) r[0] = R_INVALID_HANDLE;
        // A native-produced event has no writable guest end: the Guest must not signal it.  Clear (0x12)
        // and ResetSignal (0x17) stay legal because the real Guest SDK calls exactly those two on a
        // readable SystemEventType handle.  Native signals go through kernel_signal, not this SVC.
        else if (imm == 0x11 && o->native_event_readable_only) r[0] = R_INVALID_HANDLE;
        else if (imm == 0x11) { kernel_signal(o); r[0] = R_OK_; }
        else if (imm == 0x17 && !o->signaled) r[0] = R_INVALID_STATE;
        else { o->signaled = false; r[0] = R_OK_; }
        pthread_mutex_unlock(&g_klock);
        break;
    }
    case 0x13:  // MapSharedMemory(handle r0, addr r1, size r2, perm r3): real SHARED lease view
        r[0] = svc_map_shared(r[0], r[1], r[2], r[3]);
        break;
    case 0x14:  // UnmapSharedMemory(handle r0, addr r1, size r2): exact record, never addr-only
        r[0] = svc_unmap_shared(r[0], r[1], r[2]);
        break;
    case 0x15: {  // CreateTransferMemory(_, addr r1, size r2, perm r3) -> r1 handle
        /* The baseline (references/MHGURecomp runtime/kernel.c case 0x15) records the range and hands
         * back a handle; its plat_commit is this bridge's already-mapped view of the same guest range
         * (the loader owns it).  perm is kept for the service that receives the handle later; the
         * creator's own mapping is untouched. */
        KTransferMem *t = calloc(1, sizeof *t);
        uint32_t handle;
        if (t == NULL) {
            r[0] = R_OUT_OF_RESOURCE;
            r[1] = 0;
            break;
        }
        t->obj.type = KOBJ_TMEM;
        t->addr = r[1];
        t->size = r[2];
        t->perm = r[3];
        handle = kernel_new_handle(&t->obj);
        LOG("[kernel] CreateTransferMemory addr %08x size %x perm %x -> %x\n", r[1], r[2], r[3], handle);
        r[0] = R_OK_;
        r[1] = handle;
        break;
    }
    case 0x16: {  // CloseHandle
        bool closed;
        KObject *orphan = NULL;
        pthread_mutex_lock(&g_klock);
        closed = handle_close(r[0], &orphan);
        pthread_mutex_unlock(&g_klock);
        if (orphan) kernel_orphan_release(orphan);
        r[0] = closed ? R_OK_ : R_INVALID_HANDLE;
        break;
    }
    case 0x18: {  // WaitSynchronization(timeout lo r0, handles r1, count r2, timeout hi r3) -> r1 index
        int32_t idx = -1;
        int64_t timeout = (int64_t)(((uint64_t)r[3] << 32) | r[0]);
        r[0] = svc_wait_synchronization(r[1], (int32_t)r[2], timeout, &idx);
        r[1] = (uint32_t)idx;
        break;
    }
    case 0x19: {  // CancelSynchronization
        pthread_mutex_lock(&g_klock);
        KObject *o = handle_get(r[0]);
        if (o && o->type == KOBJ_THREAD) {
            ((KThread *)o)->cancel = true;
            wake((KThread *)o);
            r[0] = R_OK_;
        } else r[0] = R_INVALID_HANDLE;
        pthread_mutex_unlock(&g_klock);
        break;
    }
    case 0x1A: r[0] = svc_arbitrate_lock(r[0], r[1], r[2]); break;
    case 0x1B: r[0] = svc_arbitrate_unlock(r[0]); break;
    case 0x1C: {  // WaitProcessWideKeyAtomic(mutex, key, tag, timeout r3:r4)
        int64_t timeout = (int64_t)(((uint64_t)r[4] << 32) | r[3]);
        r[0] = svc_wait_process_wide_key(r[0], r[1], r[2], timeout);
        break;
    }
    case 0x1D: svc_signal_process_wide_key(r[0], (int32_t)r[1]); r[0] = R_OK_; break;
    case 0x1E: { uint64_t t = rt_ticks(); r[0] = (uint32_t)t; r[1] = (uint32_t)(t >> 32); break; }
    case 0x1F: {  // ConnectToNamedPort(_, name r1) -> r1 handle (IPC itself stays external and real)
        char name[256];
        uint32_t h;
        if (!guest_string(r[1], name, sizeof name)) {
            r[0] = R_INVALID_ADDRESS;
            r[1] = 0;
            break;
        }
        h = ipc_connect_named_port(name);
        r[0] = h ? R_OK_ : R_NOT_FOUND;
        r[1] = h;
        break;
    }
    case 0x21: r[0] = (uint32_t)ipc_handle_request(c, r[0]); break;  // SendSyncRequest
    case 0x22:  // SendSyncRequestWithUserBuffer(buf, size, handle)
        r[0] = (uint32_t)ipc_handle_request_buffer(c, r[2], r[0], r[1]);
        break;
    case 0x24: r[0] = R_OK_; r[1] = KERNEL_GUEST_PROCESS_ID; r[2] = 0; break;  // GetProcessId
    case 0x25: {  // GetThreadId(_, handle r1) -> r1:r2
        KObject *o;
        uint64_t id = 0u;
        bool ok;

        pthread_mutex_lock(&g_klock);
        o = handle_get(r[1]);
        ok = o != NULL && o->type == KOBJ_THREAD;
        if (ok) id = ((KThread *)o)->id;
        pthread_mutex_unlock(&g_klock);
        if (!ok) {
            r[0] = R_INVALID_HANDLE;
            r[1] = 0;
            r[2] = 0;
            break;
        }
        r[0] = R_OK_;
        r[1] = (uint32_t)id;
        r[2] = (uint32_t)(id >> 32);
        break;
    }
    case 0x26:  // Break(reason, info, size)
        if (r[0] & 0x80000000u) { LOG("[kernel] Break notification %x\n", r[0]); r[0] = R_OK_; break; }
        FATAL("svcBreak(reason=%x, info=%x, size=%x) at %x\n", r[0], r[1], r[2], pc);
    case 0x27: r[0] = debug_string(r[0], r[1]); break;
    case 0x29: {  // GetInfo(id1 lo r0, id0 r1, handle r2, id1 hi r3) -> r1:r2
        uint32_t res;
        uint64_t v = get_info(r[1], r[2], ((uint64_t)r[3] << 32) | r[0], &res);
        r[0] = res;
        r[1] = (uint32_t)v;
        r[2] = (uint32_t)(v >> 32);
        break;
    }
    case 0x2A: case 0x5F: r[0] = R_OK_; break;  // FlushEntireDataCache / FlushProcessDataCache
    case 0x2C:  // MapPhysicalMemory(addr, size): no native physical lease in this batch
        LOG("[kernel] MapPhysicalMemory %08x+%x unsupported\n", r[0], r[1]);
        r[0] = R_INVALID_STATE;
        break;
    case 0x2D:  // UnmapPhysicalMemory
        LOG("[kernel] UnmapPhysicalMemory %08x unsupported\n", r[0]);
        r[0] = R_INVALID_STATE;
        break;
    case 0x34: {  // WaitForAddress(addr, type, value, timeout r3:r4)
        int64_t timeout = (int64_t)(((uint64_t)r[4] << 32) | r[3]);
        r[0] = svc_wait_for_address(r[0], r[1], (int32_t)r[2], timeout);
        break;
    }
    case 0x35: r[0] = svc_signal_to_address(r[0], r[1], (int32_t)r[2], (int32_t)r[3]); break;
    case 0x45: {  // CreateEvent -> r1 writable, r2 readable
        uint32_t writable = 0, readable = 0;
        KEvent *ev = kernel_create_event_pair(&writable, &readable);
        if (ev == NULL) {
            r[0] = R_OUT_OF_RESOURCE;
            r[1] = 0;
            r[2] = 0;
            break;
        }
        r[0] = R_OK_;
        r[1] = writable;
        r[2] = readable;
        break;
    }
    default:
        FATAL("unimplemented svc 0x%x at %x (r0=%x r1=%x r2=%x)\n", imm, pc, r[0], r[1], r[2]);
    }
}

// Verify one loader-created section view exactly (base, logical size, type and final permission).
// kernel_init consumes these views; it never maps a module section a second time.
static void kernel_expect_view(const Module *m, const char *what, uint32_t guest, uint32_t size,
                               uint32_t type, uint32_t perm) {
    mhgu_aot_region_info info;
    mhgu_aot_result r = mhgu_aot_query(guest, &info);
    if (r.status != MHGU_AOT_OK)
        FATAL("kernel_init: %s %s %08x+%x is not a loader view: status %d platform %d\n", m->name, what,
              guest, size, (int)r.status, r.platform_error);
    if (info.guest != guest || info.size != size || info.type != type || info.perm != perm)
        FATAL("kernel_init: %s %s %08x+%x is guest %08x size %x type %u perm %u, expected type %u perm %u\n",
              m->name, what, guest, size, info.guest, info.size, info.type, info.perm, type, perm);
}

void kernel_init(void) {
    mhgu_aot_result r;
    uint32_t checked = 0u;
    if (g_nmodules != 2)
        FATAL("kernel_init: loader published %d modules; main and sdk (6 section views) are required\n",
              g_nmodules);
    for (int i = 0; i < g_nmodules; i++) {
        Module *m = &g_modules[i];
        uint32_t text = m->ro_off - m->text_off;
        uint32_t ro = m->data_off - m->ro_off;
        uint32_t data = m->size - m->data_off;
        if (text != 0u) {
            kernel_expect_view(m, "text", m->base + m->text_off, text, 3u,
                               MHGU_AOT_PERM_R | MHGU_AOT_PERM_X);
            checked++;
        }
        if (ro != 0u) {
            kernel_expect_view(m, "rodata", m->base + m->ro_off, ro, 3u, MHGU_AOT_PERM_R);
            checked++;
        }
        if (data != 0u) {
            kernel_expect_view(m, "data", m->base + m->data_off, data, 4u,
                               MHGU_AOT_PERM_R | MHGU_AOT_PERM_W);
            checked++;
        }
    }
    if (checked != 6u) FATAL("kernel_init: verified %u loader views, expected 6\n", checked);
    // Real TLS view for the thread code's per-thread blocks; no HLE heap and no heap region is reserved eagerly.
    r = mhgu_aot_map(TLS_BASE, TLS_SIZE, 0xCu, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W);
    if (r.status != MHGU_AOT_OK)
        FATAL("kernel_init: TLS map %08x+%x failed: status %d platform %d\n", TLS_BASE, TLS_SIZE,
              (int)r.status, r.platform_error);
    LOG("[kernel] 6 loader section views verified; TLS %08x+%x mapped; heap stays lazy\n", TLS_BASE, TLS_SIZE);
}

// A Horizon event is one signaled state with two handles; the real pthread object a waiter sleeps on is
// its own KThread.cond under g_klock (see the wait code above), so no unused per-event mutex/condvar is
// invented here.  Both handles are published only after the object and both handle slots really exist.
KEvent *kernel_create_event_pair(uint32_t *w, uint32_t *r) {
    KEvent *ev;
    uint32_t writable, readable;
    if (w == NULL || r == NULL) return NULL;
    *w = 0;
    *r = 0;
    ev = calloc(1, sizeof *ev);
    if (ev == NULL) return NULL;
    ev->type = KOBJ_EVENT;
    ev->refs = 0;
    ev->signaled = false;
    writable = kernel_new_handle(ev);
    readable = kernel_new_handle(ev);
    *w = writable;
    *r = readable;
    return ev;
}

/* A native-service event: one KOBJ_EVENT whose only guest handle is the READABLE end, held by the native
 * producer through obj.holds instead of a private writable handle nobody uses.  out_readable == NULL
 * creates the real object owner-only (holds 1, refs 0, no Guest template handle): the future event-copy
 * provider uses that shape and lets the response encoder publish the one readable handle.  Allocation and
 * a full handle table stay non-fatal Results with no handle, no reference and nothing lost; the object is
 * created outside g_klock and, when a handle is requested, published inside it with a checked lock/unlock
 * (a real failure is FATAL with the actual pthread rc, never papered over).  The readable-only restriction
 * lives on the object, not on the hold count, so the Guest still cannot signal its handle after the
 * producer is gone.  The old two-out call and the event pair above keep their existing semantics. */
uint32_t kernel_create_native_event(KEvent **out_producer, uint32_t *out_readable) {
    KEvent *ev;
    uint32_t readable = 0u;
    bool published;
    int rc;

    if (out_producer == NULL) return R_INVALID_ADDRESS;
    *out_producer = NULL;
    if (out_readable) *out_readable = 0u;
    ev = calloc(1, sizeof *ev);
    if (ev == NULL) return R_OUT_OF_RESOURCE;
    ev->type = KOBJ_EVENT;
    ev->refs = 0;
    ev->holds = 1;  /* the native producer; each response hold adds one, never a guest template */
    ev->signaled = false;
    ev->native_event_readable_only = true;
    if (out_readable == NULL) {
        /* owner-only: no private Guest template number, no table slot, refs stays 0 */
        *out_producer = ev;
        return R_OK_;
    }
    rc = pthread_mutex_lock(&g_klock);
    if (rc != 0) FATAL("kernel_create_native_event: g_klock lock failed (%d)\n", rc);
    published = handle_try_alloc_locked(ev, &readable);
    rc = pthread_mutex_unlock(&g_klock);
    if (rc != 0) FATAL("kernel_create_native_event: g_klock unlock failed (%d)\n", rc);
    if (!published) {
        free(ev); /* never published: the producer hold was never observable, so nothing leaks */
        return R_OUT_OF_RESOURCE;
    }
    *out_producer = ev;
    *out_readable = readable;
    return R_OK_;
}

/* Consume the caller's native producer hold exactly once.  The orphan decision and the wake run under
 * g_klock and the free runs after the unlock, so no Native deallocation runs under the kernel lock; the
 * caller's pointer is cleared only when the hold really went away, and a repeated call on that cleared
 * inout is a plain Result instead of a double free.  A guest handle that outlives this keeps the object
 * alive, and its own close is then what orphans and frees it.  The lock/unlock is checked: a real failure
 * is FATAL with the actual pthread rc, never treated as a consumed hold or an orphan decision. */
uint32_t kernel_release_native_event(KEvent **producer) {
    KEvent *ev;
    bool orphan;
    int rc;

    if (producer == NULL || *producer == NULL) return R_INVALID_ADDRESS;
    ev = *producer;
    rc = pthread_mutex_lock(&g_klock);
    if (rc != 0) FATAL("kernel_release_native_event: g_klock lock failed (%d)\n", rc);
    if (ev->type != KOBJ_EVENT || ev->holds <= 0) {
        rc = pthread_mutex_unlock(&g_klock);
        if (rc != 0) FATAL("kernel_release_native_event: g_klock unlock failed (%d)\n", rc);
        return R_INVALID_STATE;
    }
    ev->holds--;
    orphan = (ev->refs == 0 && ev->holds == 0);
    if (orphan) wake_syncwaiters_locked(); /* no handle and no producer: nothing may keep waiting */
    rc = pthread_mutex_unlock(&g_klock);
    if (rc != 0) FATAL("kernel_release_native_event: g_klock unlock failed (%d)\n", rc);
    *producer = NULL;
    if (orphan) free(ev);
    return R_OK_;
}

/* ---- native shared-memory object ---------------------------------------------------------------- */

static mhgu_aot_result kshm_result(mhgu_aot_status status, int platform_error)
{
    mhgu_aot_result result;

    result.status = status;
    result.platform_error = platform_error;
    result.bytes_completed = 0u;
    result.detail = 0u;
    return result;
}

/* Root an orphaned object whose lease was not consumed.  g_shmem_pending is a static root: no path
 * frees the object while its lease token is still live; it stays until a safe cleanup or process exit. */
static void kernel_shmem_park(KSharedMem *s)
{
    if (s == NULL) return;
    pthread_mutex_lock(&g_klock);
    if (!s->pending_parked) {
        s->pending_parked = true;
        s->pending_next = g_shmem_pending;
        g_shmem_pending = s;
    }
    pthread_mutex_unlock(&g_klock);
}

static mhgu_aot_result kernel_shmem_destroy(KSharedMem *s)
{
    mhgu_aot_result dr;
    bool parked;

    if (s == NULL) {
        return kshm_result(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    pthread_mutex_lock(&g_klock);
    parked = s->pending_parked;
    pthread_mutex_unlock(&g_klock);
    if (parked) {
        return kshm_result(MHGU_AOT_ERR_BUSY, 0); /* already rooted: never touch the bridge again */
    }
    dr = mhgu_aot_lease_drop(&s->lease);
    if (s->lease != 0u) {
        /* The bridge did not consume the token (a real lock/precondition failure): keep the object
         * reachable instead of losing the only root of a live lease.  No inout owner is left to retry,
         * so this is logged, not faked. */
        LOG("[kernel] shared memory lease drop not committed: status %d platform %d\n",
            (int)dr.status, dr.platform_error);
        kernel_shmem_park(s);
        return dr;
    }
    free(s); /* the lease is consumed; a pending native Free stays owned by the bridge */
    return dr;
}

mhgu_aot_result kernel_create_shared_memory(uint32_t size, uint32_t guest_max_perm,
                                            void (*on_map)(KSharedMem *), KSharedMem **out_owner,
                                            uint32_t *out_handle)
{
    KSharedMem *s;
    mhgu_aot_result lr;

    if (out_owner == NULL) {
        return kshm_result(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    *out_owner = NULL;
    if (out_handle != NULL) *out_handle = 0u;
    if (size == 0u) {
        return kshm_result(MHGU_AOT_ERR_SIZE, 0);
    }
    if ((size & (MHGU_AOT_PAGE_SIZE - 1u)) != 0u) {
        return kshm_result(MHGU_AOT_ERR_PRECONDITION, 0); /* the handle must map as one whole object */
    }
    s = calloc(1, sizeof(*s));
    if (s == NULL) {
        return kshm_result(MHGU_AOT_ERR_STORAGE, 0);
    }
    lr = mhgu_aot_lease_create(size, guest_max_perm, &s->lease);
    if (s->lease == 0u) {
        free(s);
        return lr; /* no token means the native ownership was not consumed */
    }
    s->obj.type = KOBJ_SHMEM;
    s->obj.refs = 1; /* the native creator reference */
    s->obj.holds = 0;
    s->size = size;
    s->guest_max_perm = guest_max_perm;
    s->on_map = on_map;
    s->owner_held = true;
    s->inflight = false;
    if (out_handle != NULL) {
        uint32_t handle = 0u;
        bool got;
        pthread_mutex_lock(&g_klock);
        got = handle_try_alloc_locked(&s->obj, &handle);
        pthread_mutex_unlock(&g_klock);
        if (!got) {
            /* The lease and creator reference are committed: keep the owner reachable and return a
             * real non-zero status.  The caller must release this owner (it is the only root). */
            *out_owner = s;
            LOG("[kernel] shared memory owner kept without a guest handle: handle table full\n");
            return kshm_result(MHGU_AOT_ERR_FULL, 0);
        }
        *out_handle = handle;
    }
    *out_owner = s;
    return lr; /* OK, or ERR_UNLOCK with a committed owner/handle */
}

mhgu_aot_result kernel_shmem_release_owner(KSharedMem **owner)
{
    KSharedMem *s;
    bool last;
    mhgu_aot_result dr;

    if (owner == NULL || *owner == NULL) {
        return kshm_result(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    s = *owner;
    pthread_mutex_lock(&g_klock);
    if (s->obj.type != KOBJ_SHMEM || !s->owner_held) {
        pthread_mutex_unlock(&g_klock);
        return kshm_result(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    last = (s->obj.refs == 1 && s->obj.holds == 0);
    if (last) {
        s->owner_held = false; /* refuse new native windows while the drop runs */
        s->obj.holds++;        /* keep the object and lease alive across the bridge call */
        pthread_mutex_unlock(&g_klock);
        dr = mhgu_aot_lease_drop(&s->lease);
        if (s->lease != 0u) {
            /* Not consumed: restore the creator ownership and keep the caller's pointer. */
            pthread_mutex_lock(&g_klock);
            s->owner_held = true;
            s->obj.holds--;
            pthread_mutex_unlock(&g_klock);
            return dr;
        }
        pthread_mutex_lock(&g_klock);
        s->obj.refs--;  /* the creator reference */
        s->obj.holds--; /* the temporary drop hold */
        pthread_mutex_unlock(&g_klock);
        *owner = NULL;
        free(s); /* the lease was consumed; a pending Free is owned by the bridge */
        return dr;
    }
    s->owner_held = false;
    s->obj.refs--;
    pthread_mutex_unlock(&g_klock);
    *owner = NULL;
    return kshm_result(MHGU_AOT_OK, 0);
}

mhgu_aot_result kernel_shmem_native_begin(KSharedMem *s, uint32_t offset, uint32_t size,
                                          uint32_t access, void **out_ptr, mhgu_aot_pin *out_pin)
{
    mhgu_aot_result pr;
    bool orphan;

    if (s == NULL || out_ptr == NULL || out_pin == NULL) {
        return kshm_result(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    *out_ptr = NULL;
    *out_pin = 0u;
    pthread_mutex_lock(&g_klock);
    if (s->obj.type != KOBJ_SHMEM || !s->owner_held) {
        pthread_mutex_unlock(&g_klock);
        return kshm_result(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    s->obj.holds++; /* the native window keeps the object and lease alive */
    pthread_mutex_unlock(&g_klock);
    pr = mhgu_aot_lease_pin(s->lease, offset, size, access, out_pin, out_ptr);
    if (*out_pin == 0u) {
        *out_ptr = NULL;
        pthread_mutex_lock(&g_klock);
        s->obj.holds--;
        orphan = (s->obj.refs == 0 && s->obj.holds == 0);
        pthread_mutex_unlock(&g_klock);
        if (orphan) {
            if (pr.status == MHGU_AOT_ERR_UNLOCK) kernel_shmem_park(s);
            else (void)kernel_shmem_destroy(s);
        }
        return pr;
    }
    return pr; /* a live pin is returned even on ERR_UNLOCK; the caller must native_end it */
}

mhgu_aot_result kernel_shmem_native_end(KSharedMem *s, mhgu_aot_pin *pin)
{
    mhgu_aot_result pr;
    bool orphan;

    if (s == NULL || pin == NULL || *pin == 0u) {
        return kshm_result(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    pr = mhgu_aot_lease_unpin(s->lease, pin);
    if (*pin != 0u) {
        return pr; /* the pin is still live: keep the object hold for a retry */
    }
    pthread_mutex_lock(&g_klock);
    s->obj.holds--;
    orphan = (s->obj.refs == 0 && s->obj.holds == 0);
    pthread_mutex_unlock(&g_klock);
    if (orphan) {
        if (pr.status == MHGU_AOT_ERR_UNLOCK) {
            kernel_shmem_park(s); /* committed unpin; do not re-enter the poisoned bridge */
        } else {
            mhgu_aot_result dr = kernel_shmem_destroy(s);
            if (pr.status == MHGU_AOT_OK) return dr;
        }
    }
    return pr;
}

/* Native response hold: the caller's creator reference or live hold keeps s valid across this
 * g_klock increment.  No callback and no bridge call run under the lock. */
void kernel_retain_response_shared(KSharedMem *s)
{
    if (s == NULL) return;
    pthread_mutex_lock(&g_klock);
    if (s->obj.type != KOBJ_SHMEM) {
        pthread_mutex_unlock(&g_klock);
        FATAL("kernel_retain_response_shared: not shared memory\n");
    }
    s->obj.holds++;
    pthread_mutex_unlock(&g_klock);
}

/* Encoder export: publish a fresh guest handle for the same shared object while the response hold is
 * live.  A full table is a real Result, not a FATAL and not a lost owner/lease. */
uint32_t kernel_allocate_guest_handle_from_held_shared(KSharedMem *s, uint32_t *out)
{
    uint32_t h = 0u;
    if (out == NULL) return R_INVALID_ADDRESS;
    *out = 0u;
    if (s == NULL) return R_INVALID_STATE;
    pthread_mutex_lock(&g_klock);
    if (s->obj.type != KOBJ_SHMEM || s->obj.holds <= 0) {
        pthread_mutex_unlock(&g_klock);
        return R_INVALID_STATE;
    }
    if (!handle_try_alloc_locked(&s->obj, &h)) {
        pthread_mutex_unlock(&g_klock);
        return R_OUT_OF_RESOURCE;
    }
    pthread_mutex_unlock(&g_klock);
    *out = h;
    return R_OK_;
}

/* Drop exactly one response hold.  The last ref+hold follows the accepted destroy/pending path
 * outside g_klock; a drop that cannot commit is logged/parked there instead of being faked away. */
void kernel_release_response_shared(KSharedMem *s)
{
    bool orphan;
    if (s == NULL) return;
    pthread_mutex_lock(&g_klock);
    if (s->obj.type != KOBJ_SHMEM) {
        pthread_mutex_unlock(&g_klock);
        FATAL("kernel_release_response_shared: not shared memory\n");
    }
    if (s->obj.holds <= 0) {
        pthread_mutex_unlock(&g_klock);
        LOG("[kernel] response shared release without a live hold\n");
        return;
    }
    s->obj.holds--;
    orphan = (s->obj.refs == 0 && s->obj.holds == 0);
    pthread_mutex_unlock(&g_klock);
    if (orphan) (void)kernel_shmem_destroy(s); /* logs/parks an uncommitted lease drop */
}

/* Native response hold for one copied event.  The caller must still own a live producer or response hold:
 * only a KOBJ_EVENT carrying native_event_readable_only with holds > 0 is accepted, so a Guest-refs-only
 * object is not resurrected and an ordinary writable pair event or a thread is refused (false, nothing
 * retained) instead of sharing its lifecycle.  A hold-count saturation is refused instead of wrapping.
 * A lock or unlock that really fails is hit with FATAL and the actual pthread rc, following the
 * main-owner API: no object work may continue on an unsafe lock state. */
bool kernel_retain_response_event(KEvent *ev)
{
    bool ok = false;
    int rc;
    if (ev == NULL) return false;
    rc = pthread_mutex_lock(&g_klock);
    if (rc != 0) FATAL("kernel_retain_response_event: g_klock lock failed (%d)\n", rc);
    if (ev->type == KOBJ_EVENT && ev->native_event_readable_only && ev->holds > 0 &&
        ev->holds < INT_MAX) {
        ev->holds++;
        ok = true;
    }
    rc = pthread_mutex_unlock(&g_klock);
    if (rc != 0) FATAL("kernel_retain_response_event: g_klock unlock failed (%d)\n", rc);
    return ok;
}

/* Encoder export: publish a fresh Guest READABLE handle for the same event while the response hold is
 * live.  The clear/signal restriction is the object's native_event_readable_only flag, so the copy stays
 * read-only for the Guest after the producer is gone while ClearEvent/ResetSignal stay legal.  A full
 * table is a real Result, not a FATAL and not a lost object. */
uint32_t kernel_allocate_guest_handle_from_held_event(KEvent *ev, uint32_t *out)
{
    uint32_t h = 0u;
    int rc;
    if (out == NULL) return R_INVALID_ADDRESS;
    *out = 0u;
    if (ev == NULL) return R_INVALID_STATE;
    rc = pthread_mutex_lock(&g_klock);
    if (rc != 0) FATAL("kernel_allocate_guest_handle_from_held_event: g_klock lock failed (%d)\n", rc);
    if (ev->type != KOBJ_EVENT || !ev->native_event_readable_only || ev->holds <= 0) {
        rc = pthread_mutex_unlock(&g_klock);
        if (rc != 0) FATAL("kernel_allocate_guest_handle_from_held_event: g_klock unlock failed (%d)\n", rc);
        return R_INVALID_STATE;
    }
    if (!handle_try_alloc_locked(ev, &h)) {
        rc = pthread_mutex_unlock(&g_klock);
        if (rc != 0) FATAL("kernel_allocate_guest_handle_from_held_event: g_klock unlock failed (%d)\n", rc);
        return R_OUT_OF_RESOURCE;
    }
    rc = pthread_mutex_unlock(&g_klock);
    if (rc != 0) FATAL("kernel_allocate_guest_handle_from_held_event: g_klock unlock failed (%d)\n", rc);
    *out = h;
    return R_OK_;
}

/* Drop the one response hold this response took.  The caller must own a live response hold and call this
 * exactly once; IPC clears the response slot before calling, so the same hold is never released twice.
 * A still-live object whose counter is already zero is logged and left untouched (no resurrection); a
 * raw pointer whose object was already freed is a caller contract violation this function cannot detect.
 * Wake runs under g_klock and the free after the unlock, so no deallocation runs under the kernel lock;
 * a guest handle that outlives this keeps the object alive. */
void kernel_release_response_event(KEvent *ev)
{
    bool orphan;
    int rc;
    if (ev == NULL) return;
    rc = pthread_mutex_lock(&g_klock);
    if (rc != 0) FATAL("kernel_release_response_event: g_klock lock failed (%d)\n", rc);
    if (ev->type != KOBJ_EVENT || !ev->native_event_readable_only) {
        rc = pthread_mutex_unlock(&g_klock);
        if (rc != 0) FATAL("kernel_release_response_event: g_klock unlock failed (%d)\n", rc);
        FATAL("kernel_release_response_event: not a native-factory readable event\n");
    }
    if (ev->holds <= 0) {
        rc = pthread_mutex_unlock(&g_klock);
        if (rc != 0) FATAL("kernel_release_response_event: g_klock unlock failed (%d)\n", rc);
        LOG("[kernel] response event release without a live hold\n");
        return;
    }
    ev->holds--;
    orphan = (ev->refs == 0 && ev->holds == 0);
    if (orphan) wake_syncwaiters_locked();
    rc = pthread_mutex_unlock(&g_klock);
    if (rc != 0) FATAL("kernel_release_response_event: g_klock unlock failed (%d)\n", rc);
    if (orphan) free(ev);
}
