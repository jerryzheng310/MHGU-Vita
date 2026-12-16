/* AOT guest memory bridge for the Vita build - the implementation of aot_memory.h.
 *
 * REAL BACKING, NOT A BIAS
 *   Every mapped guest region gets its own sceKernelAllocMemBlock block of
 *   SCE_KERNEL_MEMBLOCK_TYPE_USER_RW (or spare cached CDRAM for pool pages
 *   and PHYCONT for the fixed read-only caches when available), sized page-rounded upward with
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
 *   The Vita mutex serializes view changes and bulk transfers. Short scalar accesses pin
 *   a published mapping generation. A writer drains those readers before retiring or changing
 *   live views. Explicit borrows still pin individual backings and keep unmap BUSY.
 *   The bridge is not reentrant. mhgu_aot_init/shutdown belong to the
 *   caller alone with no guest thread running.  A failed unlock is reported (MHGU_AOT_ERR_UNLOCK) and never
 *   presented as a released lock; already-copied bytes and already-applied mutations are never rolled back.
 *   The first failed unlock also poisons the bridge: later lock/unlock calls return that real native error
 *   without entering the lwmutex again, so no thread can block on a lock that was never released.  The poison
 *   is cleared only by a genuinely fresh init with no live mutex/block/view/pin/lease; shutdown never
 *   pretends the old mutex or a pending block was released.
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
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdatomic.h>

#include <psp2/kernel/sysmem.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr/thread.h>

#include "aot_memory.h"
#include "os_mem.h"
#include "../../../references/tools/hactool/lz4.h"
#include "native_mutex.h"

// Declared here rather than by including runtime headers: this translation unit is the platform memory bridge and
// deliberately does not pull the guest runtime's headers (rt.h/cpu.h) into itself.
extern uint32_t rt_current_dispatch_pc(void);  // runtime/dispatch.c: the guest call currently being dispatched
// The guest heap size this port handed out (kernel.c).  A store through a null pointer is very often an
// allocation that returned 0 there, so the fatal record states how much heap the game had been given.
uint32_t kernel_heap_size(void);
// The faulting thread's registers for the fatal record below, asked for by number rather than by layout:
// this TU stays free of the guest runtime headers (see the note above).  runtime/kernel.c.
bool kernel_current_cpu_regs(uint32_t regs[4]);
uint32_t kernel_current_thread_handle(void);

#define AOT_MUTEX_NAME "mhgu_aot_mem"
/* A live borrow record, so a stale or already-closed handle is detected instead of acting twice. */
#define AOT_BORROW_LIVE 0x4c1b0000u
#define AOT_BORROW_DEAD 0xdeadbeefu
/* Native creator pins are a separate table from guest borrows and are not tied to a thread. */
#define AOT_NATIVE_PIN_LIVE 0x4e500000u
#define AOT_MAX_LEASES 64u
#define AOT_MAX_NATIVE_PINS 256u

typedef struct aot_backing {
    uint64_t uid;    /* the SceUID the kernel returned (0 is a valid UID); `used` records ownership */
    void *base;      /* sceKernelGetMemBlockBase result; NULL while the base is unknown */
    uint32_t nbyte;  /* physical bytes actually requested (page-rounded) */
    uint32_t views;  /* live views sharing this block (its reference count) */
    _Atomic uint32_t pins;   /* live guest borrows holding it */
    uint32_t native_pins; /* live native creator pins holding it */
    uint8_t used;    /* slot in use */
    uint8_t lease_owned; /* a live lease owns the block; never free it here */
    uint8_t cdram;
    uint8_t packed; /* private lossless block, restore before use */
} aot_backing;

enum aot_view_kind { AOT_VIEW_PLAIN = 0, AOT_VIEW_MAP_ALIAS = 1, AOT_VIEW_REVOKED = 2, AOT_VIEW_SHARED = 3 };

typedef struct aot_view {
    uint32_t guest;  /* guest base of this view */
    uint32_t size;   /* logical bytes of this view */
    uint32_t type;   /* caller's region tag, stored unchanged */
    uint32_t perm;   /* guest permission bits */
    uint32_t offset; /* byte offset of `guest` inside the backing block */
    int32_t backing; /* index into g_backings */
    uint8_t used;
    uint8_t kind;    /* AOT_VIEW_*: explicit, so a source at guest 0 needs no sentinel */
    uint64_t lease_token; /* exact token for AOT_VIEW_SHARED; 0 otherwise */
    /* Identity of this slot's current life, assigned monotonically under the write lock at every birth
     * (never 0 for a live view: the counter starts at 1).  Every death is a memset of the whole struct,
     * which leaves seq 0. Only live identities can publish a cache entry. */
    uint32_t seq;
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

/* One live MapMemory pair.  `used` is the explicit kind: it, not src == 0, says whether a record
 * exists.  The record keeps the exact source span, its backing offset and the permission to restore. */
enum aot_map_kind { AOT_MAP_FREE = 0, AOT_MAP_LIVE = 1 };
#define AOT_MAX_MAPS 256u
/* One segment per source view the guest span crosses: demand backing maps every pool growth chunk as
 * its own view with its own Sce block, so a span that straddles a chunk boundary (a thread alias stack
 * on Switch may sit anywhere in the pool region) mirrors into several backings.  On the console the
 * pool is one region and any subrange is a valid source; the segments keep that guest-visible truth
 * while the bridge records which chunk each piece came from. */
/* One unaligned 512 KiB alias can touch 17 small chunks. */
#define AOT_MAP_MAX_SEGS 24u
typedef struct aot_map_seg {
    uint32_t src;      /* revoked source guest base of this segment */
    uint32_t dst;      /* alias guest base of this segment */
    uint32_t size;     /* segment span, the same for source and destination */
    uint32_t src_perm; /* source permission to restore */
    uint32_t offset;   /* source/destination byte offset inside the segment's backing */
    int32_t backing;   /* index into g_backings */
} aot_map_seg;
typedef struct aot_map_record {
    uint8_t used;      /* AOT_MAP_* */
    uint8_t nseg;      /* live segments, 1..AOT_MAP_MAX_SEGS */
    uint8_t padding[2];
    uint32_t dst;      /* alias destination guest address (the whole span) */
    uint32_t src;      /* revoked source guest address (0 is legal, the whole span) */
    uint32_t size;     /* whole span, the same for source and destination */
    aot_map_seg segs[AOT_MAP_MAX_SEGS];
    uint32_t revokes;  /* live revocations for this pair (1 while live, 0 once restored) */
} aot_map_record;

/* One native lease.  `used` and `gen` survive a drop so a recycled slot always gets a new generation. */
typedef struct aot_lease {
    uint64_t token;   /* 0 while free; slot+1 in the low 32 bits, generation in the high 32 */
    uint32_t gen;     /* preserved across slot reuse so a stale token cannot name a later lease */
    uint32_t size;
    uint32_t guest_max_perm;
    uint32_t refs;    /* live SHARED views of this lease (at most MHGU_AOT_MAX_SHARED_MAPS) */
    int32_t backing;
    uint8_t used;
} aot_lease;

/* One live native creator pin.  The value token is checked again on unpin; the pointer handed out with it
 * is valid only while magic stays LIVE. */
typedef struct aot_native_pin {
    uint32_t magic;   /* AOT_NATIVE_PIN_LIVE while held */
    uint32_t gen;     /* nonzero generation; UINT32_MAX retires the slot after its last use */
    uint32_t offset;
    uint32_t size;
    uint32_t access;
    uint64_t token;   /* the lease this pin belongs to */
    int32_t backing;
} aot_native_pin;

enum aot_state { AOT_DOWN = 0, AOT_PARTIAL = 1, AOT_READY = 2 };

static int g_state = AOT_DOWN;
/* 0 while no unlock has failed; otherwise the real native unlock error.  Atomic so every thread sees the
 * poison before it enters the lwmutex. */
static _Atomic int g_lock_poison;
static mhxx_native_mutex *g_mutex;
/* Ordinary views, aliases, leases and protection splits still use the
 * public tables. Reserve a fixed tail solely for small sparse faults.
 * The extra descriptors are part of the Vita executable's own BSS.
 * Walk the full arrays when resolving, retiring or accounting memory. */
enum {
    AOT_SMALL_SLOTS = 1024,
    AOT_VIEW_SLOTS = MHGU_AOT_MAX_VIEWS + AOT_SMALL_SLOTS,
    AOT_BACKING_SLOTS = MHGU_AOT_MAX_BACKINGS + AOT_SMALL_SLOTS
};
static aot_backing g_backings[AOT_BACKING_SLOTS];
/* Allow freshly restored movie buffers to survive one pressure sweep. */
static uint8_t g_recent[AOT_BACKING_SLOTS];
static aot_view g_views[AOT_VIEW_SLOTS];
/* Monotonic view identity counter (write-lock side): the first birth gets 1, so a live view's seq is
 * never 0 and a memset-dead slot can never validate against a cached window. */
static uint32_t g_view_seq;
static aot_borrow g_borrows[MHGU_AOT_MAX_BORROWS];
static aot_map_record g_maps[AOT_MAX_MAPS];
static aot_lease g_leases[AOT_MAX_LEASES];
static aot_native_pin g_native_pins[AOT_MAX_NATIVE_PINS];
/* Real thread storage: the pins belong to the thread that opened them. */
static _Thread_local aot_borrow *tls_borrows;
/* The raw native code behind the last fast-path failure, printed by mhgu_aot_fatal.  The fast paths return a
 * compact int instead of a Result, so the platform error travels here rather than in the return value. */
static _Thread_local int tls_platform_error;

/* Short pins for generated LD/ST and exclusive operations. TPIDRURO is
 * the native Vita thread's TLS base. We use only its identity, never the
 * guest TLS or the contents of a kernel TLS slot. Owners are stable and
 * never evicted. A missing identity or a full probe goes through the mutex.
 * Independent readers never update a shared backing reference count. */
/* A reader owns these page hints exclusively. Writers only advance
 * g_generation and wait for the external active pin. Never dereference
 * a saved address before publishing that pin and rechecking generation. */
typedef struct {
    uint32_t lo, size, perm, generation;
    uintptr_t address;
} aot_hint;

typedef struct {
    _Alignas(32) _Atomic uint32_t owner;
    _Atomic uint32_t active;
} aot_reader;
enum { AOT_READERS = 256 };
static aot_reader g_readers[AOT_READERS];
static aot_hint g_hints[AOT_READERS][64];
static _Atomic uint32_t g_generation = 1u;

static inline __attribute__((always_inline)) aot_reader *aot_reader_slot(void)
{
    uint32_t id;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(id));
    if (!id) return NULL;
    uint32_t first = ((id >> 4) * 2654435761u) >> 24;
    for (unsigned j = 0; j < 16u; ++j) {
        aot_reader *r = &g_readers[(first + j) & (AOT_READERS - 1u)];
        uint32_t owner = atomic_load_explicit(&r->owner, memory_order_relaxed);
        if (owner == id || (!owner && atomic_compare_exchange_strong_explicit(
                &r->owner, &owner, id, memory_order_relaxed, memory_order_relaxed)))
            return r;
    }
    return NULL;
}

/* Stable slot for per-thread dispatch data. No pin is acquired here. */
unsigned mhgu_aot_thread_slot(void)
{
    aot_reader *r = aot_reader_slot();
    return r ? (unsigned)(r - g_readers) : AOT_READERS;
}

/* Must hold the mapping mutex. No new generation can be published until
 * this writer unlocks. Either the reader sees the generation change or
 * the writer sees its pin (SC store/load on both sides). A pinned reader
 * uses just the published snapshot and never waits for this mutex.
 * Paired SC fences prohibit both sides missing each other's publication.
 * On counter exhaustion, permanently use the checked path. */
static void aot_retire_windows(void)
{
    uint32_t gen = atomic_load_explicit(&g_generation, memory_order_relaxed);
    if (!gen) return;
    atomic_store_explicit(&g_generation, gen + 1u, memory_order_release);
    atomic_thread_fence(memory_order_seq_cst);
    for (unsigned i = 0; i < AOT_READERS; ++i)
        while (atomic_load_explicit(&g_readers[i].active, memory_order_acquire))
            sceKernelDelayThread(10);
}

/* Called with the mapping lock held. Every slot birth, including a
 * protection or MapMemory split, needs its own nonzero cache identity. */
static void aot_init_view_locked(aot_view *view)
{
    memset(view, 0, sizeof(*view));
    if (++g_view_seq == 0u)
        ++g_view_seq;
    view->seq = g_view_seq;
    view->used = 1u;
}

static mhgu_aot_result aot_res(mhgu_aot_status status, int platform_error)
{
    mhgu_aot_result result;

    result.status = status;
    result.platform_error = platform_error;
    result.bytes_completed = 0u;
    result.detail = 0u;
    return result;
}

/* A failed lock is a sceKernel* failure; a failed release is reported as such and never hidden.  Once a
 * release fails, the mutex state is not trusted: both lock and unlock return the stored real native error
 * without touching the lwmutex again. */
