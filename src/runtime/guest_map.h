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
 *
 *                A tracked region MAY additionally carry a per-byte mask
 *                (gr_map_add_ex_known_bytes).  The word array then stays the
 *                COARSE summary -- known only when all four bytes are known --
 *                while a byte store changes exactly one raw byte and exactly
 *                one known bit.  That is what a real `strb` needs: it must not
 *                be rounded up to "this word is known", and it must never
 *                auto-zero the three bytes it did not write.
 *
 *                A tracked region WITHOUT a byte mask models whole words only, so
 *                a byte access there is normally refused instead of being guessed.
 *                The ONE representable exception is a byte STORE into a word whose
 *                coarse bit is ALREADY set, with a known source value: all four
 *                bytes were guest-known, so the store changes exactly one of them,
 *                leaves the coarse bit true (as a fact, not an assumption) and
 *                leaves the other three raw bytes exactly as they were.  Nothing is
 *                invented there and no fine mask is allocated for it; an UNKNOWN
 *                word, or an unknown value, stays refused, because "one known byte
 *                of an unknown word" cannot be represented at all.
 */
#ifndef MHXX_GUEST_MAP_H
#define MHXX_GUEST_MAP_H

#include "runtime.h"

#include <stddef.h>
#include <stdint.h>

#define GR_MAP_MAX_REGIONS 16
#define GR_MAP_NAME_MAX 24

/* GRANULARITY OF A KERNEL REPLY IS FIXED, not caller-selected: the 3DS `srv:` reply
 * answer is the reply header word plus the Result word -- exactly two words, eight
 * bytes.  There is deliberately no single-word kernel write entry point, so nothing
 * can present two separate 4-byte stores as an atomic pair, and a partially written
 * reply is not expressible. */
#define GR_MAP_KERNEL_REPLY_WORDS 2u
#define GR_MAP_KERNEL_REPLY_BYTES 8u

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
    uint8_t *byte_known; /* optional finer knowledge (NULL = whole words): one *
                          * byte per `granule`, low bits = which BYTES of that *
                          * word are guest-known.  `known[]` above stays the   *
                          * coarse summary (known only when all are known).    */
    uint32_t *epoch;     /* optional per-granule write epoch when modelled;    *
                          * NULL means the region does not carry identity.     */
    /* OPTIONAL KERNEL-OWNED PROVENANCE (NULL for every earlier registration, which
     * keeps the old behaviour byte for byte).  One byte per `granule` word whose
     * low four bits say which BYTES of that word a KERNEL reply really wrote --
     * i.e. a host-side write that did not come from a guest store.  It is a SECOND,
     * SEPARATE source of truth and is never folded into `byte_known` or `known[]`:
     *   * read knownness is the UNION of the guest bits and these bits, so a kernel
     *     reply is readable afterwards without pretending the guest wrote it;
     *   * a KERNEL write sets only these bits (it never marks a guest bit and never
     *     zeroes a byte of the region);
     *   * a GUEST write of those bytes CLEARS them, so stale kernel knowledge can
     *     never be read back through bytes the guest has since overwritten.
     * Only a word-granular tracked region that also carries a byte mask may hold it. */
    uint8_t *kernel_known;
} gr_region;

/* Forward declaration only: the guest-process descriptor lives in process_info.h,
 * which itself includes THIS header (it is a policy over the map, exactly like
 * memory_query.h), so the binding has to stay opaque here and no include cycle can
 * appear.  A map with no bound descriptor keeps it NULL, which is exactly what every
 * earlier caller sees. */
struct gr_pi_model;

/* Forward declarations needed because the receipt names the address space AND the
 * ledger it was committed through, while the ledger embeds the receipt by value.
 * Plain tags are used (no repeated typedef) and every one of them is completed below. */
struct gr_map;
struct gr_map_kernel_reply_ledger;

