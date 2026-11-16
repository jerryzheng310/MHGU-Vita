// nn::os memory blocks -- the host implementation of the two imports the game's heap manager calls.
//
// Why these two symbols are implemented here instead of letting the recompiled SDK run them:
// main.nso imports _ZN2nn2os19AllocateMemoryBlockEPjj (and its Free).  Inside sdk.nso that call reaches
// nn::os::detail::MemoryHeapManager::AllocateFromHeap, which asks the system for a block of physical
// memory: a pmm/pmm:u allocation plus svcMapPhysicalMemory for the returned handle.  This port has no
// physical-memory backend (kernel.c answers 0x2C MapPhysicalMemory with a real refusal, because Vita
// gives no such handle), so every block request came back as "no memory".  That is the failure this file
// removes: the game's own heap object is constructed and registered, but its mapped base stays null, so
// its first Allocate answers 0 and the next constructor runs with this == 0 (device log: a fatal store
// to guest 0x00000000 from the constructor reached from guest 0x00a6b40c).
//
// What this is not: it is not a success that hides the request.  Each block is a real view of memory the
// bridge really owns, created by mhgu_aot_map, zeroed once by it, reached by guest loads and stores through
// the same bridge as any other region, and released by Free.  A request that cannot be met returns a real
// Result and logs the reason with the SDK status and platform code; it never answers 0 for the address and
// calls it OK.
//
// The hardware rule this file is written against: a Vita gives this title 256 MB of main memory (measured:
// 232.6 MB free at start, read out of a device crash dump's BUDGET_INFO), and this title asks, as written for
// the Switch, for blocks of 524288000, 891289600 and 67108864 bytes -- 500, 850 and 64 MiB exactly.  Those are
// hard-coded constants of the game, not figures it derived from GetInfo, so nothing the port reports can talk
// it into asking for less, and Vita3K's host memory is not a backstop either.  The rule implemented here is
// therefore "the game's allocation succeeds": a request bigger than the machine is granted as much as is
// committable right now rather than refused, because refusing is not neutral -- a heap the game registers and
// cannot back keeps its mapped base null, and the next allocation from that heap is the null `this` this file
// exists to prevent.
//
// A short grant stays honest in two ways.  The log prints the requested and the mapped size together and says
// so whenever they differ; nothing is reported as the size the game asked for.  And every pool is followed by
// an unmapped guard gap, so a game that writes past what exists faults at a stated address instead of quietly
// corrupting the neighbouring pool -- and that fault address is the measurement of how much of its reservoir
// the game really uses, which is the number that decides whether the reservoir may stay small.  Refusal
// survives only as the last safety net: a request that cannot be given even one 2 MiB page.
//
// Blocks come from the gap between the guest heap and the alias window, the only such gap: nothing is mapped
// between the heap views (the heap reached 0x14000000 of the 0xA8000000 HEAP_MAX *logical* extent) and the
// alias region the port advertises through GetInfo, and the bridge refuses a map onto an existing view, so a
// later heap growth that reached this range would show up as a logged refusal rather than corruption.  That
// range is address space only; the commit budget, not the range, is what binds.  Blocks are 2 MiB aligned:
// the caller rounds every size up to 2 MiB, and real hardware hands back blocks at that granularity, so this
// is what the guest assumes.
#include <stdint.h>
#include <pthread.h>

#include "aot_memory.h"
#include "hle.h"
#include "kernel.h"
#include "os_mem.h"
#include "rt.h"

// The demand-backing entry points, mirrored from src/platform/vita/aot_memory.c.  They are not declared in
// aot_memory.h because that header is a GAMELIB_SRCS hash input for the generated game code: adding to it
// would change the archive this port links against.  The typedef has the same shape as the one beside the
// bridge lock; the hook runs with the bridge lock held, so it may only grow a mapping through the locked
// entry point below.
typedef mhgu_aot_result (*mhgu_aot_backing_hook_fn)(uint32_t guest, uint32_t need);
extern void mhgu_aot_set_backing_hook(mhgu_aot_backing_hook_fn fn);
extern mhgu_aot_result mhgu_aot_map_locked(uint32_t guest, uint32_t size, uint32_t type, uint32_t perm);

