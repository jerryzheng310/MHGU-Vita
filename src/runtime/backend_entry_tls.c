/* Explicit opt-in "arbiter TLS helper" profile.
 *
 * WHAT THIS PROFILE IS
 *   The caller profile answers the libctru CreateAddressArbiter wrapper's
 *   svc #0x21, runs the four wrapper words and then the five original caller
 *   words, and stops at the PC the caller's POP restored (0x0012aae4) because
 *   nothing modelled that PC.  The original code really continues there with a
 *   five-word helper whose bytes are pinned
 *   (docs/evidence/runtime/device-arbiter-caller-v1/static-helper-disassembly-v1,
 *   code sha256 961dd77c...0018):
 *
 *     0x0012aae4  eb000024  bl 0x0012ab7c            link 0x0012aae8
 *     0x0012ab7c  ee1d0f70  mrc p15,0,r0,c13,c0,3   TPIDRUR0 (user read/write
 *                                                   thread pointer register)
 *     0x0012ab80  e59f1004  ldr r1,[pc,#4]          literal @0x0012ab8c
 *     0x0012ab84  e5810004  str r0,[r1,#4]          the caller's DATA word
 *     0x0012ab88  e12fff1e  bx lr                   the REAL LR decides PC/state
 *
 *   It enters with PC 0x0012aae4, SP 0x0ffffff0, r3 = the live arbiter handle and
 *   NZCV from the caller stage's own `cmp r0,#0`.  The helper stores the
 *   TPIDRUR0 answer into the initialized-data word 0x00d3f578 through the guest
 *   map and then returns through its real LR: the run then stops honestly at
 *   0x0012aae8 (the BL's own link address), whose block is NOT modelled and is
 *   never fetched.
 *
 * WHERE THE TPIDRUR0 VALUE COMES FROM
 *   Not from a constant and not from the Vita host's TLS.  The runtime already
 *   declares the CTR TLS slot 0x1ff82000/0x200; the explicit per-session
 *   main-thread TLS profile (GR_TLS_PROFILE_CTR_MAIN in runtime_run.h) replaces
 *   that declared-only range with a session-owned 512-byte backing (host poison
 *   C7, every word guest-UNKNOWN).  The initialiser here resolves that ONE region
 *   from the guest map, requires the exact pinned VA/bytes, real read AND write
 *   backing, word-granular tracked knownness and no second TLS region, and stores
 *   its base VA.  The MRC re-resolves the region before it answers and publishes
 *   THAT base VA.  A missing/duplicate/declared-but-unbacked TLS range, or a
 *   launch that did not select the profile, is refused at init, before any guest
 *   byte moves -- the profile can therefore never fabricate a TLS base.
 *
 *   The DESCRIPTOR IDENTITY is captured ONCE at that successful init
 *   (entry_tls_pin_capture: a by-value descriptor copy plus the map it came from)
 *   and is never re-pinned per execution.  Both the pinned helper's MRC and the
 *   continuous stage's generic `mrc p15,0,Rt,c13,c0,3` require
 *   entry_tls_pin_verify() to accept the freshly resolved region: same map, kind,
 *   VA/length, read/write backing POINTERS, knownness mode/granule, the SAME
 *   known/fine-mask/epoch ARRAY POINTERS and -- when the region carries one -- the
 *   SAME optional KERNEL-mask POINTER.  The same VA/length with a different
 *   owner is therefore refused, while the bytes, known bits and epoch VALUES those
 *   arrays hold stay free to change with every real guest store.
 *
 * WHAT IS DELIBERATELY NOT DONE
 *   Only this one TPIDRUR0 field is whitelisted: no other CP15 register, no other
 *   coprocessor and no native host MRC is executed anywhere.  0x0012aae8 (the BL
 *   link address) and everything after it stays unmodelled.  The TLS *content* is
 *   not read this round: the backing remains C7 with knownness 0, because no
 *   guest store established it and the kernel-ABI era where those words get real
 *   meaning does not exist yet.  The caller profile (five words, hard stop), the
 *   wrapper (four words), kernel, platform and the BSS/ctor profiles keep their
 *   exact previous stops: every entry point here checks the explicit TLS opt-in.
 *
 * ONE WORD = ONE CHECKED TRANSACTION
 *   Each word is re-read from the guest map, compared with its pinned original and
 *   decoded field by field.  A refusal leaves PC, registers, NZCV, guest memory,
 *   write epochs, the write counter, the PUSH provenance records, the object table
 *   and the semantic-step count exactly as they were (*evaluated == 0).  The only
 *   store goes through gr_map_write_u32(), so permissions, knownness and the write
 *   epoch are the model's -- never a host memcpy -- and only that real store
 *   advances the write counter.  The BL links the architectural return address, the
 *   LDR really reads the literal through the map, and the BX derives PC and
 *   ARM/Thumb state from the REAL LR: an unknown LR or an unaligned ARM target is a
 *   fault with zero slots, a legal target is committed and then stops unsupported
 *   (that PC is never fetched, even when it is an otherwise supported dispatch
 *   point), and a Thumb target follows the runtime's existing explicit
 *   unsupported-Thumb policy instead of guessing a value.
 *
 * RECEIPT
 *   The five-word receipt (word count, the TPIDRUR0 answer and its mapped region,
 *   the literal, the DATA store and its epoch before/after, the PC the real LR
 *   selected) lives in the private gr_entry_witness only: this round adds NO field
 *   to the device state JSON, and a host witness is not a device receipt.
 */
