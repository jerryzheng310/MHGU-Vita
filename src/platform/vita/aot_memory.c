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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdatomic.h>

#include <psp2/kernel/sysmem.h>

#include "aot_memory.h"
#include "native_mutex.h"

// Declared here rather than by including runtime headers: this translation unit is the platform memory bridge and
// deliberately does not pull the guest runtime's headers (rt.h/cpu.h) into itself.
extern __thread uint32_t g_dispatch_pc;  // runtime/dispatch.c: the guest call currently being dispatched
// The guest heap size this port handed out (kernel.c).  A store through a null pointer is very often an
// allocation that returned 0 there, so the fatal record states how much heap the game had been given.
uint32_t kernel_heap_size(void);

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
    uint32_t pins;   /* live guest borrows holding it */
    uint32_t native_pins; /* live native creator pins holding it */
    uint8_t used;    /* slot in use */
    uint8_t lease_owned; /* a live lease owns the block; never free it here */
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
typedef struct aot_map_record {
    uint8_t used;      /* AOT_MAP_* */
    uint8_t padding[3];
    uint32_t dst;      /* alias destination guest address */
    uint32_t src;      /* revoked source guest address (0 is legal) */
    uint32_t size;     /* span, the same for source and destination */
    uint32_t src_perm; /* source permission to restore */
    uint32_t offset;   /* source/destination byte offset inside the shared backing */
    int32_t backing;   /* index into g_backings */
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
static aot_backing g_backings[MHGU_AOT_MAX_BACKINGS];
static aot_view g_views[MHGU_AOT_MAX_VIEWS];
static aot_borrow g_borrows[MHGU_AOT_MAX_BORROWS];
static aot_map_record g_maps[AOT_MAX_MAPS];
static aot_lease g_leases[AOT_MAX_LEASES];
static aot_native_pin g_native_pins[AOT_MAX_NATIVE_PINS];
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

/* The demand-backing hook: an owner of a guest pool (src/aot/hle/os_mem.c) registers one function that can
 * grow its own mapping when a guest copy misses inside a pool it declared.  The only store happens on the
 * first Allocate, before that same call publishes any pool address, and the load happens under the bridge
 * lock: a thread that can name a pool already sees the hook.  The hook runs with the bridge lock held and
 * must not take it again; mhgu_aot_map_locked below maps under the lock the caller already holds. */
typedef mhgu_aot_result (*mhgu_aot_backing_hook_fn)(uint32_t guest, uint32_t need);
static mhgu_aot_backing_hook_fn g_backing_hook;

void mhgu_aot_set_backing_hook(mhgu_aot_backing_hook_fn fn)
{
    g_backing_hook = fn;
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
   [guest, guest + size) holds the address.  It is also a walk over every MHGU_AOT_MAX_VIEWS slot on a guest
   access, and the nn::os pools are about to make that table long, so the answer gets remembered.  An entry
   names the slot it came from and the base that slot had, and re-reads the slot before answering: it returns
   that slot only while the slot is live, still based where the entry says, and still long enough to hold the
   address.  Live views cannot overlap -- every publish point checks aot_overlaps first -- so when those
   three hold the scan would return this same slot: the cached answer is the scan's answer, not a second
   opinion on it.  Nothing here has to be told when the table changes, which is the point.  Twelve places
   publish or withdraw a view, and a forgotten invalidation is how this optimization usually goes wrong
   quietly; an entry that outlives its view simply fails its own re-read. */
#define AOT_VIEW_CACHE_SLOTS 4u

typedef struct {
    uint32_t slot;  /* the g_views index the answer came from */
    uint32_t guest; /* the base that slot had when the answer was taken */
} aot_view_cache_entry;

static aot_view_cache_entry g_view_cache[AOT_VIEW_CACHE_SLOTS];

static aot_view *view_at(uint32_t guest)
{
    aot_view_cache_entry *e = &g_view_cache[(guest >> 16) & (AOT_VIEW_CACHE_SLOTS - 1u)];
    uint32_t i;

    if (e->guest != 0u) {
        aot_view *v = &g_views[e->slot];

        if (v->used != 0u && v->guest == e->guest && (uint64_t)guest >= (uint64_t)v->guest &&
            (uint64_t)guest < (uint64_t)v->guest + (uint64_t)v->size) {
            return v;
        }
    }

    for (i = 0u; i < MHGU_AOT_MAX_VIEWS; i++) {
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

    if (b->base == NULL) {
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
    for (i = 0u; i < MHGU_AOT_MAX_VIEWS; i++) {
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
static void aot_retry_pending_backings(void)
{
    uint32_t i;

    for (i = 0u; i < MHGU_AOT_MAX_BACKINGS; i++) {
        aot_backing *b = &g_backings[i];
        int uid, rc;

        if (b->used == 0u || b->lease_owned != 0u || b->views != 0u || b->pins != 0u ||
            b->native_pins != 0u) {
            continue;
        }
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
    for (i = 0u; i < MHGU_AOT_MAX_BACKINGS; i++) {
        if (g_backings[i].used != 0u) {
            return 0;
        }
    }
    for (i = 0u; i < MHGU_AOT_MAX_VIEWS; i++) {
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
    borrows = aot_count_borrows();
    leases = aot_count_leases();
    native_pins = aot_count_native_pins();
    if (views != 0u || borrows != 0u || leases != 0u || native_pins != 0u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = views + borrows + leases + native_pins; /* bytes_completed stays 0: nothing released */
        return aot_finish(result);
    }
    result = aot_res(MHGU_AOT_OK, 0);
    for (i = 0u; i < MHGU_AOT_MAX_BACKINGS; i++) {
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
    out->live_leases = aot_count_leases();
    out->native_pins = aot_count_native_pins();
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

/* ---- mapping ------------------------------------------------------------------------------------ */

/* Allocate one real USER_RW block and record its ownership before anything else can fail.  Caller holds
 * the bridge lock; on success `backing` owns the block and its real base, on failure used/uid (and any
 * base already obtained) stay recorded so shutdown can still free it. */
static mhgu_aot_result aot_backing_alloc(int bslot, uint32_t nbyte, aot_backing *backing)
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
    opt.alignment = (SceSize)MHGU_AOT_PAGE_SIZE;
    uid = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (SceSize)nbyte, &opt);
    if (uid < 0) {
        return aot_res(MHGU_AOT_ERR_KERNEL, (int)uid);
    }
    memset(backing, 0, sizeof(*backing));
    backing->used = 1u;
    backing->uid = (uint64_t)(int64_t)uid;
    backing->nbyte = nbyte;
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

/* The map body without locking of its own: the public wrapper below takes the bridge lock around it, and the
 * demand-backing hook reaches it through mhgu_aot_map_locked with that same lock already held. */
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

    if (aot_overlaps(guest, size) != 0) {
        return aot_res(MHGU_AOT_ERR_OVERLAP, 0);
    }
    aot_retry_pending_backings();
    bslot = backing_free_slot();
    vslot = view_free_slot();
    if (bslot < 0 || vslot < 0) {
        return aot_res(MHGU_AOT_ERR_FULL, 0); /* a full table is not a kernel failure */
    }
    result = aot_backing_alloc(bslot, nbyte, &g_backings[bslot]);
    if (result.status != MHGU_AOT_OK) {
        return result;
    }
    backing = &g_backings[bslot];
    view = &g_views[vslot];
    backing->views = 1u;
    memset(view, 0, sizeof(*view));
    view->used = 1u;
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
    return aot_finish(map_locked(guest, size, type, perm));
}

/* Exported for the demand-backing path, deliberately not declared in aot_memory.h (that header is a GAMELIB
 * hash input): the caller already holds the bridge lock (backing hook path), so this maps under that lock
 * and does NOT unlock.  The caller must fold the result with its own finish once it releases the lock. */
mhgu_aot_result mhgu_aot_map_locked(uint32_t guest, uint32_t size, uint32_t type, uint32_t perm)
{
    return map_locked(guest, size, type, perm);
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
    removed = view->size; /* the logical guest bytes this metadata commit really retires */
    memset(view, 0, sizeof(*view));
    backing->views--;
    result = aot_res(MHGU_AOT_OK, 0);
    result.bytes_completed = removed; /* kept through a final free or unlock failure */
    if (backing->views != 0u) {
        return aot_finish(result); /* alias views still hold the block; this view is committed gone */
    }
    /* 0 is a valid SceUID, so a used backing is always freed by the uid the kernel returned. */
    uid = (int)(int64_t)backing->uid;
    rc = sceKernelFreeMemBlock(uid);
    if (rc < 0) {
        /* The last view is gone but the kernel kept the block: ownership stays recorded (uid, base)
         * for shutdown to retry, the bytes_completed fact stays true, and the failure is reported
         * instead of pretending success. */
        result.status = MHGU_AOT_ERR_KERNEL;
        result.platform_error = rc;
        return aot_finish(result);
    }
    memset(backing, 0, sizeof(*backing));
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
    for (i = 0u; i < MHGU_AOT_MAX_VIEWS; i++) {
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
            memset(left, 0, sizeof(*left));
            left->used = 1u;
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
            memset(right, 0, sizeof(*right));
            right->used = 1u;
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
    aot_backing *backing;
    aot_view *source;
    aot_view *alias;
    aot_map_record *record;
    mhgu_aot_result result;
    uint64_t src_end, view_end;
    uint32_t old_guest, old_offset, old_perm, old_type;
    uint32_t need;
    int rslot, slot, rc;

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
    source = view_at(src);
    if (source == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
    }
    src_end = (uint64_t)src + (uint64_t)size;
    view_end = (uint64_t)source->guest + (uint64_t)source->size;
    if (src_end > view_end) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0)); /* the source must be one contiguous view */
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
    if ((uint64_t)source->offset + ((uint64_t)src - (uint64_t)source->guest) + (uint64_t)size >
        (uint64_t)backing->nbyte) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
    }
    rslot = aot_map_free_slot();
    if (rslot < 0) {
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0));
    }
    need = 1u; /* the destination alias view */
    if ((uint64_t)src > (uint64_t)source->guest) {
        need++;
    }
    if (src_end < view_end) {
        need++;
    }
    if (need > aot_count_free_views()) {
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0));
    }
    old_guest = source->guest;
    old_offset = source->offset;
    old_perm = source->perm;
    old_type = source->type;
    if (src > old_guest) {
        aot_view *left;

        slot = view_free_slot();
        if (slot < 0) {
            return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0)); /* preflight guarantees a slot */
        }
        left = &g_views[slot];
        memset(left, 0, sizeof(*left));
        left->used = 1u;
        left->guest = old_guest;
        left->size = src - old_guest;
        left->type = old_type;
        left->perm = old_perm;
        left->offset = old_offset;
        left->backing = source->backing;
        left->kind = AOT_VIEW_PLAIN;
        backing->views++;
    }
    source->guest = src;
    source->size = size;
    source->offset = old_offset + (src - old_guest);
    source->perm = 0u;
    source->kind = AOT_VIEW_REVOKED;
    if (src_end < view_end) {
        aot_view *right;

        slot = view_free_slot();
        if (slot < 0) {
            return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0)); /* preflight guarantees a slot */
        }
        right = &g_views[slot];
        memset(right, 0, sizeof(*right));
        right->used = 1u;
        right->guest = (uint32_t)src_end;
        right->size = (uint32_t)(view_end - src_end);
        right->type = old_type;
        right->perm = old_perm;
        right->offset = source->offset + size;
        right->backing = source->backing;
        right->kind = AOT_VIEW_PLAIN;
        backing->views++;
    }
    slot = view_free_slot();
    if (slot < 0) {
        return aot_finish(aot_res(MHGU_AOT_ERR_FULL, 0)); /* preflight guarantees a slot */
    }
    alias = &g_views[slot];
    memset(alias, 0, sizeof(*alias));
    alias->used = 1u;
    alias->guest = dst;
    alias->size = size;
    alias->type = 0xBu; /* the guest-visible region tag the original MapMemory registered */
    alias->perm = MHGU_AOT_PERM_R | MHGU_AOT_PERM_W;
    alias->offset = source->offset;
    alias->backing = source->backing;
    alias->kind = AOT_VIEW_MAP_ALIAS;
    backing->views++;
    record = &g_maps[rslot];
    memset(record, 0, sizeof(*record));
    record->used = AOT_MAP_LIVE;
    record->dst = dst;
    record->src = src;
    record->size = size;
    record->src_perm = old_perm;
    record->offset = source->offset;
    record->backing = source->backing;
    record->revokes = 1u;
    return aot_finish(aot_res(MHGU_AOT_OK, 0));
}