static int aot_lock(void)
{
    mhxx_native_mutex_result r;
    int poison;

    poison = atomic_load_explicit(&g_lock_poison, memory_order_acquire);
    if (poison != 0) {
        tls_platform_error = poison;
        return poison;
    }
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
    int poison, rc;

    poison = atomic_load_explicit(&g_lock_poison, memory_order_acquire);
    if (poison != 0) {
        tls_platform_error = poison;
        return poison;
    }
    if (g_mutex == NULL) {
        return 0; /* never created: there is nothing to release */
    }
    r = mhxx_native_mutex_unlock(g_mutex);
    if (r.status != MHXX_NATIVE_MUTEX_OK) {
        rc = r.platform_error < 0 ? r.platform_error : -1;
        tls_platform_error = rc;
        atomic_store_explicit(&g_lock_poison, rc, memory_order_release);
        return rc;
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

/* A range owns virtual addresses, including its uncommitted holes.
 * Physical storage always comes from the device allocator. */
#define AOT_SPARSE_CHUNK (256u * 1024u)
#define AOT_SMALL_CHUNK (32u * 1024u)
/* Once pool compaction starts, favor small faults for allocator headers.
 * The transition is monotonic. Existing large views remain valid and a
 * bulk allocation never covers a neighbor created by a small fault. */
static int g_compacted;
#define AOT_RANGE_COUNT 33u
typedef struct { uint32_t base, size, graphics; } aot_range;
static aot_range g_ranges[AOT_RANGE_COUNT];

static aot_range *range_at(uint32_t at)
{
    for (unsigned i = 0; i < AOT_RANGE_COUNT; ++i)
        if (at - g_ranges[i].base < g_ranges[i].size) return &g_ranges[i];
    return NULL;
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

/* The scan below is the rule the rest of the bridge was written against: the first live view whose half-open
   [guest, guest + size) holds the address.  It is also a walk over every AOT_VIEW_SLOTS slot on a guest
   access, and the nn::os pools are about to make that table long, so the answer gets remembered.  An entry
   names the slot it came from and the base that slot had, and re-reads the slot before answering: it returns
   that slot only while the slot is live, still based where the entry says, and still long enough to hold the
   address.  Live views cannot overlap -- every publish point checks aot_overlaps first -- so when those
   three hold the scan would return this same slot: the cached answer is the scan's answer, not a second
   opinion on it.  Nothing here has to be told when the table changes, which is the point.  Twelve places
   publish or withdraw a view, and a forgotten invalidation is how this optimization usually goes wrong
   quietly; an entry that outlives its view simply fails its own re-read. */
#define AOT_VIEW_CACHE_SLOTS 512u

typedef struct {
    uint32_t slot;  /* the g_views index the answer came from */
    uint32_t guest; /* the base that slot had when the answer was taken */
} aot_view_cache_entry;

static aot_view_cache_entry g_view_cache[AOT_VIEW_CACHE_SLOTS];

static aot_view *view_at(uint32_t guest)
{
    aot_view_cache_entry *e = &g_view_cache[((guest >> 15) ^ (guest >> 24)) & (AOT_VIEW_CACHE_SLOTS - 1u)];
    uint32_t i;

    if (e->guest != 0u) {
        aot_view *v = &g_views[e->slot];

        if (v->used != 0u && v->guest == e->guest && (uint64_t)guest >= (uint64_t)v->guest &&
            (uint64_t)guest < (uint64_t)v->guest + (uint64_t)v->size) {
            return v;
        }
    }

    for (i = 0u; i < AOT_VIEW_SLOTS; i++) {
        aot_view *v = &g_views[i];

        if (v->used != 0u && (uint64_t)guest >= (uint64_t)v->guest &&
            (uint64_t)guest < (uint64_t)v->guest + (uint64_t)v->size) {
            e->slot = i;
            e->guest = v->guest;
            return v;
        }
    }
    e->guest = 0u; /* drop the entry: a base of zero means "empty" here, so a view mapped at guest zero */
    return NULL; /* would never be cached, which costs a walk and can never be wrong */
}

static aot_backing *backing_of(const aot_view *view)
{
    return &g_backings[view->backing];
}

/* The native address of a guest address inside its own view: base + view offset + view-local offset. */
static void *native_at(const aot_view *view, uint32_t guest)
{
    aot_backing *b = backing_of(view);

    if (b->packed || b->base == NULL) {
        return NULL; /* allocated block whose base the kernel never gave us: never a fake pointer */
    }
    return (void *)((char *)b->base + (uintptr_t)view->offset + (uintptr_t)(guest - view->guest));
}

/* A real alias shares native bytes with another live view of the same backing.  Split siblings made by
 * protect_range/MapMemory have adjacent, disjoint native intervals, so views > 1 alone is not an alias;
 * compare uint64 native endpoints and exclude the view itself. */
static int view_shares_native_bytes(const aot_view *view)
{
    const aot_backing *b = backing_of(view);
    uint64_t start = (uint64_t)view->offset;
    uint64_t end = start + (uint64_t)view->size;
    uint32_t i;

    if (b->views <= 1u) {
        return 0;
    }
    for (i = 0u; i < AOT_VIEW_SLOTS; i++) {
        const aot_view *other = &g_views[i];
        uint64_t ostart, oend;

        if (other == view || other->used == 0u || other->backing != view->backing) {
            continue;
        }
        ostart = (uint64_t)other->offset;
        oend = ostart + (uint64_t)other->size;
        if (ostart < end && start < oend) {
            return 1;
        }
    }
    return 0;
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

/* Best-effort active retry of a backing whose real Free failed earlier.  Call with the bridge lock held,
 * before choosing a free backing slot.  Only a backing with no lease anchor, view, guest borrow or
 * native pin is eligible; a failed retry keeps used/uid/nbyte exactly (budget and shutdown still count
 * it) and never overwrites the caller's current error.  uid 0 is a valid SceUID. */
static int aot_close_literals(aot_backing *b);
static void aot_retry_pending_backings(void)
{
    uint32_t i;

    for (i = 0u; i < AOT_BACKING_SLOTS; i++) {
        aot_backing *b = &g_backings[i];
        int uid, rc;

        if (b->used == 0u || b->lease_owned != 0u || b->views != 0u || b->pins != 0u ||
            b->native_pins != 0u) {
            continue;
        }
        if (aot_close_literals(b) < 0) continue;
        uid = (int)(int64_t)b->uid;
        rc = sceKernelFreeMemBlock(uid);
        if (rc < 0) {
            continue; /* keep the real pending record: uid/used/nbyte stay for budget and shutdown */
        }
        memset(b, 0, sizeof(*b));
    }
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

static int aot_overlaps_views(uint32_t guest, uint32_t size)
{
    uint32_t i;

    for (i = 0u; i < AOT_VIEW_SLOTS; i++) {
        const aot_view *v = &g_views[i];

        if (v->used != 0u && (uint64_t)guest < (uint64_t)v->guest + (uint64_t)v->size &&
            (uint64_t)v->guest < (uint64_t)guest + (uint64_t)size) {
            return 1;
        }
    }
    return 0;
}

static int aot_overlaps(uint32_t guest, uint32_t size)
{
    for (unsigned i = 0; i < AOT_RANGE_COUNT; ++i) {
        const aot_range *r = &g_ranges[i];
        if (r->size && r->base < (uint64_t)guest + size &&
            guest < (uint64_t)r->base + r->size) return 1;
    }
    return aot_overlaps_views(guest, size);
}

static uint32_t aot_count_views(void)
{
    uint32_t i, n = 0u;

    for (i = 0u; i < AOT_VIEW_SLOTS; i++) {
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

/* Call with the bridge lock held. */
static uint32_t aot_count_leases(void)
{
    uint32_t i, n = 0u;

    for (i = 0u; i < AOT_MAX_LEASES; i++) {
        n += (g_leases[i].used != 0u) ? 1u : 0u;
    }
    return n;
}

/* Call with the bridge lock held. */
static uint32_t aot_count_native_pins(void)
{
    uint32_t i, n = 0u;

    for (i = 0u; i < AOT_MAX_NATIVE_PINS; i++) {
        n += (g_native_pins[i].magic == AOT_NATIVE_PIN_LIVE) ? 1u : 0u;
    }
    return n;
}

static uint32_t aot_count_free_views(void)
{
    uint32_t i, n = 0u;

    for (i = 0u; i < MHGU_AOT_MAX_VIEWS; i++) {
        n += (g_views[i].used == 0u) ? 1u : 0u;
    }
    return n;
}

static int aot_map_free_slot(void)
{
    uint32_t i;

    for (i = 0u; i < AOT_MAX_MAPS; i++) {
        if (g_maps[i].used == AOT_MAP_FREE) {
            return (int)i;
        }
    }
    return -1;
}

static aot_map_record *aot_map_find(uint32_t dst, uint32_t src, uint32_t size)
{
    uint32_t i;

    for (i = 0u; i < AOT_MAX_MAPS; i++) {
        if (g_maps[i].used == AOT_MAP_LIVE && g_maps[i].dst == dst && g_maps[i].src == src &&
            g_maps[i].size == size) {
            return &g_maps[i];
        }
    }
    return NULL;
}

/* Call with the bridge lock held.  A slot whose generation reached UINT32_MAX is permanently retired:
 * reusing it would wrap to generation 1 and could make an old token name a future lease. */
static int lease_free_slot(void)
{
    uint32_t i;

    for (i = 0u; i < AOT_MAX_LEASES; i++) {
        if (g_leases[i].used == 0u && g_leases[i].gen != UINT32_MAX) {
            return (int)i;
        }
    }
    return -1;
}

/* Call with the bridge lock held.  The generation in the token is the ABA guard. */
static aot_lease *lease_lookup(mhgu_aot_lease token)
{
    uint32_t slot;
    aot_lease *lease;

    if (token == 0u) {
        return NULL;
    }
    slot = (uint32_t)(token & 0xffffffffu);
    if (slot == 0u || slot > AOT_MAX_LEASES) {
        return NULL;
    }
    lease = &g_leases[slot - 1u];
    if (lease->used == 0u || lease->token != token) {
        return NULL;
    }
    return lease;
}

/* A native pin token is slot+1 in the low 32 bits and a nonzero generation in the high 32, mirroring
 * the lease token.  The value is copied by the caller; a stale copy names an old generation and is
 * refused instead of unpinning a later window that reused the same slot. */
static mhgu_aot_pin native_pin_token(int slot, uint32_t gen)
{
    return ((uint64_t)gen << 32) | (uint32_t)(slot + 1);
}

/* Call with the bridge lock held.  UINT32_MAX is the permanent-retire generation: a slot that reaches
 * it is never handed out again, so no token can name a later pin. */
static aot_native_pin *native_pin_free_slot(void)
{
    uint32_t i;

    for (i = 0u; i < AOT_MAX_NATIVE_PINS; i++) {
        if (g_native_pins[i].magic == 0u && g_native_pins[i].gen != UINT32_MAX) {
            return &g_native_pins[i];
        }
    }
    return NULL;
}

/* Call with the bridge lock held. */
static aot_native_pin *native_pin_lookup(mhgu_aot_pin token)
{
    uint32_t slot, gen;
    aot_native_pin *pin;

    if (token == 0u) {
        return NULL;
    }
    slot = (uint32_t)(token & 0xffffffffu);
    gen = (uint32_t)(token >> 32);
    if (slot == 0u || slot > AOT_MAX_NATIVE_PINS || gen == 0u) {
        return NULL;
    }
    pin = &g_native_pins[slot - 1u];
    if (pin->magic != AOT_NATIVE_PIN_LIVE || pin->gen != gen ||
        native_pin_token((int)(slot - 1u), pin->gen) != token) {
        return NULL;
    }
    return pin;
}

/* ---- lifecycle ---------------------------------------------------------------------------------- */

/* Call only from init while g_state is DOWN: true when no mutex, block, view, borrow, lease, native pin
 * or MapMemory record is still live.  Retired generation slots are metadata, not resources. */
static int aot_no_live_resources(void)
{
    uint32_t i;

    if (g_mutex != NULL) {
        return 0;
    }
    for (i = 0u; i < AOT_BACKING_SLOTS; i++) {
        if (g_backings[i].used != 0u) {
            return 0;
        }
    }
    for (i = 0u; i < AOT_VIEW_SLOTS; i++) {
        if (g_views[i].used != 0u) {
            return 0;
        }
    }
    for (i = 0u; i < MHGU_AOT_MAX_BORROWS; i++) {
        if (g_borrows[i].magic != 0u) {
            return 0;
        }
    }
    for (i = 0u; i < AOT_MAX_LEASES; i++) {
        if (g_leases[i].used != 0u) {
            return 0;
        }
    }
    for (i = 0u; i < AOT_MAX_NATIVE_PINS; i++) {
        if (g_native_pins[i].magic != 0u) {
            return 0;
        }
    }
    for (i = 0u; i < AOT_MAX_MAPS; i++) {
        if (g_maps[i].used != AOT_MAP_FREE) {
            return 0;
        }
    }
    return 1;
}

mhgu_aot_result mhgu_aot_init(void)
{
    mhxx_native_mutex_result mr;
    SceKernelFreeMemorySizeInfo info;
    int poison, rc;

    if (g_state != AOT_DOWN) {
        return aot_res(MHGU_AOT_ERR_ALREADY, 0); /* a live or partially live bridge is kept as it is */
    }
    poison = atomic_load_explicit(&g_lock_poison, memory_order_acquire);
    if (poison != 0) {
        if (!aot_no_live_resources()) {
            /* The old mutex/blocks are not proven released: never clear the poison or pretend. */
            return aot_res(MHGU_AOT_ERR_STORAGE, poison);
        }
        /* A genuinely fresh bridge (no mutex, no block, no view/pin/lease) is the only place that may
         * clear the poison; it cannot hide a live old mutex or a pending block. */
        atomic_store_explicit(&g_lock_poison, 0, memory_order_release);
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
    uint32_t views, borrows, leases, native_pins, i;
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
    for (unsigned i = 0; i < AOT_RANGE_COUNT; ++i)
        if (g_ranges[i].size) ++views;
    borrows = aot_count_borrows();
    leases = aot_count_leases();
    native_pins = aot_count_native_pins();
    if (views != 0u || borrows != 0u || leases != 0u || native_pins != 0u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = views + borrows + leases + native_pins; /* bytes_completed stays 0: nothing released */
        return aot_finish(result);
    }
    result = aot_res(MHGU_AOT_OK, 0);
    for (i = 0u; i < AOT_BACKING_SLOTS; i++) {
        aot_backing *b = &g_backings[i];
        int uid;

        if (b->used == 0u) {
            continue; /* uid 0 is a valid SceUID: only `used` says this slot owns a block */
        }
        if (b->lease_owned != 0u || b->pins != 0u || b->native_pins != 0u) {
            result.status = MHGU_AOT_ERR_BUSY; /* defensive: the counts above already block this path */
            result.detail += 1u;
            continue;
        }
        uid = (int)(int64_t)b->uid;
        rc = aot_close_literals(b);
        if (rc >= 0) rc = sceKernelFreeMemBlock(uid);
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
    for (i = 0u; i < AOT_BACKING_SLOTS; i++) {
        if (g_backings[i].used != 0u) {
            out->live_backings++;
            out->backing_bytes += (uint64_t)g_backings[i].nbyte; /* uid 0 still owns real bytes */
        }
    }
    out->live_views = aot_count_views();
    out->live_leases = aot_count_leases();
    out->native_pins = aot_count_native_pins();
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

/* ---- mapping ------------------------------------------------------------------------------------ */

/* Allocate one real device block and record its ownership before anything else can fail.  Caller holds
 * the bridge lock; on success `backing` owns the block and its real base, on failure used/uid (and any
 * base already obtained) stay recorded so shutdown can still free it. */
static mhgu_aot_result aot_backing_alloc(int bslot, uint32_t nbyte, aot_backing *backing, int graphics)
{
    char name[24];
    SceKernelAllocMemBlockOpt opt;
    void *base = NULL;
    SceUID uid;
    int rc;

    (void)snprintf(name, sizeof(name), "mhgu_aot_b%03d", bslot);
    memset(&opt, 0, sizeof(opt));
    opt.size = (SceSize)sizeof(opt);
    opt.attr = SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT;
    /* Only cached, unpinned CPU-side copies use CDRAM here. Keep space
     * for native graphics allocations. The two bounded literal caches
     * may use spare PHYCONT, leaving at least 16 MiB for AVC. */
    SceKernelMemBlockType type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    if (graphics == 2) {
        SceKernelFreeMemorySizeInfo info = { .size = sizeof info };
        if (!(nbyte & 0xfffffu) && sceKernelGetFreeMemorySize(&info) == 0 &&
            info.size_phycont >= (int)(16u * 1024u * 1024u + nbyte))
            type = SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_RW;
    } else if (graphics && (nbyte == AOT_SPARSE_CHUNK || nbyte == 2u * AOT_SPARSE_CHUNK)) {
        SceKernelFreeMemorySizeInfo info = { .size = sizeof info };
        if (sceKernelGetFreeMemorySize(&info) == 0 &&
            info.size_cdram >= (int)((g_compacted ? 16u : 44u) * 1024u * 1024u + nbyte))
            type = SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_L1WBWA_RW;
    }
    /* Section allocations carry their own 1 MiB alignment and reject
     * explicit page-sized (or larger) alignment requests. */
    opt.alignment = type == SCE_KERNEL_MEMBLOCK_TYPE_USER_RW ? MHGU_AOT_PAGE_SIZE : AOT_SPARSE_CHUNK;
    uid = sceKernelAllocMemBlock(name, type, (SceSize)nbyte,
        type == SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_RW ? NULL : &opt);
    if (uid < 0 && type != SCE_KERNEL_MEMBLOCK_TYPE_USER_RW) {
        /* An optional partition may be fragmented. Fall back to real
         * ordinary RAM with its own alignment and allocation result. */
        type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
        opt.alignment = MHGU_AOT_PAGE_SIZE;
        uid = sceKernelAllocMemBlock(name, type, (SceSize)nbyte, &opt);
    }
    if (uid < 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, (int)uid);
    }
    memset(backing, 0, sizeof(*backing));
    g_recent[bslot] = 0;
    backing->used = 1u;
    backing->uid = (uint64_t)(int64_t)uid;
    backing->nbyte = nbyte;
    backing->cdram = type == SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_L1WBWA_RW;
    rc = sceKernelGetMemBlockBase(uid, &base);
    if (rc < 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc); /* the raw kernel code, never invented */
    }
    if (base == NULL) {
        /* Success with no native base: the backing is unusable, but the allocated block is already
         * owned (used + uid are kept) and shutdown frees it.  This is not a kernel return of -1. */
        return aot_res(MHGU_AOT_ERR_STORAGE, 0);
    }
    /* The real owned block is cleared once, before any view is published.  A SHARED lease map never
     * clears it again. */
    memset(base, 0, (size_t)nbyte);
    backing->base = base;
    return aot_res(MHGU_AOT_OK, 0);
}

static void aot_headroom_locked(void);

/* The public path also excludes reserved holes. Internal commits are
 * limited to the owning range and must not overlap an existing view. */
static mhgu_aot_result map_locked(uint32_t guest, uint32_t size, uint32_t type, uint32_t perm)
{
    aot_backing *backing;
    aot_view *view;
    mhgu_aot_result result;
    uint64_t physical;
    uint32_t nbyte;
    int bslot, vslot;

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

    if (aot_overlaps_views(guest, size) != 0) {
        return aot_res(MHGU_AOT_ERR_OVERLAP, 0);
    }
    aot_retry_pending_backings();
    const aot_range *range = range_at(guest);
    if (range) aot_headroom_locked();
    bslot = vslot = -1;
    if (range && size == AOT_SMALL_CHUNK) {
        for (unsigned i = 0; i < AOT_SMALL_SLOTS; ++i) {
            if (bslot < 0 && !g_backings[MHGU_AOT_MAX_BACKINGS + i].used)
                bslot = (int)(MHGU_AOT_MAX_BACKINGS + i);
            if (vslot < 0 && !g_views[MHGU_AOT_MAX_VIEWS + i].used)
                vslot = (int)(MHGU_AOT_MAX_VIEWS + i);
            if (bslot >= 0 && vslot >= 0) break;
        }
    }
    if (bslot < 0) bslot = backing_free_slot();
    if (vslot < 0) vslot = view_free_slot();
    if (bslot < 0 || vslot < 0) {
        return aot_res(MHGU_AOT_ERR_FULL, 0); /* a full table is not a kernel failure */
    }
    result = aot_backing_alloc(bslot, nbyte, &g_backings[bslot], range && range->graphics);
    if (result.status != MHGU_AOT_OK) {
        return result;
    }
    backing = &g_backings[bslot];
    view = &g_views[vslot];
    backing->views = 1u;
    aot_init_view_locked(view);
    view->guest = guest;
    view->size = size;
    view->type = type;
    view->perm = perm;
    view->offset = 0u;
    view->backing = (int32_t)bslot;
    return aot_res(MHGU_AOT_OK, 0);
}

mhgu_aot_result mhgu_aot_map(uint32_t guest, uint32_t size, uint32_t type, uint32_t perm)
{
    int rc;

    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0); /* the mutex may not exist yet: keep the lock-free answer */
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    if (aot_overlaps(guest, size))
        return aot_finish(aot_res(MHGU_AOT_ERR_OVERLAP, 0));
    return aot_finish(map_locked(guest, size, type, perm));
}

void mhgu_aot_graphics_range(uint32_t base, uint32_t size)
{
    if (g_state != AOT_READY || aot_lock() != 0) return;
    aot_range *r = range_at(base);
    if (r && r->base == base && r->size == size) r->graphics = 1u;
    (void)aot_unlock();
}

/* Cold pool blocks stay in RAM. A packed representation is private to
 * the bridge: one size header and one independent lossless LZ4 block.
 * No shared dictionary, disk backing, or pin into compressed storage.
 * Pack only when the copy saves at least a quarter of the allocation. */
typedef struct {
    uint32_t bytes, encoded, graphics;
    unsigned char data[];
} aot_packed;
static LZ4_stream_t g_pack_state;
static unsigned char g_pack_buf[2u * AOT_SPARSE_CHUNK * 3u / 4u];
static unsigned g_clock_hand;


static uint32_t aot_span_bytes(const aot_backing *b)
{
    if (!b->packed) return b->nbyte;
    uint32_t span;
    memcpy(&span, b->base, sizeof span);
    return span;
}

/* Never release the old block until the replacement is complete. */
static mhgu_aot_result aot_replace_locked(aot_backing *b, aot_backing *replacement)
{
    int rc = sceKernelFreeMemBlock((SceUID)b->uid);
    if (rc < 0) return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    replacement->views = b->views;
    *b = *replacement;
    memset(replacement, 0, sizeof *replacement);
    return aot_res(MHGU_AOT_OK, 0);
}

#define AOT_MIB (1024u * 1024u)
static void aot_cache_view_locked(uint32_t guest, const aot_view *v);
/* AOT calls are native. Only original data loads (e.g. ARM literal
 * pools) need a copy of an RX segment. Keep the single guest view and
 * its original permissions. Cache read-only pages from the offline NSO
 * only if it matches the relocated bytes, including zero padding.
 * The open handle is owned by the backing, including any aliases. */
enum { AOT_LITERAL = 2, AOT_LITERAL_PAGES = 8192 };
typedef struct {
    uint32_t bytes, payload, file_offset, capacity, count;
    SceUID fd;
    uint16_t slots[AOT_LITERAL_PAGES];
} aot_literals;
#define LITERAL_START ((sizeof(aot_literals) + MHGU_AOT_PAGE_SIZE - 1u) & ~(MHGU_AOT_PAGE_SIZE - 1u))

static int aot_close_literals(aot_backing *b)
{
    if (b->packed != AOT_LITERAL) return 0;
    aot_literals *p = b->base;
    if (p->fd < 0) return 0;
    int rc = sceIoClose(p->fd);
    if (rc >= 0) p->fd = -1;
    return rc;
}

static mhgu_aot_result aot_read_literals(const aot_literals *p, uint32_t off, uint32_t bytes, void *dst)
{
    if (off > p->bytes || bytes > p->bytes - off) return aot_res(MHGU_AOT_ERR_RANGE, 0);
    uint32_t n = off < p->payload ? p->payload - off : 0;
    if (n > bytes) n = bytes;
    if (n) {
        int got = sceIoPread(p->fd, dst, n, (SceOff)p->file_offset + off);
        if (got < 0) return aot_res(MHGU_AOT_ERR_KERNEL, got);
        if ((uint32_t)got != n) return aot_res(MHGU_AOT_ERR_STORAGE, 0);
    }
    if (n < bytes) memset((uint8_t *)dst + n, 0, bytes - n);
    return aot_res(MHGU_AOT_OK, 0);
}

uint32_t mhgu_aot_cache_literals(uint32_t base, uint32_t size, const char *path,
                                 uint32_t file_offset, uint32_t payload)
{
    if (g_state != AOT_READY || !payload || payload > size || !path ||
        size < 2u * AOT_MIB || size > AOT_LITERAL_PAGES * MHGU_AOT_PAGE_SIZE ||
        size % MHGU_AOT_PAGE_SIZE || aot_lock() != 0) return 0;
    uint32_t saved = 0;
    aot_view *v = view_at(base);
    if (!v || v->guest != base || v->size != size || v->offset ||
        v->kind != AOT_VIEW_PLAIN || v->perm != (MHGU_AOT_PERM_R | MHGU_AOT_PERM_X)) goto done;
    aot_backing *b = backing_of(v);
    if (b->views != 1u || b->pins || b->native_pins || b->packed || b->lease_owned ||
        b->nbyte != size || !b->base) goto done;
    uint32_t cache = (size >= 8u * AOT_MIB ? 4u * AOT_MIB : AOT_MIB) - LITERAL_START;
    int slot = backing_free_slot();
    if (slot < 0) goto done;
    aot_backing *out = &g_backings[slot];
    if (aot_backing_alloc(slot, LITERAL_START + cache, out, 2).status != MHGU_AOT_OK) goto done;
    aot_literals *p = out->base;
    p->fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (p->fd < 0) goto done;
    out->packed = AOT_LITERAL;
    p->bytes = size;
    p->payload = payload;
    p->file_offset = file_offset;
    p->capacity = cache / MHGU_AOT_PAGE_SIZE;
    uint8_t *buf = (uint8_t *)p + LITERAL_START;
    for (uint32_t off = 0; off < size; off += cache) {
        uint32_t n = size - off < cache ? size - off : cache;
        if (aot_read_literals(p, off, n, buf).status != MHGU_AOT_OK ||
            memcmp(buf, (uint8_t *)b->base + off, n)) goto done;
    }
    aot_retire_windows();
    if (aot_replace_locked(b, out).status == MHGU_AOT_OK) saved = size - b->nbyte;
done:
    aot_retry_pending_backings();
    (void)aot_unlock();
    return saved;
}

static mhgu_aot_result aot_literal_page(aot_view *v, uint32_t at, void *dst, uint32_t *n)
{
    aot_literals *p = backing_of(v)->base;
    uint32_t off = v->offset + (at - v->guest);
    uint32_t page = off / MHGU_AOT_PAGE_SIZE;
    uint32_t within = off % MHGU_AOT_PAGE_SIZE;
    if (page >= AOT_LITERAL_PAGES || off >= p->bytes) return aot_res(MHGU_AOT_ERR_RANGE, 0);
    uint32_t slot = p->slots[page];
    if (!slot) {
        if (p->count == p->capacity) {
            aot_retire_windows();
            memset(p->slots, 0, sizeof p->slots);
            p->count = 0;
        }
        slot = p->count + 1;
        mhgu_aot_result r = aot_read_literals(p, off - within, MHGU_AOT_PAGE_SIZE,
            (uint8_t *)p + LITERAL_START + (slot - 1u) * MHGU_AOT_PAGE_SIZE);
        if (r.status != MHGU_AOT_OK) return r;
        p->slots[page] = (uint16_t)slot;
        p->count = slot;
    }
    uint32_t pos = LITERAL_START + (slot - 1u) * MHGU_AOT_PAGE_SIZE;
    if (*n > MHGU_AOT_PAGE_SIZE - within) *n = MHGU_AOT_PAGE_SIZE - within;
    memcpy(dst, (uint8_t *)p + pos + within, *n);
    if (v->kind == AOT_VIEW_PLAIN && v->perm == (MHGU_AOT_PERM_R | MHGU_AOT_PERM_X) &&
        v->offset % MHGU_AOT_PAGE_SIZE == 0 && v->size % MHGU_AOT_PAGE_SIZE == 0) {
        aot_view window = *v;
        window.guest = at - within;
        window.size = MHGU_AOT_PAGE_SIZE;
        window.offset = pos;
        aot_cache_view_locked(at, &window);
    }
    return aot_res(MHGU_AOT_OK, 0);
}

static uint32_t aot_pack_locked(bool graphics, uint32_t target, uint32_t budget, bool sparse)
{
    uint32_t saved = 0;
    bool drained = false;
    for (unsigned step = 0; step < AOT_VIEW_SLOTS && saved < target; ++step) {
        unsigned i = graphics ? step : (g_clock_hand++ % AOT_VIEW_SLOTS);
        aot_view *v = &g_views[i];
        if (!v->used || v->kind != AOT_VIEW_PLAIN || v->type != 5u ||
            v->perm != (MHGU_AOT_PERM_R | MHGU_AOT_PERM_W) || v->offset ||
            (v->size != AOT_SPARSE_CHUNK && v->size != 2u * AOT_SPARSE_CHUNK &&
             v->size != AOT_SMALL_CHUNK)) continue;
        aot_backing *b = backing_of(v);
        if (b->views != 1u || b->pins || b->native_pins || b->lease_owned ||
            b->packed || !b->base || b->nbyte != v->size || !!b->cdram != graphics) continue;
        const aot_range *r = range_at(v->guest);
        if (!r || v->guest == r->base || v->size > r->size - (v->guest - r->base)) continue;
        if (g_recent[v->backing] && !graphics) {
            g_recent[v->backing] = 0;
            continue;
        }
        /* Drain all published fast readers before examining the first
         * candidate. While locked no new windows can be published. */
        if (!drained) { aot_retire_windows(); drained = true; }
        int n = LZ4_compress_fast_extState(&g_pack_state, b->base, (char *)g_pack_buf,
                                          v->size, (sparse ? v->size / 8u : v->size * 3u / 4u) - sizeof(aot_packed), 1);
        if (n <= 0) continue;
        uint32_t bytes = ((uint32_t)n + sizeof(aot_packed) + MHGU_AOT_PAGE_SIZE - 1u)
                         & ~(MHGU_AOT_PAGE_SIZE - 1u);
        if (bytes > budget) break;
        int slot = backing_free_slot();
        if (slot < 0) break;
        aot_backing *out = &g_backings[slot];
        if (aot_backing_alloc(slot, bytes, out, 0).status != MHGU_AOT_OK) break;
        aot_packed *p = out->base;
        p->bytes = v->size;
        p->encoded = (uint32_t)n;
        p->graphics = r->graphics;
        memcpy(p->data, g_pack_buf, n);
        out->packed = 1;
        if (aot_replace_locked(b, out).status != MHGU_AOT_OK) break;
        if (graphics) budget -= bytes;
        saved += v->size - bytes;
    }
    return saved;
}

/* Transfer intact full-size blocks to spare cached CDRAM. This is an
 * ownership transfer, not a second persistent copy. No native pointer
 * may be live, including a generated load in another thread. */
static uint32_t aot_balance_locked(uint32_t want)
{
    uint32_t moved = 0;
    SceKernelFreeMemorySizeInfo info = { .size = sizeof info };
    if (sceKernelGetFreeMemorySize(&info) < 0 || info.size_cdram <= 16 * (int)AOT_MIB)
        return 0;
    uint32_t room = info.size_cdram - 16u * AOT_MIB;
    for (unsigned i = 0; i < AOT_VIEW_SLOTS && moved < want && room >= AOT_SPARSE_CHUNK; ++i) {
        aot_view *v = &g_views[i];
        if (!v->used || v->kind != AOT_VIEW_PLAIN || v->type != 5u || v->offset ||
            v->perm != (MHGU_AOT_PERM_R | MHGU_AOT_PERM_W) || v->size > room ||
            (v->size != AOT_SPARSE_CHUNK && v->size != 2u * AOT_SPARSE_CHUNK)) continue;
        const aot_range *r = range_at(v->guest);
        aot_backing *b = backing_of(v);
        if (!r || b->views != 1u || b->pins || b->native_pins || b->lease_owned || b->packed ||
            b->cdram || !b->base || b->nbyte != v->size) continue;
        int slot = backing_free_slot();
        if (slot < 0) break;
        aot_backing *out = &g_backings[slot];
        if (aot_backing_alloc(slot, v->size, out, 1).status != MHGU_AOT_OK || !out->cdram) break;
        if (!moved) aot_retire_windows();
        memcpy(out->base, b->base, v->size);
        if (aot_replace_locked(b, out).status != MHGU_AOT_OK) break;
        room -= v->size;
        moved += v->size;
    }
    aot_retry_pending_backings();
    return moved;
}

/* A free-memory snapshot is a trigger, never a grant. Reclaim in batches
 * before the last physical page, leaving room for a full restore and
 * for allocations made outside this bridge. Skip the temporary packed
 * destination allocator itself to avoid recursion. */
static void aot_headroom_locked(void)
{
    SceKernelFreeMemorySizeInfo info = { .size = sizeof info };
    if (sceKernelGetFreeMemorySize(&info) < 0 || info.size_user >= 3 * (int)AOT_MIB) return;
    if (g_compacted && aot_balance_locked(6u * AOT_MIB) >= 2u * AOT_MIB) return;
    uint32_t freed = aot_pack_locked(false, 4u * AOT_MIB, UINT32_MAX, false);
    if (!freed && info.size_user < (int)AOT_MIB)
        aot_pack_locked(false, 2u * AOT_MIB, UINT32_MAX, false);
}

static mhgu_aot_result aot_restore_locked(aot_backing *b)
{
    if (!b->packed) return aot_res(MHGU_AOT_OK, 0);
    if (b->packed == AOT_LITERAL) {
        /* A writable alias or an explicit contiguous pointer requires
         * the full original backing. Never expose a cache pointer. */
        const aot_literals *l = b->base;
        SceUID fd = l->fd;
        int slot = backing_free_slot();
        if (slot < 0) return aot_res(MHGU_AOT_ERR_FULL, 0);
        aot_backing *out = &g_backings[slot];
        mhgu_aot_result r = aot_backing_alloc(slot, l->bytes, out, 0);
        if (r.status != MHGU_AOT_OK) return r;
        r = aot_read_literals(l, 0, l->bytes, out->base);
        if (r.status == MHGU_AOT_OK) {
            aot_retire_windows();
            r = aot_replace_locked(b, out);
            if (r.status == MHGU_AOT_OK) {
                int rc = sceIoClose(fd);
                if (rc < 0) r = aot_res(MHGU_AOT_ERR_KERNEL, rc);
            }
        }
        aot_retry_pending_backings();
        return r;
    }
    const aot_packed *p = b->base;
    if (!p || b->nbyte < sizeof *p || !p->encoded || p->encoded > b->nbyte - sizeof *p ||
        (p->bytes != AOT_SMALL_CHUNK && p->bytes != AOT_SPARSE_CHUNK &&
         p->bytes != 2u * AOT_SPARSE_CHUNK))
        return aot_res(MHGU_AOT_ERR_STORAGE, 0);
    aot_headroom_locked();
    int slot = backing_free_slot();
    if (slot < 0) return aot_res(MHGU_AOT_ERR_FULL, 0);
    aot_backing *out = &g_backings[slot];
    mhgu_aot_result r = aot_backing_alloc(slot, p->bytes, out, p->graphics);
    if (r.status != MHGU_AOT_OK) return r;
    if (LZ4_decompress_safe((const char *)p->data, out->base, p->encoded, p->bytes) != (int)p->bytes) {
        aot_retry_pending_backings();
        return aot_res(MHGU_AOT_ERR_STORAGE, 0);
    }
    r = aot_replace_locked(b, out);
    if (r.status == MHGU_AOT_OK) g_recent[b - g_backings] = 1;
    return r;
}

/* After the original SPK loader releases scratch, reclaim cached
 * graphics-pool copies. Native GXM resources are outside these views.
 * Never consume the last 16 MiB of ordinary memory for this transfer. */
uint32_t mhgu_aot_trim_graphics(void)
{
    if (g_state != AOT_READY || aot_lock() != 0) return 0;
    SceKernelFreeMemorySizeInfo info = { .size = sizeof info };
    uint32_t saved = 0;
    if (sceKernelGetFreeMemorySize(&info) == 0 && info.size_user > 16 * (int)AOT_MIB)
        saved = aot_pack_locked(true, UINT32_MAX, info.size_user - 16u * AOT_MIB, false);
    aot_retry_pending_backings();
    (void)aot_unlock();
    return saved;
}

__attribute__((weak, format(printf, 1, 2))) void rt_log_emit(const char *fmt, ...);

uint32_t mhgu_aot_compact_pools(void)
{
    if (g_state != AOT_READY || aot_lock() != 0) return 0;
    g_compacted = 1;
    SceKernelFreeMemorySizeInfo info = { .size = sizeof info };
    uint32_t released = 0;
    if (sceKernelGetFreeMemorySize(&info) == 0 && info.size_user > 2 * (int)AOT_MIB)
        released += aot_pack_locked(true, UINT32_MAX, info.size_user - 2u * AOT_MIB, true);
    if (sceKernelGetFreeMemorySize(&info) == 0 && info.size_user < 24 * (int)AOT_MIB)
        aot_balance_locked(24u * AOT_MIB - (uint32_t)(info.size_user > 0 ? info.size_user : 0));
    if (sceKernelGetFreeMemorySize(&info) == 0 && info.size_user < 14 * (int)AOT_MIB)
        released += aot_pack_locked(false, 8u * AOT_MIB, UINT32_MAX, false);
    aot_retry_pending_backings();
    (void)aot_unlock();
    if (rt_log_emit && sceKernelGetFreeMemorySize(&info) == 0)
        rt_log_emit("[memory] before AVC: free user %d CDRAM %d PHYCONT %d\n",
                    info.size_user, info.size_cdram, info.size_phycont);
    return released;
}

/* The caller still exclusively owns the completed scratch allocation.
 * Never touch allocator metadata, neighboring bytes, aliases or pinned
 * storage. A subsequent use of a discarded page commits fresh RAM. */
uint32_t mhgu_aot_discard_scratch(uint32_t base, uint32_t bytes)
{
    if (g_state != AOT_READY || bytes < AOT_SMALL_CHUNK ||
        bytes > UINT32_MAX - base || aot_lock() != 0) return 0;
    uint32_t dropped = 0;
    const aot_range *r = range_at(base);
    if (r && bytes <= r->size - (base - r->base)) {
        for (unsigned i = 0; i < AOT_VIEW_SLOTS; ++i) {
            aot_view *v = &g_views[i];
            if (!v->used || v->kind != AOT_VIEW_PLAIN || v->type != 5u ||
                v->perm != (MHGU_AOT_PERM_R | MHGU_AOT_PERM_W) ||
                (v->size != AOT_SPARSE_CHUNK && v->size != AOT_SMALL_CHUNK) || v->offset ||
                v->guest <= base || (uint64_t)v->guest + v->size >= (uint64_t)base + bytes)
                continue;
            aot_backing *b = backing_of(v);
            if (b->views != 1u || b->pins || b->native_pins || b->lease_owned) continue;
            if (!dropped) aot_retire_windows();
            dropped += v->size;
            --b->views;
            memset(v, 0, sizeof *v);
        }
        if (dropped) aot_retry_pending_backings();
    }
    (void)aot_unlock();
    return dropped;
}

/* Caller holds the bridge lock and has observed a missing view. */
static mhgu_aot_result commit_span_locked(uint32_t at, uint32_t bytes)
{
    const aot_range *r = range_at(at);
    if (!r) return aot_res(MHGU_AOT_ERR_RANGE, 0);
    uint32_t offset = (at - r->base) & ~(AOT_SPARSE_CHUNK - 1u);
    uint32_t n = r->size - offset;
    if (n > AOT_SPARSE_CHUNK) n = AOT_SPARSE_CHUNK;
    if (g_compacted && (bytes <= 64u || aot_overlaps_views(r->base + offset, n))) {
        uint32_t start = (at - r->base) & ~(AOT_SMALL_CHUNK - 1u);
        return map_locked(r->base + start, AOT_SMALL_CHUNK, 5u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W);
    }
    /* Dense NVN allocations exhausted the fixed view table during movie
     * setup. Use one physical block for a consecutive pair on forward
     * growth. Keep isolated touches, existing neighbors, CPU scratch,
     * and reservation tails at the original granularity. The kernel and
     * the CDRAM reserve still govern every allocation. */
    if (r->graphics && offset >= AOT_SPARSE_CHUNK &&
        r->size - offset >= 2u * AOT_SPARSE_CHUNK &&
        view_at(r->base + offset - 1u) &&
        !aot_overlaps_views(r->base + offset + AOT_SPARSE_CHUNK, AOT_SPARSE_CHUNK))
        n = 2u * AOT_SPARSE_CHUNK;
    return map_locked(r->base + offset, n, 5u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W);
}

static mhgu_aot_result commit_at(uint32_t at)
{
    return commit_span_locked(at, AOT_SPARSE_CHUNK);
}

/* Shrink and free inspect every intersecting view before mutating any.
 * A live stack alias, lease or pin prevents the entire release. */
mhgu_aot_result mhgu_aot_resize_range(uint32_t base, uint32_t before, uint32_t after)
{
    if (g_state != AOT_READY) return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    if (!base || before == after || ((before | after) & (AOT_SPARSE_CHUNK - 1u)) ||
        before > UINT32_MAX - base || after > UINT32_MAX - base)
        return aot_res(MHGU_AOT_ERR_SIZE, 0);
    int rc = aot_lock();
    if (rc) return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    aot_range *r = NULL;
    for (unsigned i = 0; i < AOT_RANGE_COUNT; ++i) {
        if (g_ranges[i].size == before && (!before || g_ranges[i].base == base)) {
            r = &g_ranges[i];
            break;
        }
    }
    if (!r) return aot_finish(aot_res(before ? MHGU_AOT_ERR_RANGE : MHGU_AOT_ERR_FULL, 0));
    if (after > before) {
        if (aot_overlaps(base + before, after - before))
            return aot_finish(aot_res(MHGU_AOT_ERR_OVERLAP, 0));
        if (!before) {
            mhgu_aot_result first = map_locked(base, AOT_SPARSE_CHUNK, 5u,
                                               MHGU_AOT_PERM_R | MHGU_AOT_PERM_W);
            if (first.status != MHGU_AOT_OK) return aot_finish(first);
        }
    } else {
        aot_retire_windows();
        uint32_t start = base + after, end = base + before;
        for (unsigned pass = 0; pass < 2; ++pass) {
            for (unsigned i = 0; i < AOT_VIEW_SLOTS; ++i) {
                aot_view *v = &g_views[i];
                if (!v->used || v->guest >= end || (uint64_t)v->guest + v->size <= start) continue;
                aot_backing *b = backing_of(v);
                if (!pass) {
                    if (v->guest < start || (uint64_t)v->guest + v->size > end ||
                        v->type != 5u || v->kind != AOT_VIEW_PLAIN || b->pins ||
                        b->native_pins || b->lease_owned || view_shares_native_bytes(v))
                        return aot_finish(aot_res(MHGU_AOT_ERR_BUSY, 0));
                } else {
                    --b->views;
                    memset(v, 0, sizeof(*v));
                }
            }
        }
        aot_retry_pending_backings();
    }
    *r = (aot_range){after ? base : 0u, after, after ? r->graphics : 0u};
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
    if (source->kind != AOT_VIEW_PLAIN) {
        return aot_finish(aot_res(MHGU_AOT_ERR_PERM, 0)); /* a revoked source is not live memory */
    }
    backing = backing_of(source);
    off = (uint64_t)source->offset + ((uint64_t)src - (uint64_t)source->guest);
    if (off + (uint64_t)size > (uint64_t)aot_span_bytes(backing)) {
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
    aot_init_view_locked(view);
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
    uint32_t removed;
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
    if (view->kind != AOT_VIEW_PLAIN) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = view->kind; /* MapMemory pairs and revoked sources need the strict pair path */
        return aot_finish(result);
    }
    backing = backing_of(view);
    if (backing->pins != 0u || backing->native_pins != 0u || backing->lease_owned != 0u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = backing->pins + backing->native_pins + (backing->lease_owned != 0u ? 1u : 0u);
        return aot_finish(result); /* a guest borrow, native pin or lease still owns the block */
    }
    aot_retire_windows();
    removed = view->size; /* the logical guest bytes this metadata commit really retires */
    memset(view, 0, sizeof(*view));
    backing->views--;
    result = aot_res(MHGU_AOT_OK, 0);
    result.bytes_completed = removed; /* kept through the deferred release below */
    if (backing->views != 0u) {
        return aot_finish(result); /* alias views still hold the block; this view is committed gone */
    }
    /* Leave kernel release to aot_retry_pending_backings, which also
     * retains the ownership record when Free fails. */
    (void)uid;
    (void)rc;
    return aot_finish(result);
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
    if (view->kind == AOT_VIEW_SHARED) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = view->kind;
        return aot_finish(result); /* a lease view has no generic permission mutation path */
    }
    if (view->kind == AOT_VIEW_REVOKED) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = view->perm;
        return aot_finish(result); /* a MapMemory source cannot have its RW permission handed back */
    }
    backing = backing_of(view);
    if (backing->pins != 0u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = backing->pins;
        return aot_finish(result); /* nothing changes while a borrow hands out pointers */
    }
    aot_retire_windows();
    view->perm = perm;
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

/* ---- guest-visible map/gap report and range operations ----------------------------------------- */

/* QueryMemory's source of truth: the live view table, never a second region list.  1 = mapped,
 * 0 = the enclosing gap, <0 = -(status).  Gap endpoints are 64-bit, so the whole [0, 2^32) space is
 * representable (a gap of 4 GiB is 0x100000000, never truncated to 0). */
int mhgu_aot_query_map(uint32_t guest, mhgu_aot_region_info *out, uint32_t *gap_base,
                       uint64_t *gap_size)
{
    const aot_view *view;
    const aot_backing *backing;
    uint64_t start = 0u, end = MHGU_AOT_GUEST_LIMIT;
    int have_end = 0;
    uint32_t i;
    int rc;

    if (out == NULL || gap_base == NULL || gap_size == NULL) {
        return -(int)MHGU_AOT_ERR_PRECONDITION;
    }
    memset(out, 0, sizeof(*out));
    *gap_base = 0u;
    *gap_size = 0u;
    if (g_state != AOT_READY) {
        return -(int)MHGU_AOT_ERR_NOT_INIT;
    }
    rc = aot_lock();
    if (rc != 0) {
        return -(int)MHGU_AOT_ERR_KERNEL;
    }
    view = view_at(guest);
    if (view != NULL) {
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
        rc = aot_unlock();
        return rc == 0 ? 1 : -(int)MHGU_AOT_ERR_UNLOCK;
    }
    for (i = 0u; i < AOT_VIEW_SLOTS; i++) {
        const aot_view *v = &g_views[i];
        uint64_t vstart, vend;

        if (v->used == 0u) {
            continue;
        }
        vstart = (uint64_t)v->guest;
        vend = vstart + (uint64_t)v->size; /* views never overlap, so their ends order the gaps */
        if (vend <= (uint64_t)guest) {
            if (vend > start) {
                start = vend;
            }
        } else if (vstart > (uint64_t)guest && (!have_end || vstart < end)) {
            end = vstart;
            have_end = 1;
        }
    }
    /* QueryMemory sees a logical RW region in a reserved hole. Native
     * pointer queries still require a real, committed view. */
    for (unsigned i = 0; i < AOT_RANGE_COUNT; ++i) {
        const aot_range *r = &g_ranges[i];
        if (!r->size) continue;
        uint64_t limit = (uint64_t)r->base + r->size;
        if (guest >= limit) {
            if (start < limit) start = limit;
        } else if (guest < r->base) {
            if (end > r->base) end = r->base;
        } else {
            if (start < r->base) start = r->base;
            if (end > limit) end = limit;
            out->guest = (uint32_t)start;
            out->size = (uint32_t)(end - start);
            out->type = 5u;
            out->perm = MHGU_AOT_PERM_R | MHGU_AOT_PERM_W;
            return aot_unlock() == 0 ? 1 : -(int)MHGU_AOT_ERR_UNLOCK;
        }
    }
    *gap_base = (uint32_t)start;
    *gap_size = end - start;
    rc = aot_unlock();
    return rc == 0 ? 0 : -(int)MHGU_AOT_ERR_UNLOCK;
}

/* Apply one guest permission to a range that may cover several views.  Every split is preflighted
 * under the one bridge lock before anything changes, so a failure leaves the table untouched.  A
 * subrange of a shared (alias) view is refused instead of pretending per-address protection exists,
 * and a revoked MapMemory source can never be handed its permission back here. */
mhgu_aot_result mhgu_aot_protect_range(uint32_t guest, uint32_t size, uint32_t perm)
{
    mhgu_aot_result result;
    uint64_t cursor, end;
    uint32_t need = 0u;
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
    cursor = (uint64_t)guest;
    end = cursor + (uint64_t)size;
    while (cursor < end) {
        const aot_view *v = view_at((uint32_t)cursor);
        const aot_backing *b;
        uint64_t vstart, vfinish, frag_end;

        if (!v && range_at((uint32_t)cursor)) {
            result = commit_at((uint32_t)cursor);
            if (result.status != MHGU_AOT_OK) return aot_finish(result);
            v = view_at((uint32_t)cursor);
        }
        if (v == NULL) {
            return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0)); /* a hole breaks whole coverage */
        }
        if (v->kind == AOT_VIEW_SHARED) {
            result = aot_res(MHGU_AOT_ERR_BUSY, 0);
            result.detail = v->kind;
            return aot_finish(result); /* a lease view may not be split or have its perm changed */
        }
        if (v->kind == AOT_VIEW_REVOKED) {
            result = aot_res(MHGU_AOT_ERR_BUSY, 0);
            result.detail = v->perm;
            return aot_finish(result);
        }
        b = backing_of(v);
        if (b->pins != 0u) {
            result = aot_res(MHGU_AOT_ERR_BUSY, 0);
            result.detail = b->pins;
            return aot_finish(result);
        }
        vstart = (uint64_t)v->guest;
        vfinish = vstart + (uint64_t)v->size;
        frag_end = vfinish < end ? vfinish : end;
        if (cursor > vstart || frag_end < vfinish) {
            /* Only a real native-byte overlap (or the explicit MapMemory alias kind) refuses a
             * subrange split; a split sibling has a disjoint native offset and is not an alias. */
            if (view_shares_native_bytes(v) || v->kind == AOT_VIEW_MAP_ALIAS) {
                result = aot_res(MHGU_AOT_ERR_PERM, 0);
                result.detail = v->perm;
                return aot_finish(result); /* no fake subrange protection across a real alias */
            }
            if (cursor > vstart) {
                need++;
            }
            if (frag_end < vfinish) {
                need++;
            }
        }
        cursor = frag_end;
    }
    if (need > aot_count_free_views()) {
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0));
    }
    aot_retire_windows();
    cursor = (uint64_t)guest;
    while (cursor < end) {
        aot_view *v = view_at((uint32_t)cursor);
        aot_backing *b = backing_of(v);
        uint64_t vstart = (uint64_t)v->guest;
        uint64_t vfinish = vstart + (uint64_t)v->size;
        uint64_t frag_end = vfinish < end ? vfinish : end;

        if (cursor > vstart) {
            int slot = view_free_slot();
            aot_view *left;

            if (slot < 0) {
                return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0)); /* preflight guarantees a slot */
            }
            left = &g_views[slot];
            aot_init_view_locked(left);
            left->guest = v->guest;
            left->size = (uint32_t)(cursor - vstart);
            left->type = v->type;
            left->perm = v->perm;
            left->offset = v->offset;
            left->backing = v->backing;
            left->kind = AOT_VIEW_PLAIN;
            v->offset += (uint32_t)(cursor - vstart);
            v->guest = (uint32_t)cursor;
            b->views++;
        }
        if (frag_end < vfinish) {
            int slot = view_free_slot();
            aot_view *right;

            if (slot < 0) {
                return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0)); /* preflight guarantees a slot */
            }
            right = &g_views[slot];
            aot_init_view_locked(right);
            right->guest = (uint32_t)frag_end;
            right->size = (uint32_t)(vfinish - frag_end);
            right->type = v->type;
            right->perm = v->perm;
            right->offset = v->offset + (uint32_t)(frag_end - cursor);
            right->backing = v->backing;
            right->kind = AOT_VIEW_PLAIN;
            b->views++;
        }
        v->size = (uint32_t)(frag_end - cursor);
        v->perm = perm;
        cursor = frag_end;
    }
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