#include "backend_entry_internal.h"

#define TLS_BL_PC 0x0012aae4u
#define TLS_MRC_PC 0x0012ab7cu
#define TLS_LDR_PC 0x0012ab80u
#define TLS_STR_PC 0x0012ab84u
#define TLS_BX_PC 0x0012ab88u
#define TLS_LITERAL_PC 0x0012ab8cu

/* The five real original helper words, in original order.  Each one is verified
 * through the guest map both at init and immediately before it is executed. */
static const entry_pin ENTRY_TLS_PINS[] = {
    {TLS_BL_PC, 0xeb000024u},  /* bl 0x0012ab7c (link 0x0012aae8)      */
    {TLS_MRC_PC, 0xee1d0f70u}, /* mrc p15,0,r0,c13,c0,3  (TPIDRUR0)   */
    {TLS_LDR_PC, 0xe59f1004u}, /* ldr r1,[pc,#4]                       */
    {TLS_STR_PC, 0xe5810004u}, /* str r0,[r1,#4]                       */
    {TLS_BX_PC, 0xe12fff1eu}   /* bx lr                               */
};
#define ENTRY_TLS_PIN_COUNT (sizeof(ENTRY_TLS_PINS) / sizeof(ENTRY_TLS_PINS[0]))

/* The literal the helper's own LDR reads at 0x0012ab8c.  It is verified through
 * the map (never assumed) and the STR target is derived from the word actually
 * read, plus the instruction's own +4 offset. */
#define TLS_LITERAL_VALUE 0x00d3f574u
#define TLS_STR_OFFSET 4u

#define TLS_LR_INDEX 14u
#define TLS_MRC_RT 0u
#define TLS_LDR_RD 1u
#define TLS_STR_RN 1u
#define TLS_STR_RD 0u
#define TLS_BX_RM 14u

typedef enum {
    TLS_REFUSED = 0, /* nothing was committed; *evaluated stays 0 */
    TLS_COMMITTED = 1
} tls_commit;

const entry_pin *entry_tls_pin_for(const entry_backend *b, uint32_t pc)
{
    size_t i;

    if (b == NULL || b->tls_profile == 0u) {
        return NULL;
    }
    for (i = 0u; i < ENTRY_TLS_PIN_COUNT; ++i) {
        if (ENTRY_TLS_PINS[i].pc == pc) {
            return &ENTRY_TLS_PINS[i];
        }
    }
    return NULL;
}

/* The mapped region that fully contains [va, va+len), or NULL. */
static const gr_region *tls_region_at(const gr_map *map, uint32_t va, uint32_t len)
{
    size_t i;

    if (map == NULL) {
        return NULL;
    }
    for (i = 0u; i < map->count; ++i) {
        const gr_region *region = &map->regions[i];

        if ((uint64_t)va >= region->va && (uint64_t)va + len <=
                                              (uint64_t)region->va + region->len) {
            return region;
        }
    }
    return NULL;
}

/* The ONE TLS region of a map, or NULL when there is none or more than one (an
 * ambiguous address space must never be resolved by picking one).  Exported through
 * backend_entry_internal.h so the continuous stage's GENERIC TPIDRUR0 read resolves
 * exactly this region instead of a constant; the pinned helper profile keeps using
 * it unchanged. */