/* The receipt of the MOST RECENT committed kernel reply of an address space.  It is
 * a historical observation of a completed transaction, never a standing permission:
 * gr_map_kernel_reply_receipt() only reports it as CURRENT while every fact below
 * still matches live state, so a later guest store (epoch moved), a replaced epoch
 * array or a rewritten byte invalidates it instead of leaving a stale "proof".
 *
 * It is deliberately not only "eight bytes and an epoch": it keeps the FULL committed
 * identity -- the map, the ledger, the owner token and its generation, the region
 * shape and the host/whost/known/fine/kernel/epoch POINTERS the reply was written
 * through.  A fresh backing that happens to hold an identical copy of the eight bytes
 * and the same epochs is a DIFFERENT owner and is never reported as current. */
typedef struct gr_map_kernel_receipt {
    uint32_t value[GR_MAP_KERNEL_REPLY_WORDS];
    uint32_t epoch_before[GR_MAP_KERNEL_REPLY_WORDS];
    uint32_t epoch_after[GR_MAP_KERNEL_REPLY_WORDS];
    uint32_t va;
    uint32_t len;
    uint32_t region_va;
    uint32_t region_len;
    uint32_t granule;
    const struct gr_map *map;
    const struct gr_map_kernel_reply_ledger *ledger;
    const void *owner;         /* opaque caller authority token; never interpreted */
    uint32_t owner_generation; /* the caller lifetime token it was committed for   */
    const uint8_t *host;
    uint8_t *whost;
    uint8_t *known;
    uint8_t *byte_known;
    uint8_t *kernel_known;
    uint32_t *epoch_array;
    uint8_t valid;
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
} gr_map_kernel_receipt;

/* THE EXPLICIT, CALLER-OWNED ACCOUNTING OF ONE ADDRESS SPACE'S KERNEL REPLIES.
 *
 * The counters and the receipt used to live INSIDE gr_map, which forced the commit to
 * take a mutable gr_map while every real caller holds a `const gr_map *`.  They now
 * live in this separate object: a commit mutates the ledger only, the address space
 * stays const, no const qualifier is cast away and no global/static backend map has to
 * become mutable.  A future gr_session OWNS one ledger per address space; at this
 * stage each caller (the fixture) owns its own local ledger.
 *
 * The binding is EXPLICIT, never implicit and never invented:
 *   * `map` is the ONE address space this ledger accounts for;
 *   * `owner` is an opaque caller authority token -- not a PID, not a handle and not a
 *     thread id; carrying it here authorises no service;
 *   * `owner_generation` is a caller-supplied NONZERO lifetime token, so reusing the
 *     same owner pointer for a new lifetime is still a different owner;
 *   * `live` is 1 only between gr_map_kernel_reply_ledger_init() and
 *     gr_map_kernel_reply_ledger_fini().  A plan prepared through a finished lifetime
 *     can never revalidate or commit.
 * A plan binds the ledger pointer plus those four facts, so a plan from another
 * ledger/map/owner/generation is refused instead of being reinterpreted. */
typedef struct gr_map_kernel_reply_ledger {
    const struct gr_map *map;
    const void *owner;
    uint32_t owner_generation;
    uint32_t kernel_reply_words;
    uint32_t kernel_reply_bytes;
    uint32_t kernel_reply_count;
    gr_map_kernel_receipt receipt;
    uint8_t live;
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
} gr_map_kernel_reply_ledger;

/* The CALLER-OWNED, TRUSTED description of what a kernel reply is supposed to be: the
 * destination VA and BOTH desired word values.  It is deliberately NOT derived from a
 * plan, so revalidation compares the live map AND the plan's mutable fields against
 * THIS independent object: a mutated plan cannot re-certify itself and a hash of the
 * plan is never treated as proof.  It describes a host-side operation, not a raw guest
 * request -- the outer SVC adapter is what reconstructs it from a real service reply.
 * Every 32-bit payload is a legitimate raw value at this layer. */
typedef struct {
    uint32_t va;
    uint32_t value[GR_MAP_KERNEL_REPLY_WORDS];
} gr_map_kernel_reply_intent;

/* THE GUEST ADDRESS SPACE ITSELF.  It is a CONST descriptor on every kernel-reply path:
 * no reply counter, receipt or other mutable accounting lives here any more, so a
 * commit never mutates the map object. */