// The kernel's own "no resource" answer, so a refused block reads like the refusal the game gets from
// SetHeapSize when the heap really is full (kernel.c calls the same value R_OUT_OF_RESOURCE).
#define OS_MEM_OUT_OF_RESOURCE MAKE_RESULT(7, 30)
#define OS_MEM_INVALID_STATE MAKE_RESULT(7, 34)

#define OS_MEM_BLOCK_ALIGN 0x00200000u  // 2 MiB, the granularity the guest rounds its sizes to
#define OS_MEM_WINDOW_BASE 0x20000000u  // above the modules, the HLE stubs, TLS and the heap as far as it grew
#define OS_MEM_WINDOW_END ALIAS_BASE    // the alias window is the game's to ask for; this file never takes it
#define OS_MEM_WINDOW_SIZE (OS_MEM_WINDOW_END - OS_MEM_WINDOW_BASE)
#define OS_MEM_BLOCKS 32u

typedef struct {
    uint32_t guest;  // 0 when the slot is free
    uint32_t size;   // the bytes really mapped: a write past guest + size faults in the guard gap
    uint32_t asked;  // the size the game asked for, so the difference is never lost from the log
} OsMemBlock;

static OsMemBlock g_blocks[OS_MEM_BLOCKS];
static uint32_t g_next;  // the next 2 MiB-aligned candidate address, the window base to start
static bool g_ready;
static uint32_t g_alloced;      // bytes handed out, logged with every answer
static uint32_t g_reserved;     // window VA reserved (aligned request + guard); a Free never rewinds it
static uint32_t g_failures;     // requests refused, so a log line never looks like the first one
// What the machine can really give, measured from the bridge on every request: the free user memory it
// reports already excludes what the port has mapped, and what the port still needs for itself is kept back
// on top of that.  No host memory is treated as available, and a request is never accepted because a
// measurement could not be had -- the run says out loud when it could not.
/* What is held back from the measured free figure before anything is grantable.  It was 32 MiB, and the
   first run with short grants showed that reserve is what bound: "14680064 bytes asked, 0 grantable against
   35774464 bytes free" -- 2,220,032 committable, half of it 1,110,016, rounded down to a page, zero.  The
   machine had the memory; the reserve refused it.  The reserve only has to cover what THIS port allocates
   for itself (bridge bookkeeping, its own buffers, its stacks): the game's code and .bss are already out of
   the free figure the kernel reports, so they are not covered here and never were.  If the port ever runs
   out, it shows up as an honest map failure in its own log line, not as silent corruption. */
#define OS_MEM_KEEP_BACK 0x00800000u  // 8 MiB, four 2 MiB pages: the port's own allocations only
// What one pool may take of what is committable right now.  Halved per pool: the first request gets half, the
// next a quarter, and so on, so no single request can empty the machine for the ones after it while every pool
// is given something while a page of budget is left.  This is the one constant to raise once the watermarks
// say which pool needs more; it is not tuned on a guess about the game.
#define OS_MEM_SHARE_SHIFT 1u
// Address space left unmapped after every pool.  A store past the end of a short grant lands here and faults
// at a stated address; four pages of it means a run has to overshoot by 4 MiB before it could reach anything.
#define OS_MEM_GUARD 0x00400000u
static uint64_t g_commit_budget;      // free less the keep-back, as of the measurement in g_free_measured
static uint64_t g_free_measured;      // the free user memory the bridge reported, printed with every refusal
static bool g_budget_known;           // false when the query failed: nothing is enforced, and that is said
static bool g_budget_logged;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t align_up_2m(uint32_t v, bool *overflow) {
    uint32_t add = OS_MEM_BLOCK_ALIGN - 1u;
    *overflow = (v > UINT32_MAX - add);
    return (v + add) & ~add;
}

// The slot that holds this exact address, or NULL.  An address the game never got from us is not ours to
// unmap: answering OK for one would hide a guest bookkeeping bug.
static OsMemBlock *block_find(uint32_t guest) {
    for (uint32_t i = 0; i < OS_MEM_BLOCKS; i++)
        if (g_blocks[i].guest == guest) return &g_blocks[i];
    return NULL;
}