const gr_region *entry_tls_unique_region(const gr_map *map)
{
    size_t i;
    const gr_region *found = NULL;

    if (map == NULL) {
        return NULL;
    }
    for (i = 0u; i < map->count; ++i) {
        if (map->regions[i].kind != GR_REGION_TLS) {
            continue;
        }
        if (found != NULL) {
            return NULL;
        }
        found = &map->regions[i];
    }
    return found;
}

/* A TLS region is usable only when it is the profile's own slot with real read
 * AND write backing and word-granular tracked knownness.  Anything else (a
 * declared-only slot, an untracked diagnostic map, a foreign VA) would let the
 * MRC answer a value no guest store backs, so it is refused.  Exported for the
 * continuous stage's generic TPIDRUR0 read, which must apply the SAME rule. */
int entry_tls_region_usable(const gr_region *r, char *why, size_t why_len)
{
    if (r == NULL) {
        set_why(why, why_len,
                "no single mapped TLS region: the opt-in TLS profile needs exactly one "
                "GR_REGION_TLS region with session-owned backing");
        return 0;
    }
    if (r->va != GR_TLS_SLOT_VA || r->len != GR_TLS_SLOT_LEN) {
        set_why(why, why_len,
                "mapped TLS region [0x%08lx,0x%08lx) is not the pinned slot "
                "[0x%08lx,0x%08lx)",
                (unsigned long)r->va, (unsigned long)(r->va + r->len),
                (unsigned long)GR_TLS_SLOT_VA, (unsigned long)(GR_TLS_SLOT_VA + GR_TLS_SLOT_LEN));
        return 0;
    }
    if (r->host == NULL || r->whost == NULL) {
        set_why(why, why_len,
                "mapped TLS region 0x%08lx has no owning read/write backing (declared only)",
                (unsigned long)r->va);
        return 0;
    }
    if (r->known_mode != (uint8_t)GR_KNOWN_TRACKED || r->known == NULL || r->granule != 4u ||
        (r->len % 4u) != 0u) {
        set_why(why, why_len,
                "mapped TLS region 0x%08lx has no word-granular tracked knownness",
                (unsigned long)r->va);
        return 0;
    }
    return 1;
}

/* Capture the DESCRIPTOR IDENTITY of the one TLS region ONCE, at successful init.
 * Deliberately cheap and non-allocating: a by-value copy of the descriptor plus the
 * identity of the map it was resolved from.  The arrays the descriptor points at are
 * NOT copied -- a guest store may legitimately change a TLS byte, a known bit or an
 * epoch value, and that must never invalidate the pin; only a REPLACED descriptor
 * (another map, region, backing, known grid, epoch array or kernel-mask POINTER) does.
 * The optional kernel-owned mask is therefore captured by this SAME once-only copy and
 * is never re-queried, re-pinned or compared by content later. */
void entry_tls_pin_capture(entry_backend *b, const gr_region *region)
{
    if (b == NULL || region == NULL) {
        return;
    }
    b->tls_pin_region = *region;
    b->tls_pin_map = b->map;
    b->tls_pin_valid = 1u;
}

/* Re-check the freshly resolved TLS region against the identity captured at init.
 * Returns 1 only for the very same owner; on a mismatch it writes a readable reason
 * and returns 0 so the caller refuses atomically.  Nothing here re-pins and nothing
 * reads the pointed-to arrays: their CONTENTS belong to the guest. */
