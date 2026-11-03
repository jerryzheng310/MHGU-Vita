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
    map->process = NULL;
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
        map->regions[i].byte_known = NULL;
        map->regions[i].epoch = NULL;
        map->regions[i].kernel_known = NULL;
    }
    /* The address space itself carries NO kernel-reply accounting any more: the
     * counters and the receipt live in the caller-owned gr_map_kernel_reply_ledger
     * (see guest_map.h), so gr_map_init() has no ledger state to clear and never
     * invents one. */
}

gr_status gr_map_bind_process(gr_map *map, const struct gr_pi_model *model)
{
    if (map == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (map->process == model) {
        return GR_OK; /* idempotent: nothing is replaced */
    }
    if (map->process != NULL) {
        /* Replacing a binding would silently take the descriptor away from the owner
         * that pinned it, so it is refused instead of being overwritten. */
        return GR_E_MAP_INVALID;
    }
    map->process = model;
    return GR_OK;
}

const struct gr_pi_model *gr_map_process(const gr_map *map)
{
    return (map != NULL) ? map->process : NULL;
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
                            uint32_t granule, uint8_t *byte_known, uint32_t *epoch,
                            uint8_t *kernel_known)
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
    slot->byte_known = byte_known;
    slot->epoch = epoch;
    slot->kernel_known = kernel_known;
    map->count += 1u;
    return GR_OK;
}

gr_status gr_map_add(gr_map *map, const char *name, gr_region_kind kind, uint32_t va, uint32_t len,
                     const uint8_t *host)
{
    return add_region(map, name, kind, va, len, host, NULL, (uint8_t)GR_KNOWN_UNTRACKED, NULL, 0u,
                      NULL, NULL, NULL);
}

static gr_status add_ex_impl(gr_map *map, const char *name, gr_region_kind kind, uint32_t va,
                             uint32_t len, const uint8_t *host, const gr_region_attrs *attrs,
                             uint32_t *epoch, uint8_t *byte_known, uint8_t *kernel_known)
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
    if (byte_known != NULL && known_mode != (uint8_t)GR_KNOWN_TRACKED) {
        /* A per-byte mask can only be maintained by a word-tracked region that
         * already owns a known[] summary; on an all-known or diagnostic region it
         * would be a second, unmaintainable source of truth. */
        return GR_E_MAP_INVALID;
    }
    if (kernel_known != NULL) {
        /* Kernel provenance is a SECOND byte-granular mask next to the guest one:
         * it is only representable on a word-tracked region that already carries a
         * per-byte guest mask (so the union is expressible) and a write identity
         * (so a committed reply can be invalidated by a later guest store). */
        if (known_mode != (uint8_t)GR_KNOWN_TRACKED || byte_known == NULL || epoch == NULL) {
            return GR_E_MAP_INVALID;
        }
    }
    return add_region(map, name, kind, va, len, host, whost, known_mode, known, granule, byte_known,
                      epoch, kernel_known);
}

gr_status gr_map_add_ex(gr_map *map, const char *name, gr_region_kind kind, uint32_t va, uint32_t len,
                        const uint8_t *host, const gr_region_attrs *attrs)
{
    return add_ex_impl(map, name, kind, va, len, host, attrs, NULL, NULL, NULL);
}

gr_status gr_map_add_ex_epoch(gr_map *map, const char *name, gr_region_kind kind, uint32_t va,
                              uint32_t len, const uint8_t *host, const gr_region_attrs *attrs,
                              uint32_t *epoch)
{
    if (epoch == NULL) {
        return GR_E_INVALID_ARG; /* this entry point exists only to carry identity */
    }
    return add_ex_impl(map, name, kind, va, len, host, attrs, epoch, NULL, NULL);
}

gr_status gr_map_add_ex_known_bytes(gr_map *map, const char *name, gr_region_kind kind,
                                    uint32_t va, uint32_t len, const uint8_t *host,
                                    const gr_region_attrs *attrs, uint32_t *epoch,
                                    uint8_t *byte_known)
{
    /* byte_known == NULL is exactly gr_map_add_ex_epoch(); a non-NULL mask is
     * validated inside add_ex_impl against the (already validated) knownness
     * mode, so nothing can be registered that the write paths could not keep in
     * sync. */
    return add_ex_impl(map, name, kind, va, len, host, attrs, epoch, byte_known, NULL);
}