static OsMemBlock *block_free_slot(void) {
    for (uint32_t i = 0; i < OS_MEM_BLOCKS; i++)
        if (g_blocks[i].guest == 0u) return &g_blocks[i];
    return NULL;
}

// How much of a live block the game has really used, as far as a sample can show it: the highest 64 KiB
// region holding a non-zero word, and how many of the sampled words are non-zero.  Sampling one word per
// 1 KiB is a lower bound on both numbers (a region the game filled with zeros reads as unused), which is why
// the fill count travels with the mark: a pool the game memset when it created it shows a full fill, a pool
// whose head it only touches shows a few percent, and that difference is exactly what decides whether
// committing a pool's pages on first touch saves anything at all.  The scan borrows the block through the
// bridge, so it never assumes a host pointer into guest memory.
static void block_watermark(const OsMemBlock *b, uint32_t *out_used, uint32_t *out_samples,
                            uint32_t *out_filled) {
    mhgu_aot_borrow *borrow = NULL;
    void *base = NULL;
    uint32_t region;
    *out_used = 0u;
    *out_samples = 0u;
    *out_filled = 0u;
    if (mhgu_aot_borrow_open(b->guest, b->size, MHGU_AOT_PERM_R, &borrow, &base).status != MHGU_AOT_OK) {
        *out_used = 0xffffffffu;  // reported as "unknown" by the caller
        return;
    }
    for (region = 0; region < b->size; region += 0x10000u) {
        uint32_t off;
        bool touched = false;
        for (off = 0; off < 0x10000u; off += 0x400u) {
            (*out_samples)++;
            if (*(const volatile uint32_t *)((const uint8_t *)base + region + off) != 0u) {
                (*out_filled)++;
                touched = true;
            }
        }
        if (touched) *out_used = region + 0x10000u;
    }
    if (mhgu_aot_borrow_close(&borrow).status != MHGU_AOT_OK) {
        LOG("[os-mem] watermark borrow of %x closed badly; its numbers may be short\n", b->guest);
    }
}

// The live pools and what each has been used for, at the moments that can decide something: a refusal (the
// pools have to be sized) and every eighth pool handed out (so the working set's growth is visible rather
// than one instant of it).  Eight pools is the cap: this is a console line per pool on a handheld, not a
// dump, and a capped report says so rather than looking complete.
static void pools_report(const char *why) {
    uint32_t i, shown = 0u;
    LOG("[os-mem] pool usage (%s):\n", why);
    for (i = 0; i < OS_MEM_BLOCKS && shown < 8u; i++) {
        uint32_t used, samples, filled;
        if (g_blocks[i].guest == 0u) continue;
        block_watermark(&g_blocks[i], &used, &samples, &filled);
        if (used == 0xffffffffu) {
            LOG("[os-mem]   pool %x has %u bytes mapped (the game asked for %u): usage unknown, its borrow "
                "failed\n", g_blocks[i].guest, g_blocks[i].size, g_blocks[i].asked);
        } else {
            LOG("[os-mem]   pool %x has %u bytes mapped (the game asked for %u), used at least %u, %u of %u "
                "sampled words non-zero\n", g_blocks[i].guest, g_blocks[i].size, g_blocks[i].asked, used,
                filled, samples);
        }
        shown++;
    }
    /* The heap line, in every pool report: it is the one allocation with no watermark of its own, the one
       the crash chain never inspects, and the number that decides the heap/pool rebalance.  SetHeapSize is
       request-or-fail -- the game records 192 MB whatever is mapped -- so only this sample can say how much
       of the grant is real.  Same sampling as the pools: one word per 1 KiB, a lower bound on both numbers. */
    {
        uint32_t hsize = kernel_heap_size();
        if (hsize >= OS_MEM_BLOCK_ALIGN) {
            OsMemBlock heap_view = { HEAP_BASE, hsize, 0u };
            uint32_t used, samples, filled;
            block_watermark(&heap_view, &used, &samples, &filled);
            if (used == 0xffffffffu) {
                LOG("[os-mem]   heap %x is %u bytes: usage unknown, its borrow failed\n", HEAP_BASE, hsize);
            } else {
                LOG("[os-mem]   heap %x is %u bytes (the game records more), used at least %u, %u of %u "
                    "sampled words non-zero\n", HEAP_BASE, hsize, used, filled, samples);
            }
        }
    }
}