int entry_tls_pin_verify(const entry_backend *b, const gr_region *region, char *why,
                         size_t why_len)
{
    const gr_region *pin;

    if (b == NULL || region == NULL) {
        set_why(why, why_len, "a TLS identity check needs a backend and a resolved region");
        return 0;
    }
    if (b->tls_pin_valid == 0u) {
        set_why(why, why_len,
                "no TLS descriptor identity was pinned at init; an answer at 0x%08lx would not "
                "come from a backing this run owns",
                (unsigned long)region->va);
        return 0;
    }
    pin = &b->tls_pin_region;
    if (b->tls_pin_map != b->map) {
        set_why(why, why_len,
                "the guest map behind the TLS pin was replaced after init; refusing instead of "
                "answering from the new map");
        return 0;
    }
    if (pin->kind != region->kind || pin->va != region->va || pin->len != region->len) {
        set_why(why, why_len,
                "mapped TLS region changed identity: now kind %u [0x%08lx,0x%08lx), pinned "
                "kind %u [0x%08lx,0x%08lx)",
                (unsigned int)region->kind, (unsigned long)region->va,
                (unsigned long)(region->va + region->len), (unsigned int)pin->kind,
                (unsigned long)pin->va, (unsigned long)(pin->va + pin->len));
        return 0;
    }
    if (pin->host != region->host || pin->whost != region->whost) {
        set_why(why, why_len,
                "mapped TLS region 0x%08lx was re-described with different read/write backing "
                "pointers after init (the run's own backing identity is pinned)",
                (unsigned long)region->va);
        return 0;
    }
    if (pin->known_mode != region->known_mode || pin->granule != region->granule) {
        set_why(why, why_len,
                "mapped TLS region 0x%08lx was re-described with knownness mode %u / granule %lu "
                "after init (pinned mode %u / granule %lu)",
                (unsigned long)region->va, (unsigned int)region->known_mode,
                (unsigned long)region->granule, (unsigned int)pin->known_mode,
                (unsigned long)pin->granule);
        return 0;
    }
    if (pin->known != region->known || pin->byte_known != region->byte_known ||
        pin->epoch != region->epoch) {
        set_why(why, why_len,
                "mapped TLS region 0x%08lx was re-described with different known/fine-mask/epoch "
                "array pointers after init; a replaced array is a different identity (their "
                "values are not part of it)",
                (unsigned long)region->va);
        return 0;
    }
    /* The OPTIONAL kernel-owned mask is part of the same once-captured descriptor
     * identity: a region that carried one at init must still carry that very POINTER,
     * and a region that carried none must not have grown one.  Only the pointer is
     * compared -- never its contents, never a re-query, never a re-pin and never a
     * comparison of the descriptor's padding.  A session that published no mask keeps
     * the old rule byte for byte (NULL still matches NULL), while an unowned or
     * swapped mask fails HERE, i.e. before any service reaches its own mask proof. */
    if (pin->kernel_known != region->kernel_known) {
        set_why(why, why_len,
                "mapped TLS region 0x%08lx was re-described with a different kernel-known mask "
                "pointer after init; the published mask is part of this region's pinned identity, "
                "so a replaced mask is refused before any service proof",
                (unsigned long)region->va);
        return 0;
    }
    return 1;
}

/* 0x0012aae4: bl 0x0012ab7c.  The link address is architectural (pc + 4) and the
 * only legal target is the pinned MRC entry; nothing else is entered. */
static tls_commit tls_bl(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    int32_t offset;
    uint32_t target;

    if ((word >> 28) != 0xEu || (word & 0x0F000000u) != 0x0B000000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not the helper's BL",
                (unsigned long)b->pc);
        return TLS_REFUSED;
    }
    offset = (int32_t)(word << 8) >> 6; /* sign-extended imm24 << 2 */
    target = b->pc + 8u + (uint32_t)offset;
    if (target != TLS_MRC_PC) {
        set_why(why, why_len, "helper BL target is 0x%08lx, not the pinned 0x%08lx",
                (unsigned long)target, (unsigned long)TLS_MRC_PC);
        return TLS_REFUSED;
    }
    b->r[TLS_LR_INDEX] = b->pc + 4u; /* real return address; never hardcoded */
    b->r_known_mask |= (1u << TLS_LR_INDEX);
    b->pc = target;
    return TLS_COMMITTED;
}

/* TPIDRUR0 = MRC p15,0,Rt,c13,c0,3.  This is the ONLY coprocessor transfer this
 * runtime models: cond=AL, 1110 (MRC/MCR), L=1 (read), opc1=0, CRn=c13, CRm=c0,
 * opc2=3.  Anything else -- another CP15 register, an MCR write, another
 * coprocessor -- is refused instead of being emulated or executed natively. */
static int tls_word_is_tpidrur0(uint32_t word)
{
    if ((word >> 28) != 0xEu) {
        return 0;
    }
    if ((word & 0x0F000000u) != 0x0E000000u) {
        return 0;
    }
    if ((word & (1u << 20)) == 0u) { /* L: this must be a read (MRC) */
        return 0;
    }
    if (((word >> 21) & 7u) != 0u) { /* opc1 == 0 */
        return 0;
    }
    if (((word >> 16) & 0xFu) != 13u) { /* CRn == c13 */
        return 0;
    }
    if (((word >> 8) & 0xFu) != 15u) { /* coprocessor p15 */
        return 0;
    }
    if (((word >> 5) & 7u) != 3u) { /* opc2 == 3 */
        return 0;
    }
    if ((word & 0xFu) != 0u) { /* CRm == c0 */
        return 0;
    }
    if (((word >> 12) & 0xFu) != TLS_MRC_RT) { /* Rt == r0 */
        return 0;
    }
    return 1;
}

