/* Guest address space: CTR virtual addresses -> owned host buffers.
 *
 * Invariants enforced here:
 *   * a host pointer is never handed out as a guest VA and a guest VA is never
 *     dereferenced directly;
 *   * every lookup validates non-zero length, no 32-bit wrap of va+len, and the
 *     whole [va, va+len) range inside a single registered region;
 *   * resolution returns the host pointer for the *offset within that region*
 *     only.
 *
 * Permissions and knownness (batch 2 of the actualPSV port)
 * ---------------------------------------------------------
 * The plain gr_map_add()/gr_map_read_*() pair keeps its read-only, untracked
 * behaviour, so every earlier caller and fixture is unchanged.  The segmented
 * original image needs two extra facts per region, and they are explicit:
 *
 *   permission   a region may carry a write pointer (gr_map_add_ex with
 *                attrs.whost).  gr_map_write_u32() is the ONLY write path; it
 *                validates the whole 4-byte span before touching a byte, so a
 *                rejected store has no partial effect.  The 3DS code image is
 *                registered read-only, so a guest store into it is refused with
 *                GR_E_MAP_READONLY instead of silently corrupting the image.
 *
 *   knownness    a region is either all-known (bytes copied from a verified
 *                file: text/ro/data), tracked per 4-byte granule (the original
 *                BSS: backing bytes exist but are UNKNOWN until the guest loop
 *                stores them), or untracked (diagnostic maps that do not model
 *                guest knowledge).  gr_map_read_u32() refuses a tracked span
 *                whose granule is not yet known: reading unwritten BSS fails
 *                closed instead of returning poison.  gr_map_span() remains the
 *                raw diagnostic view and never implies knownness.
 */
#ifndef MHXX_GUEST_MAP_H
#define MHXX_GUEST_MAP_H

#include "runtime.h"

#include <stddef.h>
#include <stdint.h>

#define GR_MAP_MAX_REGIONS 16
#define GR_MAP_NAME_MAX 24

typedef enum {
    GR_REGION_CODE = 0,     /* whole original .code image (legacy read-only map) */
    GR_REGION_EXHEADER = 1, /* exheader (declared, not mapped)                  */
    GR_REGION_CRS = 2,      /* static.crs module list                           */
    GR_REGION_HEAP = 3,     /* CTR heap (declared, not mapped)                  */
    GR_REGION_CONFIG_MEMORY = 4,
    GR_REGION_TLS = 5,
    GR_REGION_SYNTHETIC = 6,
    GR_REGION_TEXT = 7,   /* exheader text section: verified bytes, read-only   */
    GR_REGION_RODATA = 8, /* exheader ro section: verified bytes, read-only     */
    GR_REGION_DATA = 9,   /* exheader data section: owned writable copy         */
    GR_REGION_BSS = 10,   /* .bss: owned writable backing, per-word knownness   */
    GR_REGION_STACK = 11  /* per-process main stack: owned writable, per-word
                           * knownness; only the explicit launch profile maps it */
} gr_region_kind;

typedef enum {
    GR_KNOWN_UNTRACKED = 0, /* diagnostic region: knownness is not modelled     */
    GR_KNOWN_ALL = 1,       /* every byte is a known, verified value            */
    GR_KNOWN_TRACKED = 2    /* known[] says which granules are guest-known      */
} gr_known_mode;

typedef struct {
    char name[GR_MAP_NAME_MAX];
    gr_region_kind kind;
    uint32_t va;
    uint32_t len;
    const uint8_t *host; /* non-NULL => readable; NULL => declared only        */
    uint8_t *whost;      /* non-NULL => writable (never for text/ro)           */
    uint8_t known_mode;
    uint8_t *known;      /* one byte per `granule` when GR_KNOWN_TRACKED       */
    uint32_t granule;    /* bytes per known[] entry (0 when not tracked)       */
    uint32_t *epoch;     /* optional per-granule write epoch when modelled;    *
                          * NULL means the region does not carry identity.     */
} gr_region;

typedef struct {
    size_t count;
    gr_region regions[GR_MAP_MAX_REGIONS];
} gr_map;

/* Region attributes for gr_map_add_ex().  A NULL pointer (or zeroed struct)
 * means "read-only, knownness not modelled", which is what gr_map_add() does. */
typedef struct {
    uint8_t *whost;  /* write pointer; NULL => read-only                       */
    int known_all;   /* 1 => every byte is known                               */
    uint8_t *known;  /* required (with granule) when known_all == 0 and tracked*/
    uint32_t granule;
} gr_region_attrs;

/* Split an address whose bit 0 encodes the ARM/Thumb state.
 * Returns GR_OK and writes the aligned address plus the state bit; a NULL out
 * pointer is an argument error (never silently assumed). */
gr_status gr_guest_thumb_split(uint32_t addr, uint32_t *aligned, int *is_thumb);

void gr_map_init(gr_map *map);

/* Register a region. host == NULL declares the range without backing memory:
 * lookups inside it then fail with GR_E_MAP_UNMAPPED instead of aliasing. */
