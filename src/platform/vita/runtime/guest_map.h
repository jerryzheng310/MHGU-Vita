/* Guest address space: CTR virtual addresses -> owned host buffers, read only.
 *
 * Invariant enforced here: a host pointer is never handed out as a guest VA and
 * a guest VA is never dereferenced directly.  Every lookup validates
 *   * non-zero length,
 *   * no 32-bit wrap of va+len,
 *   * the whole [va, va+len) range inside a single registered region,
 * and returns the host pointer for the *offset within that region* only.
 * This round the map is read-only: no write path exists at all, so the 3DS code
 * image cannot be scribbled on by a not-yet-implemented backend.
 */
#ifndef MHXX_GUEST_MAP_H
#define MHXX_GUEST_MAP_H

#include "runtime.h"

#include <stddef.h>
#include <stdint.h>

#define GR_MAP_MAX_REGIONS 8
#define GR_MAP_NAME_MAX 24

typedef enum {
    GR_REGION_CODE = 0,    /* original .code image                        */
    GR_REGION_EXHEADER = 1,/* exheader (declared, not mapped this round)  */
    GR_REGION_CRS = 2,     /* static.crs module list                      */
    GR_REGION_HEAP = 3,    /* CTR heap (declared, not mapped)             */
    GR_REGION_CONFIG_MEMORY = 4,
    GR_REGION_TLS = 5,
    GR_REGION_SYNTHETIC = 6
} gr_region_kind;

typedef struct {
    char name[GR_MAP_NAME_MAX];
    gr_region_kind kind;
    uint32_t va;
    uint32_t len;
    const uint8_t *host; /* non-NULL => mapped; NULL => declared only */
} gr_region;

typedef struct {
    gr_region regions[GR_MAP_MAX_REGIONS];
    size_t count;
} gr_map;

/* Split an address whose bit 0 encodes the ARM/Thumb state.
 * Returns GR_OK and writes the aligned address plus the state bit; a NULL out
 * pointer is an argument error (never silently assumed). */
gr_status gr_guest_thumb_split(uint32_t addr, uint32_t *aligned, int *is_thumb);

void gr_map_init(gr_map *map);

/* Register a region. host == NULL declares the range without backing memory:
 * lookups inside it then fail with GR_E_MAP_UNMAPPED instead of aliasing. */
gr_status gr_map_add(gr_map *map, const char *name, gr_region_kind kind, uint32_t va, uint32_t len,
                     const uint8_t *host);

/* Read-only span lookup: on success *host points at the first byte of va. */
gr_status gr_map_span(const gr_map *map, uint32_t va, uint32_t len, const uint8_t **host);

/* Scalar helpers; all fail closed on any bound violation. */
gr_status gr_map_read_u8(const gr_map *map, uint32_t va, uint8_t *out);
gr_status gr_map_read_u16(const gr_map *map, uint32_t va, uint16_t *out);
gr_status gr_map_read_u32(const gr_map *map, uint32_t va, uint32_t *out);

/* Number of regions that are actually backed by memory. */
size_t gr_map_mapped_count(const gr_map *map);

#endif /* MHXX_GUEST_MAP_H */