/* 0x0012ab7c: mrc p15,0,r0,c13,c0,3.  The answer is the base VA of the ONE usable
 * mapped TLS region, resolved from the guest map NOW: a region that disappeared,
 * lost its backing or became ambiguous is refused, so this word never returns a
 * stale or constant value. */
static tls_commit tls_mrc(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    const gr_region *region;

    if (!tls_word_is_tpidrur0(word)) {
        set_why(why, why_len,
                "pinned word at 0x%08lx is not the whitelisted TPIDRUR0 read "
                "(mrc p15,0,r0,c13,c0,3)",
                (unsigned long)b->pc);
        return TLS_REFUSED;
    }
    region = entry_tls_unique_region(b->map);
    if (!entry_tls_region_usable(region, why, why_len)) {
        return TLS_REFUSED;
    }
    if (!entry_tls_pin_verify(b, region, why, why_len)) {
        /* The same VA/length is NOT the same owner: the whole descriptor identity
         * pinned at init (map, kind, backing, known grid, epoch array) must still be
         * this run's. */
        return TLS_REFUSED;
    }
    b->r[TLS_MRC_RT] = region->va;
    b->r_known_mask |= (1u << TLS_MRC_RT);
    b->tls_mrc_valid = 1u;
    b->tls_va = region->va;
    b->tls_len = region->len;
    b->pc += 4u;
    return TLS_COMMITTED;
}

/* 0x0012ab80: ldr r1,[pc,#4].  The word is decoded (not assumed), the literal is
 * really read through the guest map and must still be the pinned value. */
static tls_commit tls_ldr(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t address;
    uint32_t value = 0u;
    gr_status status;

    if ((word & 0x0F7F0000u) != 0x051F0000u || (word >> 28) != 0xEu ||
        ((word >> 12) & 0xFu) != TLS_LDR_RD || (word & 0xFFFu) != 4u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not the helper's ldr r1,[pc,#4]",
                (unsigned long)b->pc);
        return TLS_REFUSED;
    }
    address = b->pc + 8u;
    if ((word & (1u << 23)) != 0u) {
        address += word & 0xFFFu;
    } else {
        address -= word & 0xFFFu;
    }
    if (address != TLS_LITERAL_PC) {
        set_why(why, why_len, "helper literal address 0x%08lx is not the pinned 0x%08lx",
                (unsigned long)address, (unsigned long)TLS_LITERAL_PC);
        return TLS_REFUSED;
    }
    status = gr_map_read_u32(b->map, address, &value);
    if (status != GR_OK) {
        set_why(why, why_len, "helper literal load at 0x%08lx failed: %s",
                (unsigned long)address, gr_status_name(status));
        return TLS_REFUSED;
    }
    if (value != TLS_LITERAL_VALUE) {
        set_why(why, why_len, "helper literal at 0x%08lx is 0x%08lx, expected 0x%08lx",
                (unsigned long)address, (unsigned long)value, (unsigned long)TLS_LITERAL_VALUE);
        return TLS_REFUSED;
    }
    b->r[TLS_LDR_RD] = value;
    b->r_known_mask |= (1u << TLS_LDR_RD);
    b->tls_literal_va = address;
    b->tls_literal_value = value;
    b->tls_ldr_valid = 1u;
    b->pc += 4u;
    return TLS_COMMITTED;
}

/* 0x0012ab84: str r0,[r1,#4].  The value is the register the MRC really loaded and
 * the target is (container + 4) computed in 64 bits (a 32-bit wrap is refused, not
 * wrapped).  The pointer must be guest-known and word aligned, the target must be
 * one backed, owned/writable DATA word, and the store goes through
 * gr_map_write_u32() so span permissions and knownness are the model's.  Only a
 * store that really committed advances the write counter and publishes receipts. */
