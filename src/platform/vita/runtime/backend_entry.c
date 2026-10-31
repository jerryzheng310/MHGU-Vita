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

/* Constructor/stack mode adds the pinned 0x00100004 -> 0x00127AE0 path, the
 * 0x002E5A4C getter and both r1==0 helper paths.  Every one of these words was
 * read from the pinned original image (code sha256 961dd77c...0018); the nested
 * helpers are executed instruction by instruction, never replaced by an
 * inferred return value.  Paths that leave these PCs (r1 != 0) are not in the
 * table and therefore fail closed. */
static const entry_pin ENTRY_CTOR_PINS[] = {
    {0x00100004u, 0xeb009eb5u}, /* bl 0x00127ae0 (link 0x00100008)          */
    {0x00127ae0u, 0xe59f1044u}, /* ldr r1,[pc,#0x44]  -> 0x04000000          */
    {0x00127ae4u, 0xe3a00000u}, /* mov r0,#0                                 */
    {0x00127ae8u, 0xe92d4010u}, /* push {r4,lr}                              */
    {0x00127aecu, 0xe1a00000u}, /* mov r0,r0                                 */
    {0x00127af0u, 0xe59f1038u}, /* ldr r1,[pc,#0x38]  -> 0x04000027          */
    {0x00127af4u, 0xe3a00000u}, /* mov r0,#0                                 */
    {0x00127af8u, 0xe1a00000u}, /* mov r0,r0                                 */
    {0x00127afcu, 0xeb06f7d2u}, /* bl 0x002e5a4c                             */
    {0x00127b00u, 0xe1a04000u}, /* mov r4,r0                                 */
    {0x00127b04u, 0xe3a01000u}, /* mov r1,#0                                 */
    {0x00127b08u, 0xe1a00001u}, /* mov r0,r1                                 */
    {0x00127b0cu, 0xeb0018e6u}, /* bl 0x0012deac                             */
    {0x00127b10u, 0xe2800001u}, /* add r0,r0,#1                              */
    {0x00127b14u, 0xe3a01000u}, /* mov r1,#0                                 */
    {0x00127b18u, 0xe5840004u}, /* str r0,[r4,#4]                            */
    {0x00127b1cu, 0xe1a00001u}, /* mov r0,r1                                 */
    {0x00127b20u, 0xeb001ab3u}, /* bl 0x0012e5f4                             */
    {0x00127b24u, 0xe584000cu}, /* str r0,[r4,#0xc]                          */
    {0x00127b28u, 0xe8bd8010u}, /* pop {r4,pc}                              */
    {0x002e5a4cu, 0xe59f0000u}, /* ldr r0,[pc]        -> 0x00dd6ea4          */
    {0x002e5a50u, 0xe12fff1eu}, /* bx lr                                     */
    {0x0012deacu, 0xe92d4010u}, /* push {r4,lr}                              */
    {0x0012deb0u, 0xe3510000u}, /* cmp r1,#0                                 */
    {0x0012deb4u, 0x0a000009u}, /* beq 0x0012dee0  (r1==0 path)              */
    {0x0012dee0u, 0xe59f0008u}, /* ldr r0,[pc,#8]     -> 0x00bf4194          */
    {0x0012dee4u, 0xe08f0000u}, /* add r0,pc,r0       -> 0x00d22080          */
    {0x0012dee8u, 0xe8bd8010u}, /* pop {r4,pc}                              */
    {0x0012e5f4u, 0xe92d4010u}, /* push {r4,lr}                              */
    {0x0012e5f8u, 0xe3510000u}, /* cmp r1,#0                                 */
    {0x0012e5fcu, 0x0a000009u}, /* beq 0x0012e628  (r1==0 path)              */
    {0x0012e628u, 0xe59f0008u}, /* ldr r0,[pc,#8]     -> 0x00bf3b5c          */
    {0x0012e62cu, 0xe08f0000u}, /* add r0,pc,r0       -> 0x00d22190          */
    {0x0012e630u, 0xe8bd8010u}  /* pop {r4,pc}                              */
};
#define ENTRY_CTOR_PIN_COUNT (sizeof(ENTRY_CTOR_PINS) / sizeof(ENTRY_CTOR_PINS[0]))

/* Literal-pool words read by the pinned LDRs.  The five values are the real
 * original words; the two 0x0400xxxx values are register constants, not MMIO
 * addresses (nothing dereferences them), and the address-valued literals point
 * inside the real BSS (0x00dd6ea4) / ro/data regions (0x00bf4194, 0x00bf3b5c). */
