/* Compatible-kernel memory-query model for SVC #0x02 (QueryMemory).
 *
 * WHAT THIS IS
 *   The original caller at 0x0012AB00 asks the kernel twice for the memory
 *   region containing an address: first the page it is standing on
 *   (0x0FFF0000, inside the real owned main stack), then the page one step
 *   below it (0x0FFEF000, which is BELOW the owned stack and therefore has no
 *   guest backing at all).  A model that answered "lookup failed, so it is
 *   free" would be inventing state, and one that answered the old Python
 *   free-gap numbers would be copying a foreign model.  This header is the
 *   explicit alternative: ONE address domain this compatible kernel really
 *   owns, described by two VMAs whose provenance is stated per VMA.
 *
 * THE DOMAIN IS AN EXPLICIT LAUNCH POLICY, NOT A HARDWARE CAPTURE
 *   [GR_MQ_DOMAIN_BASE, GR_MQ_DOMAIN_TOP) is derived from two facts already in
 *   this repository: the main-stack launch profile maps the title's stack so
 *   that it ends at GR_ENTRY_CTOR_STACK_TOP (0x10000000), and the original
 *   image's own code compares its stack walk against 0x0E000000.  It is a
 *   compatibility-kernel choice.  It is NOT a 3DS kernel capture, it does not
 *   cover the whole 3DS address space, and nothing here claims that the real
 *   hardware would answer the same way.
 *
 *   * STACK VMA: the ONE mapped GR_REGION_STACK region this session owns.
 *     It is page aligned, page sized, backed read+write, and it is registered
 *     here as Committed/Locked (state LOCKED, permission RW) -- the same
 *     mapping the launch profile really created.
 *   * FREE VMA: [domain_base, stack_va) -- the part of the domain BELOW that
 *     stack, registered only after the map has been checked to contain no
 *     other backed, declared or unknown region inside it.  It is owned by this
 *     compatible kernel and NOT committed: state FREE, permission NONE and
 *     page flags 0 are the REGISTRATION state, not a raw zero read from guest
 *     memory.  No byte is allocated for it, and "free" here never means "the
 *     guest knows these bytes are zero": there are no guest bytes.  It is also
 *     NOT "any address whose lookup failed is free" -- an address outside these
 *     two VMAs is refused, never answered.
 *
 * WHAT A QUERY ANSWERS
 *   `addr` is a BYTE membership test against a VMA: any byte of a VMA resolves,
 *   including its last byte, and no 4-byte alignment or "addr+4 inside the
 *   region" rule is imposed on an input that is only an address.
 *
 * FAIL CLOSED
 *   A missing/ambiguous stack, a stack that is not page aligned/sized, a stack
 *   that does not end at the launch top or starts below the domain, backing
 *   that is not owned writable word-tracked storage, a declared-only or other
 *   region overlapping the free part, an unknown address, a replaced map, a
 *   different monitor owner or a changed model version all make the model
 *   unusable or the single query refused.  A refusal never fabricates a state,
 *   a permission or a size, and the caller turns it into an atomic refusal
 *   (zero semantic slots, no CPU/guest-memory/ledger/reservation change).
 *
 * This header depends only on guest_map.h (and the plain integer types), never
 * on the backend's private headers: the model is not part of the entry profile
 * it is used from, so there is no include cycle.
 *
 * NOT IMPLEMENTED HERE (and not claimed): ControlMemory allocation/mapping, a
 * real page table, per-page splitting, any other MemState/MemPerm, and any
 * 3DS address-space claim outside the domain above.  A later ControlMemory will
 * have to really allocate/map and UPDATE this registration; this batch does not
 * pretend it already does.
 */
#ifndef MHXX_MEMORY_QUERY_H
#define MHXX_MEMORY_QUERY_H

#include "guest_map.h"

#include <stddef.h>
#include <stdint.h>