static tls_commit tls_str(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint64_t address64;
    uint32_t address;
    uint8_t was_known = 0u;
    uint8_t epoch_valid = 0u;
    uint32_t epoch = 0u;
    uint32_t epoch_after = 0u;
    const gr_region *region;
    gr_status status;

    if ((word & 0x0FF00000u) != 0x05800000u || (word >> 28) != 0xEu ||
        ((word >> 16) & 0xFu) != TLS_STR_RN || ((word >> 12) & 0xFu) != TLS_STR_RD ||
        (word & 0xFFFu) != TLS_STR_OFFSET) {
        set_why(why, why_len, "pinned word at 0x%08lx is not the helper's str r0,[r1,#4]",
                (unsigned long)b->pc);
        return TLS_REFUSED;
    }
    if (!reg_known(b, TLS_STR_RN) || !reg_known(b, TLS_STR_RD)) {
        set_why(why, why_len,
                "helper store would read an unknown pointer or value (r1=%s r0=%s)",
                reg_known(b, TLS_STR_RN) ? "known" : "unknown",
                reg_known(b, TLS_STR_RD) ? "known" : "unknown");
        return TLS_REFUSED;
    }
    address64 = (uint64_t)b->r[TLS_STR_RN] + (uint64_t)TLS_STR_OFFSET;
    if (address64 > 0xFFFFFFFFu) {
        set_why(why, why_len, "helper store pointer 0x%08lx + %u wraps the 32-bit address space",
                (unsigned long)b->r[TLS_STR_RN], (unsigned int)TLS_STR_OFFSET);
        return TLS_REFUSED;
    }
    address = (uint32_t)address64;
    if ((address & 3u) != 0u) {
        set_why(why, why_len, "helper store target 0x%08lx is not word aligned",
                (unsigned long)address);
        return TLS_REFUSED;
    }
    region = tls_region_at(b->map, address, 4u);
    if (region == NULL) {
        set_why(why, why_len, "helper store target 0x%08lx is not inside one mapped region",
                (unsigned long)address);
        return TLS_REFUSED;
    }
    if (region->kind != GR_REGION_DATA || region->host == NULL || region->whost == NULL) {
        set_why(why, why_len,
                "helper store target 0x%08lx is not a backed owned/writable DATA word",
                (unsigned long)address);
        return TLS_REFUSED;
    }
    if (gr_map_known_word(b->map, address, &was_known) != GR_OK) {
        set_why(why, why_len, "helper store target 0x%08lx has no modelled knownness",
                (unsigned long)address);
        return TLS_REFUSED;
    }
    /* Write identity is observed only when the region really carries it; the
     * all-known DATA copy has no epoch array, and 0 there must not be read as "the
     * epoch did not advance".  Kept in LOCALS until the store committed. */
    epoch_valid = (uint8_t)((gr_map_word_epoch(b->map, address, &epoch) == GR_OK) ? 1u : 0u);
    if (epoch_valid == 0u) {
        epoch = 0u;
    }
    status = gr_map_write_u32(b->map, address, b->r[TLS_STR_RD]);
    if (status != GR_OK) {
        set_why(why, why_len, "helper store at 0x%08lx refused: %s", (unsigned long)address,
                gr_status_name(status));
        return TLS_REFUSED;
    }
    b->writes += 1u;
    if (epoch_valid != 0u) {
        uint32_t after = 0u;

        if (gr_map_word_epoch(b->map, address, &after) == GR_OK) {
            epoch_after = after;
        }
    }
    b->tls_str_valid = 1u;
    b->tls_store_epoch_valid = epoch_valid;
    b->tls_store_epoch_before = epoch;
    b->tls_store_epoch_after = epoch_after;
    b->tls_store_va = address;
    b->tls_store_value = b->r[TLS_STR_RD];
    b->pc += 4u;
    return TLS_COMMITTED;
}

/* 0x0012ab88: bx lr.  The REAL LR decides PC and state; there is no canned
 * return.  An unknown LR or an unaligned ARM target is a fault with no slot and
 * no state change.  A Thumb target follows the runtime's existing explicit
 * unsupported-Thumb policy (record the observed state, then stop) instead of
 * guessing a value.  A legal ARM target is committed and the stage then ends: the
 * dispatch layer stops unsupported at that PC without fetching it, even when the
 * PC happens to be an otherwise supported dispatch point. */