/* MapMemory: a real alias, never a copy.  [src, src+size) is split out of one live view, its
 * permission becomes 0, and the destination view shares the same backing.  The pair record carries an
 * explicit kind and every field the strict UnmapMemory needs (a source at guest 0 is legal). */
mhgu_aot_result mhgu_aot_map_memory(uint32_t dst, uint32_t src, uint32_t size)
{
    aot_map_seg segs[AOT_MAP_MAX_SEGS];
    aot_map_record *record;
    mhgu_aot_result result;
    uint64_t src_end;
    uint32_t nseg = 0u;
    uint32_t need;
    uint32_t i;
    int rslot, rc;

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
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    if (aot_overlaps(dst, size) != 0) {
        return aot_finish(aot_res(MHGU_AOT_ERR_OVERLAP, 0));
    }
    /* Walk the source span view by view (the source must be covered with no gap): each covered view
     * becomes one segment with its own backing and mirrored offset.  Every view still has to be a
     * plain, unpinned source and the span must fit its block, exactly as the single-view path did. */
    src_end = (uint64_t)src + (uint64_t)size;
    need = 0u;
    {
        uint32_t cursor = src;
        while ((uint64_t)cursor < src_end) {
            aot_view *source = view_at(cursor);
            aot_backing *backing;
            uint64_t view_end, seg_end;
            /* A stack can be aliased before its first write. Do not rely on
             * incidental over-allocation by an earlier pool access. */
            if (!source && range_at(cursor)) {
                result = commit_at(cursor);
                if (result.status != MHGU_AOT_OK) return aot_finish(result);
                source = view_at(cursor);
            }
            if (source == NULL) {
                return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
            }
            if (source->kind != AOT_VIEW_PLAIN) {
                result = aot_res(MHGU_AOT_ERR_BUSY, 0);
                result.detail = source->kind;
                return aot_finish(result); /* a revoked source or a MapMemory alias is not a source */
            }
            backing = backing_of(source);
            if (backing->pins != 0u) {
                result = aot_res(MHGU_AOT_ERR_BUSY, 0);
                result.detail = backing->pins;
                return aot_finish(result);
            }
            view_end = (uint64_t)source->guest + (uint64_t)source->size;
            seg_end = view_end < src_end ? view_end : src_end;
            if ((uint64_t)source->offset + (uint64_t)(cursor - source->guest) +
                (uint64_t)(seg_end - cursor) > (uint64_t)aot_span_bytes(backing)) {
                return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
            }
            if (nseg == AOT_MAP_MAX_SEGS) {
                return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0)); /* too fragmented for this record shape */
            }
            segs[nseg].src = cursor;
            segs[nseg].dst = dst + (uint32_t)(cursor - src);
            segs[nseg].size = (uint32_t)(seg_end - cursor);
            segs[nseg].src_perm = source->perm;
            segs[nseg].offset = source->offset + (cursor - source->guest);
            segs[nseg].backing = source->backing;
            nseg++;
            if (cursor > source->guest) {
                need++; /* the first segment starts inside its view: the head stays a plain view */
            }
            if (view_end > src_end) {
                need++; /* the last segment ends inside its view: the tail stays a plain view */
            }
            cursor = (uint32_t)seg_end;
        }
    }
    rslot = aot_map_free_slot();
    if (rslot < 0) {
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0));
    }
    need += nseg; /* one alias view per segment */
    if (need > aot_count_free_views()) {
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0));
    }
    aot_retire_windows();
    for (i = 0u; i < nseg; i++) {
        aot_view *source = view_at(segs[i].src);
        aot_backing *backing = backing_of(source);
        uint32_t old_guest = source->guest;
        uint32_t old_offset = source->offset;
        uint32_t old_perm = source->perm;
        uint32_t old_type = source->type;
        uint64_t view_end = (uint64_t)old_guest + (uint64_t)source->size;
        uint64_t seg_end = (uint64_t)segs[i].src + (uint64_t)segs[i].size;
        aot_view *alias;
        int slot;
        if ((uint64_t)segs[i].src > (uint64_t)old_guest) {
            aot_view *left;
            slot = view_free_slot();
            if (slot < 0) {
                return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0)); /* preflight guarantees a slot */
            }
            left = &g_views[slot];
            aot_init_view_locked(left);
            left->guest = old_guest;
            left->size = segs[i].src - old_guest;
            left->type = old_type;
            left->perm = old_perm;
            left->offset = old_offset;
            left->backing = source->backing;
            left->kind = AOT_VIEW_PLAIN;
            backing->views++;
        }
        source->guest = segs[i].src;
        source->size = segs[i].size;
        source->offset = segs[i].offset;
        source->perm = 0u;
        source->kind = AOT_VIEW_REVOKED;
        if (seg_end < view_end) {
            aot_view *right;
            slot = view_free_slot();
            if (slot < 0) {
                return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0)); /* preflight guarantees a slot */
            }
            right = &g_views[slot];
            aot_init_view_locked(right);
            right->guest = (uint32_t)seg_end;
            right->size = (uint32_t)(view_end - seg_end);
            right->type = old_type;
            right->perm = old_perm;
            right->offset = segs[i].offset + segs[i].size;
            right->backing = source->backing;
            right->kind = AOT_VIEW_PLAIN;
            backing->views++;
        }
        slot = view_free_slot();
        if (slot < 0) {
            return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0)); /* preflight guarantees a slot */
        }
        alias = &g_views[slot];
        aot_init_view_locked(alias);
        alias->guest = segs[i].dst;
        alias->size = segs[i].size;
        alias->type = 0xBu; /* the guest-visible region tag the original MapMemory registered */
        alias->perm = MHGU_AOT_PERM_R | MHGU_AOT_PERM_W;
        alias->offset = segs[i].offset;
        alias->backing = segs[i].backing;
        alias->kind = AOT_VIEW_MAP_ALIAS;
        backing->views++;
    }
    record = &g_maps[rslot];
    memset(record, 0, sizeof(*record));
    record->used = AOT_MAP_LIVE;
    record->nseg = (uint8_t)nseg;
    record->dst = dst;
    record->src = src;
    record->size = size;
    for (i = 0u; i < nseg; i++) {
        record->segs[i] = segs[i];
    }
    record->revokes = 1u;
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

