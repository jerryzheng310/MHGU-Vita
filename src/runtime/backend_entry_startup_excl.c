/* Exclusive monitor (LDREX/STREX) of the continuous startup stage.
 *
 * WHAT IS MODELLED
 *   Only the WORD encodings `ldrex Rt,[Rn]` and `strex Rd,Rt,[Rn]`.  Every other
 *   member of that encoding family (LDREXB/H/D, STREXB/H/D, and any conditional
 *   form -- the A32 exclusives are unconditional) is classified here and refused
 *   as unsupported, so an exclusive word can never be misread as a multiply, a
 *   swap or a plain single data transfer (all of which share the same bits).
 *
 * THE RESERVATION IS REAL
 *   `ldrex` reads the word through gr_map_read_u32 (so an unknown word refuses
 *   instead of inventing a value) and takes a reservation that carries:
 *     * the owning backend instance's own monotonic id (a second run can never
 *       consume it),
 *     * the guest word's VA,
 *     * that word's WRITE EPOCH at the moment it was read,
 *     * the identity of the region/backing the address resolved to (base, length
 *       and both pointers), re-checked at the STREX.
 *   A region without per-word write identity is refused outright: a reservation
 *   that could not observe a later same-value write would be a fake monitor.
 *
 * THE STREX OUTCOMES ARE SEPARATE
 *   * architectural exclusive success: every part of the reservation still
 *     matches -> the word is stored through gr_map_write_u32() (the only guest
 *     write path, so permissions/knownness/epoch are the model's), Rd = 0, the
 *     write counter advances by exactly one, and the reservation is consumed.
 *   * architectural exclusive failure: the reservation is absent, belongs to
 *     another instance, covers another address, the backing identity changed, or
 *     the word's epoch moved (an intermediate write -- INCLUDING one that stored
 *     the same value -- always moves it; the memory bytes are never compared,
 *     because equal bytes are not the same write). Then Rd = 1, nothing is
 *     stored, and the reservation is consumed.
 *   * FAULT: a real store is needed but the value register is unknown, or the
 *     map refuses the store.  That is not "the exclusive failed": the word
 *     retires zero slots, nothing moves, and the reservation is KEPT so the
 *     direct step API can retry after the operand/mapping is corrected.
 *
 * LIFETIME
 *   One monitor per backend instance, cleared by entry_startup_reservation_clear()
 *   at close.  This runtime models one main thread; it does not claim that thread
 *   scheduling or memory sharing exists.
 */
#include "backend_entry_startup_internal.h"

/* Bits 27..20 of the two word forms, plus the shared bits 11..4 = 1111 1001. */
#define EXCL_LDREX_MASK 0x0FF00FFFu
#define EXCL_LDREX_WORD 0x01900F9Fu
#define EXCL_STREX_MASK 0x0FF00FF0u
#define EXCL_STREX_WORD 0x01800F90u
#define EXCL_FAMILY_MASK 0xFFu
#define EXCL_FAMILY_BITS 0xF9u

/* Classify the encoding.  The two word forms this stage executes are matched
 * first; the rest of the family (bits 11..4 = 0xF9 with op 0x18..0x1F) is
 * reported as OTHER so it is refused rather than decoded as something else. */
static int excl_class(uint32_t word)
{
    uint32_t op;

    if ((word & EXCL_LDREX_MASK) == EXCL_LDREX_WORD) {
        return (word >> 28) == 0xEu ? ENTRY_EXCL_LDREX_WORD : ENTRY_EXCL_OTHER;
    }
    if ((word & EXCL_STREX_MASK) == EXCL_STREX_WORD) {
        return (word >> 28) == 0xEu ? ENTRY_EXCL_STREX_WORD : ENTRY_EXCL_OTHER;
    }
    op = (word >> 20) & 0xFFu;
    if (op >= 0x18u && op <= 0x1Fu && ((word >> 4) & EXCL_FAMILY_MASK) == EXCL_FAMILY_BITS) {
        return ENTRY_EXCL_OTHER;
    }
    return ENTRY_EXCL_NONE;
}

int entry_a32_exclusive_class(uint32_t word)
{
    return excl_class(word);
}

/* Returns 1 only when the reservation still names exactly this word: same
 * instance, same VA, same backing identity and the same write epoch.  Every
 * failure is the architectural exclusive failure (not a fault), so the caller
 * publishes Rd = 1 without storing anything. */
