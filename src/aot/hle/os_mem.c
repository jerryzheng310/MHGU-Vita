// nn::os retains the Switch block alignment and a guard gap between
// allocations. The bridge commits Vita pages on access, including for an
// alias stack whose source has not yet been touched.
#include <stdint.h>
#include <pthread.h>

#include "aot_memory.h"
#include "hle.h"
#include "kernel.h"
#include "os_mem.h"
#include "rt.h"

// The kernel's own "no resource" answer, so a refused block reads like the refusal the game gets from
// SetHeapSize when the heap really is full (kernel.c calls the same value R_OUT_OF_RESOURCE).
#define OS_MEM_OUT_OF_RESOURCE MAKE_RESULT(7, 30)
#define OS_MEM_INVALID_STATE MAKE_RESULT(7, 34)

#define OS_MEM_BLOCK_ALIGN 0x00200000u  // 2 MiB, the granularity the guest rounds its sizes to
#define OS_MEM_WINDOW_BASE 0x20000000u  // above the modules, the HLE stubs, TLS and the heap as far as it grew
#define OS_MEM_WINDOW_END ALIAS_BASE    // the alias window is the game's to ask for; this file never takes it
#define OS_MEM_GUARD 0x00400000u  // unmapped gap after every reservation
#define OS_MEM_BLOCKS 32u

typedef struct {
    uint32_t guest;  // 0 when the slot is free
    uint32_t size;   // aligned guest reservation
    uint32_t asked;
} OsMemBlock;

static OsMemBlock g_blocks[OS_MEM_BLOCKS];
static uint32_t g_next = OS_MEM_WINDOW_BASE;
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

void mhgu_os_mem_pools(const char *why) {
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < OS_MEM_BLOCKS; i++) {
        const OsMemBlock *b = &g_blocks[i];
        if (b->guest) LOG("[os-mem] %s: VA %x +%u requested %u\n", why, b->guest, b->size, b->asked);
    }
    pthread_mutex_unlock(&g_lock);
}

HLE_FUNC("_ZN2nn2os19AllocateMemoryBlockEPjj", os_allocate_memory_block) {
    uint32_t out = ARG(0), request = ARG(1);
    bool overflow;
    uint32_t size = align_up_2m(request, &overflow);
    if (!out || !request) { RET(OS_MEM_INVALID_STATE); return; }
    pthread_mutex_lock(&g_lock);
    OsMemBlock *slot = block_free_slot();
    uint32_t base = g_next;
    if (!slot || overflow || (uint64_t)base + size + OS_MEM_GUARD > OS_MEM_WINDOW_END) {
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_OUT_OF_RESOURCE);
        return;
    }
    mhgu_aot_result r = mhgu_aot_resize_range(base, 0u, size);
    if (r.status != MHGU_AOT_OK) {
        LOG("[os-mem] reserve %x +%u failed status %d platform %d\n", base, size,
            (int)r.status, r.platform_error);
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_OUT_OF_RESOURCE);
        return;
    }
    *slot = (OsMemBlock){base, size, request};
    g_next = base + size + OS_MEM_GUARD;
    r = mhgu_aot_write(out, sizeof base, &base);
    if (r.status != MHGU_AOT_OK) {
        if (mhgu_aot_resize_range(base, size, 0u).status == MHGU_AOT_OK) {
            *slot = (OsMemBlock){0};
            g_next = base;
        }
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_INVALID_STATE);
        return;
    }
    pthread_mutex_unlock(&g_lock);
    RET(RES_OK);
}

// nn::os::FreeMemoryBlock(u32 address, u32 size)
HLE_FUNC("_ZN2nn2os15FreeMemoryBlockEjj", os_free_memory_block) {
    uint32_t guest = ARG(0), size = ARG(1);
    OsMemBlock *slot;
    mhgu_aot_result r;
    pthread_mutex_lock(&g_lock);
    slot = block_find(guest);
    if (!slot || !guest || (size && size != slot->asked && size != slot->size)) {
        pthread_mutex_unlock(&g_lock);
        RET(OS_MEM_INVALID_STATE);
        return;
    }
    r = mhgu_aot_resize_range(guest, slot->size, 0u);
    if (r.status == MHGU_AOT_OK) {
        if (guest + slot->size + OS_MEM_GUARD == g_next) g_next = guest;
        *slot = (OsMemBlock){0};
    } else {
        LOG("[os-mem] release %x failed status %d platform %d\n", guest, (int)r.status, r.platform_error);
    }
    pthread_mutex_unlock(&g_lock);
    RET(r.status == MHGU_AOT_OK ? RES_OK : OS_MEM_INVALID_STATE);
}