/* UnmapMemory: only the exact pair recorded by mhgu_aot_map_memory restores the source permission
 * and retires the destination alias.  Every segment is verified first; a mismatched dst/src/size/
 * segment restores nothing, exactly as the single-segment path did. */
mhgu_aot_result mhgu_aot_unmap_memory(uint32_t dst, uint32_t src, uint32_t size)
{
    aot_map_record *record;
    mhgu_aot_result result;
    uint32_t i;
    int rc;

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
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    record = aot_map_find(dst, src, size);
    if (record == NULL || record->nseg == 0u || record->nseg > AOT_MAP_MAX_SEGS) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
    }
    if (record->revokes != 1u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = record->revokes;
        return aot_finish(result);
    }
    for (i = 0u; i < (uint32_t)record->nseg; i++) {
        const aot_map_seg *seg = &record->segs[i];
        aot_view *alias = view_at(seg->dst);
        aot_view *revoked = view_at(seg->src);
        aot_backing *backing;
        if (alias == NULL || revoked == NULL) {
            return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
        }
        if (alias->guest != seg->dst || alias->size != seg->size || alias->kind != AOT_VIEW_MAP_ALIAS ||
            alias->backing != seg->backing || alias->offset != seg->offset) {
            return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
        }
        if (revoked->guest != seg->src || revoked->size != seg->size || revoked->kind != AOT_VIEW_REVOKED ||
            revoked->backing != seg->backing || revoked->offset != seg->offset || revoked->perm != 0u) {
            return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0)); /* the pair no longer matches: no restore */
        }
        backing = backing_of(revoked);
        if (backing->pins != 0u) {
            result = aot_res(MHGU_AOT_ERR_BUSY, 0);
            result.detail = backing->pins;
            return aot_finish(result);
        }
    }
    aot_retire_windows();
    /* Commit: restore every segment's source permission and retire every alias view.  The source
     * views still hold their backings, so no block is freed and no native UID is dropped here. */
    for (i = 0u; i < (uint32_t)record->nseg; i++) {
        const aot_map_seg *seg = &record->segs[i];
        aot_view *alias = view_at(seg->dst);
        aot_view *revoked = view_at(seg->src);
        aot_backing *backing = backing_of(revoked);
        revoked->perm = seg->src_perm;
        revoked->kind = AOT_VIEW_PLAIN;
        memset(alias, 0, sizeof(*alias));
        backing->views--;
    }
    record->revokes = 0u;
    record->used = AOT_MAP_FREE;
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

