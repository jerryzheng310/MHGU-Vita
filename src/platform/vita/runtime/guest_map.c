#include "guest_map.h"

#include <string.h>

/* Refusal statuses used below (GR_E_MAP_READONLY / GR_E_MAP_UNKNOWN) are
 * declared in runtime.h, which guest_map.h includes. */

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
        map->regions[i].whost = NULL;
        map->regions[i].known_mode = (uint8_t)GR_KNOWN_UNTRACKED;
        map->regions[i].known = NULL;
        map->regions[i].granule = 0u;
        map->regions[i].epoch = NULL;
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

static gr_status add_region(gr_map *map, const char *name, gr_region_kind kind, uint32_t va, uint32_t len,
                            const uint8_t *host, uint8_t *whost, uint8_t known_mode, uint8_t *known,
                            uint32_t granule, uint32_t *epoch)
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
    slot->whost = whost;
    slot->known_mode = known_mode;
    slot->known = known;
    slot->granule = granule;
    slot->epoch = epoch;
    map->count += 1u;
    return GR_OK;
}

gr_status gr_map_add(gr_map *map, const char *name, gr_region_kind kind, uint32_t va, uint32_t len,
                     const uint8_t *host)
{
    return add_region(map, name, kind, va, len, host, NULL, (uint8_t)GR_KNOWN_UNTRACKED, NULL, 0u,
                      NULL);
}

static gr_status add_ex_impl(gr_map *map, const char *name, gr_region_kind kind, uint32_t va,
                             uint32_t len, const uint8_t *host, const gr_region_attrs *attrs,
                             uint32_t *epoch)
{
    uint8_t *whost = NULL;
    uint8_t known_mode = (uint8_t)GR_KNOWN_UNTRACKED;
    uint8_t *known = NULL;
    uint32_t granule = 0u;

    if (map == NULL || name == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (attrs != NULL) {
        if (attrs->whost != NULL) {
            /* A write pointer without a read pointer would make the region
             * half-visible; refuse instead of guessing. */
            if (host == NULL) {
                return GR_E_MAP_INVALID;
            }
            whost = attrs->whost;
        }
        if (attrs->known_all && attrs->granule != 0u) {
            return GR_E_MAP_INVALID; /* all-known and per-granule are exclusive */
        }
        if (attrs->known_all) {
            known_mode = (uint8_t)GR_KNOWN_ALL;
        } else if (attrs->granule != 0u || attrs->known != NULL) {
            /* Tracked knownness is word-granular in this runtime: the only guest
             * writer is a 32-bit STR and the arm of the check is 4 bytes. */
            if (attrs->granule != 4u || attrs->known == NULL) {
                return GR_E_MAP_INVALID;
            }
            if ((len % 4u) != 0u || (va % 4u) != 0u) {
                return GR_E_MAP_INVALID;
            }
            known_mode = (uint8_t)GR_KNOWN_TRACKED;
            known = attrs->known;
            granule = attrs->granule;
        }
    }
    if (epoch != NULL && known_mode != (uint8_t)GR_KNOWN_TRACKED) {
        return GR_E_MAP_INVALID; /* write identity needs tracked word granules */
    }
    return add_region(map, name, kind, va, len, host, whost, known_mode, known, granule, epoch);
}

gr_status gr_map_add_ex(gr_map *map, const char *name, gr_region_kind kind, uint32_t va, uint32_t len,
                        const uint8_t *host, const gr_region_attrs *attrs)
{
    return add_ex_impl(map, name, kind, va, len, host, attrs, NULL);
}

gr_status gr_map_add_ex_epoch(gr_map *map, const char *name, gr_region_kind kind, uint32_t va,
                              uint32_t len, const uint8_t *host, const gr_region_attrs *attrs,
                              uint32_t *epoch)
{
    if (epoch == NULL) {
        return GR_E_INVALID_ARG; /* this entry point exists only to carry identity */
    }
    return add_ex_impl(map, name, kind, va, len, host, attrs, epoch);
}

/* Resolve [va, va+len) into one backed region.  Returns the region and the
 * offset of va inside it; every failure leaves the out parameters untouched. */
static gr_status find_span(const gr_map *map, uint32_t va, uint32_t len, const gr_region **out_region,
                           uint32_t *out_offset)
{
    size_t i;

    if (map == NULL) {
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
            return GR_E_MAP_UNMAPPED; /* declared but not backed */
        }
        if (out_region != NULL) {
            *out_region = region;
        }
        if (out_offset != NULL) {
            *out_offset = offset;
        }
        return GR_OK;
    }
    return GR_E_MAP_UNMAPPED;
}

