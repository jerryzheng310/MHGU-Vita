/* Stack-transfer and push/pop execution for the bounded ARM entry backend.
 * Split from backend_entry.c to keep each translation unit under 64 KiB.
 * Bodies are byte-identical to the original except for removal of the
 * `static` linkage on functions that main calls, and the addition of
 * `static` on helpers that only this TU needs. */

#include "backend_entry_internal.h"
#include "backend_entry_startup_internal.h"

/* ---------- internal helpers (private to this TU) ---------- */

static const gr_region *find_stack(const gr_map *map)
{
    size_t i;
    const gr_region *found = NULL;

    for (i = 0; i < map->count; ++i) {
        if (map->regions[i].kind == GR_REGION_STACK) {
            if (found != NULL) {
                return NULL; /* ambiguous: more than one stack region */
            }
            found = &map->regions[i];
        }
    }
    return found;
}

static int push_record_find(const entry_backend *b, uint32_t slot, uint32_t reg, uint32_t *raw,
                            uint8_t *known, uint32_t *epoch)
{
    uint32_t i;

    for (i = 0u; i < b->push_count; ++i) {
        if (b->pushes[i].slot == slot && b->pushes[i].reg == (uint8_t)reg) {
            *raw = b->pushes[i].raw;
            *known = b->pushes[i].known;
            *epoch = b->pushes[i].epoch;
            return (int)i;
        }
    }
    return -1;
}

static void push_record_remove(entry_backend *b, int index)
{
    uint32_t i = (uint32_t)index;

    if (index < 0 || (uint32_t)index >= b->push_count) {
        return;
    }
    for (; i + 1u < b->push_count; ++i) {
        b->pushes[i] = b->pushes[i + 1u];
    }
    b->push_count -= 1u;
}

/* ---------- shared helpers (called from both TUs) ---------- */

int slot_in_stack(const entry_backend *b, uint32_t va, uint32_t len)
{
    return (uint64_t)va >= b->stack_va &&
           (uint64_t)va + len <= (uint64_t)b->stack_va + b->stack_bytes;
}

/* ---------- stack verification (called from main init) ---------- */

gr_status verify_stack(entry_backend *b, int sp_supplied, char *why, size_t why_len)
{
    const gr_region *stack = find_stack(b->map);
    uint32_t known = 0u;
    uint32_t total = 0u;
    uint32_t top;
    gr_status status;

    if (stack == NULL) {
        set_why(why, why_len, "ctor backend needs exactly one %s region",
                GR_ENTRY_CTOR_STACK_NAME);
        return GR_E_BACKEND_PIN_MISMATCH;
    }
    if (stack->host == NULL || stack->whost == NULL || stack->known == NULL ||
        stack->known_mode != (uint8_t)GR_KNOWN_TRACKED || stack->granule != 4u) {
        set_why(why, why_len, "stack region is not owned writable word-tracked storage");
        return GR_E_BACKEND_PIN_MISMATCH;
    }
    if (stack->len == 0u || (stack->len % 4u) != 0u || (stack->va % 4u) != 0u ||
        (stack->va & (ENTRY_STACK_ALIGN - 1u)) != 0u) {
        set_why(why, why_len, "stack region size/address is not word aligned");
        return GR_E_BACKEND_PIN_MISMATCH;
    }
    top = stack->va + stack->len; /* both validated <= 2^32 by the map */
    if (top != GR_ENTRY_CTOR_STACK_TOP) {
        set_why(why, why_len, "stack top 0x%08lx is not the launch-policy top 0x%08lx",
                (unsigned long)top, (unsigned long)GR_ENTRY_CTOR_STACK_TOP);
        return GR_E_BACKEND_PIN_MISMATCH;
    }
    if (stack->va < GR_ENTRY_CTOR_STACK_HEAP_BASE) {
        set_why(why, why_len, "stack base 0x%08lx falls below the modelled heap base",
                (unsigned long)stack->va);
        return GR_E_BACKEND_PIN_MISMATCH;
    }
    status = gr_map_known_span(b->map, stack->va, stack->len, &known, &total);
    if (status != GR_OK || known != 0u || total != stack->len / 4u) {
        set_why(why, why_len, "stack knownness must start all-unknown (%lu known of %lu)",
                (unsigned long)known, (unsigned long)total);
        return GR_E_BACKEND_PIN_MISMATCH;
    }
    b->stack_va = stack->va;
    b->stack_bytes = stack->len;
    b->stack_words = stack->len / 4u;
    b->stack_words_known = 0u;

    if (sp_supplied) {
        if (!reg_known(b, 13u)) {
            set_why(why, why_len, "launch supplies an SP slot it does not declare known");
            return GR_E_INVALID_ARG;
        }
        if (b->r[13] < stack->va || b->r[13] > top || (b->r[13] & 3u) != 0u) {
            set_why(why, why_len, "launch SP 0x%08lx is outside the mapped stack",
                    (unsigned long)b->r[13]);
            return GR_E_INVALID_ARG;
        }
    } else {
        b->r[13] = top;
        b->r_known_mask |= (1u << 13);
    }
    return GR_OK;
}