/* Shrink one view's logical size.  Whole tail views are freed by mhgu_aot_unmap; this keeps the last
 * view's Sce block, SceUID and nbyte, so query_budget keeps counting the physical bytes. */
mhgu_aot_result mhgu_aot_shrink_view(uint32_t guest, uint32_t new_size)
{
    aot_view *view;
    aot_backing *backing;
    mhgu_aot_result result;
    int rc;

    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    if (new_size == 0u) {
        return aot_res(MHGU_AOT_ERR_SIZE, 0); /* freeing a whole view is mhgu_aot_unmap's job */
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    view = view_at(guest);
    if (view == NULL || view->guest != guest) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
    }
    if (new_size > view->size) {
        return aot_finish(aot_res(MHGU_AOT_ERR_SIZE, 0));
    }
    if (view->kind != AOT_VIEW_PLAIN) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = view->kind;
        return aot_finish(result);
    }
    backing = backing_of(view);
    if (backing->pins != 0u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = backing->pins;
        return aot_finish(result);
    }
    if (view_shares_native_bytes(view)) {
        return aot_finish(aot_res(MHGU_AOT_ERR_BUSY, 0)); /* a true alias cannot lose its tail */
    }
    if (new_size != view->size) {
        aot_retire_windows();
        view->size = new_size; /* logical only; uid/nbyte/block stay alive */
    }
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