// The pool report at a moment chosen outside this file; os_mem.h says why that moment matters and why nothing
// calls it yet.  pools_report does not lock: every caller inside this file already holds g_lock.
void mhgu_os_mem_pools(const char *why) {
    pthread_mutex_lock(&g_lock);
    pools_report(why);
    pthread_mutex_unlock(&g_lock);
}

// Grows the pool that owns `at` so the guest copy that missed can continue.  The bridge calls this with its
// own lock held and NOT with g_lock: the slot fields below are read without that lock.  That race was
// analyzed accepted -- a slot is published before any thread can hold its address, growth touches only its
// own slot, and the window placement stays under g_lock.  The bridge's query_budget takes the bridge lock
// itself, so it cannot be measured from here; the native allocation attempt below is the honest judge.
static mhgu_aot_result os_mem_backing_hook(uint32_t at, uint32_t need) {
    OsMemBlock *slot = NULL;
    mhgu_aot_result r = { MHGU_AOT_ERR_RANGE, 0, 0u, 0u };  // no slot or no room: today's fail-closed RANGE
    uint32_t asked_aligned = 0u;
    uint64_t want, target64;
    uint32_t target, chunk;
    bool overflow;

    for (uint32_t i = 0; i < OS_MEM_BLOCKS; i++) {
        OsMemBlock *b = &g_blocks[i];
        if (b->guest == 0u) continue;  // a free slot's guest is 0 and is never a pool address
        asked_aligned = align_up_2m(b->asked, &overflow);
        if (overflow) asked_aligned = UINT32_MAX;  // the same clamp the allocate entry point uses
        if ((uint64_t)b->guest + (uint64_t)b->size <= (uint64_t)at &&
            (uint64_t)at < (uint64_t)b->guest + (uint64_t)asked_aligned) {
            slot = b;
            break;
        }
    }
    if (slot == NULL) return r;
    // Pool-relative on purpose: the window starts at OS_MEM_WINDOW_BASE, so an absolute at + need would
    // always clamp to the whole asked span and turn the first miss into one pool-sized allocation.  The
    // requested end offset is rounded up to the 2 MiB step and then at least doubled from what is mapped.
    want = ((uint64_t)at - (uint64_t)slot->guest + (uint64_t)need + (OS_MEM_BLOCK_ALIGN - 1u)) &
           ~(uint64_t)(OS_MEM_BLOCK_ALIGN - 1u);
    if (want > (uint64_t)asked_aligned) want = (uint64_t)asked_aligned;
    target64 = (uint64_t)slot->size * 2u;
    if (target64 < want) target64 = want;
    if (target64 > (uint64_t)asked_aligned) target64 = (uint64_t)asked_aligned;
    if (target64 <= (uint64_t)slot->size) return r;  // backed as far as it asked: no room to grow
    target = (uint32_t)target64;
    chunk = target - slot->size;
    r = mhgu_aot_map_locked(slot->guest + slot->size, chunk, 5u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W);
    if (r.status != MHGU_AOT_OK) {
        LOG("[os-mem] demand backing: pool %x +%u bytes failed: status %d platform %d\n", slot->guest,
            chunk, (int)r.status, r.platform_error);
        return r;  // the real status; the copy path still reports its own fail-closed RANGE
    }
    slot->size = target;
    g_alloced += chunk;
    LOG("[os-mem] demand backing: pool %x +%u bytes (now %u of %u asked)\n", slot->guest, chunk, slot->size,
        slot->asked);
    return r;
}