/* ---------- PUSH/POP/BX/STR execution (called from main dispatch) ---------- */

/* PUSH {list} = STMDB sp!,{list}.  The whole target span is validated before a
 * word is written, so a refusal leaves memory and SP untouched.  An unknown
 * source register is copied raw with its knownness cleared: a typed transfer,
 * not a conversion of unknown memory into an integer. */
/* Shared PUSH core.  `word` is the instruction really in front of the PC: the old
 * pinned exec_push() below resolves its pin first and then calls this, so every
 * older profile keeps the identical check, message and behaviour, while the
 * continuous startup stage passes the word it fetched from the executable region.
 * The whole target span, the provenance capacity and every slot's write identity
 * are validated BEFORE a byte is written, and an unknown source register is still
 * copied raw with its knownness cleared (a typed transfer, not an invented zero). */
/* Shared frame-save transaction: `regs[0..count)` are the SOURCE registers in
 * ascending list order and are written to [sp - 4*count, sp).  Every caller (the list
 * PUSH core below, the canonical single-store PUSH alias and the older pinned
 * profiles through exec_push) runs exactly this ONE transaction, so the atomic
 * preflight, the write identity, the knownness rules and the provenance ledger of a
 * frame save can never drift apart between them.
 *
 * ATOMIC PREFLIGHT: every target slot is proven to be tracked word-granular storage
 * whose write identity can still ADVANCE before a single byte, counter or ledger
 * record moves.  The shared gr_map_write_u32_typed() refuses a slot whose epoch is
 * already UINT32_MAX, so without this check a LATER saturated slot could fail after
 * an EARLIER slot of the same frame had already been stored. */