typedef struct gr_map {
    size_t count;
    gr_region regions[GR_MAP_MAX_REGIONS];
    /* OPTIONAL typed binding to the ONE guest-process descriptor this address space
     * belongs to (initialised to NULL by gr_map_init()).  It is a POLICY binding, not
     * a region, not a handle, not a guest PID and not a linear/physical memory claim:
     * nothing here allocates or maps a byte, and a map without it behaves exactly as
     * before.  The continuous startup stage pins the descriptor it finds here at
     * successful init and revalidates it before every SVC #0x2B. */
    const struct gr_pi_model *process;
} gr_map;

/* A PREPARED-BUT-NOT-APPLIED kernel reply (it is declared after `gr_map` because it
 * names that type).  It is a real transaction snapshot, not only two output words:
 * it binds the ACTUAL identities it was prepared against, so the revalidation before
 * the commit compares the live address space against real captured metadata instead
 * of against itself.
 *
 *   * `map`, `region_va/len`, `granule`, `host`, `whost`, `known`, `byte_known`,
 *     `kernel_known` and `epoch` are POINTER/SCALAR IDENTITIES: a replaced region,
 *     backing, knownness array, fine mask, kernel mask or write-identity array is a
 *     DIFFERENT owner and is refused rather than reinterpreted.  The VALUES behind
 *     those arrays are deliberately absent from the identity -- a guest store may
 *     legitimately change a byte, a known bit or an epoch -- except for the two
 *     pre-commit epochs of the target words, which are part of the transaction.
 *   * `owner` is an OPAQUE authority token supplied by the caller.  This layer never
 *     interprets, allocates or invents it: it is not a PID, not a handle and not a
 *     thread id, and carrying it here does NOT authorise any service.  The outer
 *     service layer is the only place that can validate real process/main-thread
 *     authority, and it must do so BEFORE it prepares a plan.
 *   * `prepared` is 1 from a successful prepare until the ONE SUCCESSFUL commit that
 *     consumes it.  A REFUSED commit deliberately leaves it 1, so an honest repeat of
 *     the same refused transaction reports the SAME refusal again; a second attempt
 *     after a SUCCESS is the argument error GR_E_INVALID_ARG.
 *   * `ledger`/`owner`/`owner_generation` bind the plan to the accounting object and to
 *     the caller's lifetime, so a plan can never commit through another ledger. */
typedef struct {
    const gr_map *map;
    uint32_t region_va;
    uint32_t region_len;
    uint32_t granule;
    const uint8_t *host;
    uint8_t *whost;
    uint8_t *known;
    uint8_t *byte_known;
    uint8_t *kernel_known;
    uint32_t *epoch;
    uint32_t va;           /* word aligned; [va, va + 8) inside ONE region        */
    uint32_t value[GR_MAP_KERNEL_REPLY_WORDS];
    uint32_t epoch_before[GR_MAP_KERNEL_REPLY_WORDS];
    const gr_map_kernel_reply_ledger *ledger; /* the ledger it was prepared through */
    const void *owner;     /* opaque caller authority; never interpreted here    */
    uint32_t owner_generation; /* caller lifetime token at prepare time          */
    uint8_t prepared;      /* 1 = commit-able; consumed by ONE SUCCESSFUL commit */
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
} gr_map_kernel_reply_plan;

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

/* Binds (or, with NULL, unbinds) the optional guest-process descriptor of this
 * address space.  Refuses a NULL map, and refuses to REPLACE a different descriptor
 * already bound (another owner's binding is never cleared); re-binding the same
 * pointer is a no-op.  Binding allocates and maps nothing. */
gr_status gr_map_bind_process(gr_map *map, const struct gr_pi_model *model);

/* The bound descriptor, or NULL when this map carries none. */
const struct gr_pi_model *gr_map_process(const gr_map *map);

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

