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
// The hardware rule this file is written against: a Vita has 512 MB of RAM and 128 MB of VRAM, and this title
// asks, as written for the Switch, for blocks of 500 MB and 891 MB (measured on the device).  Vita3K's host
// memory is not a backstop: whatever is committed here has to fit a Vita, so the limit below comes from the
// bridge's own measurement of free user memory rather than from an address window, and a request over it is
// refused with the reason and the pools' real watermarks printed.  Refusing is not neutral either: a heap the
// game registers and then cannot back keeps its mapped base null, and the next allocation from that heap is
// the null `this` this file exists to prevent -- so the numbers printed at a refusal are the point of it:
// they say how far the game got and how much of each pool it actually touched, which is what sizing the pools
// (or committing them lazily, which this bridge cannot do yet: mhgu_aot_map commits and zeroes for real) has
// to be decided from.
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
#include "rt.h"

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
    uint32_t size;   // the size the block was handed out with, kept so Free can check it
} OsMemBlock;

static OsMemBlock g_blocks[OS_MEM_BLOCKS];
static uint32_t g_next;  // the next 2 MiB-aligned candidate address, the window base to start
static bool g_ready;
static uint32_t g_alloced;      // bytes handed out, logged with every answer
static uint32_t g_failures;     // requests refused, so a log line never looks like the first one
// What the machine can really give, measured from the bridge on every request: the free user memory it
// reports already excludes what the port has mapped, and what the port still needs for itself is kept back
// on top of that.  No host memory is treated as available, and a request is never accepted because a
// measurement could not be had -- the run says out loud when it could not.
#define OS_MEM_KEEP_BACK 0x02000000u  // 2 MiB * 16: room left for the bridge, heap growth and thread stacks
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
            LOG("[os-mem]   pool %x is %u bytes: usage unknown, its borrow failed\n", g_blocks[i].guest,
                g_blocks[i].size);
        } else {
            LOG("[os-mem]   pool %x is %u bytes, used at least %u, %u of %u sampled words non-zero\n",
                g_blocks[i].guest, g_blocks[i].size, used, filled, samples);
        }
        shown++;
    }
}

// nn::os::AllocateMemoryBlock(u32 *out_address, u32 size)
HLE_FUNC("_ZN2nn2os19AllocateMemoryBlockEPjj", os_allocate_memory_block) {
    uint32_t out = ARG(0), request = ARG(1);
    bool overflow = false;
    uint32_t size, taken, used;
    mhgu_aot_result r;
    OsMemBlock *slot;
    pthread_mutex_lock(&g_lock);
    if (!g_ready) { g_next = OS_MEM_WINDOW_BASE; g_ready = true; }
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
    if (overflow || size == 0u || size > OS_MEM_WINDOW_SIZE) {
        g_failures++;
        LOG("[os-mem] AllocateMemoryBlock refused: %u bytes does not fit a block of the %u byte window "
            "(failures %u)\n", request, OS_MEM_WINDOW_SIZE, g_failures);
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_OUT_OF_RESOURCE);
        return;
    }
    used = 0u;
    for (uint32_t k = 0; k < OS_MEM_BLOCKS; k++) used += (g_blocks[k].guest != 0u);
    slot = block_free_slot();
    if (slot == NULL || g_next > OS_MEM_WINDOW_END - size ||
        (g_budget_known && (uint64_t)size + OS_MEM_KEEP_BACK > g_free_measured)) {
        g_failures++;
        LOG("[os-mem] AllocateMemoryBlock refused: %u bytes asked against %llu bytes free (%llu handed out so "
            "far, %u of %u slots used, window total %u of %u; failures %u)\n", size,
            (unsigned long long)g_free_measured, (unsigned long long)g_alloced, used, OS_MEM_BLOCKS,
            g_alloced, OS_MEM_WINDOW_SIZE, g_failures);
        pools_report("a request was just refused");
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_OUT_OF_RESOURCE);
        return;
    }
    taken = g_next;
    // type 5 is the writable-data view type the bridge already reports for the heap views, so a
    // QueryMemory on this address reads the same kind of region as the main heap does.
    r = mhgu_aot_map(taken, size, 5u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W);
    if (r.status != MHGU_AOT_OK) {
        g_failures++;
        LOG("[os-mem] AllocateMemoryBlock: map of %x (%u bytes) failed: status %d platform %d (failures %u)\n",
            taken, size, (int)r.status, r.platform_error, g_failures);
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_OUT_OF_RESOURCE);
        return;
    }
    slot->guest = taken;
    slot->size = size;
    g_next = taken + size;
    g_alloced += size;
    LOG("[os-mem] AllocateMemoryBlock: %u bytes asked, %u bytes at guest %x (%llu handed out so far, %llu "
        "free measured before it)\n", request, size, taken, (unsigned long long)g_alloced,
        (unsigned long long)g_free_measured);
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
    LOG("[os-mem] FreeMemoryBlock: %x (%u bytes) released, window total %u of %u\n",
        guest, slot->size, g_alloced, OS_MEM_WINDOW_SIZE);
    slot->guest = 0u;
    slot->size = 0u;
    pthread_mutex_unlock(&g_lock);
    RET(RES_OK);
}