static int reservation_matches(entry_backend *b, uint32_t address, uint32_t *epoch_now,
                               char *why, size_t why_len)
{
    const gr_region *region;
    uint32_t epoch = 0u;

    if (b->excl_owner == 0u) {
        set_why(why, why_len, "STREX at 0x%08lx refused architecturally: this run owns no monitor",
                (unsigned long)address);
        return 0;
    }
    if (b->excl_live_owner != b->excl_owner) {
        set_why(why, why_len,
                "STREX at 0x%08lx refused architecturally: the reservation was armed by owner "
                "%lu, not by the live owner %lu",
                (unsigned long)address, (unsigned long)b->excl_live_owner,
                (unsigned long)b->excl_owner);
        return 0;
    }
    if (b->excl_valid == 0u) {
        set_why(why, why_len, "STREX at 0x%08lx refused architecturally: no reservation is held",
                (unsigned long)address);
        return 0;
    }
    if (b->excl_va != address) {
        set_why(why, why_len,
                "STREX at 0x%08lx refused architecturally: the reservation covers 0x%08lx",
                (unsigned long)address, (unsigned long)b->excl_va);
        return 0;
    }
    region = entry_region_at(b->map, address, 4u);
    if (region == NULL) {
        set_why(why, why_len,
                "STREX at 0x%08lx refused architecturally: the address no longer resolves",
                (unsigned long)address);
        return 0;
    }
    if (region->va != b->excl_region_va || region->len != b->excl_region_len ||
        region->host != b->excl_host || region->whost != b->excl_whost) {
        set_why(why, why_len,
                "STREX at 0x%08lx refused architecturally: the backing identity changed since the "
                "reservation",
                (unsigned long)address);
        return 0;
    }
    if (region->epoch != b->excl_epoch_array) {
        /* Same VALUES, different identity: an array that was replaced after the
         * reservation can no longer witness the write it promised to watch. */
        set_why(why, why_len,
                "STREX at 0x%08lx refused architecturally: the region's write-identity array was "
                "replaced after the reservation",
                (unsigned long)address);
        return 0;
    }
    if (gr_map_word_epoch(b->map, address, &epoch) != GR_OK) {
        set_why(why, why_len,
                "STREX at 0x%08lx refused architecturally: the word lost its write identity",
                (unsigned long)address);
        return 0;
    }
    if (epoch != b->excl_epoch) {
        set_why(why, why_len,
                "STREX at 0x%08lx refused architecturally: the word was written after the "
                "reservation (epoch %lu -> %lu)",
                (unsigned long)address, (unsigned long)b->excl_epoch, (unsigned long)epoch);
        return 0;
    }
    *epoch_now = epoch;
    return 1;
}

/* Consume the reservation.  Called for BOTH architectural outcomes, never for a
 * fault (a fault left the word unexecuted). */
/* Drops the reservation BINDING.  Used for both architectural outcomes (success and
 * exclusive failure).  The live owner id is deliberately kept: it identifies the
 * running instance across slices, while what is dropped here is only the binding. */
static void reservation_consume(entry_backend *b)
{
    if (b->excl_valid != 0u) {
        b->excl_cleared += 1u;
    }
    b->excl_valid = 0u;
    b->excl_va = 0u;
    b->excl_epoch = 0u;
    b->excl_region_va = 0u;
    b->excl_region_len = 0u;
    b->excl_host = NULL;
    b->excl_whost = NULL;
    b->excl_epoch_array = NULL;
    b->excl_live_owner = 0u;
}

/* Consumes ONLY the reservation BINDING.  A real kernel entry drops the monitor but
 * the running instance keeps its identity: this is what a SUCCESSFUL SVC #0x02 uses,
 * so a following LDREX on the same run still arms and matches (its live owner id was
 * never touched).  The word/epoch/backing binding is dropped and counted exactly like
 * any other architectural consumption. */
void entry_startup_reservation_release(entry_backend *b)
{
    if (b == NULL) {
        return;
    }
    reservation_consume(b);
}

/* Lifetime end (the one fini): every part of the monitor goes away, including the
 * live owner id, so a freed/reused instance can never be matched by a stale one.
 * The compat memory-query model is revoked here too (it allocates nothing, so this
 * only drops its binding); it must never survive the instance that owned it. */
void entry_startup_reservation_clear(entry_backend *b)
{
    if (b == NULL) {
        return;
    }
    entry_startup_reservation_release(b);
    b->excl_owner = 0u;
    gr_mq_model_release(&b->mq);
}