/* Same as gr_map_add_ex_epoch(), plus an explicit PER-BYTE knownness mask: one
 * byte per 4-byte word whose low four bits say which bytes of that word are
 * guest-known.  Like the epoch array it is a separate argument rather than a new
 * gr_region_attrs member (a partially initialised attrs struct must never smuggle
 * a wild pointer in), it is CALLER-OWNED storage that must outlive the map, and
 * it starts zeroed ("no byte of any word is known yet").  `known[]` keeps its
 * coarse meaning: an entry is set only when all four bytes are known, so every
 * existing word-granular counter, report and fixture reads the same answer.
 *
 * Either array may be NULL: byte_known == NULL is byte-for-byte the behaviour of
 * gr_map_add_ex_epoch(), and epoch == NULL means the region carries no write
 * identity.  A byte mask on a region whose knownness is not word-tracked is
 * refused (it could not be maintained), as is a NULL `known` array. */
gr_status gr_map_add_ex_known_bytes(gr_map *map, const char *name, gr_region_kind kind,
                                    uint32_t va, uint32_t len, const uint8_t *host,
                                    const gr_region_attrs *attrs, uint32_t *epoch,
                                    uint8_t *byte_known);

/* Same as gr_map_add_ex_known_bytes(), plus an explicit KERNEL-OWNED provenance mask:
 * one byte per 4-byte word whose low four bits say which BYTES of that word a KERNEL
 * reply really wrote.  Like the epoch and fine-mask arrays it is a separate argument
 * rather than a new gr_region_attrs member (a partially initialised attrs struct must
 * never smuggle a wild pointer in), it is CALLER-OWNED storage that must outlive the
 * map, and it starts zeroed ("no kernel byte written yet").
 *
 * The old gr_map_add_ex_known_bytes() signature and its NULL behaviour are UNCHANGED,
 * and kernel_known == NULL here is byte for byte that function: a region registered
 * without a kernel mask has no kernel provenance at all, so the read-knownness union
 * below is exactly the original guest-knownness rule.
 *
 * A kernel mask is only representable where the union is: a GR_KNOWN_TRACKED region
 * with granule 4 that ALSO carries a per-byte guest mask and a write-identity array.
 * Anything else is refused instead of registered in a shape the write paths could not
 * keep consistent. */
gr_status gr_map_add_ex_known_kernel(gr_map *map, const char *name, gr_region_kind kind,
                                     uint32_t va, uint32_t len, const uint8_t *host,
                                     const gr_region_attrs *attrs, uint32_t *epoch,
                                     uint8_t *byte_known, uint8_t *kernel_known);

/* Clears a reply plan to "nothing prepared" (safe on NULL). */
void gr_map_kernel_reply_plan_init(gr_map_kernel_reply_plan *plan);

/* Initialises an EXPLICIT ledger for one address space: it binds the map, the opaque
 * caller authority token and a caller-supplied NONZERO lifetime/generation token, and
 * marks that lifetime live.  It allocates nothing, starts with zero counters and no
 * receipt, and it is never created implicitly: no map carries a ledger and no global
 * or static backend map becomes mutable.  Refuses a NULL ledger, a NULL map, a NULL
 * owner token and a zero generation (all GR_E_INVALID_ARG), and in those cases leaves
 * *ledger zeroed and NOT live rather than half-initialised. */
gr_status gr_map_kernel_reply_ledger_init(gr_map_kernel_reply_ledger *ledger, const gr_map *map,
                                          const void *owner, uint32_t owner_generation);

/* Ends that lifetime: the ledger stops being live, its receipt and counters are
 * cleared, and every plan prepared through it can no longer revalidate or commit.
 * Safe on NULL.  No map field is touched. */
void gr_map_kernel_reply_ledger_fini(gr_map_kernel_reply_ledger *ledger);

/* 1 while the ledger is initialised and its lifetime is still live. */
int gr_map_kernel_reply_ledger_live(const gr_map_kernel_reply_ledger *ledger);

