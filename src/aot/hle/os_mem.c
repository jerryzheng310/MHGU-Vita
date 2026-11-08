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
// What this is not: it is not a success that hides the request.  Each block is a real view of real Vita
// memory created by mhgu_aot_map in the alias region the port already advertises through GetInfo, it is
// zeroed once by the bridge, guest loads and stores reach it through the same bridge as any other
// region, and Free releases that same view.  A request that cannot be met returns a real Result and logs
// the reason with the SDK status and platform code; it never answers 0 for the address and calls it OK.
//
// Addresses come from the alias window because that is the region this port tells the game is reserved
// for this kind of memory (get_info id 2 and 3 answer ALIAS_BASE and ALIAS_SIZE), and because nothing
// else is mapped there.  Blocks are 2 MiB aligned: the caller rounds every size up to 2 MiB, and real
// hardware hands back blocks at that granularity, so the alignment is what the guest already assumes.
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
#define OS_MEM_BLOCKS 32u

typedef struct {
    uint32_t guest;  // 0 when the slot is free
    uint32_t size;   // the size the block was handed out with, kept so Free can check it
} OsMemBlock;

static OsMemBlock g_blocks[OS_MEM_BLOCKS];
static uint32_t g_next;  // the next 2 MiB-aligned candidate address, ALIAS_BASE to start
static bool g_ready;
static uint32_t g_alloced;      // bytes handed out, logged with every answer
static uint32_t g_failures;     // requests refused, so a log line never looks like the first one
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

// nn::os::AllocateMemoryBlock(u32 *out_address, u32 size)
HLE_FUNC("_ZN2nn2os19AllocateMemoryBlockEPjj", os_allocate_memory_block) {
    uint32_t out = ARG(0), request = ARG(1);
    bool overflow = false;
    uint32_t size, taken, used;
    mhgu_aot_result r;
    OsMemBlock *slot;
    pthread_mutex_lock(&g_lock);
    if (!g_ready) { g_next = ALIAS_BASE; g_ready = true; }
    if (out == 0u || request == 0u) {
        g_failures++;
        LOG("[os-mem] AllocateMemoryBlock refused: address pointer %x, requested %u bytes (failures %u)\n",
            out, request, g_failures);
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_INVALID_STATE);
        return;
    }
    size = align_up_2m(request, &overflow);
    if (overflow || size == 0u || size > ALIAS_SIZE) {
        g_failures++;
        LOG("[os-mem] AllocateMemoryBlock refused: %u bytes does not fit a block (failures %u)\n",
            request, g_failures);
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_OUT_OF_RESOURCE);
        return;
    }
    used = 0u;
    for (uint32_t k = 0; k < OS_MEM_BLOCKS; k++) used += (g_blocks[k].guest != 0u);
    slot = block_free_slot();
    if (slot == NULL || g_next > ALIAS_BASE + ALIAS_SIZE - size) {
        g_failures++;
        LOG("[os-mem] AllocateMemoryBlock refused: %u bytes asked, %u bytes of the %u byte alias window "
            "already handed out, %u of %u slots used (failures %u)\n",
            size, g_alloced, ALIAS_SIZE, used, OS_MEM_BLOCKS, g_failures);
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
    LOG("[os-mem] AllocateMemoryBlock: %u bytes asked, %u bytes at guest %x (alias total %u of %u)\n",
        request, size, taken, g_alloced, ALIAS_SIZE);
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
    LOG("[os-mem] FreeMemoryBlock: %x (%u bytes) released, alias total %u of %u\n",
        guest, slot->size, g_alloced, ALIAS_SIZE);
    slot->guest = 0u;
    slot->size = 0u;
    pthread_mutex_unlock(&g_lock);
    RET(RES_OK);
}