typedef struct {
    uint32_t pc;
    uint32_t value;
} entry_literal_pin;

static const entry_literal_pin ENTRY_CTOR_LITERALS[] = {
    {0x00127b2cu, 0x04000000u},
    {0x00127b30u, 0x04000027u},
    {0x0012def0u, 0x00bf4194u},
    {0x0012e638u, 0x00bf3b5cu},
    {0x002e5a54u, 0x00dd6ea4u}
};
#define ENTRY_CTOR_LITERAL_COUNT (sizeof(ENTRY_CTOR_LITERALS) / sizeof(ENTRY_CTOR_LITERALS[0]))

#define ENTRY_NZCV_N 0x8u
#define ENTRY_NZCV_Z 0x4u
#define ENTRY_NZCV_C 0x2u
#define ENTRY_NZCV_V 0x1u
#define ENTRY_NZCV_API 0x0fu

#define ENTRY_MODE_BSS_ONLY 0u
#define ENTRY_MODE_CTOR_STACK 1u
#define ENTRY_STACK_ALIGN 0x1000u /* exheader stack allocations are page aligned */

#define ENTRY_PUSH_MAX 16u
#define ENTRY_REWRITE_WITNESS 8u

typedef struct {
    uint32_t slot; /* guest VA of the saved word        */
    uint8_t reg;   /* register index saved from         */
    uint8_t known; /* 1 = the saved value was guest-known */
    uint32_t raw;  /* bit-preserving raw value          */
    uint32_t epoch; /* write epoch of the slot right after this PUSH */
} entry_push_record;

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
    uint8_t mode;
    uint32_t steps;
    uint32_t writes;
    uint32_t bss_va;
    uint32_t bss_bytes;
    uint32_t bss_words;
    uint32_t bss_words_known;
    uint32_t stack_va;
    uint32_t stack_bytes;
    uint32_t stack_words;
    uint32_t stack_words_known;
    entry_push_record pushes[ENTRY_PUSH_MAX];
    uint32_t push_count;
    struct {
        uint32_t va;
        uint32_t value;
    } rewrites[ENTRY_REWRITE_WITNESS];
    uint32_t rewrite_count;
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

static int pc_supported(const entry_backend *b, uint32_t pc)
{
    size_t i;

    for (i = 0; i < ENTRY_PIN_COUNT; ++i) {
        if (ENTRY_PINS[i].pc == pc) {
            return 1;
        }
    }
    if (b->mode == ENTRY_MODE_CTOR_STACK) {
        for (i = 0; i < ENTRY_CTOR_PIN_COUNT; ++i) {
            if (ENTRY_CTOR_PINS[i].pc == pc) {
                return 1;
            }
        }
    }
    return 0;
}

static const entry_pin *ctor_pin_for(uint32_t pc)
{
    size_t i;

    for (i = 0; i < ENTRY_CTOR_PIN_COUNT; ++i) {
        if (ENTRY_CTOR_PINS[i].pc == pc) {
            return &ENTRY_CTOR_PINS[i];
        }
    }
    return NULL;
}

static const entry_literal_pin *literal_pin_for(uint32_t pc)
{
    size_t i;

    for (i = 0; i < ENTRY_CTOR_LITERAL_COUNT; ++i) {
        if (ENTRY_CTOR_LITERALS[i].pc == pc) {
            return &ENTRY_CTOR_LITERALS[i];
        }
    }
    return NULL;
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

    if (b->mode == ENTRY_MODE_CTOR_STACK) {
        /* Re-check every constructor-word and every literal-pool value through
         * the guest map: the dispatcher below executes exactly these words, so
         * a changed byte is a pin mismatch, not a different program. */
        for (offset = 0u; offset < ENTRY_CTOR_PIN_COUNT; ++offset) {
            if (!verify_word(b, ENTRY_CTOR_PINS[offset].pc, ENTRY_CTOR_PINS[offset].word, why,
                             why_len)) {
                return GR_E_BACKEND_PIN_MISMATCH;
            }
        }
        for (offset = 0u; offset < ENTRY_CTOR_LITERAL_COUNT; ++offset) {
            uint32_t value = 0u;

            status = gr_map_read_u32(b->map, ENTRY_CTOR_LITERALS[offset].pc, &value);
            if (status != GR_OK) {
                set_why(why, why_len, "literal at 0x%08lx is unreadable: %s",
                        (unsigned long)ENTRY_CTOR_LITERALS[offset].pc, gr_status_name(status));
                return GR_E_BACKEND_PIN_MISMATCH;
            }
            if (value != ENTRY_CTOR_LITERALS[offset].value) {
                set_why(why, why_len,
                        "literal at 0x%08lx is 0x%08lx, expected 0x%08lx",
                        (unsigned long)ENTRY_CTOR_LITERALS[offset].pc, (unsigned long)value,
                        (unsigned long)ENTRY_CTOR_LITERALS[offset].value);
                return GR_E_BACKEND_PIN_MISMATCH;
            }
        }
    }
    return GR_OK;
}