/* PURE prepare of an atomic 8-byte kernel reply.  It reads the live address space and
 * fills *plan_out; it writes NO byte, NO known bit, NO epoch, NO ledger counter and NO
 * receipt, so a caller that rejects the plan has nothing to undo and no rollback path
 * exists to get wrong.  *plan_out is REINITIALIZED first, so preparing again over an
 * already-prepared (or stale) plan is legal and leaves nothing of the old transaction.
 *
 * Every refusal happens HERE, including the SECOND word, so there is no late failure
 * after the first byte moved:
 *   * a NULL plan_out, map, ledger or intent: GR_E_INVALID_ARG;
 *   * a ledger that is not live, that accounts for another map, or that carries no
 *     owner token or a zero generation: GR_E_INVALID_ARG;
 *   * an unaligned va, a destination outside one backed region, an 8-byte span that
 *     leaves it, or a 32-bit wrap: GR_E_MAP_INVALID -- the unmapped destination is
 *     normalized to the same documented MAP_INVALID the commit has always reported
 *     (a wrap keeps GR_E_MAP_WRAP);
 *   * a region without a write pointer: GR_E_MAP_READONLY;
 *   * a region that is not word-tracked granule 4, or that carries no epoch array, no
 *     per-byte guest mask or no kernel mask: GR_E_MAP_INVALID (a kernel reply needs
 *     all three to stay representable and invalidatable);
 *   * either prior word epoch == UINT32_MAX, or a reply counter that cannot advance:
 *     GR_E_BACKEND_FAULT.
 * The PAYLOAD is NOT validated here: every 32-bit word is a legitimate raw kernel
 * value at this layer, and a service-specific header/Result policy belongs to the
 * future pure service handler, never to the generic map.
 *
 * `intent` is the caller's own trusted statement of the operation (destination VA plus
 * both desired word values) and is copied into the plan; `owner` and
 * `owner_generation` are taken from the ledger and are never invented here. */
gr_status gr_map_kernel_reply_prepare(const gr_map *map, gr_map_kernel_reply_ledger *ledger,
                                      const gr_map_kernel_reply_intent *intent,
                                      gr_map_kernel_reply_plan *plan_out);

/* Re-checks a prepared plan against BOTH the LIVE address space and the caller's
 * CURRENT trusted intent, and returns GR_OK only while every one of these holds:
 *   * the plan is still prepared, its ledger is THIS one and still live for this map,
 *     with the SAME owner token AND the SAME nonzero generation;
 *   * the intent's va and both word values still equal the plan's -- a plan whose
 *     mutable destination/payload no longer matches the independent intent is
 *     GR_E_MAP_INVALID, because the plan never certifies itself and no hash of it is
 *     treated as proof;
 *   * the same region at region_va/region_len/granule with the same
 *     host/whost/known/fine/kernel/epoch POINTERS, and BOTH target epochs still equal
 *     to epoch_before.
 * This is a comparison against the map's real current metadata and the caller's own
 * intent, not a self-comparison of the plan with itself.  It writes nothing anywhere
 * and never consumes the plan. */
gr_status gr_map_kernel_reply_revalidate(const gr_map *map,
                                        const gr_map_kernel_reply_ledger *ledger,
                                        const gr_map_kernel_reply_intent *intent,
                                        const gr_map_kernel_reply_plan *plan);

/* The atomic commit of a prepared reply: revalidate first, then write ALL EIGHT bytes,
 * set exactly those eight kernel-known bits, advance exactly those TWO word epochs,
 * and only then publish the receipt and the counters IN THE LEDGER.  Nothing after the
 * first byte can fail, because every refusal was decided by the prepare and re-run by
 * the revalidate.
 *
 * The ONE SUCCESSFUL commit consumes the plan (prepared goes to 0) and a further
 * attempt is GR_E_INVALID_ARG.  A REFUSED commit changes nothing at all -- no byte, no
 * mask bit, no epoch, no counter, no receipt -- and deliberately LEAVES the plan
 * prepared, so repeating the same refused transaction reports the same refusal again
 * instead of turning into an argument error.
 *
 * The commit deliberately does NOT touch the guest's coarse known[] summary and does
 * NOT touch the per-byte guest mask: a kernel reply is host-side provenance, so it can
 * never claim that the GUEST wrote those bytes, and it never zeroes a byte of the
 * region.  It also never touches the other 504 bytes of a 512-byte TLS slot.
 *
 * The ADDRESS SPACE is const here and the MUTABLE object is the caller-owned ledger:
 * the per-region arrays are reached through the const descriptor exactly like
 * gr_map_write_u32() does, and the accounting/receipt are no longer fields of gr_map.
 * No const qualifier is cast away and no global or static map is made mutable. */