/* The one managed address domain: [0x0E000000, 0x10000000).  See above. */
#define GR_MQ_DOMAIN_BASE 0x0E000000u
#define GR_MQ_DOMAIN_TOP 0x10000000u
#define GR_MQ_PAGE 0x1000u
/* Model identity/version.  A model whose version is not this one is not the
 * policy this code implements, so it is refused instead of being interpreted. */
#define GR_MQ_POLICY_VERSION 1u

/* 3DS MemState values used here (documented subset, nothing inferred). */
#define GR_MQ_STATE_FREE 0u
#define GR_MQ_STATE_LOCKED 11u
/* 3DS MemPerm values used here. */
#define GR_MQ_PERM_NONE 0u
#define GR_MQ_PERM_RW 3u

/* VMA provenance of one answer. */
#define GR_MQ_VMA_NONE 0u
#define GR_MQ_VMA_STACK 1u /* the real owned main stack: Committed/Locked */
#define GR_MQ_VMA_FREE 2u  /* compat-kernel owned, uncommitted Free VMA     */

/* One prepared answer.  Every field is either taken from the mapped stack
 * region or is the documented registration of the Free VMA; nothing is a
 * default value that merely looks plausible. */
typedef struct {
    uint32_t base;
    uint32_t size;
    uint32_t perm;
    uint32_t state;
    uint32_t page_flags; /* always 0: no page-flag capture is modelled */
    uint32_t vma;        /* GR_MQ_VMA_*                                */
} gr_mq_answer;

/* The model: an inline snapshot of what was validated at open time.  It owns no
 * memory (the arrays belong to the session's map), so releasing it only drops
 * the binding. */
typedef struct {
    const gr_map *map;   /* the map this model was validated against      */
    uint32_t owner;      /* the monitor owner identity that owns the model */
    uint32_t version;    /* GR_MQ_POLICY_VERSION                          */
    uint32_t domain_base;
    uint32_t domain_top;
    uint32_t stack_va;
    uint32_t stack_len;
    uint32_t free_va;
    uint32_t free_len; /* 0 = the domain has no part below the stack */
    /* Identity of the stack backing, re-checked on every query/prepare/commit. */
    const uint8_t *stack_host;
    uint8_t *stack_whost;
    uint8_t *stack_known;
    uint32_t *stack_epoch;
    uint32_t stack_granule;
    uint8_t stack_known_mode;
    uint32_t stack_index; /* the region array index the identity came from */
    uint8_t usable;       /* 1 = the model validated; 0 = every query refuses */
} gr_mq_model;

/* Validates `map` and records the model.  Never allocates and never writes the
 * map.  A model that does not validate leaves usable == 0 (and therefore
 * refuses every query) instead of failing the whole backend: the continuous
 * stage keeps running, only QueryMemory is refused. */
void gr_mq_model_init(gr_mq_model *model, const gr_map *map, uint32_t owner);

/* Drops the whole binding (lifetime end).  The inline model owns no bytes, so
 * this only forgets the identity; nothing the session owns is freed here. */
void gr_mq_model_release(gr_mq_model *model);

/* Re-validates the LIVE map against the recorded model: the same map pointer,
 * a non-zero and unchanged owner, the same policy version, exactly one stack
 * region with the exact recorded VA/len/backing/knownness/epoch identity, and
 * no backed, declared or otherwise registered region inside the free part.
 * Returns 1 when the model still describes the live map, 0 (with a reason) when
 * it does not. */
int gr_mq_revalidate(const gr_mq_model *model, const gr_map *map, uint32_t owner, char *why,
                     size_t why_len);

/* PREPARES one answer: revalidates first, then resolves `addr` by byte
 * membership.  Returns GR_OK with a complete answer, or a map error (and a
 * reason) when the address is outside the two VMAs or the model does not
 * validate.  Nothing is written anywhere, so the caller must revalidate again
 * immediately before it commits. */
gr_status gr_mq_query(const gr_mq_model *model, const gr_map *map, uint32_t owner, uint32_t addr,
                      gr_mq_answer *out, char *why, size_t why_len);

#endif /* MHXX_MEMORY_QUERY_H */