/* UnmapMemory: only the exact pair recorded by mhgu_aot_map_memory restores the source permission
 * and retires the destination alias.  A mismatched dst/src/size/backing offset changes nothing. */
mhgu_aot_result mhgu_aot_unmap_memory(uint32_t dst, uint32_t src, uint32_t size)
{
    aot_map_record *record;
    aot_view *alias, *revoked;
    aot_backing *backing;
    mhgu_aot_result result;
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
    if (record == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
    }
    alias = view_at(dst);
    revoked = view_at(src);
    if (alias == NULL || revoked == NULL) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
    }
    if (alias->guest != dst || alias->size != size || alias->kind != AOT_VIEW_MAP_ALIAS ||
        alias->backing != record->backing || alias->offset != record->offset) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0));
    }
    if (revoked->guest != src || revoked->size != size || revoked->kind != AOT_VIEW_REVOKED ||
        revoked->backing != record->backing || revoked->offset != record->offset ||
        revoked->perm != 0u) {
        return aot_finish(aot_res(MHGU_AOT_ERR_RANGE, 0)); /* the pair no longer matches: no restore */
    }
    if (record->revokes != 1u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = record->revokes;
        return aot_finish(result);
    }
    backing = backing_of(revoked);
    if (backing->pins != 0u) {
        result = aot_res(MHGU_AOT_ERR_BUSY, 0);
        result.detail = backing->pins;
        return aot_finish(result);
    }
    /* Commit: restore the source permission and retire the alias view.  The source view still holds
     * the backing, so no block is freed and no native UID is dropped here. */
    revoked->perm = record->src_perm;
    revoked->kind = AOT_VIEW_PLAIN;
    memset(alias, 0, sizeof(*alias));
    backing->views--;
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
        view->size = new_size; /* logical only; uid/nbyte/block stay alive */
    }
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
        if (view == NULL && g_backing_hook != NULL &&
            g_backing_hook(at, size - done).status == MHGU_AOT_OK) {
            /* The pool owner grows its own mapping here, with this same bridge lock held (the hook must not
             * take it again).  A hook that fails changes nothing: the miss stays one fail-closed RANGE. */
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
    result = aot_backing_alloc(bslot, nbyte, backing);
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
    memset(view, 0, sizeof(*view));
    view->used = 1u;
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
        record->backing < 0 || record->backing >= (int32_t)MHGU_AOT_MAX_BACKINGS) {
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

// The diagnostics that name a bridge failure are declared at the top of this file (see the includes).

_Noreturn void mhgu_aot_fatal(uint32_t guest, uint32_t width, int code, const char *op)
{
    (void)fprintf(stderr,
                  "mhgu_aot: %s failed at guest 0x%08x width %u code %d native %d (in guest function 0x%08x)\n",
                  op != NULL ? op : "?", (unsigned)guest, (unsigned)width, code, tls_platform_error,
                  (unsigned)g_dispatch_pc);
    (void)fflush(stderr);
    (void)fprintf(stderr, "[heap] guest heap handed to the game: %u bytes (0x%x)\n",
                  (unsigned)kernel_heap_size(), (unsigned)kernel_heap_size());
    // The native return addresses below are the AOT call chain: generated guest functions are ordinary C calls, so
    // each frame here is one guest function, and the addresses resolve to f_<guest address> symbols in the link map.
    // Printed only on this path, so it costs nothing while the game runs.
    // Depth >= 1 is "unsafe" in general because a frame may not have a caller this deep; that is acceptable here and
    // only here, because this function never returns (it aborts), and the addresses are the last thing that can make
    // the failure diagnosable.  The warning is suppressed locally for exactly these lines, not for the file.
    (void)fprintf(stderr, "[stack] native frames, innermost first:\n");
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wframe-address"
    (void)fprintf(stderr, "[stack]   0: %p\n", __builtin_extract_return_addr(__builtin_return_address(0)));
    (void)fprintf(stderr, "[stack]   1: %p\n", __builtin_extract_return_addr(__builtin_return_address(1)));
    (void)fprintf(stderr, "[stack]   2: %p\n", __builtin_extract_return_addr(__builtin_return_address(2)));
    (void)fprintf(stderr, "[stack]   3: %p\n", __builtin_extract_return_addr(__builtin_return_address(3)));
    (void)fprintf(stderr, "[stack]   4: %p\n", __builtin_extract_return_addr(__builtin_return_address(4)));
    (void)fprintf(stderr, "[stack]   5: %p\n", __builtin_extract_return_addr(__builtin_return_address(5)));
    (void)fprintf(stderr, "[stack]   6: %p\n", __builtin_extract_return_addr(__builtin_return_address(6)));
    (void)fprintf(stderr, "[stack]   7: %p\n", __builtin_extract_return_addr(__builtin_return_address(7)));
#pragma clang diagnostic pop
    (void)fflush(stderr);
    abort(); /* never return a zero or NULL to the game and let it run on */
}