gr_status gr_map_kernel_reply_commit(const gr_map *map, gr_map_kernel_reply_ledger *ledger,
                                     const gr_map_kernel_reply_intent *intent,
                                     gr_map_kernel_reply_plan *plan);

/* Reports the ledger's most recent reply receipt ONLY while it is still current: the
 * ledger is live and bound to this map, its owner token and generation are unchanged,
 * the receipt's va and both values equal the caller's trusted intent, and the LIVE
 * region still has the same shape and the same host/whost/known/fine/kernel POINTERS
 * and epoch array, both epochs still equal to epoch_after, the eight bytes still equal
 * to the committed data, and all eight kernel-known bits still set.  A guest overwrite
 * (word or byte), a replaced backing -- even one holding an identical copy of the eight
 * bytes with the same epochs --, a replaced mask/epoch array or a different owner makes
 * it stale, so a historical observation can never be presented as current proof.
 * Returns 1 with *out set, or 0 with *out left NULL. */
int gr_map_kernel_reply_receipt(const gr_map *map, const gr_map_kernel_reply_ledger *ledger,
                               const gr_map_kernel_reply_intent *intent,
                               const gr_map_kernel_receipt **out);

/* Exact host-side reply accounting of ONE ledger: words and bytes really committed
 * (always GR_MAP_KERNEL_REPLY_WORDS/BYTES per commit) and the number of commits.  These
 * are SEPARATE from any guest write counter and move only on a genuine commit; a NULL
 * or finished ledger reports zero. */
uint32_t gr_map_kernel_reply_words(const gr_map_kernel_reply_ledger *ledger);
uint32_t gr_map_kernel_reply_bytes(const gr_map_kernel_reply_ledger *ledger);
uint32_t gr_map_kernel_reply_count(const gr_map_kernel_reply_ledger *ledger);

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

/* Byte store: changes exactly ONE raw byte.  On a tracked region it also touches
 * ONE known bit, which is representable in two cases only:
 *   * the region carries a byte mask (gr_map_add_ex_known_bytes), or
 *   * the target word is WORD-ONLY but its coarse bit is already set and
 *     value_known == 1 -- every byte of that word was already known, the changed
 *     byte stays known and the coarse bit is simply still true.  The three bytes
 *     this store does not touch keep their raw values; no fine mask is allocated.
 * Everywhere else -- a word-only tracked word that is NOT yet known, or an unknown
 * source value -- the store is refused with GR_E_MAP_INVALID BEFORE a byte is
 * written, so a partial write can never be rounded up to "the whole word is known".
 * On the masked path the coarse word summary is recomputed from the whole mask, so a
 * byte store into a known word either keeps it known (all four bits still set) or
 * turns it UNKNOWN (one bit cleared) -- it never leaves the summary claiming a value
 * the mask does not back.
 * The word's write epoch advances by one on EVERY successful byte store, including
 * a same-value one, exactly like a word store; a byte store in the same word
 * therefore invalidates a pending exclusive reservation.  The store is refused
 * (GR_E_MAP_INVALID, nothing written) when the word's epoch is already UINT32_MAX,
 * because the identity could not advance and a silent wrap would make a stale
 * reservation look current. */
gr_status gr_map_write_u8(const gr_map *map, uint32_t va, uint8_t value, int value_known);

/* Query ONE byte's knownness without reading it.  Returns GR_E_MAP_INVALID for a
 * region that does not model byte granularity (word-only tracked, or untracked),
 * which is deliberately reported as neither known nor unknown. */
gr_status gr_map_known_byte(const gr_map *map, uint32_t va, uint8_t *known);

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