/* Refuse a read of tracked bytes that no guest store has established yet. */
static gr_status known_check(const gr_region *region, uint32_t offset, uint32_t len)
{
    uint32_t first;
    uint32_t last;
    uint32_t i;

    if (region == NULL || region->known_mode != (uint8_t)GR_KNOWN_TRACKED) {
        return GR_OK; /* all-known or diagnostic/untracked region */
    }
    first = offset / region->granule;
    last = (offset + len - 1u) / region->granule;
    for (i = first; i <= last; ++i) {
        if (region->known[i] == 0u) {
            return GR_E_MAP_UNKNOWN;
        }
    }
    return GR_OK;
}

gr_status gr_map_span(const gr_map *map, uint32_t va, uint32_t len, const uint8_t **host)
{
    const gr_region *region = NULL;
    uint32_t offset = 0u;
    gr_status status;

    if (host == NULL) {
        return GR_E_INVALID_ARG;
    }
    status = find_span(map, va, len, &region, &offset);
    if (status != GR_OK) {
        return status;
    }
    *host = region->host + offset;
    return GR_OK;
}

gr_status gr_map_span_writable(const gr_map *map, uint32_t va, uint32_t len, uint8_t **host)
{
    const gr_region *region = NULL;
    uint32_t offset = 0u;
    gr_status status;

    if (host == NULL) {
        return GR_E_INVALID_ARG;
    }
    status = find_span(map, va, len, &region, &offset);
    if (status != GR_OK) {
        return status;
    }
    if (region->whost == NULL) {
        return GR_E_MAP_READONLY;
    }
    *host = region->whost + offset;
    return GR_OK;
}

gr_status gr_map_read_u8(const gr_map *map, uint32_t va, uint8_t *out)
{
    const gr_region *region = NULL;
    uint32_t offset = 0u;
    gr_status status;

    if (out == NULL) {
        return GR_E_INVALID_ARG;
    }
    status = find_span(map, va, 1u, &region, &offset);
    if (status != GR_OK) {
        return status;
    }
    status = known_check(region, offset, 1u);
    if (status != GR_OK) {
        return status;
    }
    *out = region->host[offset];
    return GR_OK;
}

gr_status gr_map_read_u16(const gr_map *map, uint32_t va, uint16_t *out)
{
    const gr_region *region = NULL;
    uint32_t offset = 0u;
    gr_status status;

    if (out == NULL) {
        return GR_E_INVALID_ARG;
    }
    status = find_span(map, va, 2u, &region, &offset);
    if (status != GR_OK) {
        return status;
    }
    status = known_check(region, offset, 2u);
    if (status != GR_OK) {
        return status;
    }
    /* CTR/ARM11 data accesses in this runtime are little-endian. */
    *out = (uint16_t)((uint16_t)region->host[offset] |
                      ((uint16_t)region->host[offset + 1u] << 8));
    return GR_OK;
}

gr_status gr_map_read_u32(const gr_map *map, uint32_t va, uint32_t *out)
{
    const gr_region *region = NULL;
    uint32_t offset = 0u;
    const uint8_t *p;
    gr_status status;

    if (out == NULL) {
        return GR_E_INVALID_ARG;
    }
    status = find_span(map, va, 4u, &region, &offset);
    if (status != GR_OK) {
        return status;
    }
    status = known_check(region, offset, 4u);
    if (status != GR_OK) {
        return status;
    }
    p = region->host + offset;
    *out = ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    return GR_OK;
}

gr_status gr_map_write_u32(const gr_map *map, uint32_t va, uint32_t value)
{
    return gr_map_write_u32_typed(map, va, value, 1);
}

