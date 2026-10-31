#include "guest_map.h"

#include <string.h>

gr_status gr_guest_thumb_split(uint32_t addr, uint32_t *aligned, int *is_thumb)
{
    if (aligned == NULL || is_thumb == NULL) {
        return GR_E_INVALID_ARG;
    }
    *is_thumb = (int)(addr & 1u);
    *aligned = addr & ~1u;
    return GR_OK;
}

void gr_map_init(gr_map *map)
{
    size_t i;

    if (map == NULL) {
        return;
    }
    map->count = 0u;
    for (i = 0; i < GR_MAP_MAX_REGIONS; ++i) {
        map->regions[i].name[0] = '\0';
        map->regions[i].kind = GR_REGION_SYNTHETIC;
        map->regions[i].va = 0u;
        map->regions[i].len = 0u;
        map->regions[i].host = NULL;
    }
}

/* True when [a, a+alen) and [b, b+blen) share at least one byte.
 *
 * Endpoints are computed in 64 bits on purpose.  In 32-bit arithmetic a range
 * that ends exactly at 2^32 wraps its end to 0, so a duplicate registration of
 * the last byte of the address space (va=0xFFFFFFFF,len=1) compared as
 * non-overlapping and was accepted twice; two overlapping high-end ranges had
 * the same blind spot.  Callers still reject a range that wraps (va+len >
 * 2^32) before getting here, so every endpoint below is <= 2^32 and exact. */
static int ranges_overlap(uint32_t a, uint32_t alen, uint32_t b, uint32_t blen)
{
    uint64_t a_end = (uint64_t)a + (uint64_t)alen;
    uint64_t b_end = (uint64_t)b + (uint64_t)blen;

    return ((uint64_t)a < b_end) && ((uint64_t)b < a_end);
}

gr_status gr_map_add(gr_map *map, const char *name, gr_region_kind kind, uint32_t va, uint32_t len,
                     const uint8_t *host)
{
    gr_region *slot;
    size_t i;

    if (map == NULL || name == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (len == 0u) {
        return GR_E_MAP_INVALID;
    }
    /* Reject 32-bit address wrap: va+len must stay inside the address space. */
    if (va > (uint32_t)(0xFFFFFFFFu - len) + 1u) {
        return GR_E_MAP_WRAP;
    }
    if (map->count >= GR_MAP_MAX_REGIONS) {
        return GR_E_MAP_INVALID;
    }
    for (i = 0; i < map->count; ++i) {
        const gr_region *other = &map->regions[i];
        if (ranges_overlap(va, len, other->va, other->len)) {
            return GR_E_MAP_OVERLAP;
        }
    }

    slot = &map->regions[map->count];
    /* Name is a diagnostic label only; truncation is safe and explicit. */
    strncpy(slot->name, name, sizeof(slot->name) - 1u);
    slot->name[sizeof(slot->name) - 1u] = '\0';
    slot->kind = kind;
    slot->va = va;
    slot->len = len;
    slot->host = host;
    map->count += 1u;
    return GR_OK;
}

gr_status gr_map_span(const gr_map *map, uint32_t va, uint32_t len, const uint8_t **host)
{
    size_t i;

    if (map == NULL || host == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (len == 0u) {
        return GR_E_MAP_INVALID;
    }
    if (va > (uint32_t)(0xFFFFFFFFu - len) + 1u) {
        return GR_E_MAP_WRAP;
    }
    for (i = 0; i < map->count; ++i) {
        const gr_region *region = &map->regions[i];
        uint32_t offset;

        if (va < region->va) {
            continue;
        }
        offset = va - region->va;
        if (offset >= region->len) {
            continue;
        }
        if (len > region->len - offset) {
            return GR_E_MAP_UNMAPPED; /* straddles the end of this region */
        }
        if (region->host == NULL) {
            return GR_E_MAP_UNMAPPED; /* declared but not backed this round */
        }
        *host = region->host + offset;
        return GR_OK;
    }
    return GR_E_MAP_UNMAPPED;
}

gr_status gr_map_read_u8(const gr_map *map, uint32_t va, uint8_t *out)
{
    const uint8_t *host = NULL;
    gr_status status;

    if (out == NULL) {
        return GR_E_INVALID_ARG;
    }
    status = gr_map_span(map, va, 1u, &host);
    if (status != GR_OK) {
        return status;
    }
    *out = host[0];
    return GR_OK;
}

gr_status gr_map_read_u16(const gr_map *map, uint32_t va, uint16_t *out)
{
    const uint8_t *host = NULL;
    gr_status status;

    if (out == NULL) {
        return GR_E_INVALID_ARG;
    }
    status = gr_map_span(map, va, 2u, &host);
    if (status != GR_OK) {
        return status;
    }
    /* CTR/ARM11 data accesses in this runtime are little-endian. */
    *out = (uint16_t)((uint16_t)host[0] | ((uint16_t)host[1] << 8));
    return GR_OK;
}

gr_status gr_map_read_u32(const gr_map *map, uint32_t va, uint32_t *out)
{
    const uint8_t *host = NULL;
    gr_status status;

    if (out == NULL) {
        return GR_E_INVALID_ARG;
    }
    status = gr_map_span(map, va, 4u, &host);
    if (status != GR_OK) {
        return status;
    }
    *out = ((uint32_t)host[0]) | ((uint32_t)host[1] << 8) | ((uint32_t)host[2] << 16) |
           ((uint32_t)host[3] << 24);
    return GR_OK;
}

size_t gr_map_mapped_count(const gr_map *map)
{
    size_t i;
    size_t mapped = 0u;

    if (map == NULL) {
        return 0u;
    }
    for (i = 0; i < map->count; ++i) {
        if (map->regions[i].host != NULL) {
            mapped += 1u;
        }
    }
    return mapped;
}