// nn::os::AllocateMemoryBlock(u32 *out_address, u32 size)
HLE_FUNC("_ZN2nn2os19AllocateMemoryBlockEPjj", os_allocate_memory_block) {
    uint32_t out = ARG(0), request = ARG(1);
    bool overflow = false;
    uint32_t size, grant, taken, used;
    mhgu_aot_result r;
    OsMemBlock *slot;
    pthread_mutex_lock(&g_lock);
    if (!g_ready) {
        g_next = OS_MEM_WINDOW_BASE;
        g_ready = true;
        /* Registered on the first Allocate, before any pool address leaves this call: from then on a copy
           that misses inside a pool can ask the bridge to back more of that same pool. */
        mhgu_aot_set_backing_hook(os_mem_backing_hook);
    }
    /* The bridge's free figure already excludes everything it has mapped, so each request is checked against
       the memory measured right now.  Striking one budget at the first request went wrong on the device: by
       then the game's own 192 MB heap and its loaded modules had taken the pool, the measurement came back
       at or under the keep-back, a budget of zero read as "no limit", and the port handed out 1090519040
       bytes on a 512 MB machine without saying so.  One syscall per request is nothing next to the mapping
       that follows it. */
    {
        mhgu_aot_budget b;
        mhgu_aot_result q = mhgu_aot_query_budget(&b);

        g_budget_known = q.status == MHGU_AOT_OK;
        g_free_measured = g_budget_known ? b.user_rw : 0ull;
        g_commit_budget = (g_budget_known && b.user_rw > OS_MEM_KEEP_BACK) ? b.user_rw - OS_MEM_KEEP_BACK
                                                                           : 0ull;
        if (!g_budget_logged || !g_budget_known) {
            g_budget_logged = true;
            LOG("[os-mem] %llu bytes of user memory free now, %llu of them committable, %u kept back for the "
                "port, %u bytes asked (a Vita has 512 MB of RAM and host memory is not borrowed): %s\n",
                (unsigned long long)g_free_measured, (unsigned long long)g_commit_budget, OS_MEM_KEEP_BACK,
                request,
                g_budget_known ? "measured from the kernel, not assumed by the port"
                               : "BUDGET UNKNOWN, nothing enforced: the query failed, so this run cannot "
                                 "claim it fits a Vita");
        }
    }
    if (out == 0u || request == 0u) {
        g_failures++;
        LOG("[os-mem] AllocateMemoryBlock refused: address pointer %x, requested %u bytes (failures %u)\n",
            out, request, g_failures);
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_INVALID_STATE);
        return;
    }
    size = align_up_2m(request, &overflow);
    if (overflow) size = UINT32_MAX;  // more than a 32-bit window holds: grant the largest share that fits
    used = 0u;
    for (uint32_t k = 0; k < OS_MEM_BLOCKS; k++) used += (g_blocks[k].guest != 0u);
    /* Grant, do not refuse (see the file header): one pool takes at most its share of what is committable now.
       When the budget could not be measured nothing is clamped, as before, and that run already said out loud
       that it cannot claim to fit a Vita. */
    grant = size;
    if (g_budget_known) {
        uint64_t share = (g_commit_budget >> OS_MEM_SHARE_SHIFT) & ~(uint64_t)(OS_MEM_BLOCK_ALIGN - 1u);
        if (grant > share) grant = (uint32_t)(share > UINT32_MAX ? UINT32_MAX : share);
    }
    grant &= ~(uint32_t)(OS_MEM_BLOCK_ALIGN - 1u);
    /* The page floor: a share that rounds below one page still gets one page while the machine measures a
       page free.  v50 closed the causal chain on exactly this case: the crash container's backing pool asks
       500 MB, the half-share of the 2.2 MB left rounds to zero, the refusal stores a null table pointer and
       the game dies on it.  The floor may dip below the keep-back for this one page -- the keep-back still
       shapes the share, it no longer gates the floor -- because a pool with a real (if tiny) backing is a
       measurable run while a refused one is a dead one.  The safety net below now means what it says:
       measured free below one page, nothing left at all. */
    if (grant == 0u && g_budget_known && g_free_measured >= OS_MEM_BLOCK_ALIGN)
        grant = OS_MEM_BLOCK_ALIGN;
    slot = block_free_slot();
    if (grant == 0u || slot == NULL ||
        (uint64_t)g_next + (uint64_t)size + OS_MEM_GUARD > (uint64_t)OS_MEM_WINDOW_END) {
        g_failures++;
        LOG("[os-mem] AllocateMemoryBlock refused (last safety net): %u bytes asked, %u grantable against "
            "%llu bytes free (%llu handed out so far, %llu reserved, %u of %u slots used, window total %u of "
            "%u; failures %u)\n",
            request, grant, (unsigned long long)g_free_measured, (unsigned long long)g_alloced,
            (unsigned long long)g_reserved, used, OS_MEM_BLOCKS, g_alloced, OS_MEM_WINDOW_SIZE, g_failures);
        pools_report("a request was just refused");
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_OUT_OF_RESOURCE);
        return;
    }
    taken = g_next;
    // type 5 is the writable-data view type the bridge already reports for the heap views, so a
    // QueryMemory on this address reads the same kind of region as the main heap does.
    r = mhgu_aot_map(taken, grant, 5u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W);
    if (r.status != MHGU_AOT_OK) {
        g_failures++;
        LOG("[os-mem] AllocateMemoryBlock: map of %x (%u bytes) failed: status %d platform %d (failures %u)\n",
            taken, grant, (int)r.status, r.platform_error, g_failures);
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_OUT_OF_RESOURCE);
        return;
    }
    slot->guest = taken;
    slot->size = grant;
    slot->asked = request;
    // Reserve the full aligned request, not the short grant: the room above the grant is this pool's own
    // demand-backing span, and the guard gap sits after it (address space only, it is never mapped).
    g_next = taken + size + OS_MEM_GUARD;
    g_alloced += grant;
    g_reserved += size + OS_MEM_GUARD;
    if (grant < size) {
        LOG("[os-mem] AllocateMemoryBlock SHORT GRANT: %u bytes asked, %u mapped at guest %x.  The room above "
            "the grant stays this pool's demand-backing span: a write there grows the pool (one logged step at "
            "a time, bounded by the aligned ask), and only a write past %x + %u reaches the guard gap and fails "
            "closed; the backing lines measure how much of the reservoir it uses (%llu handed out so far, %llu "
            "free measured before it)\n", request, grant, taken, taken, size,
            (unsigned long long)g_alloced, (unsigned long long)g_free_measured);
        pools_report("a pool was granted short");
    } else {
        LOG("[os-mem] AllocateMemoryBlock: %u bytes asked, %u mapped at guest %x (%llu handed out so far, %llu "
            "free measured before it)\n", request, grant, taken, (unsigned long long)g_alloced,
            (unsigned long long)g_free_measured);
    }
    if (((used + 1u) % 8u) == 0u) pools_report("every eighth pool");
    pthread_mutex_unlock(&g_lock);
    {  // The address goes back through the bridge, not a host pointer: the guest owns only this word.
        mhgu_aot_result w = mhgu_aot_write(out, 4u, &taken);
        if (w.status != MHGU_AOT_OK) {
            LOG("[os-mem] AllocateMemoryBlock: writing the address to %x failed: status %d platform %d\n",
                out, (int)w.status, w.platform_error);
            RET(OS_MEM_INVALID_STATE);
            return;
        }
    }
    RET(RES_OK);
}