/* Validate the explicit main-stack profile: exactly one owned, writable,
 * word-tracked stack region whose end is the launch-policy top.  Its storage is
 * host poison and its knownness map must start all-zero (no byte of it is
 * claimed guest-known).  The guest SP is the top unless a launch explicitly
 * supplies one (used by the boundary fixtures), and then it must stay inside
 * the mapped stack and be word aligned. */
static gr_status verify_stack(entry_backend *b, int sp_supplied, char *why, size_t why_len)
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

static gr_status entry_init_common(void **self, const gr_map *map, const gr_log *log,
                                   const gr_entry_launch *launch, uint8_t mode, char *why,
                                   size_t why_len)
{
    entry_backend *b;
    uint32_t pc;
    int sp_supplied = 0;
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
    b->mode = mode;
    pc = (launch != NULL) ? launch->pc : ((mode == ENTRY_MODE_CTOR_STACK) ? GR_ENTRY_ENTRY_PC
                                                                          : GR_ENTRY_ENTRY_PC);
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
        sp_supplied = (launch->r_known_mask & (1u << 13)) != 0u;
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
    if (!pc_supported(b, pc)) {
        set_why(why, why_len, "PC 0x%08lx is not a supported dispatch point", (unsigned long)pc);
        free(b);
        return GR_E_BACKEND_UNSUPPORTED;
    }
    status = verify_layout(b, why, why_len);
    if (status != GR_OK) {
        free(b);
        return status;
    }
    if (mode == ENTRY_MODE_CTOR_STACK) {
        status = verify_stack(b, sp_supplied, why, why_len);
        if (status != GR_OK) {
            free(b);
            return status;
        }
    }
    b->magic = ENTRY_MAGIC;
    gr_log_emit(log, "entry-backend: ready mode=%u pc=0x%08lx bss=[0x%08lx,0x%08lx) %lu words",
                (unsigned int)mode, (unsigned long)pc, (unsigned long)b->bss_va,
                (unsigned long)(b->bss_va + b->bss_bytes), (unsigned long)b->bss_words);
    *self = b;
    return GR_OK;
}

gr_status gr_backend_entry_init(void **self, const gr_map *map, const gr_log *log,
                                const gr_entry_launch *launch, char *why, size_t why_len)
{
    return entry_init_common(self, map, log, launch, ENTRY_MODE_BSS_ONLY, why, why_len);
}

gr_status gr_backend_entry_ctor_init(void **self, const gr_map *map, const gr_log *log,
                                     char *why, size_t why_len)
{
    return entry_init_common(self, map, log, NULL, ENTRY_MODE_CTOR_STACK, why, why_len);
}

gr_status gr_backend_entry_ctor_init_with_launch(void **self, const gr_map *map, const gr_log *log,
                                                 const gr_entry_launch *launch, char *why,
                                                 size_t why_len)
{
    return entry_init_common(self, map, log, launch, ENTRY_MODE_CTOR_STACK, why, why_len);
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
    out->backend = (b->mode == ENTRY_MODE_CTOR_STACK) ? GR_ENTRY_CTOR_BACKEND_NAME
                                                      : GR_ENTRY_BACKEND_NAME;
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
    out->entry_mode = b->mode;
    out->stack_va = b->stack_va;
    out->stack_bytes = b->stack_bytes;
    out->stack_words = b->stack_words;
    out->stack_words_known = b->stack_words_known;
    out->bss_rewrite_count = (uint8_t)b->rewrite_count;
    memcpy(out->bss_rewrites, b->rewrites, sizeof(b->rewrites));
    out->live_record_count = b->push_count;
    return GR_OK;
}

/* Record a store into an already-known BSS word (the ctor rewrites).  Bounded
 * ring: eight entries are enough for the two pinned rewrites and never grows a
 * per-store report. */