static entry_dispatch excl_ldrex(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t rn = (word >> 16) & 0xFu;
    uint32_t rt = (word >> 12) & 0xFu;
    uint32_t address;
    uint32_t value = 0u;
    uint32_t epoch = 0u;
    const gr_region *region;
    gr_status status;

    if (rn == 15u || rt == 15u) {
        set_why(why, why_len, "LDREX with pc as base or destination at PC 0x%08lx",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (!reg_known(b, rn)) {
        set_why(why, why_len, "LDREX would read an unknown base r%lu", (unsigned long)rn);
        return ENTRY_DISPATCH_FAULT;
    }
    address = b->r[rn];
    if ((address & 3u) != 0u) {
        set_why(why, why_len, "LDREX address 0x%08lx is not word aligned",
                (unsigned long)address);
        return ENTRY_DISPATCH_FAULT;
    }
    region = entry_region_at(b->map, address, 4u);
    if (region == NULL || region->host == NULL) {
        set_why(why, why_len, "LDREX address 0x%08lx is not readable inside one mapped region",
                (unsigned long)address);
        return ENTRY_DISPATCH_FAULT;
    }
    if (gr_map_word_epoch(b->map, address, &epoch) != GR_OK) {
        set_why(why, why_len,
                "LDREX address 0x%08lx carries no per-word write identity, so no honest "
                "reservation can be taken (a later same-value write would be invisible)",
                (unsigned long)address);
        return ENTRY_DISPATCH_FAULT;
    }
    status = gr_map_read_u32(b->map, address, &value);
    if (status != GR_OK) {
        set_why(why, why_len, "LDREX at 0x%08lx refused: %s", (unsigned long)address,
                gr_status_name(status));
        return ENTRY_DISPATCH_FAULT;
    }
    b->r[rt] = value;
    b->r_known_mask |= (1u << rt);
    b->excl_valid = 1u;
    b->excl_va = address;
    b->excl_epoch = epoch;
    b->excl_region_va = region->va;
    b->excl_region_len = region->len;
    b->excl_host = region->host;
    b->excl_whost = region->whost;
    b->excl_epoch_array = region->epoch; /* the LIVE array this epoch came from */
    b->excl_live_owner = b->excl_owner;  /* the owner that really armed it      */
    b->excl_acquired += 1u;
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

static entry_dispatch excl_strex(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t rn = (word >> 16) & 0xFu;
    uint32_t rd = (word >> 12) & 0xFu;
    uint32_t rt = word & 0xFu;
    uint32_t address;
    uint32_t epoch_now = 0u;
    gr_status status;

    if (rn == 15u || rd == 15u || rt == 15u) {
        set_why(why, why_len, "STREX with pc as base, status or value at PC 0x%08lx",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (rd == rn || rd == rt) {
        /* ARMv6K: STREX with Rd == Rn (the status would overwrite the address) or
         * Rd == Rt (the status would overwrite the value) is UNPREDICTABLE.  It is
         * refused HERE, before the base/value registers are read and before the
         * monitor is touched, so the custom "store, then publish the status" order is
         * never invented. */
        set_why(why, why_len,
                "STREX with Rd == Rn or Rd == Rt at PC 0x%08lx is UNPREDICTABLE in ARMv6K; "
                "refusing instead of inventing an ordering",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (!reg_known(b, rn)) {
        set_why(why, why_len, "STREX would read an unknown base r%lu", (unsigned long)rn);
        return ENTRY_DISPATCH_FAULT;
    }
    address = b->r[rn];
    if ((address & 3u) != 0u) {
        set_why(why, why_len, "STREX address 0x%08lx is not word aligned",
                (unsigned long)address);
        return ENTRY_DISPATCH_FAULT;
    }
    if (!reservation_matches(b, address, &epoch_now, why, why_len)) {
        /* Architectural exclusive failure: publish Rd = 1 and store NOTHING.  The
         * reservation is consumed, exactly like a real monitor. */
        b->r[rd] = 1u;
        b->r_known_mask |= (1u << rd);
        b->excl_failed += 1u;
        b->excl_last_state_valid = 1u;
        b->excl_last_ok = 0u;
        b->excl_last_va = address;
        reservation_consume(b);
        b->pc += 4u;
        return ENTRY_DISPATCH_STEP;
    }
    /* A real store is required, so the value must be guest-known: an unknown
     * value is a refusal with zero slots and the reservation is kept, so the word
     * can be retried once the operand is established. */
    if (!reg_known(b, rt)) {
        set_why(why, why_len,
                "STREX at 0x%08lx would store an unknown r%lu; refusing with zero slots and "
                "keeping the reservation",
                (unsigned long)address, (unsigned long)rt);
        return ENTRY_DISPATCH_FAULT;
    }
    status = gr_map_write_u32(b->map, address, b->r[rt]);
    if (status != GR_OK) {
        set_why(why, why_len,
                "STREX store at 0x%08lx refused: %s; reservation kept for a corrected retry",
                (unsigned long)address, gr_status_name(status));
        return ENTRY_DISPATCH_FAULT;
    }
    /* The word was guest-known before the reservation (the LDREX read it as a
     * known word of a tracked region), so the known-word counters cannot change
     * here; only the real store count does. */
    b->writes += 1u;
    b->r[rd] = 0u;
    b->r_known_mask |= (1u << rd);
    b->excl_succeeded += 1u;
    b->excl_last_state_valid = 1u;
    b->excl_last_ok = 1u;
    b->excl_last_va = address;
    (void)epoch_now;
    reservation_consume(b);
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

entry_dispatch entry_a32_exclusive(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    int cls = excl_class(word);

    switch (cls) {
    case ENTRY_EXCL_LDREX_WORD:
        return excl_ldrex(b, word, why, why_len);
    case ENTRY_EXCL_STREX_WORD:
        return excl_strex(b, word, why, why_len);
    case ENTRY_EXCL_OTHER:
        set_why(why, why_len,
                "exclusive-access encoding 0x%08lx at PC 0x%08lx: only the word LDREX/STREX forms "
                "are modelled (byte/half/double/conditional forms are not)",
                (unsigned long)word, (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    default:
        set_why(why, why_len, "0x%08lx at PC 0x%08lx is not an exclusive-access encoding",
                (unsigned long)word, (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
}