// nn::os::FreeMemoryBlock(u32 address, u32 size)
HLE_FUNC("_ZN2nn2os15FreeMemoryBlockEjj", os_free_memory_block) {
    uint32_t guest = ARG(0), size = ARG(1);
    OsMemBlock *slot;
    mhgu_aot_result r;
    pthread_mutex_lock(&g_lock);
    slot = block_find(guest);
    if (slot == NULL) {
        g_failures++;
        LOG("[os-mem] FreeMemoryBlock refused: %x was never handed out (failures %u)\n", guest, g_failures);
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_INVALID_STATE);
        return;
    }
    if (size != 0u && size != slot->size) {
        LOG("[os-mem] FreeMemoryBlock: %x was given as %u bytes, %u asked: releasing the whole block\n",
            guest, slot->size, size);
    }
    r = mhgu_aot_unmap(guest);
    if (r.status != MHGU_AOT_OK) {
        LOG("[os-mem] FreeMemoryBlock: unmap of %x failed: status %d platform %d\n",
            guest, (int)r.status, r.platform_error);
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_INVALID_STATE);
        return;
    }
    g_alloced -= slot->size;
    LOG("[os-mem] FreeMemoryBlock: %x released, %u bytes mapped (%u asked for it, window total %u of %u)\n",
        guest, slot->size, slot->asked, g_alloced, OS_MEM_WINDOW_SIZE);
    slot->guest = 0u;
    slot->size = 0u;
    slot->asked = 0u;
    pthread_mutex_unlock(&g_lock);
    RET(RES_OK);
}