/* ---- bulk copy, one fragment per view ---------------------------------------------------------------- */

/* Copy between a guest span and a caller buffer.  `dst` non-NULL copies out of the guest, `src` non-NULL
 * copies in.  Each fragment goes through the view that actually owns those guest bytes, so regions that are
 * adjacent in the guest space but not in memory are still copied correctly, and the copy stops at the first
 * unmapped / forbidden byte with bytes_completed saying what happened. */
static inline __attribute__((always_inline)) aot_reader *aot_fast_pin(uint32_t, uint32_t, uint32_t, void **);
static inline void aot_fast_unpin(aot_reader *);


/* NVN checks the same index and uniform ranges repeatedly. A span may
 * cover several noncontiguous native allocations. Cache only permission
 * proofs here, never pointers. Revocation invalidates both caches. */
typedef struct {
    uint32_t lo, size, perm, generation;
} aot_span;
static aot_span g_spans[AOT_READERS][16];

bool mhgu_aot_cached_span(uint32_t guest, uint32_t size, uint32_t perm)
{
    if (g_state != AOT_READY || !size || !guest || size - 1u > UINT32_MAX - guest) return false;
    aot_reader *r = aot_reader_slot();
    if (!r) return false;
    uint32_t idx = ((guest >> 12) ^ (guest >> 16) ^ (guest >> 20)) & 15u;
    aot_span *span = &g_spans[r - g_readers][idx];
    uint32_t gen = atomic_load_explicit(&g_generation, memory_order_acquire);
    if (gen && span->generation == gen && (span->perm & perm) == perm &&
        guest >= span->lo && size <= span->size && guest - span->lo <= span->size - size)
        return true;

    /* A normal scalar window can already certify a single-view span.
     * Keep large multi-view ranges out of the scalar hint table. */
    void *ptr;
    if (size <= AOT_SMALL_CHUNK) {
        aot_reader *reader = aot_fast_pin(guest, size, perm, &ptr);
        if (reader) { aot_fast_unpin(reader); return true; }
    }
    if (aot_lock() != 0) return false;
    uint32_t remaining = size, at = guest;
    while (remaining) {
        const aot_view *v = view_at(at);
        if (!v || (v->perm & perm) != perm) break;
        uint32_t n = v->size - (at - v->guest);
        if (n >= remaining) { remaining = 0; break; }
        remaining -= n;
        at += n;
    }
    gen = atomic_load_explicit(&g_generation, memory_order_relaxed);
    if (aot_unlock() != 0 || remaining) return false;
    *span = (aot_span){guest, size, perm, gen};
    return true;
}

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
        if (!view && range_at(at)) {
            /* Fresh holes in a reservation are zero-initialized. A bulk
             * clear of an untouched page need not allocate that page. */
            const aot_range *r = range_at(at);
            uint32_t unit = g_compacted ? AOT_SMALL_CHUNK : AOT_SPARSE_CHUNK;
            uint32_t left = unit - ((at - r->base) & (unit - 1u));
            if (left > size - done) left = size - done;
            if (src) {
                const unsigned char *data = (const unsigned char *)src + done;
                uint32_t i = 0u;
                while (i < left && !data[i]) ++i;
                if (i == left) { done += left; continue; }
            }
            /* A one-byte preparation read commonly precedes a complete
             * decoded frame. Prefer dense backing for these reads when
             * there are no small committed neighbors in the same span. */
            result = commit_span_locked(at, src ? size - done : AOT_SPARSE_CHUNK);
            if (result.status != MHGU_AOT_OK) break;
            view = view_at(at);
        }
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
        aot_backing *b = backing_of(view);
        if (dst && b->packed == AOT_LITERAL) {
            result = aot_literal_page(view, at, (uint8_t *)dst + done, &chunk);
            if (result.status != MHGU_AOT_OK) break;
            done += chunk;
            continue;
        }
        if (b->packed) {
            mhgu_aot_result restored = aot_restore_locked(b);
            if (restored.status != MHGU_AOT_OK) {
                result.status = restored.status;
                result.platform_error = restored.platform_error;
                break;
            }
        }
        nat = native_at(view, at);
        if (nat == NULL) {
            result.status = MHGU_AOT_ERR_KERNEL;
            break;
        }
        if (size <= 16384u && view->used == 1u &&
            (view->kind == AOT_VIEW_PLAIN || view->kind == AOT_VIEW_MAP_ALIAS))
            aot_cache_view_locked(at, view);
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

/* Fixed-size transfers keep GXM capture and short guest structures
 * inside ARM code, without entering libc/HLE under a generation pin. */