gr_status gr_map_add_ex_known_kernel(gr_map *map, const char *name, gr_region_kind kind,
                                     uint32_t va, uint32_t len, const uint8_t *host,
                                     const gr_region_attrs *attrs, uint32_t *epoch,
                                     uint8_t *byte_known, uint8_t *kernel_known)
{
    /* The ONLY addition over gr_map_add_ex_known_bytes() is the optional
     * kernel-owned mask; that older entry point keeps its exact signature and its
     * exact NULL behaviour, and no `gr_region_attrs` member was added (a partially
     * initialised attrs struct can therefore never smuggle a wild pointer in).
     * kernel_known == NULL here is byte for byte gr_map_add_ex_known_bytes(). */
    if (kernel_known == NULL) {
        return gr_map_add_ex_known_bytes(map, name, kind, va, len, host, attrs, epoch, byte_known);
    }
    return add_ex_impl(map, name, kind, va, len, host, attrs, epoch, byte_known, kernel_known);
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

/* Refuse a read of tracked bytes that no guest store has established yet.  A
 * region that carries a per-byte mask is checked byte by byte, so a word read
 * needs all four bits while a byte read needs exactly the one bit for that byte;
 * a word-only region keeps its original granule-summary rule. */
static gr_status known_check(const gr_region *region, uint32_t offset, uint32_t len)
{
    uint32_t first;
    uint32_t last;
    uint32_t i;

    if (region == NULL || region->known_mode != (uint8_t)GR_KNOWN_TRACKED) {
        return GR_OK; /* all-known or diagnostic/untracked region */
    }
    if (region->byte_known != NULL) {
        uint32_t b;

        for (b = offset; b < offset + len; ++b) {
            uint32_t word = b / region->granule;
            uint32_t bit = b % region->granule;
            uint8_t bits = region->byte_known[word];

            /* READ KNOWNNESS IS THE UNION of what the guest really stored and what a
             * kernel reply really wrote.  The two masks stay SEPARATE sources of truth
             * (a kernel reply must never claim the guest wrote a byte), but a byte that
             * either side established is readable.  With kernel_known == NULL the union
             * is exactly the original guest-only rule. */
            if (region->kernel_known != NULL) {
                bits = (uint8_t)(bits | region->kernel_known[word]);
            }
            if ((bits & (uint8_t)(1u << bit)) == 0u) {
                return GR_E_MAP_UNKNOWN;
            }
        }
        return GR_OK;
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

/* Recompute the coarse word summary from the fine mask: a word is summarised
 * known only when ALL of its bytes are.  Called by every byte store, so the
 * summary can never claim a value the mask does not back. */
static void byte_mask_sync(const gr_region *region, uint32_t index)
{
    uint8_t full = (uint8_t)((1u << region->granule) - 1u);

    region->known[index] =
        (uint8_t)((region->byte_known[index] & full) == full ? 1u : 0u);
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
    if (region->epoch != NULL && region->epoch[offset / region->granule] == 0xFFFFFFFFu) {
        /* The identity cannot advance any further.  A silent wrap would make a
         * stale exclusive reservation look current, so the store is refused
         * BEFORE a byte moves and the caller can report an honest failure. */
        return GR_E_MAP_INVALID;
    }
    p = region->whost + offset;
    p[0] = (uint8_t)(value & 0xffu);
    p[1] = (uint8_t)((value >> 8) & 0xffu);
    p[2] = (uint8_t)((value >> 16) & 0xffu);
    p[3] = (uint8_t)((value >> 24) & 0xffu);
    if (region->known_mode == (uint8_t)GR_KNOWN_TRACKED) {
        region->known[offset / region->granule] = value_known ? 1u : 0u;
        if (region->byte_known != NULL) {
            /* A word store determines all four bytes, so the fine mask moves to
             * "all known" or "none known" -- never to a partial state. */
            region->byte_known[offset / region->granule] =
                value_known ? (uint8_t)((1u << region->granule) - 1u) : 0u;
            byte_mask_sync(region, offset / region->granule);
        }
    }
    if (region->epoch != NULL) {
        /* Identity advances on EVERY successful write, including a same-value /
         * same-known rewrite: content equality alone must not preserve a saved
         * provenance record.  Per-granule, so writes to other slots do not
         * invalidate an outer frame's record. */
        region->epoch[offset / region->granule] += 1u;
    }
    if (region->kernel_known != NULL) {
        /* A GUEST word store of these four bytes destroys the kernel's claim on them.
         * The exact four bits of THIS word are cleared, so stale kernel knowledge can
         * never be read back through bytes the guest has since overwritten, and no
         * other word's kernel bits are touched.  Since known_check() takes the union,
         * clearing the kernel half cannot make a guest-known byte unreadable. */
        region->kernel_known[offset / region->granule] = 0u;
    }
    return GR_OK;
}

/* THE SINGLE GRANULE-KNOWNNESS RULE, shared by gr_map_known_word(),
 * gr_map_known_span() and (indirectly) every read: a granule counts as known when the
 * GUEST bits and the KERNEL bits TOGETHER cover all of its bytes; a region without a
 * fine mask keeps its original coarse summary.  One helper is what stops the span
 * counter from disagreeing with the word/byte queries about the very same 8 bytes. */
static int known_granule_at(const gr_region *region, uint32_t index)
{
    if (region->byte_known != NULL) {
        uint8_t full = (uint8_t)((1u << region->granule) - 1u);
        uint8_t bits = region->byte_known[index];

        if (region->kernel_known != NULL) {
            bits = (uint8_t)(bits | region->kernel_known[index]);
        }
        return ((bits & full) == full) ? 1 : 0;
    }
    return (region->known[index] != 0u) ? 1 : 0;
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
        *known = (uint8_t)known_granule_at(region, offset / region->granule);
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
        /* The SAME union rule gr_map_read_u32()/gr_map_known_word()/gr_map_known_byte()
         * apply: a word-granule counts as known only when the guest bits AND the kernel
         * bits together cover all of its bytes.  A region without a fine mask keeps its
         * original coarse summary, byte for byte as before.  So a KERNEL-only span
         * reports its real count instead of a contradictory 0, a mixed guest/kernel
         * span is counted once per granule, and no cached summary is trusted. */
        known += (uint32_t)known_granule_at(region, offset / region->granule + i);
    }
    *known_granules = known;
    *total_granules = total;
    return GR_OK;
}

/* Byte store (see guest_map.h).  ORDER IS THE CONTRACT: every refusal -- not
 * mapped, read-only, byte granularity not representable, unknown value on a
 * region that cannot represent it, epoch unable to advance -- happens BEFORE the
 * raw byte is touched, so a rejected store leaves the byte, the fine mask, the
 * coarse summary and the write identity exactly as they were. */
gr_status gr_map_write_u8(const gr_map *map, uint32_t va, uint8_t value, int value_known)
{
    const gr_region *region = NULL;
    uint32_t offset = 0u;
    gr_status status;

    status = find_span(map, va, 1u, &region, &offset);
    if (status != GR_OK) {
        return status;
    }
    if (region->whost == NULL) {
        return GR_E_MAP_READONLY;
    }
    if (region->known_mode == (uint8_t)GR_KNOWN_TRACKED) {
        uint32_t index;
        uint32_t bit;

        index = offset / region->granule;
        bit = offset % region->granule;
        if (region->byte_known == NULL) {
            /* WORD-ONLY knowledge: one known bit per four bytes, so the model
             * cannot express "this one byte is known and those three are not".
             * Exactly ONE class of byte store is still faithful: the whole word is
             * ALREADY guest-known and the source value is known.  Then all four
             * bytes were known values before the store, the byte that changes is a
             * known value after it, the coarse bit stays TRUE as a FACT (not as an
             * assumption) and the three bytes this store does not touch keep their
             * own raw values -- no byte is invented and no fine mask is allocated.
             * Everything else stays fail-closed: an UNKNOWN word (GR_KNOWN_TRACKED
             * with a clear coarse bit) and an unknown source value are refused. */
            if (region->granule != 4u || region->known[index] == 0u || value_known == 0) {
                return GR_E_MAP_INVALID;
            }
            if (region->epoch != NULL && region->epoch[index] == 0xFFFFFFFFu) {
                /* Preflight the identity BEFORE the byte moves: a silent wrap would
                 * make a stale exclusive reservation look current. */
                return GR_E_MAP_INVALID;
            }
            region->whost[offset] = value;
            /* known[index] stays 1: all four bytes were known and still are. */
            if (region->epoch != NULL) {
                /* EVERY byte store advances the word's identity, a same-value one
                 * included, so a byte store in this word invalidates a pending
                 * exclusive reservation taken on it. */
                region->epoch[index] += 1u;
            }
            return GR_OK;
        }
        if (region->epoch != NULL && region->epoch[index] == 0xFFFFFFFFu) {
            return GR_E_MAP_INVALID; /* identity cannot advance; fail closed */
        }
        region->whost[offset] = value;
        if (value_known) {
            region->byte_known[index] |= (uint8_t)(1u << bit);
        } else {
            region->byte_known[index] &= (uint8_t)(~(uint8_t)(1u << bit));
        }
        byte_mask_sync(region, index);
        if (region->kernel_known != NULL) {
            /* Exactly this BYTE's kernel bit is cleared: the guest has overwritten the
             * byte, so the kernel's claim on it is no longer true.  The other three
             * bytes of the word keep their own kernel bits, and the guest fine mask
             * above was updated by the same store, so the union stays accurate. */
            region->kernel_known[index] &= (uint8_t)(~(uint8_t)(1u << bit));
        }
        if (region->epoch != NULL) {
            /* EVERY byte store advances the word's identity, a same-value one
             * included: content equality must not preserve a saved record, and a
             * byte write in the same word has to invalidate a reservation taken on
             * that word. */
            region->epoch[index] += 1u;
        }
        return GR_OK;
    }
    if (!value_known) {
        return GR_E_MAP_INVALID; /* an all-known region cannot hold unknown bits */
    }
    region->whost[offset] = value;
    return GR_OK;
}

gr_status gr_map_known_byte(const gr_map *map, uint32_t va, uint8_t *known)
{
    const gr_region *region = NULL;
    uint32_t offset = 0u;
    gr_status status;

    if (known == NULL) {
        return GR_E_INVALID_ARG;
    }
    status = find_span(map, va, 1u, &region, &offset);
    if (status != GR_OK) {
        return status;
    }
    if (region->known_mode == (uint8_t)GR_KNOWN_ALL) {
        *known = 1u;
        return GR_OK;
    }
    if (region->known_mode != (uint8_t)GR_KNOWN_TRACKED || region->byte_known == NULL) {
        return GR_E_MAP_INVALID; /* no byte granularity is modelled here */
    }
    {
        uint32_t index = offset / region->granule;
        uint32_t bit = offset % region->granule;
        uint8_t bits = region->byte_known[index];

        if (region->kernel_known != NULL) {
            bits = (uint8_t)(bits | region->kernel_known[index]);
        }
        *known = (uint8_t)(((bits >> bit) & 1u) != 0u ? 1u : 0u);
    }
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

/* ================= kernel-owned reply provenance (atomic 8-byte pair) =============
 *
 * A kernel reply is EXACTLY the two words GR_MAP_KERNEL_REPLY_WORDS describes (the
 * `srv:` reply header plus the Result), committed as ONE transaction.  There is no
 * single-word kernel write entry point here on purpose: two separate 4-byte stores
 * could leave a half-written reply, and presenting them as a pair would be a claim
 * this layer cannot keep.
 *
 * THE TRANSACTION IS PREPARE -> REVALIDATE -> COMMIT
 *   prepare     reads the live address space, binds the REAL identities (map, region
 *               shape, host/whost, known, fine mask, kernel mask, epoch array), both
 *               pre-commit epochs, both output words, the opaque owner token, and
 *               checks BOTH words and ALL counter room.  It writes nothing.
 *   revalidate  re-reads the live address space and compares it against those bound
 *               identities and epochs.  It is NOT a self-comparison and NOT a hash:
 *               a replaced mask/epoch array, a moved epoch (any guest store, including
 *               a byte store or a same-value one) or another map is refused.
 *   commit      runs revalidate again and then, and only then, writes all eight bytes,
 *               sets exactly those eight kernel-known bits, advances exactly those two
 *               word epochs and publishes the receipt and the counters.
 *
 * WHAT IT DELIBERATELY DOES NOT DO
 *   It does not touch the guest coarse summary `known[]`, the guest per-byte mask, the
 *   other bytes of the region (504 of a 512-byte TLS slot stay byte-identical, the
 *   +0x88 payload placeholder included) or any other word's epoch.  So a kernel reply
 *   can never be read as "the guest wrote this", never zeroes a byte, and never claims
 *   the whole slot is initialised.  It also does not validate authority: `owner` is an
 *   opaque token carried verbatim, and only the outer service layer may decide that a
 *   real process/main-thread identity backs it.
 */

void gr_map_kernel_reply_plan_init(gr_map_kernel_reply_plan *plan)
{
    if (plan == NULL) {
        return;
    }
    memset(plan, 0, sizeof(*plan));
}

gr_status gr_map_kernel_reply_ledger_init(gr_map_kernel_reply_ledger *ledger, const gr_map *map,
                                          const void *owner, uint32_t owner_generation)
{
    if (ledger == NULL) {
        return GR_E_INVALID_ARG;
    }
    /* Start from a fully zeroed object: a refused init must never leave a
     * half-initialised ledger whose counters or receipt could be read. */
    memset(ledger, 0, sizeof(*ledger));
    if (map == NULL || owner == NULL || owner_generation == 0u) {
        /* No ledger without a real address space, a caller-supplied authority token
         * and a nonzero lifetime token: this layer invents none of them. */
        return GR_E_INVALID_ARG;
    }
    ledger->map = map;
    ledger->owner = owner;
    ledger->owner_generation = owner_generation;
    ledger->live = 1u;
    return GR_OK;
}

void gr_map_kernel_reply_ledger_fini(gr_map_kernel_reply_ledger *ledger)
{
    if (ledger == NULL) {
        return;
    }
    /* Ending the lifetime invalidates the accounting AND every plan prepared through
     * it: the receipt is dropped, the counters are cleared and `live` becomes 0, so a
     * stale plan can neither revalidate nor commit afterwards.  No map field moves. */
    memset(ledger, 0, sizeof(*ledger));
}

int gr_map_kernel_reply_ledger_live(const gr_map_kernel_reply_ledger *ledger)
{
    return (ledger != NULL && ledger->live != 0u) ? 1 : 0;
}

/* ONE normalization for every reply path: a destination that is not inside a backed
 * region (or whose 8-byte span leaves it) is, for a kernel reply, simply an INVALID
 * destination -- exactly what guest_map.h documents and what the commit path already
 * reported.  READONLY keeps its own honest status and a 32-bit wrap keeps
 * GR_E_MAP_WRAP, so the normalization never hides a different failure. */
static gr_status kernel_reply_status(gr_status status)
{
    return (status == GR_E_MAP_UNMAPPED) ? GR_E_MAP_INVALID : status;
}

/* The ledger must be LIVE, must account for THIS address space, and must carry a real
 * authority token with a nonzero lifetime token.  Anything else is an argument error:
 * this layer never invents an owner and never borrows another ledger's accounting. */
static int kernel_reply_ledger_usable(const gr_map *map,
                                      const gr_map_kernel_reply_ledger *ledger)
{
    if (ledger == NULL || map == NULL) {
        return 0;
    }
    if (ledger->live == 0u || ledger->map != map) {
        return 0;
    }
    if (ledger->owner == NULL || ledger->owner_generation == 0u) {
        return 0;
    }
    return 1;
}

/* Resolves [va, va+len) to the ONE region able to carry a kernel reply and reports the
 * offset of va inside it.  Returns NULL with *status set when that is impossible.  The
 * shape requirement is deliberate: a reply needs a write pointer, word-granular tracked
 * knownness, a per-byte GUEST mask, a kernel mask and a write-identity array, because
 * those are exactly the state a faithful commit and a later invalidation must maintain. */
static const gr_region *kernel_reply_region(const gr_map *map, uint32_t va, uint32_t len,
                                            uint32_t *offset, gr_status *status)
{
    const gr_region *region = NULL;
    uint32_t off = 0u;
    gr_status s;

    if (offset == NULL || status == NULL) {
        return NULL;
    }
    if (map == NULL) {
        *status = GR_E_INVALID_ARG;
        return NULL;
    }
    if ((va & 3u) != 0u) {
        *status = GR_E_MAP_INVALID; /* unaligned: a reply is two whole words */
        return NULL;
    }
    s = find_span(map, va, len, &region, &off);
    if (s != GR_OK) {
        *status = s;
        return NULL;
    }
    if ((len % 4u) != 0u || (off % 4u) != 0u) {
        *status = GR_E_MAP_INVALID;
        return NULL;
    }
    if (region->whost == NULL) {
        *status = GR_E_MAP_READONLY;
        return NULL;
    }
    if (region->known_mode != (uint8_t)GR_KNOWN_TRACKED || region->granule != 4u ||
        region->known == NULL || region->byte_known == NULL || region->kernel_known == NULL ||
        region->epoch == NULL) {
        *status = GR_E_MAP_INVALID;
        return NULL;
    }
    *offset = off;
    *status = GR_OK;
    return region;
}

/* Counter room is part of the PREFLIGHT, never of the commit: a reply whose accounting
 * could not be recorded is refused before a byte moves.  The three counters are checked
 * SEPARATELY, each against its own increment (2 words, 8 bytes, 1 commit). */
static int kernel_reply_counter_room(const gr_map_kernel_reply_ledger *ledger)
{
    if (ledger == NULL) {
        return 0;
    }
    if (ledger->kernel_reply_words > 0xFFFFFFFDu) {
        return 0; /* + GR_MAP_KERNEL_REPLY_WORDS (2) would wrap */
    }
    if (ledger->kernel_reply_bytes > 0xFFFFFFF7u) {
        return 0; /* + GR_MAP_KERNEL_REPLY_BYTES (8) would wrap */
    }
    if (ledger->kernel_reply_count == 0xFFFFFFFFu) {
        return 0;
    }
    return 1;
}

gr_status gr_map_kernel_reply_prepare(const gr_map *map, gr_map_kernel_reply_ledger *ledger,
                                      const gr_map_kernel_reply_intent *intent,
                                      gr_map_kernel_reply_plan *plan_out)
{
    const gr_region *region;
    uint32_t offset = 0u;
    uint32_t i;
    gr_status status = GR_OK;

    if (plan_out == NULL) {
        return GR_E_INVALID_ARG;
    }
    /* A prepare REINITIALIZES its output.  An already-prepared or stale plan is not an
     * error: it is replaced by the new snapshot, so a caller can prepare again without
     * a separate reset and no field of the old transaction survives. */
    gr_map_kernel_reply_plan_init(plan_out);
    if (!kernel_reply_ledger_usable(map, ledger) || intent == NULL) {
        return GR_E_INVALID_ARG;
    }
    region = kernel_reply_region(map, intent->va, GR_MAP_KERNEL_REPLY_BYTES, &offset, &status);
    if (region == NULL) {
        return kernel_reply_status(status);
    }
    /* BOTH words are validated here, the SECOND one included, so there is no late
     * failure after the first byte could have moved.  The PAYLOAD itself is NOT
     * validated: every 32-bit value is a legitimate raw kernel value at this layer, and
     * a service-specific header/Result policy belongs to the future service handler. */
    for (i = 0u; i < GR_MAP_KERNEL_REPLY_WORDS; ++i) {
        uint32_t index = offset / region->granule + i;

        if (region->epoch[index] == 0xFFFFFFFFu) {
            /* The identity could not advance, so a committed reply could not be told
             * apart from a stale one afterwards: refuse with zero changes. */
            return GR_E_BACKEND_FAULT;
        }
        plan_out->epoch_before[i] = region->epoch[index];
    }
    if (!kernel_reply_counter_room(ledger)) {
        return GR_E_BACKEND_FAULT;
    }
    plan_out->map = map;
    plan_out->ledger = ledger;
    plan_out->region_va = region->va;
    plan_out->region_len = region->len;
    plan_out->granule = region->granule;
    plan_out->host = region->host;
    plan_out->whost = region->whost;
    plan_out->known = region->known;
    plan_out->byte_known = region->byte_known;
    plan_out->kernel_known = region->kernel_known;
    plan_out->epoch = region->epoch;
    plan_out->va = intent->va;
    plan_out->value[0] = intent->value[0];
    plan_out->value[1] = intent->value[1];
    plan_out->owner = ledger->owner;
    plan_out->owner_generation = ledger->owner_generation;
    plan_out->prepared = 1u;
    return GR_OK;
}

gr_status gr_map_kernel_reply_revalidate(const gr_map *map,
                                        const gr_map_kernel_reply_ledger *ledger,
                                        const gr_map_kernel_reply_intent *intent,
                                        const gr_map_kernel_reply_plan *plan)
{
    const gr_region *region;
    uint32_t offset = 0u;
    uint32_t i;
    gr_status status = GR_OK;

    if (map == NULL || ledger == NULL || intent == NULL || plan == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (plan->prepared == 0u || plan->owner == NULL) {
        /* A consumed plan, a never-prepared plan and a plan without an authority token
         * are all argument errors: nothing here can be revalidated. */
        return GR_E_INVALID_ARG;
    }
    if (plan->map != map || plan->ledger != ledger) {
        return GR_E_INVALID_ARG; /* another address space or another ledger */
    }
    if (!kernel_reply_ledger_usable(map, ledger)) {
        return GR_E_INVALID_ARG; /* finished lifetime, or a ledger that is not ours */
    }
    if (ledger->owner != plan->owner || ledger->owner_generation != plan->owner_generation) {
        return GR_E_INVALID_ARG; /* same pointer, different owner lifetime */
    }
    if (intent->va != plan->va || intent->value[0] != plan->value[0] ||
        intent->value[1] != plan->value[1]) {
        /* The plan's own mutable destination/payload must still be the caller's CURRENT
         * trusted intent.  A plan cannot certify itself and no hash of it is proof. */
        return GR_E_MAP_INVALID;
    }
    region = kernel_reply_region(map, plan->va, GR_MAP_KERNEL_REPLY_BYTES, &offset, &status);
    if (region == NULL) {
        return kernel_reply_status(status);
    }
    /* Real identity comparison against the LIVE descriptor, field by field: no whole-
     * struct memcmp, no padding, and no comparison of the plan with itself. */
    if (region->va != plan->region_va || region->len != plan->region_len ||
        region->granule != plan->granule || region->host != plan->host ||
        region->whost != plan->whost || region->known != plan->known ||
        region->byte_known != plan->byte_known || region->kernel_known != plan->kernel_known ||
        region->epoch != plan->epoch) {
        return GR_E_MAP_INVALID;
    }
    for (i = 0u; i < GR_MAP_KERNEL_REPLY_WORDS; ++i) {
        if (region->epoch[offset / region->granule + i] != plan->epoch_before[i]) {
            /* Any store since the prepare -- a guest word store, a byte store in the
             * same word, or a same-value rewrite -- moved this identity. */
            return GR_E_MAP_INVALID;
        }
    }
    if (!kernel_reply_counter_room(ledger)) {
        return GR_E_BACKEND_FAULT;
    }
    return GR_OK;
}

gr_status gr_map_kernel_reply_commit(const gr_map *map, gr_map_kernel_reply_ledger *ledger,
                                     const gr_map_kernel_reply_intent *intent,
                                     gr_map_kernel_reply_plan *plan)
{
    const gr_region *region;
    gr_map_kernel_receipt *receipt;
    uint32_t offset = 0u;
    uint32_t index;
    uint32_t i;
    gr_status status;

    if (plan == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (plan->prepared == 0u) {
        /* The ONE successful commit consumed it: a second attempt is an argument error
         * and never a second write. */
        return GR_E_INVALID_ARG;
    }
    status = gr_map_kernel_reply_revalidate(map, ledger, intent, plan);
    if (status != GR_OK) {
        /* Refused BEFORE the first byte, so nothing is written and nothing needs to be
         * rolled back.  The plan deliberately STAYS prepared, so an honest repeat of the
         * same refused transaction reports the same refusal again instead of turning
         * into an argument error. */
        return status;
    }
    region = kernel_reply_region(map, plan->va, GR_MAP_KERNEL_REPLY_BYTES, &offset, &status);
    if (region == NULL) {
        return kernel_reply_status(status); /* unreachable after a passing revalidate */
    }
    plan->prepared = 0u;
    index = offset / region->granule;
    for (i = 0u; i < GR_MAP_KERNEL_REPLY_WORDS; ++i) {
        uint32_t value = plan->value[i];
        uint8_t *p = region->whost + offset + 4u * i;

        p[0] = (uint8_t)(value & 0xffu);
        p[1] = (uint8_t)((value >> 8) & 0xffu);
        p[2] = (uint8_t)((value >> 16) & 0xffu);
        p[3] = (uint8_t)((value >> 24) & 0xffu);
        /* Exactly these eight bytes become KERNEL-known.  The guest coarse summary and
         * the guest per-byte mask are deliberately left alone: the guest did not write
         * them, and claiming it did would fabricate guest state. */
        region->kernel_known[index + i] = (uint8_t)((1u << region->granule) - 1u);
        region->epoch[index + i] += 1u;
    }
    ledger->kernel_reply_words += GR_MAP_KERNEL_REPLY_WORDS;
    ledger->kernel_reply_bytes += GR_MAP_KERNEL_REPLY_BYTES;
    ledger->kernel_reply_count += 1u;
    /* The receipt keeps the FULL committed identity, so a later query can prove the
     * observation is still the same transaction and not a same-byte look-alike. */
    receipt = &ledger->receipt;
    receipt->value[0] = plan->value[0];
    receipt->value[1] = plan->value[1];
    receipt->epoch_before[0] = plan->epoch_before[0];
    receipt->epoch_before[1] = plan->epoch_before[1];
    receipt->epoch_after[0] = region->epoch[index];
    receipt->epoch_after[1] = region->epoch[index + 1u];
    receipt->va = plan->va;
    receipt->len = GR_MAP_KERNEL_REPLY_BYTES;
    receipt->region_va = region->va;
    receipt->region_len = region->len;
    receipt->granule = region->granule;
    receipt->map = map;
    receipt->ledger = ledger;
    receipt->owner = ledger->owner;
    receipt->owner_generation = ledger->owner_generation;
    receipt->host = region->host;
    receipt->whost = region->whost;
    receipt->known = region->known;
    receipt->byte_known = region->byte_known;
    receipt->kernel_known = region->kernel_known;
    receipt->epoch_array = region->epoch;
    receipt->reserved0 = 0u;
    receipt->reserved1 = 0u;
    receipt->reserved2 = 0u;
    receipt->valid = 1u;
    return GR_OK;
}

int gr_map_kernel_reply_receipt(const gr_map *map, const gr_map_kernel_reply_ledger *ledger,
                               const gr_map_kernel_reply_intent *intent,
                               const gr_map_kernel_receipt **out)
{
    const gr_map_kernel_receipt *receipt;
    const gr_region *region = NULL;
    uint32_t offset = 0u;
    uint32_t index;
    uint32_t i;
    gr_status status = GR_OK;

    if (out != NULL) {
        *out = NULL;
    }
    if (map == NULL || ledger == NULL || intent == NULL || out == NULL) {
        return 0;
    }
    if (!kernel_reply_ledger_usable(map, ledger)) {
        return 0; /* finished lifetime, or a ledger that is not bound to this map */
    }
    receipt = &ledger->receipt;
    if (receipt->valid == 0u || receipt->map != map || receipt->ledger != ledger ||
        receipt->owner != ledger->owner ||
        receipt->owner_generation != ledger->owner_generation) {
        return 0;
    }
    if (receipt->va != intent->va || receipt->value[0] != intent->value[0] ||
        receipt->value[1] != intent->value[1]) {
        return 0; /* a different transaction than the caller's trusted intent */
    }
    region = kernel_reply_region(map, intent->va, GR_MAP_KERNEL_REPLY_BYTES, &offset, &status);
    if (region == NULL) {
        return 0;
    }
    if (region->va != receipt->region_va || region->len != receipt->region_len ||
        region->granule != receipt->granule || region->host != receipt->host ||
        region->whost != receipt->whost || region->known != receipt->known ||
        region->byte_known != receipt->byte_known ||
        region->kernel_known != receipt->kernel_known ||
        region->epoch != receipt->epoch_array) {
        /* A replaced backing, mask, epoch array or region shape is a different owner --
         * even when a fresh buffer happens to hold the same eight bytes and epochs. */
        return 0;
    }
    index = offset / region->granule;
    for (i = 0u; i < GR_MAP_KERNEL_REPLY_WORDS; ++i) {
        const uint8_t *p = region->host + offset + 4u * i;
        uint8_t full = (uint8_t)((1u << region->granule) - 1u);
        uint32_t raw = ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
                       ((uint32_t)p[3] << 24);

        if (region->epoch[index + i] != receipt->epoch_after[i]) {
            return 0; /* a later store invalidated the receipt */
        }
        if ((region->kernel_known[index + i] & full) != full) {
            return 0; /* a guest overwrite cleared the kernel claim */
        }
        if (raw != receipt->value[i]) {
            return 0; /* the bytes are no longer the ones that were committed */
        }
    }
    *out = receipt;
    return 1;
}

uint32_t gr_map_kernel_reply_words(const gr_map_kernel_reply_ledger *ledger)
{
    return (ledger != NULL && ledger->live != 0u) ? ledger->kernel_reply_words : 0u;
}

uint32_t gr_map_kernel_reply_bytes(const gr_map_kernel_reply_ledger *ledger)
{
    return (ledger != NULL && ledger->live != 0u) ? ledger->kernel_reply_bytes : 0u;
}

uint32_t gr_map_kernel_reply_count(const gr_map_kernel_reply_ledger *ledger)
{
    return (ledger != NULL && ledger->live != 0u) ? ledger->kernel_reply_count : 0u;
}
