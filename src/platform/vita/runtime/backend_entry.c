#include "backend_entry.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ENTRY_MAGIC 0x454e5452u /* 'ENTR' */

/* The real original instruction words.  These are the pinned bytes of the ARM
 * entry/BSS fragment; each one is re-checked through the guest map before its
 * recompiled semantics are dispatched.  facts: docs/evidence/runtime/
 * psv-entry-backend-prepare/facts-v1.json + parent-facts-correction-v2.md. */
typedef struct {
    uint32_t pc;
    uint32_t word;
} entry_pin;

static const entry_pin ENTRY_PINS[] = {
    {0x00100000u, 0xeb000007u}, /* bl 0x00100024 (link 0x00100004) */
    {0x00100024u, 0xe59f0014u}, /* ldr r0,[pc,#0x14]               */
    {0x00100028u, 0xe59f1014u}, /* ldr r1,[pc,#0x14]               */
    {0x0010002cu, 0xe3a02000u}, /* mov r2,#0                       */
    {0x00100030u, 0xe1500001u}, /* cmp r0,r1                       */
    {0x00100034u, 0x34802004u}, /* strlo r2,[r0],#4                */
    {0x00100038u, 0x3afffffcu}, /* blo 0x00100030                  */
    {0x0010003cu, 0xe12fff1eu}  /* bx lr                           */
};
#define ENTRY_PIN_COUNT (sizeof(ENTRY_PINS) / sizeof(ENTRY_PINS[0]))
#define ENTRY_LITERAL0_PC 0x00100040u
#define ENTRY_LITERAL1_PC 0x00100044u
#define ENTRY_WINDOW_START 0x00100000u
#define ENTRY_WINDOW_BYTES 0x48u

#define ENTRY_NZCV_N 0x8u
#define ENTRY_NZCV_Z 0x4u
#define ENTRY_NZCV_C 0x2u
#define ENTRY_NZCV_V 0x1u
#define ENTRY_NZCV_API 0x0fu

typedef struct {
    uint32_t magic;
    const gr_map *map;
    const gr_log *log;
    uint32_t pc;
    uint32_t r[GR_ENTRY_CPU_REGS];
    uint32_t r_known_mask;
    uint32_t cpsr_nzcv;
    uint8_t cpsr_known;
    uint8_t thumb;       /* 0 = ARM; 1 = a Thumb target was observed */
    uint8_t state_known;
    uint32_t steps;
    uint32_t writes;
    uint32_t bss_va;
    uint32_t bss_bytes;
    uint32_t bss_words;
    uint32_t bss_words_known;
} entry_backend;

typedef enum {
    ENTRY_DISPATCH_FAULT = 0,
    ENTRY_DISPATCH_STEP = 1,
    ENTRY_DISPATCH_COMPLETE = 2,
    ENTRY_DISPATCH_UNSUPPORTED = 3
} entry_dispatch;

static void set_why(char *why, size_t why_len, const char *fmt, ...)
{
    va_list args;

    if (why == NULL || why_len == 0u) {
        return;
    }
    va_start(args, fmt);
    (void)vsnprintf(why, why_len, fmt, args);
    va_end(args);
}

static int reg_known(const entry_backend *b, uint32_t index)
{
    return (int)((b->r_known_mask >> index) & 1u);
}

static const gr_region *find_region(const gr_map *map, uint32_t va, uint32_t len)
{
    size_t i;

    for (i = 0; i < map->count; ++i) {
        const gr_region *region = &map->regions[i];
        uint64_t region_end = (uint64_t)region->va + region->len;

        if ((uint64_t)va >= region->va && (uint64_t)va + len <= region_end) {
            return region;
        }
    }
    return NULL;
}

static const gr_region *find_bss(const gr_map *map)
{
    size_t i;
    const gr_region *found = NULL;

    for (i = 0; i < map->count; ++i) {
        if (map->regions[i].kind == GR_REGION_BSS) {
            if (found != NULL) {
                return NULL; /* ambiguous: more than one BSS region */
            }
            found = &map->regions[i];
        }
    }
    return found;
}

static int pc_supported(uint32_t pc)
{
    size_t i;

    for (i = 0; i < ENTRY_PIN_COUNT; ++i) {
        if (ENTRY_PINS[i].pc == pc) {
            return 1;
        }
    }
    return 0;
}