static inline void aot_pinned_copy(void *to, const void *from, uint32_t bytes)
{
    uint8_t *dst = to;
    const uint8_t *src = from;
    while (bytes >= 64u) {
        __builtin_memcpy_inline(dst,src,64);
        dst += 64; src += 64; bytes -= 64;
    }
    if (bytes & 32u) { __builtin_memcpy_inline(dst,src,32); dst+=32; src+=32; }
    if (bytes & 16u) { __builtin_memcpy_inline(dst,src,16); dst+=16; src+=16; }
    if (bytes & 8u) { __builtin_memcpy_inline(dst,src,8); dst+=8; src+=8; }
    if (bytes & 4u) { __builtin_memcpy_inline(dst,src,4); dst+=4; src+=4; }
    if (bytes & 2u) { __builtin_memcpy_inline(dst,src,2); dst+=2; src+=2; }
    if (bytes & 1u) *dst = *src;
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
    /* Keep the short pin bounded and never call an OS service with it.
     * Cross-view, sparse and packed ranges still take the exact slow path. */
    if (size && size <= 16384u) {
        void *ptr;
        aot_reader *reader = aot_fast_pin(guest, size, MHGU_AOT_PERM_R, &ptr);
        if (reader) {
            aot_pinned_copy(dst, ptr, size);
            aot_fast_unpin(reader);
            result.bytes_completed = size;
            return result;
        }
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
    /* Keep the short pin bounded and never call an OS service with it.
     * Cross-view, sparse and packed ranges still take the exact slow path. */
    if (size && size <= 16384u) {
        void *ptr;
        aot_reader *reader = aot_fast_pin(guest, size, MHGU_AOT_PERM_W, &ptr);
        if (reader) {
            aot_pinned_copy(ptr, src, size);
            aot_fast_unpin(reader);
            result.bytes_completed = size;
            return result;
        }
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
    if (!view && range_at(guest)) {
        result = commit_at(guest);
        if (result.status != MHGU_AOT_OK) return aot_finish(result);
        view = view_at(guest);
    }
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
    if (backing->packed) {
        result = aot_restore_locked(backing);
        if (result.status != MHGU_AOT_OK) return aot_finish(result);
    }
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
    for (i = 0u; i < AOT_VIEW_SLOTS; i++) {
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

/* ---- native shared-memory leases ---------------------------------------------------------------- */

mhgu_aot_result mhgu_aot_lease_create(uint32_t size, uint32_t guest_max_perm, mhgu_aot_lease *out_lease)
{
    aot_backing *backing;
    aot_lease *lease;
    mhgu_aot_result result;
    uint64_t physical;
    uint32_t nbyte, gen;
    int bslot, lslot, rc;

    if (out_lease == NULL) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    *out_lease = 0u;
    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    if (size == 0u) {
        return aot_res(MHGU_AOT_ERR_SIZE, 0);
    }
    if ((size & (MHGU_AOT_PAGE_SIZE - 1u)) != 0u) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0); /* whole-object 0x13 map needs a page-aligned size */
    }
    if (guest_max_perm != MHGU_AOT_PERM_R &&
        guest_max_perm != (MHGU_AOT_PERM_R | MHGU_AOT_PERM_W)) {
        return aot_res(MHGU_AOT_ERR_PERM, 0); /* guest max is R or RW; the native owner stays separate */
    }
    physical = (uint64_t)size + (uint64_t)(MHGU_AOT_PAGE_SIZE - 1u);
    if (physical > (uint64_t)UINT32_MAX) {
        return aot_res(MHGU_AOT_ERR_OVERFLOW, 0);
    }
    nbyte = (uint32_t)(physical & ~(uint64_t)(MHGU_AOT_PAGE_SIZE - 1u));

    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    aot_retry_pending_backings();
    lslot = lease_free_slot();
    bslot = backing_free_slot();
    if (lslot < 0 || bslot < 0) {
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0));
    }
    backing = &g_backings[bslot];
    result = aot_backing_alloc(bslot, nbyte, backing, 0);
    if (result.status != MHGU_AOT_OK) {
        /* The token is not issued; an already allocated block stays recorded (used + uid) for shutdown. */
        return aot_finish(result);
    }
    lease = &g_leases[lslot];
    gen = lease->gen + 1u;
    if (gen == 0u) {
        lease->gen = UINT32_MAX; /* defensive: retire this slot instead of reusing generation 1 */
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0));
    }
    memset(lease, 0, sizeof(*lease));
    lease->gen = gen;
    lease->token = ((uint64_t)gen << 32) | (uint32_t)(lslot + 1);
    lease->size = size;
    lease->guest_max_perm = guest_max_perm;
    lease->backing = (int32_t)bslot;
    lease->used = 1u;
    backing->views = 0u;      /* no guest view yet: the lease itself is a real owner */
    backing->lease_owned = 1u;
    *out_lease = lease->token;
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

mhgu_aot_result mhgu_aot_lease_map(mhgu_aot_lease token, uint32_t guest, uint32_t size, uint32_t type,
                                   uint32_t perm)
{
    aot_lease *lease;
    aot_backing *backing;
    aot_view *view;
    mhgu_aot_result result;
    int vslot, rc;

    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    result = aot_check_span(guest, size);
    if (result.status != MHGU_AOT_OK) {
        return result;
    }
    if ((guest & (MHGU_AOT_PAGE_SIZE - 1u)) != 0u ||
        (size & (MHGU_AOT_PAGE_SIZE - 1u)) != 0u) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    if (perm != MHGU_AOT_PERM_R && perm != (MHGU_AOT_PERM_R | MHGU_AOT_PERM_W)) {
        return aot_res(MHGU_AOT_ERR_PERM, 0);
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    lease = lease_lookup(token);
    if (lease == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_PRECONDITION, 0)); /* stale token/generation */
    }
    if (size != lease->size) {
        return aot_finish(aot_res(MHGU_AOT_ERR_SIZE, 0)); /* whole object only, never a subrange */
    }
    if ((perm & ~lease->guest_max_perm) != 0u) {
        return aot_finish(aot_res(MHGU_AOT_ERR_PERM, 0));
    }
    backing = &g_backings[lease->backing];
    if (backing->used == 0u || backing->base == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_STORAGE, 0));
    }
    if (lease->refs >= MHGU_AOT_MAX_SHARED_MAPS) {
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0));
    }
    if (aot_overlaps(guest, size) != 0) {
        return aot_finish(aot_res(MHGU_AOT_ERR_OVERLAP, 0));
    }
    vslot = view_free_slot();
    if (vslot < 0) {
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0));
    }
    view = &g_views[vslot];
    aot_init_view_locked(view);
    view->guest = guest;
    view->size = size;
    view->type = type;
    view->perm = perm;
    view->offset = 0u; /* the whole lease object, never an interior alias */
    view->backing = lease->backing;
    view->kind = AOT_VIEW_SHARED;
    view->lease_token = lease->token;
    backing->views++;
    lease->refs++;
    result = aot_res(MHGU_AOT_OK, 0);
    result.bytes_completed = size; /* the SHARED view committed even if the final unlock fails */
    return aot_finish(result);
}

mhgu_aot_result mhgu_aot_lease_unmap_exact(mhgu_aot_lease token, uint32_t guest, uint32_t size,
                                           uint32_t perm)
{
    aot_lease *lease;
    aot_view *view;
    aot_backing *backing;
    mhgu_aot_result result;
    uint32_t removed;
    int rc;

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
    lease = lease_lookup(token);
    if (lease == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_PRECONDITION, 0));
    }
    view = view_at(guest);
    if (view == NULL || view->used == 0u || view->kind != AOT_VIEW_SHARED ||
        view->guest != guest || view->size != size || view->offset != 0u ||
        view->backing != lease->backing || view->lease_token != lease->token) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0)); /* no exact SHARED view identity */
    }
    if (view->perm != perm) {
        result = aot_res(MHGU_AOT_ERR_PERM, 0);
        result.detail = view->perm;
        return aot_finish(result);
    }
    backing = backing_of(view);
    if (backing->pins != 0u || backing->native_pins != 0u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = backing->pins + backing->native_pins;
        return aot_finish(result); /* a borrow or native window still owns the backing */
    }
    if (lease->refs == 0u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        return aot_finish(result);
    }
    removed = view->size;
    memset(view, 0, sizeof(*view));
    backing->views--;
    lease->refs--;
    result = aot_res(MHGU_AOT_OK, 0);
    result.bytes_completed = removed; /* committed removal; the lease still owns the block */
    return aot_finish(result);
}

mhgu_aot_result mhgu_aot_lease_pin(mhgu_aot_lease token, uint32_t offset, uint32_t size,
                                   uint32_t access, mhgu_aot_pin *out_pin, void **out_ptr)
{
    aot_lease *lease;
    aot_backing *backing;
    aot_native_pin *pin;
    uint32_t gen;
    int rc;

    if (out_pin == NULL || out_ptr == NULL) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    *out_pin = 0u;
    *out_ptr = NULL;
    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    if (size == 0u) {
        return aot_res(MHGU_AOT_ERR_SIZE, 0);
    }
    if ((uint64_t)offset + (uint64_t)size > MHGU_AOT_GUEST_LIMIT) {
        return aot_res(MHGU_AOT_ERR_OVERFLOW, 0);
    }
    /* The native creator may read, write or both; this is independent of guest_max_perm. */
    if (access == 0u || (access & ~(MHGU_AOT_PERM_R | MHGU_AOT_PERM_W)) != 0u) {
        return aot_res(MHGU_AOT_ERR_PERM, 0);
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc);
    }
    lease = lease_lookup(token);
    if (lease == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_PRECONDITION, 0));
    }
    backing = &g_backings[lease->backing];
    if (backing->used == 0u || backing->base == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_STORAGE, 0));
    }
    if ((uint64_t)offset + (uint64_t)size > (uint64_t)lease->size) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
    }
    pin = native_pin_free_slot();
    if (pin == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0));
    }
    gen = pin->gen + 1u; /* free_slot never returns UINT32_MAX, so this cannot wrap to 0 */
    memset(pin, 0, sizeof(*pin));
    pin->magic = AOT_NATIVE_PIN_LIVE;
    pin->gen = gen;
    pin->offset = offset;
    pin->size = size;
    pin->access = access;
    pin->token = lease->token;
    pin->backing = lease->backing;
    backing->native_pins++;
    *out_pin = native_pin_token((int)(pin - g_native_pins), gen);
    *out_ptr = (void *)((char *)backing->base + (uintptr_t)offset);
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

mhgu_aot_result mhgu_aot_lease_unpin(mhgu_aot_lease token, mhgu_aot_pin *pin)
{
    aot_native_pin *record;
    aot_backing *backing;
    uint32_t gen;
    int rc;

    if (pin == NULL || *pin == 0u) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc); /* the caller's token is not consumed */
    }
    record = native_pin_lookup(*pin);
    if (record == NULL || record->token != token ||
        record->backing < 0 || record->backing >= (int32_t)AOT_BACKING_SLOTS) {
        return aot_finish(aot_res(MHGU_AOT_ERR_PRECONDITION, 0));
    }
    backing = &g_backings[record->backing];
    if (backing->used == 0u) {
        return aot_finish(aot_res(MHGU_AOT_ERR_PRECONDITION, 0));
    }
    if (backing->native_pins != 0u) {
        backing->native_pins--;
    }
    gen = record->gen;
    memset(record, 0, sizeof(*record));
    record->gen = gen; /* preserve the generation; UINT32_MAX permanently retires the slot */
    *pin = 0u; /* the unpin committed, even if the final unlock then fails */
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

mhgu_aot_result mhgu_aot_lease_drop(mhgu_aot_lease *token)
{
    aot_lease *lease;
    aot_backing *backing;
    mhgu_aot_result result;
    uint32_t gen;
    int uid, rc;

    if (token == NULL || *token == 0u) {
        return aot_res(MHGU_AOT_ERR_PRECONDITION, 0);
    }
    if (g_state != AOT_READY) {
        return aot_res(MHGU_AOT_ERR_NOT_INIT, 0);
    }
    rc = aot_lock();
    if (rc != 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, rc); /* not consumed: the caller keeps the token */
    }
    lease = lease_lookup(*token);
    if (lease == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_PRECONDITION, 0));
    }
    backing = &g_backings[lease->backing];
    if (backing->used == 0u) {
        return aot_finish(aot_res(MHGU_AOT_ERR_PRECONDITION, 0));
    }
    if (lease->refs != 0u || backing->views != 0u || backing->pins != 0u ||
        backing->native_pins != 0u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = lease->refs + backing->views + backing->pins + backing->native_pins;
        return aot_finish(result); /* the token is not consumed while a view or pin remains */
    }
    gen = lease->gen;
    memset(lease, 0, sizeof(*lease));
    lease->gen = gen; /* preserve the generation: the next lease on this slot gets gen+1 */
    backing->lease_owned = 0u;
    *token = 0u;      /* the drop committed before the native Free/unlock can fail */
    uid = (int)(int64_t)backing->uid;
    rc = sceKernelFreeMemBlock(uid);
    if (rc < 0) {
        /* The token is gone but the block stays owned (used + uid) so shutdown can retry; the raw
         * kernel code is reported, not hidden. */
        result = aot_res(MHGU_AOT_ERR_KERNEL, rc);
        return aot_finish(result);
    }
    memset(backing, 0, sizeof(*backing));
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

/* ---- fast paths for the recompiled game code ------------------------------------------------------- */

/* Plain access: 0 on success, -(status) on failure, with the platform error (if any) left in
 * tls_platform_error for mhgu_aot_fatal. */
/* ---- LD/ST fast path ---------------------------------------------------
 * Each generated scalar access used to look up several emulated TLS objects,
 * including a Vita kernel TLS call per lookup. Cache the last plain mapping
 * for a guest page instead. A collision is only a miss. A live stack
 * alias is checked by its own sequence and offset. Revoked, shared and
 * cross-view copies always use aot_take_locked.
 *
 * Writers publish snapshots under the mapping mutex. The version
 * protects against a concurrent cache collision and the generation
 * protects the lifetime and permissions of the published span. */
/* Sparse allocations are at least 32 KiB. A single published window
 * can cover eight pages. Keep page-sized literals and split aliases
 * in a separate bank to avoid evicting hot stacks and heap objects.
 * Both banks together use the previous 8192 snapshots. */
enum { AOT_WAYS = 4, AOT_SETS = 1024, AOT_LARGE_SHIFT = 15 };
typedef struct {
    _Atomic uint32_t version, seq, lo, size, perm, offset;
    _Atomic uint32_t generation;
    _Atomic(void *) base;
} aot_fast_win;
typedef struct {
    aot_fast_win way[AOT_WAYS];
    unsigned next; /* mapping lock only */
} aot_win_set;
static aot_win_set g_fast_windows[2][AOT_SETS];