static entry_dispatch tls_bx(entry_backend *b, uint32_t word, int *evaluated, char *why,
                             size_t why_len)
{
    if ((word & 0x0FFFFFF0u) != 0x012FFF10u || (word & 0xFu) != TLS_BX_RM) {
        set_why(why, why_len, "pinned word at 0x%08lx is not the helper's bx lr",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    if (!reg_known(b, TLS_LR_INDEX)) {
        set_why(why, why_len, "helper bx would read an unknown LR");
        return ENTRY_DISPATCH_FAULT;
    }
    if ((b->r[TLS_LR_INDEX] & 1u) != 0u) {
        b->thumb = 1u;
        b->state_known = 1u;
        b->pc = b->r[TLS_LR_INDEX] & ~1u;
        b->tls_steps += 1u;
        b->tls_bx_valid = 1u;
        b->tls_bx_pc = b->pc;
        *evaluated = 1;
        set_why(why, why_len,
                "helper bx target 0x%08lx selects Thumb, which is not implemented",
                (unsigned long)b->r[TLS_LR_INDEX]);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if ((b->r[TLS_LR_INDEX] & 2u) != 0u) {
        set_why(why, why_len, "helper bx target 0x%08lx is not word aligned",
                (unsigned long)b->r[TLS_LR_INDEX]);
        return ENTRY_DISPATCH_FAULT;
    }
    b->pc = b->r[TLS_LR_INDEX];
    b->tls_steps += 1u;
    b->tls_bx_valid = 1u;
    b->tls_bx_pc = b->pc;
    *evaluated = 1;
    set_why(why, why_len,
            "helper bx restored the real LR PC 0x%08lx; the opt-in helper stage ends after "
            "its five words, so that PC is not fetched or executed",
            (unsigned long)b->pc);
    return ENTRY_DISPATCH_UNSUPPORTED;
}

entry_dispatch entry_tls_step(entry_backend *b, int *evaluated, char *why, size_t why_len)
{
    const entry_pin *pin;
    tls_commit committed = TLS_REFUSED;
    size_t index;

    *evaluated = 0;
    if (b == NULL || b->tls_profile == 0u) {
        /* Every other profile stops at 0x0012aae4 exactly as it did before: that PC
         * is the caller profile's honest stop, not an instruction it executes. */
        set_why(why, why_len,
                "PC 0x%08lx is the caller's TLS helper, which only the opt-in "
                "arbiter-TLS profile executes",
                (unsigned long)((b != NULL) ? b->pc : 0u));
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (b->caller_profile == 0u || b->caller_stage == 0u ||
        b->caller_steps < (uint8_t)ENTRY_CALLER_WORDS || b->wrapper_svc_answered == 0u ||
        b->wrapper_steps < (uint8_t)4u) {
        set_why(why, why_len,
                "helper word 0x%08lx was reached without the caller stage's five words "
                "retiring after the answered svc",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    if (b->tls_steps >= (uint8_t)ENTRY_TLS_WORDS) {
        set_why(why, why_len, "all %u helper words were already executed at 0x%08lx",
                (unsigned int)ENTRY_TLS_WORDS, (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    pin = entry_tls_pin_for(b, b->pc);
    if (pin == NULL) {
        set_why(why, why_len, "0x%08lx is not one of the five pinned helper words",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    /* The stage is strictly sequential: word N may only run at the PC the pinned
     * original has for index N, so the BL -> MRC -> LDR -> STR -> BX order cannot
     * be re-entered or reordered.  A difference of two `const entry_pin *` is
     * ALREADY an element index; dividing it by sizeof(entry_pin) a second time
     * collapsed words 1..4 onto index 0, so the BL retired (0/8 == its own index
     * 0) and the stage then refused the MRC at 0x0012ab7c as "word 0 with 1 word
     * already retired" -- a guest fault instead of the real TPIDRUR0 read. */
    index = (size_t)(pin - ENTRY_TLS_PINS);
    if (index != (size_t)b->tls_steps) {
        set_why(why, why_len,
                "helper word 0x%08lx is word %lu of the stage, but %u word(s) already "
                "retired",
                (unsigned long)b->pc, (unsigned long)index, (unsigned int)b->tls_steps);
        return ENTRY_DISPATCH_FAULT;
    }
    /* Re-read the real word through the guest map before decoding it. */
    if (!verify_word(b, pin->pc, pin->word, why, why_len)) {
        return ENTRY_DISPATCH_FAULT;
    }
    switch (pin->pc) {
    case TLS_BL_PC:
        committed = tls_bl(b, pin->word, why, why_len);
        break;
    case TLS_MRC_PC:
        committed = tls_mrc(b, pin->word, why, why_len);
        break;
    case TLS_LDR_PC:
        committed = tls_ldr(b, pin->word, why, why_len);
        break;
    case TLS_STR_PC:
        committed = tls_str(b, pin->word, why, why_len);
        break;
    case TLS_BX_PC:
        return tls_bx(b, pin->word, evaluated, why, why_len);
    default:
        set_why(why, why_len, "0x%08lx is not a helper dispatch point", (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    if (committed != TLS_COMMITTED) {
        /* Refused: no register, flag, byte, epoch or slot moved. */
        return ENTRY_DISPATCH_FAULT;
    }
    b->tls_steps += 1u;
    *evaluated = 1;
    return ENTRY_DISPATCH_STEP;
}

void entry_tls_witness(const entry_backend *b, gr_entry_witness *out)
{
    out->tls_profile = b->tls_profile;
    out->tls_steps = b->tls_steps;
    out->tls_mrc_valid = b->tls_mrc_valid;
    out->tls_ldr_valid = b->tls_ldr_valid;
    out->tls_str_valid = b->tls_str_valid;
    out->tls_store_epoch_valid = b->tls_store_epoch_valid;
    out->tls_bx_valid = b->tls_bx_valid;
    out->tls_va = b->tls_va;
    out->tls_len = b->tls_len;
    out->tls_literal_va = b->tls_literal_va;
    out->tls_literal_value = b->tls_literal_value;
    out->tls_store_va = b->tls_store_va;
    out->tls_store_value = b->tls_store_value;
    out->tls_store_epoch_before = b->tls_store_epoch_before;
    out->tls_store_epoch_after = b->tls_store_epoch_after;
    out->tls_bx_pc = b->tls_bx_pc;
}

/* Initialiser: the caller profile's pinned prefix/stack/object table, its four
 * wrapper words and its five caller words, then the five helper words and the ONE
 * session-owned mapped TLS region.  A helper word that is not the original one, or
 * a TLS range that is absent/duplicated/unbacked/mistyped, is refused HERE, before
 * any guest byte can move. */
static gr_status tls_init_common(void **self, const gr_map *map, const gr_log *log,
                                 const gr_entry_launch *launch, char *why, size_t why_len)
{
    entry_backend *b;
    const gr_region *region;
    gr_status status;
    size_t i;

    if (launch != NULL) {
        status = gr_backend_entry_arbiter_caller_init_with_launch(self, map, log, launch, why,
                                                                 why_len);
    } else {
        status = gr_backend_entry_arbiter_caller_init(self, map, log, why, why_len);
    }
    if (status != GR_OK) {
        return status;
    }
    b = (entry_backend *)*self;
    for (i = 0u; i < ENTRY_TLS_PIN_COUNT; ++i) {
        if (!verify_word(b, ENTRY_TLS_PINS[i].pc, ENTRY_TLS_PINS[i].word, why, why_len)) {
            gr_backend_entry_fini(b);
            *self = NULL;
            return GR_E_BACKEND_PIN_MISMATCH;
        }
    }
    region = entry_tls_unique_region(map);
    if (!entry_tls_region_usable(region, why, why_len)) {
        gr_backend_entry_fini(b);
        *self = NULL;
        return GR_E_BACKEND_PIN_MISMATCH;
    }
    b->tls_va = region->va;
    b->tls_len = region->len;
    /* Pin the descriptor identity of THAT region ONCE; every later MRC compares
     * against it and never re-pins. */
    entry_tls_pin_capture(b, region);
    b->tls_profile = 1u;
    gr_log_emit(log, "entry-backend: tls profile base=0x%08lx bytes=%lu (session-owned, known=0)",
                (unsigned long)b->tls_va, (unsigned long)b->tls_len);
    return GR_OK;
}

gr_status gr_backend_entry_arbiter_tls_init(void **self, const gr_map *map, const gr_log *log,
                                            char *why, size_t why_len)
{
    return tls_init_common(self, map, log, NULL, why, why_len);
}

gr_status gr_backend_entry_arbiter_tls_init_with_launch(void **self, const gr_map *map,
                                                        const gr_log *log,
                                                        const gr_entry_launch *launch, char *why,
                                                        size_t why_len)
{
    return tls_init_common(self, map, log, launch, why, why_len);
}

static gr_status entry_tls_ops_init(void **self, const gr_map *map, const gr_log *log, char *why,
                                    size_t why_len)
{
    return gr_backend_entry_arbiter_tls_init(self, map, log, why, why_len);
}

/* A separate builtin ops identity: the runtime's typed witness guard recognises
 * exactly this pointer before it reads the entry_backend behind it. */
const gr_backend_ops gr_backend_entry_arbiter_tls_ops = {
    GR_ENTRY_ARBITER_TLS_BACKEND_NAME,
    entry_tls_ops_init,
    entry_ops_step,
    gr_backend_entry_fini,
};