static entry_dispatch push_frame_commit(entry_backend *b, const uint8_t *regs, uint32_t count,
                                        char *why, size_t why_len)
{
    uint32_t new_sp;
    uint32_t k;
    uint8_t *host = NULL;
    gr_status status;

    if (count == 0u || count > 16u) {
        set_why(why, why_len, "a frame save of %lu register(s) is not representable",
                (unsigned long)count);
        return ENTRY_DISPATCH_FAULT;
    }
    if (!reg_known(b, 13u)) {
        set_why(why, why_len, "PUSH needs a known SP");
        return ENTRY_DISPATCH_FAULT;
    }
    if (b->push_count + count > ENTRY_PUSH_MAX) {
        set_why(why, why_len, "PUSH provenance table is full");
        return ENTRY_DISPATCH_FAULT;
    }
    if ((uint64_t)b->r[13] < (uint64_t)b->stack_va + 4u * count) {
        set_why(why, why_len, "PUSH would underflow the mapped stack at SP 0x%08lx",
                (unsigned long)b->r[13]);
        return ENTRY_DISPATCH_FAULT;
    }
    new_sp = b->r[13] - 4u * count;
    if (!slot_in_stack(b, new_sp, 4u * count)) {
        set_why(why, why_len, "PUSH span [0x%08lx,0x%08lx) leaves the mapped stack",
                (unsigned long)new_sp, (unsigned long)(new_sp + 4u * count));
        return ENTRY_DISPATCH_FAULT;
    }
    /* ATOMIC PREFLIGHT.  Before a single counter or byte moves, prove that the region
     * that really backs [new_sp, new_sp + 4*count) is the tracked, word-granular,
     * epoch-carrying STACK storage the typed store below requires, and that every slot
     * has modelled knownness and write identity.  gr_map_write_u32_typed() refuses a
     * non-tracked region with GR_E_MAP_INVALID, and the old order had already bumped
     * stack_words_known by then, so a mixed-knownness frame could fail halfway.  With
     * the whole span preflighted (and no concurrent map mutation in this one-writer
     * runtime) the write loop below cannot fail.  This is NOT the init-time
     * verify_stack(), which additionally demands the initial all-poison knownness. */
    {
        const gr_region *stack_region = entry_region_at(b->map, new_sp, 4u * count);
        uint32_t probe = 0u;

        if (stack_region == NULL || stack_region->kind != GR_REGION_STACK) {
            set_why(why, why_len,
                    "PUSH target [0x%08lx,0x%08lx) is not inside the mapped STACK region",
                    (unsigned long)new_sp, (unsigned long)(new_sp + 4u * count));
            return ENTRY_DISPATCH_FAULT;
        }
        if (stack_region->host == NULL || stack_region->whost == NULL ||
            stack_region->known == NULL ||
            stack_region->known_mode != (uint8_t)GR_KNOWN_TRACKED ||
            stack_region->granule != 4u || stack_region->epoch == NULL) {
            set_why(why, why_len,
                    "PUSH target region 0x%08lx is not tracked word-granular storage with write "
                    "identity; the transfer is refused before any store",
                    (unsigned long)stack_region->va);
            return ENTRY_DISPATCH_FAULT;
        }
        for (k = 0u; k < count; ++k) {
            uint8_t slot_known = 0u;

            if (gr_map_known_word(b->map, new_sp + 4u * k, &slot_known) != GR_OK) {
                set_why(why, why_len, "PUSH slot 0x%08lx has no modelled knownness",
                        (unsigned long)(new_sp + 4u * k));
                return ENTRY_DISPATCH_FAULT;
            }
            if (gr_map_word_epoch(b->map, new_sp + 4u * k, &probe) != GR_OK) {
                set_why(why, why_len, "PUSH slot 0x%08lx has no write-epoch identity",
                        (unsigned long)(new_sp + 4u * k));
                return ENTRY_DISPATCH_FAULT;
            }
            /* The identity must be able to ADVANCE, not merely to exist.  A slot
             * already at UINT32_MAX would be refused by the typed store, so testing
             * it here -- for EVERY slot, before the first store -- is what keeps the
             * whole frame atomic instead of leaving an earlier slot written.  No
             * rollback and no bound widening: the refusal simply happens earlier. */
            if (probe == 0xFFFFFFFFu) {
                set_why(why, why_len,
                        "PUSH slot 0x%08lx already carries the maximum write epoch, so its "
                        "identity cannot advance; refusing before the first store",
                        (unsigned long)(new_sp + 4u * k));
                return ENTRY_DISPATCH_FAULT;
            }
        }
    }
    status = gr_map_span_writable(b->map, new_sp, 4u * count, &host);
    if (status != GR_OK) {
        set_why(why, why_len, "PUSH target span is not writable: %s", gr_status_name(status));
        return ENTRY_DISPATCH_FAULT;
    }
    (void)host;
    /* Identity metadata must exist for every saved slot BEFORE any store, so a
     * missing epoch can never leave a partially written frame. */
    for (k = 0u; k < count; ++k) {
        uint32_t epoch_probe = 0u;

        if (gr_map_word_epoch(b->map, new_sp + 4u * k, &epoch_probe) != GR_OK) {
            set_why(why, why_len, "PUSH slot 0x%08lx has no write-epoch identity",
                    (unsigned long)(new_sp + 4u * k));
            return ENTRY_DISPATCH_FAULT;
        }
    }

    for (k = 0u; k < count; ++k) {
        uint32_t src = (uint32_t)regs[k];
        uint32_t slot = new_sp + 4u * k;
        uint8_t was_known = 0u;
        uint8_t known = (uint8_t)reg_known(b, src);

        if (gr_map_known_word(b->map, slot, &was_known) == GR_OK && was_known != known) {
            if (known) {
                b->stack_words_known += 1u;
            } else if (b->stack_words_known > 0u) {
                b->stack_words_known -= 1u;
            }
        }
        status = gr_map_write_u32_typed(b->map, slot, b->r[src], (int)known);
        if (status != GR_OK) {
            set_why(why, why_len, "PUSH store at 0x%08lx failed after validation: %s",
                    (unsigned long)slot, gr_status_name(status));
            return ENTRY_DISPATCH_FAULT;
        }
        b->pushes[b->push_count].slot = slot;
        b->pushes[b->push_count].reg = (uint8_t)src;
        b->pushes[b->push_count].known = known;
        b->pushes[b->push_count].raw = b->r[src];
        {
            uint32_t epoch = 0u;

            if (gr_map_word_epoch(b->map, slot, &epoch) != GR_OK) {
                set_why(why, why_len, "PUSH slot 0x%08lx lost its write identity",
                        (unsigned long)slot);
                return ENTRY_DISPATCH_FAULT;
            }
            b->pushes[b->push_count].epoch = epoch;
        }
        b->push_count += 1u;
        b->writes += 1u;
    }
    b->r[13] = new_sp;
    b->r_known_mask |= (1u << 13);
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

/* The list PUSH encoding: decode the register list (a real bit list, ascending
 * register order = ascending slot address) and hand the operands to the shared
 * transaction above.  The encoding checks are unchanged. */
entry_dispatch entry_push_core(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint8_t regs[16];
    uint32_t list;
    uint32_t count = 0u;
    uint32_t i;

    if ((word & 0x0FFF0000u) != 0x092D0000u) {
        set_why(why, why_len, "word at 0x%08lx is not PUSH {list} (STMDB sp!)",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    list = word & 0xFFFFu;
    if (list == 0u || (list & (1u << 15)) != 0u) {
        set_why(why, why_len, "PUSH list is empty or contains pc");
        return ENTRY_DISPATCH_FAULT;
    }
    for (i = 0u; i < 16u; ++i) {
        if ((list & (1u << i)) != 0u) {
            regs[count] = (uint8_t)i;
            count += 1u;
        }
    }
    return push_frame_commit(b, regs, count, why, why_len);
}

/* The canonical SINGLE-REGISTER PUSH alias `str Rt,[sp,#-4]!` (the original words
 * 0xE52DE004 at 0x0012BA80 and 0xE52D0004 at 0x0012C254).  It is decoded by its
 * FIELDS at any PC and runs the SAME frame-save transaction as a one-entry list, so
 * there is exactly one preflight, one ledger and one identity rule.  Rt == sp/pc is
 * not a canonical save and is refused instead of being guessed; a non-canonical
 * SP-writeback store never reaches this function (the decoder refuses it before any
 * memory access). */
entry_dispatch entry_push_single_core(entry_backend *b, uint32_t rt, char *why, size_t why_len)
{
    uint8_t regs[1];

    /* `str Rt,[sp,#-4]!` is a real frame save for every general register INCLUDING lr:
     * the original word 0xE52DE004 at 0x0012BA80 explicitly saves LR before the callee
     * touches it, so r14 is a canonical save and must reach the shared transaction (the
     * matching `ldr pc,[sp],#4` consumes that r14 receipt).  Only sp (which has no
     * representable save slot) and pc/out-of-range field values stay refused, still
     * BEFORE any memory access. */
    if (rt == 13u || rt >= 15u) {
        set_why(why, why_len,
                "a canonical single-register PUSH of r%lu (sp, pc or an out-of-range field) "
                "is not a representable frame save; refusing before any memory access",
                (unsigned long)rt);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    regs[0] = (uint8_t)rt;
    return push_frame_commit(b, regs, 1u, why, why_len);
}

/* The old pinned wrapper: resolve the pin FIRST (so every existing profile keeps
 * exactly the same condition and the same message) and then run the shared core. */
entry_dispatch exec_push(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = path_pin_for(b, b->pc);

    if (pin == NULL || (pin->word & 0x0FFF0000u) != 0x092D0000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not PUSH {list} (STMDB sp!)",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    return entry_push_core(b, pin->word, why, why_len);
}

/* POP {list} = LDMIA sp!,{list}.  Every slot is inspected (raw bits + knownness
 * + push provenance) before any register or SP changes.  An unknown slot may
 * only restore its register if this backend pushed exactly that slot from that
 * register with those identical raw bits; then the raw value is restored and
 * the register stays unknown.  A PC value must be known and word-aligned ARM. */
/* Shared POP core.  `require_supported_pc` is the only difference between the two
 * callers: the old pinned stages judge the restored PC against their pin tables
 * exactly as before (1), while the continuous startup stage accepts whatever real
 * return target the frame restores (0) -- a return is not a stop.  Everything
 * else (whole-frame validation before any register/SP change, provenance, write
 * identity, unknown-slot rules, Thumb refusal) is shared, not re-implemented. */
/* Shared frame-restore transaction: `regs[0..count)` are the DESTINATION registers
 * in ascending slot order and are read from [sp, sp + 4*count).  Every caller (the
 * list POP core below, the canonical single-load POP alias and the older pinned
 * profiles through exec_pop) runs exactly this ONE transaction, so the whole-frame
 * validation before any register/SP change, the provenance receipts, the write
 * identity, the unknown-slot rules and the Thumb refusal can never drift apart.
 *
 * A destination of r15 is the POP-pc case: the slot must be guest-known, must still
 * carry the LR provenance receipt it was saved with (same raw value, same knownness,
 * same write epoch) and must select a word-aligned ARM target.  Nothing is read from
 * the raw r15 slot and no return address is guessed. */
static entry_dispatch pop_frame_commit(entry_backend *b, const uint8_t *regs, uint32_t count,
                                       char *why, size_t why_len)
{
    uint32_t sp;
    uint32_t k;
    uint32_t dst;
    uint32_t raws[16];
    uint8_t knowns[16];
    int record_index[16];
    int pc_loaded = 0;
    uint8_t *host = NULL;
    gr_status status;

    if (count == 0u || count > 16u) {
        set_why(why, why_len, "a frame restore of %lu register(s) is not representable",
                (unsigned long)count);
        return ENTRY_DISPATCH_FAULT;
    }
    if (!reg_known(b, 13u)) {
        set_why(why, why_len, "POP needs a known SP");
        return ENTRY_DISPATCH_FAULT;
    }
    sp = b->r[13];
    if ((uint64_t)sp + 4u * count > (uint64_t)b->stack_va + b->stack_bytes) {
        set_why(why, why_len, "POP span at SP 0x%08lx leaves the mapped stack", (unsigned long)sp);
        return ENTRY_DISPATCH_FAULT;
    }
    if (!slot_in_stack(b, sp, 4u * count)) {
        set_why(why, why_len, "POP span at SP 0x%08lx leaves the mapped stack", (unsigned long)sp);
        return ENTRY_DISPATCH_FAULT;
    }
    status = gr_map_span_writable(b->map, sp, 4u * count, &host);
    if (status != GR_OK) {
        set_why(why, why_len, "POP source span is not readable/writable: %s",
                gr_status_name(status));
        return ENTRY_DISPATCH_FAULT;
    }

    /* Phase 1: decode every slot and validate provenance/identity/PC legality.
     * Nothing in the live backend is modified here: a refusal leaves PC, T,
     * registers, SP, memory and provenance records exactly as they were. */
    for (k = 0u; k < count; ++k) {
        dst = (uint32_t)regs[k];
        {
            uint8_t known = 0u;
            uint32_t saved_raw = 0u;
            uint8_t saved_known = 0u;
            uint32_t saved_epoch = 0u;
            uint32_t epoch = 0u;
            uint32_t find_reg;
            int index;

            raws[k] = ((uint32_t)host[4u * k]) | ((uint32_t)host[4u * k + 1u] << 8) |
                      ((uint32_t)host[4u * k + 2u] << 16) | ((uint32_t)host[4u * k + 3u] << 24);
            if (gr_map_known_word(b->map, sp + 4u * k, &known) != GR_OK) {
                set_why(why, why_len, "POP slot 0x%08lx has no modelled knownness",
                        (unsigned long)(sp + 4u * k));
                return ENTRY_DISPATCH_FAULT;
            }
            if (gr_map_word_epoch(b->map, sp + 4u * k, &epoch) != GR_OK) {
                set_why(why, why_len, "POP slot 0x%08lx has no write-epoch identity",
                        (unsigned long)(sp + 4u * k));
                return ENTRY_DISPATCH_FAULT;
            }
            knowns[k] = known;
            record_index[k] = -1;
            /* A POP of PC consumes the record of the register PUSH actually
             * saved into that slot: LR is recorded as r14, while the POP list
             * names pc (r15).  Matching by r15 would never consume it. */
            find_reg = (dst == 15u) ? 14u : dst;
            index = push_record_find(b, sp + 4u * k, find_reg, &saved_raw, &saved_known,
                                     &saved_epoch);
            if (index >= 0) {
                if (saved_raw != raws[k] || saved_known != known || saved_epoch != epoch) {
                    set_why(why, why_len,
                            "POP slot 0x%08lx no longer holds the pushed r%lu value/identity",
                            (unsigned long)(sp + 4u * k), (unsigned long)find_reg);
                    return ENTRY_DISPATCH_FAULT;
                }
                record_index[k] = index;
            }
            if (dst == 15u) {
                if (!known) {
                    set_why(why, why_len, "POP pc from unknown stack slot 0x%08lx",
                            (unsigned long)(sp + 4u * k));
                    return ENTRY_DISPATCH_FAULT;
                }
                if (index < 0) {
                    set_why(why, why_len,
                            "POP pc slot 0x%08lx has no LR push provenance",
                            (unsigned long)(sp + 4u * k));
                    return ENTRY_DISPATCH_FAULT;
                }
                if ((raws[k] & 1u) != 0u) {
                    /* No Thumb executor exists.  Refuse the WHOLE POP with no
                     * state change rather than half-committing T/PC. */
                    set_why(why, why_len,
                            "POP pc target 0x%08lx selects Thumb; whole POP refused atomically",
                            (unsigned long)raws[k]);
                    return ENTRY_DISPATCH_FAULT;
                }
                if ((raws[k] & 2u) != 0u) {
                    set_why(why, why_len, "POP pc target 0x%08lx is not word aligned",
                            (unsigned long)raws[k]);
                    return ENTRY_DISPATCH_FAULT;
                }
            } else if (!known && index < 0) {
                set_why(why, why_len,
                        "POP r%lu from unknown slot 0x%08lx without push provenance",
                        (unsigned long)dst, (unsigned long)(sp + 4u * k));
                return ENTRY_DISPATCH_FAULT;
            }
        }
    }

    /* Phase 2: commit.  No failure path remains, so SP, registers, provenance
     * and PC move as a unit; T and CPSR are untouched. */
    for (k = 0u; k < count; ++k) {
        dst = (uint32_t)regs[k];
        if (record_index[k] >= 0) {
            int removed = record_index[k];
            uint32_t j;

            push_record_remove(b, removed);
            /* Removing shifts later records; fix the stored indices. */
            for (j = k + 1u; j < count; ++j) {
                if (record_index[j] > removed) {
                    record_index[j] -= 1u;
                }
            }
        }
        if (dst == 15u) {
            b->pc = raws[k];
            pc_loaded = 1;
        } else {
            b->r[dst] = raws[k];
            if (knowns[k]) {
                b->r_known_mask |= (1u << dst);
            } else {
                b->r_known_mask &= ~(1u << dst);
            }
        }
    }
    b->r[13] = sp + 4u * count;
    b->r_known_mask |= (1u << 13);
    if (!pc_loaded) {
        /* PC was not in the list: advance past the POP instruction. */
        b->pc += 4u;
    }
    return ENTRY_DISPATCH_STEP;
}

/* The list POP encoding: decode the destination registers in ascending slot order
 * and hand them to the shared transaction; the older pinned stages then judge the
 * restored PC against their pin tables exactly as before. */
entry_dispatch entry_pop_core(entry_backend *b, uint32_t word, int require_supported_pc, char *why,
                             size_t why_len)
{
    uint8_t regs[16];
    uint32_t list;
    uint32_t count = 0u;
    uint32_t i;
    entry_dispatch result;

    if ((word & 0x0FFF0000u) != 0x08BD0000u) {
        set_why(why, why_len, "word at 0x%08lx is not POP {list} (LDMIA sp!)",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    list = word & 0xFFFFu;
    if (list == 0u) {
        set_why(why, why_len, "POP list is empty");
        return ENTRY_DISPATCH_FAULT;
    }
    for (i = 0u; i < 16u; ++i) {
        if ((list & (1u << i)) != 0u) {
            regs[count] = (uint8_t)i;
            count += 1u;
        }
    }
    result = pop_frame_commit(b, regs, count, why, why_len);
    if (result != ENTRY_DISPATCH_STEP || require_supported_pc == 0) {
        return result;
    }
    if (!pc_supported(b, b->pc) && b->pc != GR_ENTRY_CTOR_RETURN_PC) {
        set_why(why, why_len, "POP pc target 0x%08lx has no supported block",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    return ENTRY_DISPATCH_STEP;
}

/* The canonical SINGLE-REGISTER POP alias `ldr Rt,[sp],#4` (the original word
 * 0xE49DF004 at 0x0012BAB4).  It is decoded by its FIELDS at any PC and committed
 * through the very same frame-restore transaction, so `Rt == pc` still consumes the
 * real saved-LR receipt, validates the ARM target and refuses a Thumb target
 * atomically, while an ordinary Rt restores its own knownness.  Rt == sp is not a
 * canonical restore: it is refused BEFORE any memory access instead of being written
 * back as a bare GPR.
 *
 * The guest word is executed as fetched: no E92D/E8BD substitute word is ever
 * synthesised, so verify_word still compares the REAL instruction and the
 * last_word/diagnostic receipt stays the original one. */
entry_dispatch entry_pop_single_core(entry_backend *b, uint32_t rt, char *why, size_t why_len)
{
    uint8_t regs[1];

    if (rt == 13u || rt > 15u) {
        set_why(why, why_len,
                "a canonical single-register POP into r%lu (sp) is not a representable frame "
                "restore; refusing before any memory access",
                (unsigned long)rt);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    regs[0] = (uint8_t)rt;
    return pop_frame_commit(b, regs, 1u, why, why_len);
}

/* The old pinned wrapper: same pin check first, then the core judged against the
 * pin tables exactly as before. */
entry_dispatch exec_pop(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = path_pin_for(b, b->pc);

    if (pin == NULL || (pin->word & 0x0FFF0000u) != 0x08BD0000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not POP {list} (LDMIA sp!)",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    return entry_pop_core(b, pin->word, 1, why, why_len);
}

/* Shared BX core.  `generic` is the only difference between the two callers: the
 * old pinned stages judge the target against their pin tables (generic == 0,
 * including the platform mode's 0x00100008 continuation and the ctor mode's
 * COMPLETE), while the continuous startup stage commits the real target and lets
 * the next fetch decide (generic == 1).  The Thumb/alignment rules are identical
 * for both: a Thumb target commits the observed state and then stops under the
 * runtime's existing unsupported-Thumb policy. */
entry_dispatch entry_bx_core(entry_backend *b, uint32_t word, int generic, char *why,
                             size_t why_len)
{
    uint32_t rm;

    if ((word & 0x0FFFFFF0u) != 0x012FFF10u) {
        set_why(why, why_len, "word at 0x%08lx is not BX register", (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    rm = word & 0xFu;
    if (!reg_known(b, rm)) {
        set_why(why, why_len, "BX would read an unknown r%lu", (unsigned long)rm);
        return ENTRY_DISPATCH_FAULT;
    }
    if ((b->r[rm] & 1u) != 0u) {
        b->thumb = 1u;
        b->state_known = 1u;
        b->pc = b->r[rm] & ~1u;
        set_why(why, why_len, "BX target 0x%08lx selects Thumb", (unsigned long)b->r[rm]);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if ((b->r[rm] & 2u) != 0u) {
        set_why(why, why_len, "BX target 0x%08lx is not word aligned",
                (unsigned long)b->r[rm]);
        return ENTRY_DISPATCH_FAULT;
    }
    b->pc = b->r[rm];
    if (generic == 0) {
        if (b->pc == GR_ENTRY_CTOR_RETURN_PC) {
            if (b->mode == ENTRY_MODE_PLATFORM_SVC_PREFIX) {
                /* Platform mode: 0x00100008 is the next pinned BL, not a stop. */
                return ENTRY_DISPATCH_STEP;
            }
            return ENTRY_DISPATCH_COMPLETE;
        }
        if (!pc_supported(b, b->pc)) {
            set_why(why, why_len, "BX target 0x%08lx has no supported block",
                    (unsigned long)b->pc);
            return ENTRY_DISPATCH_UNSUPPORTED;
        }
    }
    return ENTRY_DISPATCH_STEP;
}

/* The old pinned wrapper: same pin check first, then the core judged against the
 * pin tables exactly as before. */
entry_dispatch exec_bx(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = path_pin_for(b, b->pc);

    if (pin == NULL || (pin->word & 0x0FFFFFF0u) != 0x012FFF10u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not BX register",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    return entry_bx_core(b, pin->word, 0, why, why_len);
}

/* STR r0,[sp]: plain store into the stack region.  Unlike exec_str_imm which
 * rejects stack stores, this IS on the pinned prefix path. */
entry_dispatch exec_str_to_stack(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = path_pin_for(b, b->pc);
    uint32_t word;
    uint32_t rn, rd;
    uint32_t address;
    uint8_t was_known = 0u;
    gr_status status;

    if (pin == NULL || (pin->word & 0x0FF00000u) != 0x05800000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not a plain STR immediate",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    rn = (word >> 16) & 0xFu;
    rd = (word >> 12) & 0xFu;
    if (!reg_known(b, rn) || !reg_known(b, rd) || rd == 15u) {
        set_why(why, why_len, "STR to stack would read an unknown register");
        return ENTRY_DISPATCH_FAULT;
    }
    if ((word & 0xFFFu) != 0u) {
        set_why(why, why_len, "STR-to-stack with non-zero offset is not pinned");
        return ENTRY_DISPATCH_FAULT;
    }
    address = b->r[rn];
    if (!slot_in_stack(b, address, 4u)) {
        set_why(why, why_len, "STR-to-stack target 0x%08lx is outside the mapped stack",
                (unsigned long)address);
        return ENTRY_DISPATCH_FAULT;
    }
    if (gr_map_known_word(b->map, address, &was_known) != GR_OK) {
        was_known = 0u;
    }
    status = gr_map_write_u32(b->map, address, b->r[rd]);
    if (status != GR_OK) {
        set_why(why, why_len, "STR-to-stack at 0x%08lx refused: %s",
                (unsigned long)address, gr_status_name(status));
        return ENTRY_DISPATCH_FAULT;
    }
    b->writes += 1u;
    if (was_known == 0u) {
        b->stack_words_known += 1u;
    }
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

/* STR r0,[sp,#-4]!: pre-index store with SP writeback.  Computes new SP,
 * validates writability, performs the store, then writes back SP atomically. */
entry_dispatch exec_str_preindex(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = path_pin_for(b, b->pc);
    uint32_t word;
    uint32_t rn, rd;
    uint32_t new_sp;
    uint8_t was_known = 0u;
    gr_status status;

    if (pin == NULL) {
        set_why(why, why_len, "no pinned word at 0x%08lx for STR pre-index",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    /* STR pre-index with writeback: cond 010 P=1 U=0 W=1 B=0 L=0 1 Rn Rd imm12 */
    if ((word & 0x0FF00000u) != 0x05200000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not STR pre-index",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    rn = (word >> 16) & 0xFu;
    rd = (word >> 12) & 0xFu;
    if (!reg_known(b, rn) || !reg_known(b, rd) || rd == 15u) {
        set_why(why, why_len, "STR pre-index would read an unknown register");
        return ENTRY_DISPATCH_FAULT;
    }
    /* U=0 means subtract: new_sp = rn - imm12 */
    if ((word & (1u << 23)) != 0u || (word & (1u << 24)) == 0u) {
        set_why(why, why_len, "unexpected STR pre-index encoding at 0x%08lx",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    new_sp = b->r[rn] - (word & 0xFFFu);
    if (!slot_in_stack(b, new_sp, 4u)) {
        set_why(why, why_len, "STR pre-index target 0x%08lx is outside the mapped stack",
                (unsigned long)new_sp);
        return ENTRY_DISPATCH_FAULT;
    }
    if (gr_map_known_word(b->map, new_sp, &was_known) != GR_OK) {
        was_known = 0u;
    }
    status = gr_map_write_u32(b->map, new_sp, b->r[rd]);
    if (status != GR_OK) {
        set_why(why, why_len, "STR pre-index store at 0x%08lx refused: %s",
                (unsigned long)new_sp, gr_status_name(status));
        return ENTRY_DISPATCH_FAULT;
    }
    b->writes += 1u;
    if (was_known == 0u) {
        b->stack_words_known += 1u;
    }
    /* Writeback: SP = new_sp (atomic with the store above). */
    b->r[rn] = new_sp;
    b->r_known_mask |= (1u << rn);
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

/* ---------- SP move of the continuous stage (one checked transaction) ---------- */

/* The continuous stage's `add sp,sp,#imm` / `sub sp,sp,#imm` (and their register
 * forms) go through here instead of the GPR-only data-processing path.  ORDER IS THE
 * CONTRACT:
 *   1. PREPARE/VALIDATE everything about the old and the new SP (known, word
 *      aligned, inside the mapped stack) -- nothing is written yet, so a refusal is
 *      atomic and leaves SP, PC, memory and the ledger exactly as they were;
 *   2. COMMIT the CPU (r13 + PC, one slot); from here on nothing can fail;
 *   3. only for an UPWARD move, retire exactly the PUSH provenance records whose
 *      slots fall inside the released interval [old_sp, new_sp).  A DOWNWARD move is
 *      a frame allocation: it is validated but retires nothing.
 * Records belonging to still-live callers sit BELOW old_sp and are never touched, and
 * no guest byte, knownness bit or write epoch is cleared: a released frame slot is
 * still real memory with its real identity (it may be read back, and a later PUSH
 * into it must still be able to observe a same-value write). */
entry_dispatch entry_sp_move_core(entry_backend *b, uint32_t new_sp, char *why, size_t why_len)
{
    uint32_t old_sp;
    uint32_t i;

    if (!reg_known(b, 13u)) {
        set_why(why, why_len, "an SP move needs a guest-known SP");
        return ENTRY_DISPATCH_FAULT;
    }
    old_sp = b->r[13];
    if ((old_sp & 3u) != 0u || !slot_in_stack(b, old_sp, 0u)) {
        set_why(why, why_len,
                "current SP 0x%08lx is not a word-aligned address inside the mapped stack",
                (unsigned long)old_sp);
        return ENTRY_DISPATCH_FAULT;
    }
    if ((new_sp & 3u) != 0u || !slot_in_stack(b, new_sp, 0u)) {
        set_why(why, why_len,
                "SP move to 0x%08lx leaves the mapped stack (or is not word aligned); refusing "
                "instead of moving the guest stack out of its backing",
                (unsigned long)new_sp);
        return ENTRY_DISPATCH_FAULT;
    }
    b->r[13] = new_sp;
    b->r_known_mask |= (1u << 13);
    b->pc += 4u;
    if ((uint64_t)new_sp > (uint64_t)old_sp) {
        i = 0u;
        while (i < b->push_count) {
            uint32_t slot = b->pushes[i].slot;

            if ((uint64_t)slot >= (uint64_t)old_sp && (uint64_t)slot + 4u <= (uint64_t)new_sp) {
                push_record_remove(b, (int)i);
            } else {
                i += 1u;
            }
        }
    }
    return ENTRY_DISPATCH_STEP;
}