static void record_rewrite(entry_backend *b, uint32_t va, uint32_t value)
{
    if (b->rewrite_count < ENTRY_REWRITE_WITNESS) {
        b->rewrites[b->rewrite_count].va = va;
        b->rewrites[b->rewrite_count].value = value;
        b->rewrite_count += 1u;
    } else {
        /* Keep the newest eight; shift is O(8), not per-store in the BSS loop. */
        memmove(&b->rewrites[0], &b->rewrites[1],
                sizeof(b->rewrites[0]) * (ENTRY_REWRITE_WITNESS - 1u));
        b->rewrites[ENTRY_REWRITE_WITNESS - 1u].va = va;
        b->rewrites[ENTRY_REWRITE_WITNESS - 1u].value = value;
    }
}

static uint32_t ror32(uint32_t value, uint32_t rotate)
{
    rotate &= 31u;
    if (rotate == 0u) {
        return value;
    }
    return (value >> rotate) | (value << (32u - rotate));
}

static void set_nzcv_sub(entry_backend *b, uint32_t a, uint32_t c)
{
    uint32_t result = a - c;
    uint32_t n = (result >> 31) & 1u;
    uint32_t z = (result == 0u) ? 1u : 0u;
    uint32_t carry = (a >= c) ? 1u : 0u;
    uint32_t v = (((a ^ c) & (a ^ result)) >> 31) & 1u;

    b->cpsr_nzcv = (n << 3) | (z << 2) | (carry << 1) | v;
    b->cpsr_known = ENTRY_NZCV_API;
}

/* Read a register operand; r15 reads as the current instruction address + 8,
 * which is the original ARM data-processing PC value.  Unknown registers are
 * refused, never treated as zero. */
static int read_operand(const entry_backend *b, uint32_t index, uint32_t *out, char *why,
                        size_t why_len)
{
    if (index == 15u) {
        *out = b->pc + 8u;
        return 1;
    }
    if (index >= GR_ENTRY_CPU_REGS || !reg_known(b, index)) {
        set_why(why, why_len, "instruction would read an unknown r%lu", (unsigned long)index);
        return 0;
    }
    *out = b->r[index];
    return 1;
}