static int verify_word(entry_backend *b, uint32_t pc, uint32_t expected, char *why, size_t why_len)
{
    uint32_t actual = 0u;
    gr_status status = gr_map_read_u32(b->map, pc, &actual);

    if (status != GR_OK) {
        set_why(why, why_len, "pinned word at 0x%08lx is not readable: %s", (unsigned long)pc,
                gr_status_name(status));
        return 0;
    }
    if (actual != expected) {
        set_why(why, why_len, "pinned word at 0x%08lx is 0x%08lx, expected 0x%08lx",
                (unsigned long)pc, (unsigned long)actual, (unsigned long)expected);
        return 0;
    }
    return 1;
}

/* Validate that the guest map really holds the segmented layout this backend
 * recompiled: the entry window must be backed by the TEXT region and there must
 * be exactly one writable BSS region whose own bounds are the two literals. */
static gr_status verify_layout(entry_backend *b, char *why, size_t why_len)
{
    const gr_region *text;
    const gr_region *bss;
    uint32_t literal0 = 0u;
    uint32_t literal1 = 0u;
    uint32_t offset;
    gr_status status;

    text = find_region(b->map, ENTRY_WINDOW_START, ENTRY_WINDOW_BYTES);
    if (text == NULL) {
        set_why(why, why_len, "pinned entry window is not inside one mapped region");
        return GR_E_BACKEND_PIN_MISMATCH;
    }
    if (text->kind != GR_REGION_TEXT || text->host == NULL) {
        set_why(why, why_len, "pinned entry window is not in a backed TEXT region");
        return GR_E_BACKEND_PIN_MISMATCH;
    }

    bss = find_bss(b->map);
    if (bss == NULL) {
        set_why(why, why_len, "no single BSS region is registered");
        return GR_E_BACKEND_PIN_MISMATCH;
    }
    if (bss->host == NULL || bss->whost == NULL || bss->len == 0u || (bss->len % 4u) != 0u ||
        (bss->va % 4u) != 0u) {
        set_why(why, why_len, "BSS region is not a word-aligned writable backing");
        return GR_E_BACKEND_PIN_MISMATCH;
    }

    status = gr_map_read_u32(b->map, ENTRY_LITERAL0_PC, &literal0);
    if (status != GR_OK) {
        set_why(why, why_len, "bss base literal is unreadable: %s", gr_status_name(status));
        return GR_E_BACKEND_PIN_MISMATCH;
    }
    status = gr_map_read_u32(b->map, ENTRY_LITERAL1_PC, &literal1);
    if (status != GR_OK) {
        set_why(why, why_len, "bss end literal is unreadable: %s", gr_status_name(status));
        return GR_E_BACKEND_PIN_MISMATCH;
    }
    if (literal0 != bss->va || (uint64_t)literal1 != (uint64_t)bss->va + bss->len) {
        set_why(why, why_len,
                "literals [0x%08lx,0x%08lx) do not match the BSS region [0x%08lx,0x%08lx)",
                (unsigned long)literal0, (unsigned long)literal1, (unsigned long)bss->va,
                (unsigned long)(bss->va + bss->len));
        return GR_E_BACKEND_PIN_MISMATCH;
    }

    for (offset = 0u; offset < ENTRY_PIN_COUNT; ++offset) {
        if (!verify_word(b, ENTRY_PINS[offset].pc, ENTRY_PINS[offset].word, why, why_len)) {
            return GR_E_BACKEND_PIN_MISMATCH;
        }
    }
    b->bss_va = bss->va;
    b->bss_bytes = bss->len;
    b->bss_words = bss->len / 4u;
    b->bss_words_known = 0u;
    return GR_OK;
}