gr_status gr_map_add(gr_map *map, const char *name, gr_region_kind kind, uint32_t va, uint32_t len,
                     const uint8_t *host);

/* Same, plus an explicit permission/knownness description.  Rejects an
 * inconsistent description (write pointer without a read pointer, a granule
 * without a known[] array, a misaligned/uncovered granule grid). */
gr_status gr_map_add_ex(gr_map *map, const char *name, gr_region_kind kind, uint32_t va, uint32_t len,
                        const uint8_t *host, const gr_region_attrs *attrs);

/* Same as gr_map_add_ex(), plus an explicit per-granule write-epoch array
 * (one uint32_t per 4-byte word).  The array is CALLER-OWNED storage that must
 * outlive the map; it starts zeroed and is advanced by every successful guest
 * write to the region (ordinary or typed, even when value/knownness are
 * unchanged).  This is a separate argument, not a new gr_region_attrs member,
 * so every existing caller that leaves a partially-initialised attrs struct
 * cannot accidentally pass a wild pointer.  Only GR_KNOWN_TRACKED regions may
 * carry epochs; a stack profile uses 4 bytes per word (16384 words = 64 KiB),
 * while BSS deliberately carries none. */
gr_status gr_map_add_ex_epoch(gr_map *map, const char *name, gr_region_kind kind, uint32_t va,
                              uint32_t len, const uint8_t *host, const gr_region_attrs *attrs,
                              uint32_t *epoch);

/* Read-only span lookup: on success *host points at the first byte of va.
 * This is the raw byte view: it does not claim the bytes are guest-known. */
gr_status gr_map_span(const gr_map *map, uint32_t va, uint32_t len, const uint8_t **host);

/* Writable span lookup: like gr_map_span, but only a region registered with a
 * write pointer succeeds.  A backed read-only region yields GR_E_MAP_READONLY.
 * This is the raw byte view: it bypasses knownness and write epochs, so it is
 * only for controlled diagnostic/model reads.  Guest-visible mutation MUST go
 * through gr_map_write_u32()/gr_map_write_u32_typed() so the write epoch and
 * knownness advance; bytes changed through this pointer are outside the model
 * (including fault-injected changes) and are not claimed to be detectable. */
gr_status gr_map_span_writable(const gr_map *map, uint32_t va, uint32_t len, uint8_t **host);

/* Scalar helpers; all fail closed on any bound violation.  They additionally
 * return GR_E_MAP_UNKNOWN when the span is inside a tracked region and at least
 * one covered granule has not been established by a guest store yet. */
gr_status gr_map_read_u8(const gr_map *map, uint32_t va, uint8_t *out);
gr_status gr_map_read_u16(const gr_map *map, uint32_t va, uint16_t *out);
gr_status gr_map_read_u32(const gr_map *map, uint32_t va, uint32_t *out);

/* The only guest write path.  Validates the complete 4-byte span (mapped,
 * writable, no wrap, word-aligned) BEFORE writing; a rejected store leaves the
 * backing bytes and the knownness map untouched.  On success it stores the word
 * little-endian and marks its granule known. */
gr_status gr_map_write_u32(const gr_map *map, uint32_t va, uint32_t value);

/* Typed register-save copy: identical bounds/atomicity contract as
 * gr_map_write_u32(), but the caller also states whether the *value* is
 * guest-known.  On a GR_KNOWN_TRACKED region the granule is set to
 * value_known (1 keeps/sets known, 0 clears it) -- this is what lets a PUSH of
 * an unknown register preserve its raw host bits without claiming them known.
 * It is not a general "unknown as integer" relaxation: gr_map_read_u32() still
 * refuses a granule cleared this way.  value_known == 0 cannot be represented
 * on an all-known region and is refused instead of silently claiming knowledge. */
gr_status gr_map_write_u32_typed(const gr_map *map, uint32_t va, uint32_t value, int value_known);

/* Query one word-granule's knownness without reading its bytes.  Returns
 * GR_E_MAP_INVALID for a diagnostic/untracked region (no knownness modelled),
 * which is deliberately not reported as either known or unknown. */
gr_status gr_map_known_word(const gr_map *map, uint32_t va, uint8_t *known);

/* Query the per-granule write epoch (identity) of a word.  Returns
 * GR_E_MAP_INVALID when the region carries no epoch metadata (e.g. BSS). */
gr_status gr_map_word_epoch(const gr_map *map, uint32_t va, uint32_t *epoch);

/* Count known/total granules of a tracked writable region span.  Fails with
 * GR_E_MAP_INVALID for a span that is not inside one GR_KNOWN_TRACKED region. */
gr_status gr_map_known_span(const gr_map *map, uint32_t va, uint32_t len, uint32_t *known_granules,
                            uint32_t *total_granules);

/* Number of regions that are actually backed by memory. */
size_t gr_map_mapped_count(const gr_map *map);

#endif /* MHXX_GUEST_MAP_H */