static entry_dispatch exec_bl(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = ctor_pin_for(b->pc);
    uint32_t word;
    int32_t offset;
    uint32_t target;

    if (pin == NULL) {
        set_why(why, why_len, "no pinned BL word at 0x%08lx", (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    if ((word & 0x0F000000u) != 0x0B000000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not BL", (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    offset = (int32_t)(word << 8) >> 6; /* sign-extended imm24 << 2 */
    target = b->pc + 8u + (uint32_t)offset;
    if (!pc_supported(b, target)) {
        set_why(why, why_len, "BL target 0x%08lx is not a pinned dispatch point",
                (unsigned long)target);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    b->r[14] = b->pc + 4u; /* architectural return address; never hardcoded */
    b->r_known_mask |= (1u << 14);
    b->pc = target;
    return ENTRY_DISPATCH_STEP;
}

static entry_dispatch exec_ldr_literal(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = ctor_pin_for(b->pc);
    const entry_literal_pin *lit;
    uint32_t word;
    uint32_t address;
    uint32_t rd;
    uint32_t value = 0u;
    gr_status status;

    if (pin == NULL) {
        set_why(why, why_len, "no pinned LDR word at 0x%08lx", (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    if ((word & 0x0F7F0000u) != 0x051F0000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not LDR literal r,[pc,#imm]",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    address = b->pc + 8u;
    if ((word & (1u << 23)) != 0u) {
        address += word & 0xFFFu;
    } else {
        address -= word & 0xFFFu;
    }
    lit = literal_pin_for(address);
    if (lit == NULL) {
        set_why(why, why_len, "literal load 0x%08lx has no pinned literal value",
                (unsigned long)address);
        return ENTRY_DISPATCH_FAULT;
    }
    status = gr_map_read_u32(b->map, address, &value);
    if (status != GR_OK) {
        set_why(why, why_len, "literal load at 0x%08lx failed: %s", (unsigned long)address,
                gr_status_name(status));
        return ENTRY_DISPATCH_FAULT;
    }
    if (value != lit->value) {
        set_why(why, why_len, "literal at 0x%08lx changed: 0x%08lx != 0x%08lx",
                (unsigned long)address, (unsigned long)value, (unsigned long)lit->value);
        return ENTRY_DISPATCH_FAULT;
    }
    rd = (word >> 12) & 0xFu;
    if (rd == 15u) {
        set_why(why, why_len, "literal LDR into pc is not part of the pinned path");
        return ENTRY_DISPATCH_FAULT;
    }
    b->r[rd] = value;
    b->r_known_mask |= (1u << rd);
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

static entry_dispatch exec_mov_imm(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = ctor_pin_for(b->pc);
    uint32_t word;
    uint32_t rd;
    uint32_t value;

    if (pin == NULL || (pin->word & 0x0FE00000u) != 0x03A00000u ||
        ((pin->word >> 16) & 0xFu) != 0u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not a plain MOV immediate",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    rd = (word >> 12) & 0xFu;
    if (rd == 15u) {
        set_why(why, why_len, "MOV into pc is not part of the pinned path");
        return ENTRY_DISPATCH_FAULT;
    }
    value = ror32(word & 0xFFu, ((word >> 8) & 0xFu) * 2u);
    b->r[rd] = value;
    b->r_known_mask |= (1u << rd);
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

static entry_dispatch exec_mov_reg(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = ctor_pin_for(b->pc);
    uint32_t word;
    uint32_t rm;
    uint32_t rd;

    if (pin == NULL || (pin->word & 0x0FE00000u) != 0x01A00000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not MOV register",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    rm = word & 0xFu;
    rd = (word >> 12) & 0xFu;
    if (rm == 15u || rd == 15u) {
        set_why(why, why_len, "MOV with pc operand is not part of the pinned path");
        return ENTRY_DISPATCH_FAULT;
    }
    if (!reg_known(b, rm)) {
        set_why(why, why_len, "MOV would read an unknown r%lu", (unsigned long)rm);
        return ENTRY_DISPATCH_FAULT;
    }
    b->r[rd] = b->r[rm];
    b->r_known_mask |= (1u << rd);
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

static entry_dispatch exec_add_imm(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = ctor_pin_for(b->pc);
    uint32_t word;
    uint32_t rn;
    uint32_t rd;
    uint32_t operand = 0u;
    uint32_t imm;

    if (pin == NULL || (pin->word & 0x0FE00000u) != 0x02800000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not ADD immediate",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    rn = (word >> 16) & 0xFu;
    rd = (word >> 12) & 0xFu;
    if (!read_operand(b, rn, &operand, why, why_len)) {
        return ENTRY_DISPATCH_FAULT;
    }
    imm = ror32(word & 0xFFu, ((word >> 8) & 0xFu) * 2u);
    b->r[rd] = operand + imm;
    b->r_known_mask |= (1u << rd);
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

static entry_dispatch exec_add_reg(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = ctor_pin_for(b->pc);
    uint32_t word;
    uint32_t rn;
    uint32_t rm;
    uint32_t rd;
    uint32_t a = 0u;
    uint32_t c = 0u;

    if (pin == NULL || (pin->word & 0x0FE00000u) != 0x00800000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not ADD register",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    rn = (word >> 16) & 0xFu;
    rm = word & 0xFu;
    rd = (word >> 12) & 0xFu;
    if (!read_operand(b, rn, &a, why, why_len) || !read_operand(b, rm, &c, why, why_len)) {
        return ENTRY_DISPATCH_FAULT;
    }
    b->r[rd] = a + c;
    b->r_known_mask |= (1u << rd);
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

static entry_dispatch exec_cmp_imm(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = ctor_pin_for(b->pc);
    uint32_t word;
    uint32_t rn;
    uint32_t operand = 0u;
    uint32_t imm;

    if (pin == NULL || (pin->word & 0x0FF00000u) != 0x03500000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not CMP immediate",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    rn = (word >> 16) & 0xFu;
    if (!read_operand(b, rn, &operand, why, why_len)) {
        return ENTRY_DISPATCH_FAULT;
    }
    imm = ror32(word & 0xFFu, ((word >> 8) & 0xFu) * 2u);
    set_nzcv_sub(b, operand, imm);
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

static entry_dispatch exec_beq(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = ctor_pin_for(b->pc);
    uint32_t word;
    int32_t offset;
    uint32_t target;

    if (pin == NULL || (pin->word & 0x0F000000u) != 0x0A000000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not BEQ", (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    if ((b->cpsr_known & ENTRY_NZCV_Z) == 0u) {
        set_why(why, why_len, "BEQ needs the Z flag, which is unknown");
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    offset = (int32_t)(word << 8) >> 6;
    target = b->pc + 8u + (uint32_t)offset;
    if ((b->cpsr_nzcv & ENTRY_NZCV_Z) != 0u) {
        if (!pc_supported(b, target)) {
            set_why(why, why_len, "BEQ target 0x%08lx is not a pinned dispatch point",
                    (unsigned long)target);
            return ENTRY_DISPATCH_UNSUPPORTED;
        }
        b->pc = target;
        return ENTRY_DISPATCH_STEP;
    }
    /* Z clear: fall through into the un-modelled non-zero helper path.  The next
     * PC is not in the pin table, so the next dispatch fails closed. */
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

static int slot_in_stack(const entry_backend *b, uint32_t va, uint32_t len);

static entry_dispatch exec_str_imm(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = ctor_pin_for(b->pc);
    uint32_t word;
    uint32_t rn;
    uint32_t rd;
    uint32_t base = 0u;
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
    if (!read_operand(b, rn, &base, why, why_len) || !reg_known(b, rd) || rd == 15u) {
        set_why(why, why_len, "STR would read an unknown base/value register");
        return ENTRY_DISPATCH_FAULT;
    }
    if ((word & (1u << 23)) == 0u) {
        set_why(why, why_len, "STR with a subtract offset is not pinned");
        return ENTRY_DISPATCH_FAULT;
    }
    address = base + (word & 0xFFFu);
    if (slot_in_stack(b, address, 4u)) {
        set_why(why, why_len, "plain STR into the main stack is not part of the pinned path");
        return ENTRY_DISPATCH_FAULT;
    }
    if ((uint64_t)address >= b->bss_va &&
        (uint64_t)address + 4u <= (uint64_t)b->bss_va + b->bss_bytes) {
        if (gr_map_known_word(b->map, address, &was_known) != GR_OK) {
            was_known = 0u;
        }
    }
    status = gr_map_write_u32(b->map, address, b->r[rd]);
    if (status != GR_OK) {
        set_why(why, why_len, "guest store at 0x%08lx refused: %s", (unsigned long)address,
                gr_status_name(status));
        return ENTRY_DISPATCH_FAULT;
    }
    b->writes += 1u;
    if ((uint64_t)address >= b->bss_va &&
        (uint64_t)address + 4u <= (uint64_t)b->bss_va + b->bss_bytes) {
        if (was_known) {
            record_rewrite(b, address, b->r[rd]);
        } else {
            b->bss_words_known += 1u;
        }
    }
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

static int slot_in_stack(const entry_backend *b, uint32_t va, uint32_t len)
{
    return (uint64_t)va >= b->stack_va &&
           (uint64_t)va + len <= (uint64_t)b->stack_va + b->stack_bytes;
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

/* PUSH {list} = STMDB sp!,{list}.  The whole target span is validated before a
 * word is written, so a refusal leaves memory and SP untouched.  An unknown
 * source register is copied raw with its knownness cleared: a typed transfer,
 * not a conversion of unknown memory into an integer. */
static entry_dispatch exec_push(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = ctor_pin_for(b->pc);
    uint32_t word;
    uint32_t list;
    uint32_t count = 0u;
    uint32_t new_sp;
    uint32_t i;
    uint32_t k;
    uint8_t *host = NULL;
    gr_status status;

    if (pin == NULL || (pin->word & 0x0FFF0000u) != 0x092D0000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not PUSH {list} (STMDB sp!)",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    list = word & 0xFFFFu;
    if (list == 0u || (list & (1u << 15)) != 0u) {
        set_why(why, why_len, "PUSH list is empty or contains pc");
        return ENTRY_DISPATCH_FAULT;
    }
    for (i = 0u; i < 16u; ++i) {
        if ((list & (1u << i)) != 0u) {
            count += 1u;
        }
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
    status = gr_map_span_writable(b->map, new_sp, 4u * count, &host);
    if (status != GR_OK) {
        set_why(why, why_len, "PUSH target span is not writable: %s", gr_status_name(status));
        return ENTRY_DISPATCH_FAULT;
    }
    (void)host;
    /* Identity metadata must exist for every saved slot BEFORE any store, so a
     * missing epoch can never leave a partially written frame. */
    k = 0u;
    for (i = 0u; i < 16u; ++i) {
        uint32_t epoch_probe = 0u;

        if ((list & (1u << i)) == 0u) {
            continue;
        }
        if (gr_map_word_epoch(b->map, new_sp + 4u * k, &epoch_probe) != GR_OK) {
            set_why(why, why_len, "PUSH slot 0x%08lx has no write-epoch identity",
                    (unsigned long)(new_sp + 4u * k));
            return ENTRY_DISPATCH_FAULT;
        }
        k += 1u;
    }

    k = 0u;
    for (i = 0u; i < 16u; ++i) {
        if ((list & (1u << i)) != 0u) {
            uint32_t slot = new_sp + 4u * k;
            uint8_t was_known = 0u;
            uint8_t known = (uint8_t)reg_known(b, i);

            if (gr_map_known_word(b->map, slot, &was_known) == GR_OK &&
                was_known != known) {
                if (known) {
                    b->stack_words_known += 1u;
                } else if (b->stack_words_known > 0u) {
                    b->stack_words_known -= 1u;
                }
            }
            status = gr_map_write_u32_typed(b->map, slot, b->r[i], (int)known);
            if (status != GR_OK) {
                set_why(why, why_len, "PUSH store at 0x%08lx failed after validation: %s",
                        (unsigned long)slot, gr_status_name(status));
                return ENTRY_DISPATCH_FAULT;
            }
            b->pushes[b->push_count].slot = slot;
            b->pushes[b->push_count].reg = (uint8_t)i;
            b->pushes[b->push_count].known = known;
            b->pushes[b->push_count].raw = b->r[i];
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
            k += 1u;
        }
    }
    b->r[13] = new_sp;
    b->r_known_mask |= (1u << 13);
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

/* POP {list} = LDMIA sp!,{list}.  Every slot is inspected (raw bits + knownness
 * + push provenance) before any register or SP changes.  An unknown slot may
 * only restore its register if this backend pushed exactly that slot from that
 * register with those identical raw bits; then the raw value is restored and
 * the register stays unknown.  A PC value must be known and word-aligned ARM. */
static entry_dispatch exec_pop(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = ctor_pin_for(b->pc);
    uint32_t word;
    uint32_t list;
    uint32_t count = 0u;
    uint32_t sp;
    uint32_t i;
    uint32_t k;
    uint32_t raws[16];
    uint8_t knowns[16];
    int record_index[16];
    int pc_loaded = 0;
    uint8_t *host = NULL;
    gr_status status;

    if (pin == NULL || (pin->word & 0x0FFF0000u) != 0x08BD0000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not POP {list} (LDMIA sp!)",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    list = word & 0xFFFFu;
    if (list == 0u) {
        set_why(why, why_len, "POP list is empty");
        return ENTRY_DISPATCH_FAULT;
    }
    for (i = 0u; i < 16u; ++i) {
        if ((list & (1u << i)) != 0u) {
            count += 1u;
        }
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
    k = 0u;
    for (i = 0u; i < 16u; ++i) {
        if ((list & (1u << i)) == 0u) {
            continue;
        }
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
            find_reg = (i == 15u) ? 14u : i;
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
            if (i == 15u) {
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
                        (unsigned long)i, (unsigned long)(sp + 4u * k));
                return ENTRY_DISPATCH_FAULT;
            }
        }
        k += 1u;
    }

    /* Phase 2: commit.  No failure path remains, so SP, registers, provenance
     * and PC move as a unit; T and CPSR are untouched. */
    k = 0u;
    for (i = 0u; i < 16u; ++i) {
        if ((list & (1u << i)) == 0u) {
            continue;
        }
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
        if (i == 15u) {
            b->pc = raws[k];
            pc_loaded = 1;
        } else {
            b->r[i] = raws[k];
            if (knowns[k]) {
                b->r_known_mask |= (1u << i);
            } else {
                b->r_known_mask &= ~(1u << i);
            }
        }
        k += 1u;
    }
    b->r[13] = sp + 4u * count;
    b->r_known_mask |= (1u << 13);
    if (!pc_loaded) {
        /* PC was not in the list: advance past the POP instruction. */
        b->pc += 4u;
    }
    if (!pc_supported(b, b->pc) && b->pc != GR_ENTRY_CTOR_RETURN_PC) {
        set_why(why, why_len, "POP pc target 0x%08lx has no supported block",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    return ENTRY_DISPATCH_STEP;
}

static entry_dispatch exec_bx(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = ctor_pin_for(b->pc);
    uint32_t word;
    uint32_t rm;

    if (pin == NULL || (pin->word & 0x0FFFFFF0u) != 0x012FFF10u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not BX register",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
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
    if (b->pc == GR_ENTRY_CTOR_RETURN_PC) {
        return ENTRY_DISPATCH_COMPLETE;
    }
    if (!pc_supported(b, b->pc)) {
        set_why(why, why_len, "BX target 0x%08lx has no supported block",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    return ENTRY_DISPATCH_STEP;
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
    if (b->mode == ENTRY_MODE_CTOR_STACK) {
        const entry_pin *pin = ctor_pin_for(b->pc);

        if (pin != NULL && !verify_word(b, pin->pc, pin->word, why, why_len)) {
            return ENTRY_DISPATCH_FAULT;
        }
    }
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
            {
                uint8_t was_known = 0u;
                int in_bss = ((uint64_t)b->r[0] >= b->bss_va &&
                              (uint64_t)b->r[0] + 4u <= (uint64_t)b->bss_va + b->bss_bytes);

                /* Query before the write: only a word that was not already
                 * known can grow bss_words_known (O(1), no per-store scan). */
                if (in_bss && gr_map_known_word(b->map, b->r[0], &was_known) != GR_OK) {
                    was_known = 0u;
                }
                status = gr_map_write_u32(b->map, b->r[0], b->r[2]);
                if (status != GR_OK) {
                    set_why(why, why_len, "guest store at 0x%08lx refused: %s",
                            (unsigned long)b->r[0], gr_status_name(status));
                    return ENTRY_DISPATCH_FAULT;
                }
                b->writes += 1u;
                if (in_bss) {
                    if (was_known) {
                        record_rewrite(b, b->r[0], b->r[2]);
                    } else {
                        b->bss_words_known += 1u;
                    }
                }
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
        if (b->mode == ENTRY_MODE_BSS_ONLY && b->pc == GR_ENTRY_RETURN_PC) {
            set_why(why, why_len,
                    "entry/BSS path complete: returned to 0x00100004, next block unsupported");
            return ENTRY_DISPATCH_COMPLETE;
        }
        if (b->mode == ENTRY_MODE_CTOR_STACK && b->pc == GR_ENTRY_CTOR_RETURN_PC) {
            set_why(why, why_len,
                    "ctor path complete: returned to 0x00100008, next block unsupported");
            return ENTRY_DISPATCH_COMPLETE;
        }
        if (b->mode == ENTRY_MODE_CTOR_STACK && pc_supported(b, b->pc)) {
            /* BX to 0x00100004 in ctor mode is the next pinned BL, not a stop. */
            return ENTRY_DISPATCH_STEP;
        }
        set_why(why, why_len, "BX target 0x%08lx has no supported block",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_UNSUPPORTED;

    /* ---- constructor + main-stack mode: pinned 0x00100004 path ---------- */
    case 0x00100004u:
    case 0x00127afcu:
    case 0x00127b0cu:
    case 0x00127b20u:
        return exec_bl(b, why, why_len);

    case 0x00127ae0u:
    case 0x00127af0u:
    case 0x002e5a4cu:
    case 0x0012dee0u:
    case 0x0012e628u:
        return exec_ldr_literal(b, why, why_len);

    case 0x00127ae4u:
    case 0x00127af4u:
    case 0x00127b04u:
    case 0x00127b14u:
        return exec_mov_imm(b, why, why_len);

    case 0x00127aecu:
    case 0x00127af8u:
    case 0x00127b00u:
    case 0x00127b08u:
    case 0x00127b1cu:
        return exec_mov_reg(b, why, why_len);

    case 0x00127b10u:
        return exec_add_imm(b, why, why_len);

    case 0x0012dee4u:
    case 0x0012e62cu:
        return exec_add_reg(b, why, why_len);

    case 0x0012deb0u:
    case 0x0012e5f8u:
        return exec_cmp_imm(b, why, why_len);

    case 0x0012deb4u:
    case 0x0012e5fcu:
        return exec_beq(b, why, why_len);

    case 0x00127b18u:
    case 0x00127b24u:
        return exec_str_imm(b, why, why_len);

    case 0x00127ae8u:
    case 0x0012deacu:
    case 0x0012e5f4u:
        return exec_push(b, why, why_len);

    case 0x00127b28u:
    case 0x0012dee8u:
    case 0x0012e630u:
        return exec_pop(b, why, why_len);

    case 0x002e5a50u:
        return exec_bx(b, why, why_len);

    default:
        *evaluated = 0;
        if (b->mode == ENTRY_MODE_CTOR_STACK && b->pc == GR_ENTRY_CTOR_RETURN_PC) {
            set_why(why, why_len,
                    "ctor path complete: reached 0x00100008, next block unsupported");
            return ENTRY_DISPATCH_COMPLETE;
        }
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

static gr_status entry_ctor_ops_init(void **self, const gr_map *map, const gr_log *log, char *why,
                                     size_t why_len)
{
    return gr_backend_entry_ctor_init(self, map, log, why, why_len);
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
    if (b->thumb != 0u) {
        /* A Thumb target was observed and this runtime has no Thumb executor.
         * Never dispatch an ARM instruction at that PC on a later call. */
        *executed = 0u;
        *pc = b->pc;
        set_why(why, why_len, "backend is in unsupported Thumb state; no execution");
        return GR_E_BACKEND_UNSUPPORTED;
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

const gr_backend_ops gr_backend_entry_ctor_ops = {
    GR_ENTRY_CTOR_BACKEND_NAME,
    entry_ctor_ops_init,
    entry_ops_step,
    entry_ops_fini,
};