static inline aot_win_set *aot_window(uint32_t guest, unsigned small)
{
    uint32_t key = guest >> (small ? 12 : AOT_LARGE_SHIFT);
    return &g_fast_windows[small][(key ^ (key >> 10)) & (AOT_SETS - 1u)];
}

static void aot_cache_view_locked(uint32_t guest, const aot_view *v)
{
    aot_win_set *set = aot_window(guest, v->size < (1u << AOT_LARGE_SHIFT));
    uint32_t gen = atomic_load_explicit(&g_generation, memory_order_relaxed);
    aot_fast_win *w = NULL;
    for (unsigned i = 0; i < AOT_WAYS; ++i) {
        aot_fast_win *slot = &set->way[i];
        if (atomic_load_explicit(&slot->generation, memory_order_relaxed) != gen) {
            if (!w) w = slot;
        } else if (atomic_load_explicit(&slot->seq, memory_order_relaxed) == v->seq &&
                   atomic_load_explicit(&slot->lo, memory_order_relaxed) == v->guest) {
            return;
        }
    }
    if (!w) w = &set->way[set->next++ % AOT_WAYS];
    uint32_t start = atomic_load_explicit(&w->version, memory_order_relaxed);
    atomic_store_explicit(&w->version, start + 1u, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    atomic_store_explicit(&w->seq, v->seq, memory_order_relaxed);
    atomic_store_explicit(&w->lo, v->guest, memory_order_relaxed);
    atomic_store_explicit(&w->size, v->size, memory_order_relaxed);
    atomic_store_explicit(&w->perm, v->perm, memory_order_relaxed);
    atomic_store_explicit(&w->offset, v->offset, memory_order_relaxed);
    atomic_store_explicit(&w->generation, atomic_load_explicit(&g_generation, memory_order_relaxed),
                          memory_order_relaxed);
    atomic_store_explicit(&w->base, g_backings[v->backing].base, memory_order_relaxed);
    atomic_store_explicit(&w->version, start + 2u, memory_order_release);
}

static __attribute__((noinline)) aot_reader *aot_pin_shared(
    uint32_t guest, uint32_t width, uint32_t need, void **out, aot_reader *r, aot_hint *hint)
{
    uint32_t gen = atomic_load_explicit(&g_generation, memory_order_relaxed);
    if (!gen) return NULL;
    const aot_fast_win *w = NULL;
    uint32_t start = 0, lo = 0, size = 0;
    for (unsigned bank = 0; bank < 2 && !w; ++bank) {
        const aot_win_set *set = aot_window(guest, bank);
        for (unsigned i = 0; i < AOT_WAYS; ++i) {
            const aot_fast_win *slot = &set->way[i];
            start = atomic_load_explicit(&slot->version, memory_order_acquire);
            if (start & 1u) continue;
            lo = atomic_load_explicit(&slot->lo, memory_order_relaxed);
            size = atomic_load_explicit(&slot->size, memory_order_relaxed);
            if (guest >= lo && width <= size && guest - lo <= size - width &&
                atomic_load_explicit(&slot->generation, memory_order_relaxed) == gen) {
                w = slot;
                break;
            }
        }
    }
    if (!w) return NULL;
    uint32_t perm = atomic_load_explicit(&w->perm, memory_order_relaxed);
    uint32_t offset = atomic_load_explicit(&w->offset, memory_order_relaxed);
    void *base = atomic_load_explicit(&w->base, memory_order_relaxed);
    atomic_thread_fence(memory_order_acquire);
    if (atomic_load_explicit(&w->version, memory_order_relaxed) != start || !base ||
        (perm & need) != need) return NULL;
    atomic_store_explicit(&r->active, 1u, memory_order_relaxed);
    atomic_thread_fence(memory_order_seq_cst);
    if (atomic_load_explicit(&g_generation, memory_order_acquire) != gen) {
        atomic_store_explicit(&r->active, 0u, memory_order_release);
        return NULL;
    }
    *hint = (aot_hint){lo, size, perm, gen, (uintptr_t)base + offset};
    *out = (uint8_t *)base + offset + (guest - lo);
    return r;
}

static inline __attribute__((always_inline)) aot_reader *aot_fast_pin(uint32_t guest, uint32_t width, uint32_t need, void **out)
{
    aot_reader *r = aot_reader_slot();
    if (!r) return NULL;
    uint32_t page = guest >> AOT_LARGE_SHIFT;
    aot_hint *hint = &g_hints[r - g_readers][(page ^ (page >> 5) ^ (page >> 10)) & 63u];
    uint32_t delta = guest - hint->lo;
    if (guest >= hint->lo && width <= hint->size && delta <= hint->size - width &&
        (hint->perm & need) == need && hint->generation) {
        atomic_store_explicit(&r->active, 1u, memory_order_relaxed);
        atomic_thread_fence(memory_order_seq_cst);
        if (atomic_load_explicit(&g_generation, memory_order_acquire) == hint->generation) {
            *out = (void *)(hint->address + delta);
            return r;
        }
        atomic_store_explicit(&r->active, 0u, memory_order_release);
        hint->generation = 0;
    }
    return aot_pin_shared(guest, width, need, out, r, hint);
}

static inline void aot_fast_unpin(aot_reader *r)
{
    atomic_store_explicit(&r->active, 0u, memory_order_release);
}

static __attribute__((noinline)) int aot_scalar_miss(uint32_t guest, uint32_t width,
                                                       void *dst, const void *src, uint32_t need)
{
    mhgu_aot_result result;
    int rc;
    /* Emulated TLS calls into the kernel. Only failures consume this
     * detail, and a successful acquisition needs no previous error. */
    rc = aot_lock();
    if (rc != 0) {
        tls_platform_error = rc;
        return -(int)MHGU_AOT_ERR_KERNEL;
    }
    result = aot_take_locked(guest, width, dst, src, need);
    if (result.status != MHGU_AOT_OK) tls_platform_error = result.platform_error;
    return aot_release(result.status == MHGU_AOT_OK ? 0 : -(int)result.status);
}

/* Specialize read and write at compile time. A successful pin already
 * bounds the entire access in a non-wrapping view. */
static inline __attribute__((always_inline)) int aot_copy(
    uint32_t guest, uint32_t width, void *dst, const void *src, uint32_t need)
{
    if (g_state != AOT_READY) return -(int)MHGU_AOT_ERR_NOT_INIT;
    if (!aot_width_ok(width)) return -(int)MHGU_AOT_ERR_SIZE;
    void *ptr;
    aot_reader *reader = aot_fast_pin(guest, width, need, &ptr);
    if (__builtin_expect(reader != NULL, 1)) {
        void *to = dst ? dst : ptr;
        const void *from = dst ? ptr : src;
        switch (width) {
        case 4: memcpy(to, from, 4); break;
        case 1: memcpy(to, from, 1); break;
        case 2: memcpy(to, from, 2); break;
        default: memcpy(to, from, 8); break;
        }
        aot_fast_unpin(reader);
        return 0;
    }
    if (guest > UINT32_MAX - (width - 1u)) return -(int)MHGU_AOT_ERR_OVERFLOW;
    return aot_scalar_miss(guest, width, dst, src, need);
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
    if (!view && range_at(guest)) {
        mhgu_aot_result r = commit_span_locked(guest, width);
        if (r.status != MHGU_AOT_OK) {
            tls_platform_error = r.platform_error;
            return -(int)r.status;
        }
        view = view_at(guest);
    }
    if (view == NULL ||
        (uint64_t)guest + (uint64_t)width > (uint64_t)view->guest + (uint64_t)view->size) {
        return -(int)MHGU_AOT_ERR_RANGE;
    }
    if ((view->perm & need) != need) {
        return -(int)MHGU_AOT_ERR_PERM;
    }
    if (backing_of(view)->packed) {
        mhgu_aot_result restored = aot_restore_locked(backing_of(view));
        if (restored.status != MHGU_AOT_OK) {
            tls_platform_error = restored.platform_error;
            return -(int)restored.status;
        }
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
    if (view->kind == AOT_VIEW_PLAIN || view->kind == AOT_VIEW_MAP_ALIAS)
        aot_cache_view_locked(guest, view);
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
    const uint32_t need = MHGU_AOT_PERM_R;
    aot_reader *reader = aot_fast_pin(guest, width, need, &nat);
    if (reader) {
        if ((guest | (uintptr_t)nat) & (width - 1u)) {
            aot_fast_unpin(reader);
            return -(int)MHGU_AOT_ERR_PRECONDITION;
        }
        code = 0;
    } else {
        tls_platform_error = 0;
        rc = aot_lock();
        if (rc != 0) return -(int)MHGU_AOT_ERR_KERNEL;
        code = aot_pin(guest, width, need, &nat, &backing);
    }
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
        if (reader) { aot_fast_unpin(reader); return code; }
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
    const uint32_t need = MHGU_AOT_PERM_W;
    aot_reader *reader = aot_fast_pin(guest, width, need, &nat);
    if (reader) {
        if ((guest | (uintptr_t)nat) & (width - 1u)) {
            aot_fast_unpin(reader);
            return -(int)MHGU_AOT_ERR_PRECONDITION;
        }
        code = 0;
    } else {
        tls_platform_error = 0;
        rc = aot_lock();
        if (rc != 0) return -(int)MHGU_AOT_ERR_KERNEL;
        code = aot_pin(guest, width, need, &nat, &backing);
    }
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
        if (reader) { aot_fast_unpin(reader); return code; }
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
    const uint32_t need = MHGU_AOT_PERM_R | MHGU_AOT_PERM_W;
    aot_reader *reader = aot_fast_pin(guest, width, need, &nat);
    if (reader) {
        if ((guest | (uintptr_t)nat) & (width - 1u)) {
            aot_fast_unpin(reader);
            return -(int)MHGU_AOT_ERR_PRECONDITION;
        }
        code = 0;
    } else {
        tls_platform_error = 0;
        rc = aot_lock();
        if (rc != 0) return -(int)MHGU_AOT_ERR_KERNEL;
        code = aot_pin(guest, width, need, &nat, &backing);
    }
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
        if (reader) { aot_fast_unpin(reader); return code; }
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
    const uint32_t need = MHGU_AOT_PERM_R | MHGU_AOT_PERM_W;
    aot_reader *reader = aot_fast_pin(guest, width, need, &nat);
    if (reader) {
        if ((guest | (uintptr_t)nat) & (width - 1u)) {
            aot_fast_unpin(reader);
            return -(int)MHGU_AOT_ERR_PRECONDITION;
        }
        code = 0;
    } else {
        tls_platform_error = 0;
        rc = aot_lock();
        if (rc != 0) return -(int)MHGU_AOT_ERR_KERNEL;
        code = aot_pin(guest, width, need, &nat, &backing);
    }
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
        if (reader) { aot_fast_unpin(reader); return code; }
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

// The diagnostics that name a bridge failure are declared at the top of this file (see the includes).

/* Weak on purpose: this file is compiled ONCE into the ARM archive and used by BOTH links, and
 * MHGU_DIAGNOSTIC_SCENE_LINK is defined only for the entry compile, so a compile-time guard here
 * would be wrong.  The diagnostic scene link deliberately does not pull dispatch.o (which defines
 * rt_log_emit) out of the archive; a weak undefined symbol resolves to 0 there and the macro
 * falls back to plain stderr, i.e. exactly the previous behaviour.  In the production link the
 * bridge fault lines reach the delivered aot.log instead of only the system TTY. */
#define MEM_FATAL_LOG(...) do { \
    if (rt_log_emit != NULL) rt_log_emit(__VA_ARGS__); \
    else (void)fprintf(stderr, __VA_ARGS__); \
} while (0)

_Noreturn void mhgu_aot_fatal(uint32_t guest, uint32_t width, int code, const char *op)
{
    MEM_FATAL_LOG("mhgu_aot: %s failed at guest 0x%08x width %u code %d native %d (in guest function 0x%08x)\n",
                  op != NULL ? op : "?", (unsigned)guest, (unsigned)width, code, tls_platform_error,
                  (unsigned)rt_current_dispatch_pc());
    (void)fflush(stderr);
    /* The faulting thread's own register state.  The line above prints g_dispatch_pc, which only updates
     * on DISPATCHED (indirect) calls and can therefore be any number of direct C calls stale -- a log of
     * one stopped boot named a lock function that never issued the faulting store.  SP and LR are current
     * truth, and they are what tells "this data pointer is wrong" apart from "this thread's stack pointer
     * is wrong": the two print identically above and need opposite fixes.  Fatal path only, so the game
     * pays nothing while it runs, and a host thread with no guest context simply prints no line. */
    {
        uint32_t regs[4];
        if (kernel_current_cpu_regs(regs)) {
            MEM_FATAL_LOG("[fault] thread %08x guest pc=%08x sp=%08x lr=%08x tpidruro=%08x\n",
                          (unsigned)kernel_current_thread_handle(), (unsigned)regs[0],
                          (unsigned)regs[1], (unsigned)regs[2], (unsigned)regs[3]);
        }
    }
    MEM_FATAL_LOG("[heap] guest heap handed to the game: %u bytes (0x%x)\n",
                  (unsigned)kernel_heap_size(), (unsigned)kernel_heap_size());
    /* Optimized AOT callers may omit frame pointers. Chasing their frame
     * chains here can fault a second time and hide the original failure. */
    MEM_FATAL_LOG("[stack] immediate caller: %p\n",
                  __builtin_extract_return_addr(__builtin_return_address(0)));
    (void)fflush(stderr);
    abort(); /* never return a zero or NULL to the game and let it run on */
}