gr_status gr_backend_entry_init(void **self, const gr_map *map, const gr_log *log,
                                const gr_entry_launch *launch, char *why, size_t why_len)
{
    entry_backend *b;
    uint32_t pc;
    gr_status status;

    if (why != NULL && why_len > 0u) {
        why[0] = '\0';
    }
    if (self == NULL || map == NULL) {
        set_why(why, why_len, "entry backend needs a self slot and a guest map");
        return GR_E_INVALID_ARG;
    }
    *self = NULL;
    b = (entry_backend *)calloc(1u, sizeof(*b));
    if (b == NULL) {
        set_why(why, why_len, "entry backend state allocation failed");
        return GR_E_OUT_OF_MEMORY;
    }
    b->map = map;
    b->log = log;
    pc = (launch != NULL) ? launch->pc : GR_ENTRY_ENTRY_PC;
    if (launch != NULL) {
        if ((launch->r_known_mask & (1u << 15)) != 0u) {
            set_why(why, why_len, "launch declares the PC slot as a supplied register");
            free(b);
            return GR_E_INVALID_ARG;
        }
        memcpy(b->r, launch->r, sizeof(b->r));
        b->r_known_mask = launch->r_known_mask & 0x7fffu;
        b->cpsr_nzcv = launch->cpsr_nzcv & ENTRY_NZCV_API;
        b->cpsr_known = (uint8_t)(launch->cpsr_known & ENTRY_NZCV_API);
    }
    b->r[15] = pc;
    b->pc = pc;
    b->thumb = 0u;
    b->state_known = 1u; /* the launch declares ARM state; Thumb is never assumed */

    if ((pc & 1u) != 0u) {
        set_why(why, why_len, "entry backend does not support a Thumb entry PC");
        free(b);
        return GR_E_BACKEND_UNSUPPORTED;
    }
    if (!pc_supported(pc)) {
        set_why(why, why_len, "PC 0x%08lx is not a supported dispatch point", (unsigned long)pc);
        free(b);
        return GR_E_BACKEND_UNSUPPORTED;
    }
    status = verify_layout(b, why, why_len);
    if (status != GR_OK) {
        free(b);
        return status;
    }
    b->magic = ENTRY_MAGIC;
    gr_log_emit(log, "entry-backend: ready pc=0x%08lx bss=[0x%08lx,0x%08lx) %lu words pinned",
                (unsigned long)pc, (unsigned long)b->bss_va,
                (unsigned long)(b->bss_va + b->bss_bytes), (unsigned long)b->bss_words);
    *self = b;
    return GR_OK;
}

void gr_backend_entry_fini(void *self)
{
    entry_backend *b = (entry_backend *)self;

    if (b == NULL) {
        return;
    }
    b->magic = 0u;
    free(b);
}