gr_status gr_map_write_u32_typed(const gr_map *map, uint32_t va, uint32_t value, int value_known)
{
    const gr_region *region = NULL;
    uint32_t offset = 0u;
    uint8_t *p;
    gr_status status;

    /* Alignment is checked before resolution: an unaligned guest word store is
     * not something this runtime models, so it must not silently split. */
    if ((va & 3u) != 0u) {
        return GR_E_MAP_INVALID;
    }
    status = find_span(map, va, 4u, &region, &offset);
    if (status != GR_OK) {
        return status;
    }
    if (region->whost == NULL) {
        return GR_E_MAP_READONLY;
    }
    if (!value_known && region->known_mode != (uint8_t)GR_KNOWN_TRACKED) {
        /* An all-known region cannot represent a value that is not known; a
         * diagnostic region does not model knowledge at all.  Refuse rather
         * than write bits that would then be read back as "known". */
        return GR_E_MAP_INVALID;
    }
    p = region->whost + offset;
    p[0] = (uint8_t)(value & 0xffu);
    p[1] = (uint8_t)((value >> 8) & 0xffu);
    p[2] = (uint8_t)((value >> 16) & 0xffu);
    p[3] = (uint8_t)((value >> 24) & 0xffu);
    if (region->known_mode == (uint8_t)GR_KNOWN_TRACKED) {
        region->known[offset / region->granule] = value_known ? 1u : 0u;
    }
    if (region->epoch != NULL) {
        /* Identity advances on EVERY successful write, including a same-value /
         * same-known rewrite: content equality alone must not preserve a saved
         * provenance record.  Per-granule, so writes to other slots do not
         * invalidate an outer frame's record. */
        region->epoch[offset / region->granule] += 1u;
    }
    return GR_OK;
}

gr_status gr_map_known_word(const gr_map *map, uint32_t va, uint8_t *known)
{
    const gr_region *region = NULL;
    uint32_t offset = 0u;
    gr_status status;

    if (known == NULL) {
        return GR_E_INVALID_ARG;
    }
    if ((va & 3u) != 0u) {
        return GR_E_MAP_INVALID;
    }
    status = find_span(map, va, 4u, &region, &offset);
    if (status != GR_OK) {
        return status;
    }
    if (region->known_mode == (uint8_t)GR_KNOWN_TRACKED) {
        *known = (region->known[offset / region->granule] != 0u) ? 1u : 0u;
        return GR_OK;
    }
    if (region->known_mode == (uint8_t)GR_KNOWN_ALL) {
        *known = 1u;
        return GR_OK;
    }
    return GR_E_MAP_INVALID;
}

gr_status gr_map_word_epoch(const gr_map *map, uint32_t va, uint32_t *epoch)
{
    const gr_region *region = NULL;
    uint32_t offset = 0u;
    gr_status status;

    if (epoch == NULL) {
        return GR_E_INVALID_ARG;
    }
    if ((va & 3u) != 0u) {
        return GR_E_MAP_INVALID;
    }
    status = find_span(map, va, 4u, &region, &offset);
    if (status != GR_OK) {
        return status;
    }
    if (region->epoch == NULL) {
        return GR_E_MAP_INVALID; /* no identity modelled for this region */
    }
    *epoch = region->epoch[offset / region->granule];
    return GR_OK;
}

gr_status gr_map_known_span(const gr_map *map, uint32_t va, uint32_t len, uint32_t *known_granules,
                            uint32_t *total_granules)
{
    const gr_region *region = NULL;
    uint32_t offset = 0u;
    uint32_t total;
    uint32_t known = 0u;
    uint32_t i;
    gr_status status;

    if (known_granules == NULL || total_granules == NULL) {
        return GR_E_INVALID_ARG;
    }
    status = find_span(map, va, len, &region, &offset);
    if (status != GR_OK) {
        return status;
    }
    if (region->known_mode != (uint8_t)GR_KNOWN_TRACKED) {
        return GR_E_MAP_INVALID; /* no per-granule knownness to count */
    }
    if ((offset % region->granule) != 0u || (len % region->granule) != 0u) {
        return GR_E_MAP_INVALID;
    }
    total = len / region->granule;
    for (i = 0; i < total; ++i) {
        if (region->known[offset / region->granule + i] != 0u) {
            known += 1u;
        }
    }
    *known_granules = known;
    *total_granules = total;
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
