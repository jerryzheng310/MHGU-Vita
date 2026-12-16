#ifndef MHGU_AOT_OS_MEM_H
#define MHGU_AOT_OS_MEM_H

#include "aot_memory.h"

/* One heap and up to 32 nn::os address ranges. All ownership and backing
 * transitions are serialized by the Vita memory bridge. */
mhgu_aot_result mhgu_aot_resize_range(uint32_t base, uint32_t before, uint32_t after);

void mhgu_aot_graphics_range(uint32_t base, uint32_t size);
uint32_t mhgu_aot_cache_literals(uint32_t base, uint32_t size, const char *path,
                                 uint32_t file_offset, uint32_t payload);
/* Compact unshared pool blocks, returning physical USER_RW bytes freed. */
uint32_t mhgu_aot_compact_pools(void);
/* Return net bytes saved after moving compressed graphics data to USER_RW. */
uint32_t mhgu_aot_trim_graphics(void);
uint32_t mhgu_aot_discard_scratch(uint32_t base, uint32_t bytes);
/* A transfer or output buffer needs physical storage across all views.
 * Only the owner of an existing reservation can service a missing page.
 * The byte read is non-destructive. Recheck the resulting permissions. */
static inline mhgu_aot_result mhgu_aot_prepare_view(uint32_t at, mhgu_aot_region_info *info)
{
    mhgu_aot_result r = mhgu_aot_query(at, info);
    if (r.status == MHGU_AOT_ERR_RANGE) {
        uint8_t byte;
        r = mhgu_aot_read(at, 1u, &byte);
        if (r.status == MHGU_AOT_OK) r = mhgu_aot_query(at, info);
    }
    return r;
}

void mhgu_os_mem_pools(const char *why);

#endif  // MHGU_AOT_OS_MEM_H