gr_status gr_backend_entry_witness(const void *self, gr_entry_witness *out)
{
    const entry_backend *b = (const entry_backend *)self;

    if (b == NULL || b->magic != ENTRY_MAGIC || out == NULL) {
        return GR_E_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    out->backend = GR_ENTRY_BACKEND_NAME;
    out->pc = b->pc;
    out->arm_state = (b->thumb == 0u) ? 1u : 0u;
    out->state_known = b->state_known;
    memcpy(out->r, b->r, sizeof(out->r));
    out->r_known_mask = b->r_known_mask;
    out->cpsr_nzcv = b->cpsr_nzcv;
    out->cpsr_known = b->cpsr_known;
    out->semantic_steps = b->steps;
    out->memory_writes = b->writes;
    out->bss_va = b->bss_va;
    out->bss_bytes = b->bss_bytes;
    out->bss_words = b->bss_words;
    out->bss_words_known = b->bss_words_known;
    return GR_OK;
}

/* CMP r0,r1: NZCV with unsigned no-borrow C and signed overflow V. */
static void execute_cmp(entry_backend *b)
{
    uint32_t a = b->r[0];
    uint32_t c = b->r[1];
    uint32_t result = a - c;
    uint32_t n = (result >> 31) & 1u;
    uint32_t z = (result == 0u) ? 1u : 0u;
    uint32_t carry = (a >= c) ? 1u : 0u;
    uint32_t v = (((a ^ c) & (a ^ result)) >> 31) & 1u;

    b->cpsr_nzcv = (n << 3) | (z << 2) | (carry << 1) | v;
    b->cpsr_known = ENTRY_NZCV_API;
}

static entry_dispatch dispatch_one(entry_backend *b, int *evaluated, char *why, size_t why_len)
{
    uint32_t literal_address;
    uint32_t value = 0u;
    gr_status status;

    *evaluated = 1;
    switch (b->pc) {
    case 0x00100000u:
        if (!verify_word(b, 0x00100000u, 0xeb000007u, why, why_len)) {
            return ENTRY_DISPATCH_FAULT;
        }
        /* BL: the link address is the next instruction in the original image. */
        b->r[14] = 0x00100004u;
        b->r_known_mask |= (1u << 14);
        b->pc = 0x00100024u;
        return ENTRY_DISPATCH_STEP;

    case 0x00100024u:
    case 0x00100028u: {
        uint32_t expected = (b->pc == 0x00100024u) ? 0xe59f0014u : 0xe59f1014u;
        uint32_t index = (b->pc == 0x00100024u) ? 0u : 1u;

        if (!verify_word(b, b->pc, expected, why, why_len)) {
            return ENTRY_DISPATCH_FAULT;
        }
        /* LDR literal: base PC + 8, immediate +#0x14. */
        literal_address = b->pc + 8u + 0x14u;
        status = gr_map_read_u32(b->map, literal_address, &value);
        if (status != GR_OK) {
            set_why(why, why_len, "literal load at 0x%08lx failed: %s",
                    (unsigned long)literal_address, gr_status_name(status));
            return ENTRY_DISPATCH_FAULT;
        }
        b->r[index] = value;
        b->r_known_mask |= (1u << index);
        b->pc += 4u;
        return ENTRY_DISPATCH_STEP;
    }

    case 0x0010002cu:
        if (!verify_word(b, 0x0010002cu, 0xe3a02000u, why, why_len)) {
            return ENTRY_DISPATCH_FAULT;
        }
        b->r[2] = 0u;
        b->r_known_mask |= (1u << 2);
        b->pc = 0x00100030u;
        return ENTRY_DISPATCH_STEP;

    case 0x00100030u:
        if (!verify_word(b, 0x00100030u, 0xe1500001u, why, why_len)) {
            return ENTRY_DISPATCH_FAULT;
        }
        if (!reg_known(b, 0u) || !reg_known(b, 1u)) {
            set_why(why, why_len, "CMP would read an unknown register (r0=%s r1=%s)",
                    reg_known(b, 0u) ? "known" : "unknown", reg_known(b, 1u) ? "known" : "unknown");
            return ENTRY_DISPATCH_FAULT;
        }
        execute_cmp(b);
        b->pc = 0x00100034u;
        return ENTRY_DISPATCH_STEP;

    case 0x00100034u:
        if (!verify_word(b, 0x00100034u, 0x34802004u, why, why_len)) {
            return ENTRY_DISPATCH_FAULT;
        }
        if ((b->cpsr_known & ENTRY_NZCV_C) == 0u) {
            set_why(why, why_len, "predicated store needs the C flag, which is unknown");
            return ENTRY_DISPATCH_FAULT;
        }
        if ((b->cpsr_nzcv & ENTRY_NZCV_C) == 0u) {
            /* LO (C == 0): store r2 at r0 then post-increment r0 by 4.  The
             * whole span is validated before a byte changes, so a rejected
             * store leaves r0 and memory untouched. */
            if (!reg_known(b, 0u) || !reg_known(b, 2u)) {
                set_why(why, why_len, "store would read an unknown register (r0=%s r2=%s)",
                        reg_known(b, 0u) ? "known" : "unknown",
                        reg_known(b, 2u) ? "known" : "unknown");
                return ENTRY_DISPATCH_FAULT;
            }
            status = gr_map_write_u32(b->map, b->r[0], b->r[2]);
            if (status != GR_OK) {
                set_why(why, why_len, "guest store at 0x%08lx refused: %s",
                        (unsigned long)b->r[0], gr_status_name(status));
                return ENTRY_DISPATCH_FAULT;
            }
            b->writes += 1u;
            if ((uint64_t)b->r[0] >= b->bss_va &&
                (uint64_t)b->r[0] + 4u <= (uint64_t)b->bss_va + b->bss_bytes) {
                b->bss_words_known += 1u;
            }
            b->r[0] += 4u; /* post-index only after the successful write */
            b->pc = 0x00100038u;
            return ENTRY_DISPATCH_STEP;
        }
        /* Condition false: no memory access at all, no post-increment. */
        b->pc = 0x00100038u;
        return ENTRY_DISPATCH_STEP;

    case 0x00100038u:
        if (!verify_word(b, 0x00100038u, 0x3afffffcu, why, why_len)) {
            return ENTRY_DISPATCH_FAULT;
        }
        if ((b->cpsr_known & ENTRY_NZCV_C) == 0u) {
            set_why(why, why_len, "BLO needs the C flag, which is unknown");
            return ENTRY_DISPATCH_FAULT;
        }
        b->pc = ((b->cpsr_nzcv & ENTRY_NZCV_C) == 0u) ? 0x00100030u : 0x0010003cu;
        return ENTRY_DISPATCH_STEP;

    case 0x0010003cu:
        if (!verify_word(b, 0x0010003cu, 0xe12fff1eu, why, why_len)) {
            return ENTRY_DISPATCH_FAULT;
        }
        if (!reg_known(b, 14u)) {
            set_why(why, why_len, "BX would read an unknown LR");
            return ENTRY_DISPATCH_FAULT;
        }
        if ((b->r[14] & 1u) != 0u) {
            /* BX with bit 0 set changes T to Thumb.  This runtime does not
             * implement Thumb, so it records the observed state and refuses. */
            b->thumb = 1u;
            b->state_known = 1u;
            b->pc = b->r[14] & ~1u;
            set_why(why, why_len,
                    "BX target 0x%08lx selects Thumb, which is not implemented",
                    (unsigned long)b->r[14]);
            return ENTRY_DISPATCH_UNSUPPORTED;
        }
        if ((b->r[14] & 2u) != 0u) {
            set_why(why, why_len, "BX target 0x%08lx is not word aligned",
                    (unsigned long)b->r[14]);
            return ENTRY_DISPATCH_FAULT;
        }
        b->pc = b->r[14];
        if (b->pc == GR_ENTRY_RETURN_PC) {
            set_why(why, why_len,
                    "entry/BSS path complete: returned to 0x00100004, next block unsupported");
            return ENTRY_DISPATCH_COMPLETE;
        }
        set_why(why, why_len, "BX target 0x%08lx has no supported block",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;

    default:
        *evaluated = 0;
        set_why(why, why_len, "PC 0x%08lx is not a supported dispatch point",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
}

static gr_status entry_ops_init(void **self, const gr_map *map, const gr_log *log, char *why,
                                size_t why_len)
{
    return gr_backend_entry_init(self, map, log, NULL, why, why_len);
}

static gr_status entry_ops_step(void *self, uint32_t budget, uint32_t *executed, uint32_t *pc,
                                char *why, size_t why_len)
{
    entry_backend *b = (entry_backend *)self;
    uint32_t done = 0u;
    uint32_t limit;
    gr_status status;

    if (b == NULL || b->magic != ENTRY_MAGIC || executed == NULL || pc == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (why != NULL && why_len > 0u) {
        why[0] = '\0';
    }
    *executed = 0u;
    if (*pc != b->pc) {
        set_why(why, why_len, "step PC 0x%08lx does not match backend PC 0x%08lx",
                (unsigned long)*pc, (unsigned long)b->pc);
        return GR_E_INVALID_ARG;
    }

    limit = budget;
    if (limit > GR_ENTRY_MAX_SEMANTIC_STEPS) {
        limit = GR_ENTRY_MAX_SEMANTIC_STEPS;
    }
    if (limit > GR_ENTRY_MAX_SEMANTIC_STEPS - b->steps) {
        limit = GR_ENTRY_MAX_SEMANTIC_STEPS - b->steps;
    }

    for (;;) {
        entry_dispatch result;
        int evaluated = 0;

        if (done >= limit) {
            /* Honest stop: no fabricated return, no further stores. */
            set_why(why, why_len,
                    "semantic budget exhausted after %lu step(s) at pc 0x%08lx",
                    (unsigned long)done, (unsigned long)b->pc);
            status = GR_E_BACKEND_BUDGET;
            break;
        }
        result = dispatch_one(b, &evaluated, why, why_len);
        if (result == ENTRY_DISPATCH_FAULT) {
            status = GR_E_BACKEND_FAULT;
            break;
        }
        if (evaluated) {
            done += 1u;
            b->steps += 1u;
        }
        if (result == ENTRY_DISPATCH_COMPLETE) {
            status = GR_E_BACKEND_ENTRY_COMPLETE;
            break;
        }
        if (result == ENTRY_DISPATCH_UNSUPPORTED) {
            status = GR_E_BACKEND_UNSUPPORTED;
            break;
        }
    }

    *executed = done;
    *pc = b->pc;
    gr_log_emit(b->log, "entry-backend: stop=%s steps=%lu writes=%lu pc=0x%08lx", gr_status_name(status),
                (unsigned long)done, (unsigned long)b->writes, (unsigned long)b->pc);
    return status;
}

static void entry_ops_fini(void *self)
{
    gr_backend_entry_fini(self);
}

const gr_backend_ops gr_backend_entry_ops = {
    GR_ENTRY_BACKEND_NAME,
    entry_ops_init,
    entry_ops_step,
    entry_ops_fini,
};
