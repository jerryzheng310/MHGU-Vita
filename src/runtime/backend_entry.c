#include "backend_entry.h"
#include "backend_entry_internal.h"
#include "backend_entry_startup_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The real original instruction words.  These are the pinned bytes of the ARM
 * entry/BSS fragment; each one is re-checked through the guest map before its
 * recompiled semantics are dispatched.  facts: docs/evidence/runtime/
 * psv-entry-backend-prepare/facts-v1.json + parent-facts-correction-v2.md. */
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

/* Platform-init prefix mode adds the pinned path from the ctor's return address
 * to the libctru CreateAddressArbiter wrapper's SVC.  Every word below was read
 * from the pinned original image (code sha256 961dd77c...0018) in this batch and
 * archived under docs/evidence/runtime/psv-platform-init-svc-prefix-model/;
 * none of them is inferred.  0x0012aad4 (`pop {r3,r4,r5,pc}`, the "handle is
 * already cached" epilogue) is deliberately NOT pinned: the zero branch is the
 * only modelled path and the other one must fail closed. */
static const entry_pin ENTRY_PREFIX_PINS[] = {
    {0x00100008u, 0xeb0797b4u}, /* bl 0x002e5ee0 (link 0x0010000c)   */
    {0x002e5ee0u, 0xe92d4010u}, /* push {r4,lr}                      */
    {0x002e5ee4u, 0xebf912fcu}, /* bl 0x0012aadc (link 0x002e5ee8)   */
    {0x0012aadcu, 0xe92d4010u}, /* push {r4,lr}                      */
    {0x0012aae0u, 0xebffffeeu}, /* bl 0x0012aaa0 (link 0x0012aae4)   */
    {0x0012aaa0u, 0xe92d4038u}, /* push {r3,r4,r5,lr}                */
    {0x0012aaa4u, 0xe59f402cu}, /* ldr r4,[pc,#0x2c] -> 0x0012aad8   */
    {0x0012aaa8u, 0xe5940000u}, /* ldr r0,[r4]      -> data 0xd41058 */
    {0x0012aaacu, 0xe3500000u}, /* cmp r0,#0                         */
    {0x0012aab0u, 0x1a000007u}, /* bne 0x0012aad4  (not modelled)    */
    {0x0012aab4u, 0xe3a00000u}, /* mov r0,#0                         */
    {0x0012aab8u, 0xe58d0000u}, /* str r0,[sp]     (out-slot overwrite) */
    {0x0012aabcu, 0xe1a0000du}, /* mov r0,sp       (out pointer arg) */
    {0x0012aac0u, 0xeb000192u}, /* bl 0x0012b110 (link 0x0012aac4)   */
    {0x0012b110u, 0xe52d0004u}, /* str r0,[sp,#-4]! (libctru push {r0}) */
    {0x0012b114u, 0xef000021u}  /* svc #0x21       CreateAddressArbiter */
};
#define ENTRY_PREFIX_PIN_COUNT (sizeof(ENTRY_PREFIX_PINS) / sizeof(ENTRY_PREFIX_PINS[0]))

/* Literal read by the prefix's `ldr r4,[pc,#0x2c]`.  Kept separate from the
 * ctor literals so the ctor mode's verified pin set stays exactly as it was. */
static const entry_literal_pin ENTRY_PREFIX_LITERALS[] = {
    {0x0012aad8u, 0x00d41058u}
};
#define ENTRY_PREFIX_LITERAL_COUNT (sizeof(ENTRY_PREFIX_LITERALS) / sizeof(ENTRY_PREFIX_LITERALS[0]))

/* Initialized data read through that address.  This is NOT a BSS assumption: the
 * word is part of the image's initialized .data section and was read statically
 * at file offset 0xc41058 (va - 0x100000).  Pinning it at init is what authorises
 * the zero branch; the load itself still reads the CURRENT mapped word, so a
 * mutated global changes the branch instead of being hidden by the pin. */
static const entry_literal_pin ENTRY_PREFIX_DATA[] = {
    {0x00d41058u, 0x00000000u}
};
#define ENTRY_PREFIX_DATA_COUNT (sizeof(ENTRY_PREFIX_DATA) / sizeof(ENTRY_PREFIX_DATA[0]))

/* The NZCV bit layout now lives in backend_entry_internal.h: the continuous
 * startup stage's condition/flag decoder needs the same five values, and one
 * definition is what keeps them from drifting apart.  Values are unchanged. */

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

/* The same lookup, reachable from the execution TUs: the continuous startup
 * stage must resolve an address to the region that really backs it, exactly like
 * the pinned profiles do.  This is not a new policy or a second implementation --
 * the body above is the only one. */
const gr_region *entry_region_at(const gr_map *map, uint32_t va, uint32_t len)
{
    if (map == NULL) {
        return NULL;
    }
    return find_region(map, va, len);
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

int pc_supported(const entry_backend *b, uint32_t pc)
{
    size_t i;

    for (i = 0; i < ENTRY_PIN_COUNT; ++i) {
        if (ENTRY_PINS[i].pc == pc) {
            return 1;
        }
    }
    if (b->mode == ENTRY_MODE_CTOR_STACK || b->mode == ENTRY_MODE_PLATFORM_SVC_PREFIX) {
        for (i = 0; i < ENTRY_CTOR_PIN_COUNT; ++i) {
            if (ENTRY_CTOR_PINS[i].pc == pc) {
                return 1;
            }
        }
    }
    if (b->mode == ENTRY_MODE_PLATFORM_SVC_PREFIX) {
        for (i = 0; i < ENTRY_PREFIX_PIN_COUNT; ++i) {
            if (ENTRY_PREFIX_PINS[i].pc == pc) {
                return 1;
            }
        }
    }
    return 0;
}

const entry_pin *path_pin_for(const entry_backend *b, uint32_t pc)
{
    size_t i;

    if (b->mode == ENTRY_MODE_CTOR_STACK || b->mode == ENTRY_MODE_PLATFORM_SVC_PREFIX) {
        for (i = 0; i < ENTRY_CTOR_PIN_COUNT; ++i) {
            if (ENTRY_CTOR_PINS[i].pc == pc) {
                return &ENTRY_CTOR_PINS[i];
            }
        }
    }
    if (b->mode == ENTRY_MODE_PLATFORM_SVC_PREFIX) {
        for (i = 0; i < ENTRY_PREFIX_PIN_COUNT; ++i) {
            if (ENTRY_PREFIX_PINS[i].pc == pc) {
                return &ENTRY_PREFIX_PINS[i];
            }
        }
    }
    /* Opt-in arbiter-caller and arbiter-TLS stages: their words resolve through
     * the same tables the shared POP and the pre-dispatch word check use (NULL
     * otherwise). */
    {
        const entry_pin *pin = entry_caller_pin_for(b, pc);

        if (pin != NULL) {
            return pin;
        }
    }
    return entry_tls_pin_for(b, pc);
}

static const entry_literal_pin *literal_pin_for(const entry_backend *b, uint32_t pc)
{
    size_t i;

    if (b->mode == ENTRY_MODE_CTOR_STACK || b->mode == ENTRY_MODE_PLATFORM_SVC_PREFIX) {
        for (i = 0; i < ENTRY_CTOR_LITERAL_COUNT; ++i) {
            if (ENTRY_CTOR_LITERALS[i].pc == pc) {
                return &ENTRY_CTOR_LITERALS[i];
            }
        }
    }
    if (b->mode == ENTRY_MODE_PLATFORM_SVC_PREFIX) {
        for (i = 0; i < ENTRY_PREFIX_LITERAL_COUNT; ++i) {
            if (ENTRY_PREFIX_LITERALS[i].pc == pc) {
                return &ENTRY_PREFIX_LITERALS[i];
            }
        }
    }
    return NULL;
}

/* READ-knownness of the four bytes at `va` in `r`: guest OR kernel knowledge
 * counts: the fine|kernel byte union when the fine mask exists, the old coarse
 * known[] otherwise, ALL always, UNTRACKED never; find_region() proved the word bounds. */
static int word_known_in_region(const gr_region *r, uint32_t va)
{
    uint32_t off;

    if (r->known_mode == (uint8_t)GR_KNOWN_ALL) {
        return 1;
    }
    if (r->known_mode != (uint8_t)GR_KNOWN_TRACKED || r->known == NULL || r->granule == 0u) {
        return 0;
    }
    if (r->granule == 4u && r->byte_known != NULL) {
        for (off = 0u; off < 4u; ++off) {
            const uint32_t index = (va + off - r->va) / r->granule;
            uint8_t bits = r->byte_known[index];

            if (r->kernel_known != NULL) {
                bits = (uint8_t)(bits | r->kernel_known[index]);
            }
            if ((bits & (uint8_t)(1u << (off % r->granule))) == 0u) {
                return 0;
            }
        }
        return 1;
    }
    for (off = 0u; off < 4u; off += r->granule) {
        if (r->known[(va + off - r->va) / r->granule] == 0u) {
            return 0;
        }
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

    if (b->mode == ENTRY_MODE_CTOR_STACK || b->mode == ENTRY_MODE_PLATFORM_SVC_PREFIX) {
        /* Re-check every constructor-word and every literal-pool value through
         * the guest map: the dispatcher below executes exactly these words, so
         * a changed byte is a pin mismatch, not a different program.  The
         * prefix model runs entry + BSS + ctor first, so it inherits these. */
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

    if (b->mode == ENTRY_MODE_PLATFORM_SVC_PREFIX) {
        /* Prefix-only additions on top of the inherited ctor pins/literals.  The
         * pinned instructions and literal-pool words are re-read through the map;
         * the initialized-data word additionally must live in a backed, owned,
         * writable DATA region and be guest-known, so an unknown/poison global is
         * never silently accepted as the expected 0. */
        for (offset = 0u; offset < ENTRY_PREFIX_PIN_COUNT; ++offset) {
            if (!verify_word(b, ENTRY_PREFIX_PINS[offset].pc, ENTRY_PREFIX_PINS[offset].word, why,
                             why_len)) {
                return GR_E_BACKEND_PIN_MISMATCH;
            }
        }
        for (offset = 0u; offset < ENTRY_PREFIX_LITERAL_COUNT; ++offset) {
            uint32_t value = 0u;

            status = gr_map_read_u32(b->map, ENTRY_PREFIX_LITERALS[offset].pc, &value);
            if (status != GR_OK) {
                set_why(why, why_len, "prefix literal at 0x%08lx is unreadable: %s",
                        (unsigned long)ENTRY_PREFIX_LITERALS[offset].pc, gr_status_name(status));
                return GR_E_BACKEND_PIN_MISMATCH;
            }
            if (value != ENTRY_PREFIX_LITERALS[offset].value) {
                set_why(why, why_len, "prefix literal at 0x%08lx is 0x%08lx, expected 0x%08lx",
                        (unsigned long)ENTRY_PREFIX_LITERALS[offset].pc, (unsigned long)value,
                        (unsigned long)ENTRY_PREFIX_LITERALS[offset].value);
                return GR_E_BACKEND_PIN_MISMATCH;
            }
        }
        for (offset = 0u; offset < ENTRY_PREFIX_DATA_COUNT; ++offset) {
            uint32_t addr = ENTRY_PREFIX_DATA[offset].pc;
            uint32_t value = 0u;
            const gr_region *data;

            data = find_region(b->map, addr, 4u);
            if (data == NULL) {
                set_why(why, why_len, "prefix data word at 0x%08lx is not inside one mapped region",
                        (unsigned long)addr);
                return GR_E_BACKEND_PIN_MISMATCH;
            }
            if (data->kind != GR_REGION_DATA || data->host == NULL || data->whost == NULL) {
                set_why(why, why_len,
                        "prefix data word at 0x%08lx is not in a backed owned/writable DATA region",
                        (unsigned long)addr);
                return GR_E_BACKEND_PIN_MISMATCH;
            }
            if (!word_known_in_region(data, addr)) {
                set_why(why, why_len,
                        "prefix data word at 0x%08lx is not guest-known in its DATA region",
                        (unsigned long)addr);
                return GR_E_BACKEND_PIN_MISMATCH;
            }
            status = gr_map_read_u32(b->map, addr, &value);
            if (status != GR_OK) {
                set_why(why, why_len, "prefix data word at 0x%08lx is unreadable: %s",
                        (unsigned long)addr, gr_status_name(status));
                return GR_E_BACKEND_PIN_MISMATCH;
            }
            if (value != ENTRY_PREFIX_DATA[offset].value) {
                set_why(why, why_len, "prefix data word at 0x%08lx is 0x%08lx, expected 0x%08lx",
                        (unsigned long)addr, (unsigned long)value,
                        (unsigned long)ENTRY_PREFIX_DATA[offset].value);
                return GR_E_BACKEND_PIN_MISMATCH;
            }
        }
    }
    return GR_OK;
}

gr_status entry_init_common(void **self, const gr_map *map, const gr_log *log,
                            const gr_entry_launch *launch, uint8_t mode, int kernel, char *why,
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
    if (mode == ENTRY_MODE_CTOR_STACK || mode == ENTRY_MODE_PLATFORM_SVC_PREFIX) {
        status = verify_stack(b, sp_supplied, why, why_len);
        if (status != GR_OK) {
            free(b);
            return status;
        }
    }
    if (kernel != 0) {
        /* Per-run HLE context.  This is the LAST initialisation step on purpose:
         * every validation above can still fail without a table to clean up,
         * and a failed table allocation leaves nothing behind.  A successful
         * one is owned by this backend and released exactly once by
         * gr_backend_entry_fini(). */
        b->hle.objects = gr_kernel_objects_create(GR_KO_ARBITER_CAPACITY);
        if (b->hle.objects == NULL) {
            set_why(why, why_len, "kernel object table allocation failed");
            free(b);
            return GR_E_OUT_OF_MEMORY;
        }
        b->hle.magic = GR_HLE_CONTEXT_MAGIC;
        b->kernel_profile = 1u;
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
    return entry_init_common(self, map, log, launch, ENTRY_MODE_BSS_ONLY, 0, why, why_len);
}

gr_status gr_backend_entry_ctor_init(void **self, const gr_map *map, const gr_log *log,
                                     char *why, size_t why_len)
{
    return entry_init_common(self, map, log, NULL, ENTRY_MODE_CTOR_STACK, 0, why, why_len);
}

gr_status gr_backend_entry_ctor_init_with_launch(void **self, const gr_map *map, const gr_log *log,
                                                 const gr_entry_launch *launch, char *why,
                                                 size_t why_len)
{
    return entry_init_common(self, map, log, launch, ENTRY_MODE_CTOR_STACK, 0, why, why_len);
}

gr_status gr_backend_entry_platform_init(void **self, const gr_map *map, const gr_log *log,
                                        char *why, size_t why_len)
{
    return entry_init_common(self, map, log, NULL, ENTRY_MODE_PLATFORM_SVC_PREFIX, 0, why,
                             why_len);
}

gr_status gr_backend_entry_platform_init_with_launch(void **self, const gr_map *map,
                                                     const gr_log *log,
                                                     const gr_entry_launch *launch, char *why,
                                                     size_t why_len)
{
    return entry_init_common(self, map, log, launch, ENTRY_MODE_PLATFORM_SVC_PREFIX, 0, why,
                             why_len);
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
    const entry_pin *pin = path_pin_for(b, b->pc);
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
    const entry_pin *pin = path_pin_for(b, b->pc);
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
    lit = literal_pin_for(b, address);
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
    const entry_pin *pin = path_pin_for(b, b->pc);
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
    const entry_pin *pin = path_pin_for(b, b->pc);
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
    const entry_pin *pin = path_pin_for(b, b->pc);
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
    const entry_pin *pin = path_pin_for(b, b->pc);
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
    const entry_pin *pin = path_pin_for(b, b->pc);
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
    const entry_pin *pin = path_pin_for(b, b->pc);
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

static entry_dispatch exec_str_imm(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = path_pin_for(b, b->pc);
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

/* ---- Platform-init prefix instruction executors (mode 2 only) ---------- */

/* LDR r0,[r4]: register-offset load from the initialized data word.  Reads the
 * CURRENT mapped value (not the pinned initial); records the observation in the
 * backend so the witness reports what the BNE decision was actually made on. */
/* LDR r[rd], [r[rn], #0]: base-register + immediate-0 encoding (bits [23:21]=011,
 * P=1 U=1 W=0 I=0).  This is NOT the ARM register-offset variant (which would
 * have I=1 in bit 25).  The pinned prefix path uses only this fixed displacement
 * form.  Alignment is enforced before any read or state mutation because the
 * modelling layer does not replicate SCTLR.A platform semantics; unaligned
 * access faults unconditionally. */
static entry_dispatch exec_ldr_reg(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = path_pin_for(b, b->pc);
    uint32_t word;
    uint32_t rn, rd;
    uint32_t address;
    uint32_t value = 0u;
    gr_status status;

    if (pin == NULL || (pin->word & 0x0FF00000u) != 0x05900000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not LDR r,[r,#0]",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    rn = (word >> 16) & 0xFu;
    rd = (word >> 12) & 0xFu;
    if (rd == 15u || rn == 15u) {
        set_why(why, why_len, "LDR reg with pc operand is not in the pinned prefix path");
        return ENTRY_DISPATCH_FAULT;
    }
    if (!reg_known(b, rn)) {
        set_why(why, why_len, "LDR would read an unknown base r%lu", (unsigned long)rn);
        return ENTRY_DISPATCH_FAULT;
    }
    address = b->r[rn];
    /* Alignment check before any read, witness mutation, or register update. */
    if ((address & 3u) != 0u) {
        set_why(why, why_len, "LDR [r%lu]=0x%08lx is unaligned",
                (unsigned long)rn, (unsigned long)address);
        return ENTRY_DISPATCH_FAULT;
    }
    status = gr_map_read_u32(b->map, address, &value);
    if (status != GR_OK) {
        set_why(why, why_len, "LDR [r%lu]=0x%08lx read failed: %s",
                (unsigned long)rn, (unsigned long)address, gr_status_name(status));
        return ENTRY_DISPATCH_FAULT;
    }
    /* Record the data-word observation for the witness. */
    b->data_word_va = address;
    b->data_word_value = value;
    b->data_word_valid = 1u;
    b->r[rd] = value;
    b->r_known_mask |= (1u << rd);
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

/* BNE: branch if Z==0 (inverse of BEQ).  Falls through when Z is set. */
static entry_dispatch exec_bne(entry_backend *b, char *why, size_t why_len)
{
    const entry_pin *pin = path_pin_for(b, b->pc);
    uint32_t word;
    int32_t offset;
    uint32_t target;

    if (pin == NULL || (pin->word & 0x0F000000u) != 0x0A000000u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not BNE", (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    if ((b->cpsr_known & ENTRY_NZCV_Z) == 0u) {
        set_why(why, why_len, "BNE needs the Z flag, which is unknown");
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    offset = (int32_t)(word << 8) >> 6;
    target = b->pc + 8u + (uint32_t)offset;
    if ((b->cpsr_nzcv & ENTRY_NZCV_Z) == 0u) {
        /* Z clear: branch taken.  The target is 0x0012aad4 (the non-zero path),
         * which is NOT pinned.  Fail closed. */
        if (!pc_supported(b, target)) {
            set_why(why, why_len, "BNE target 0x%08lx is not a pinned dispatch point",
                    (unsigned long)target);
            return ENTRY_DISPATCH_UNSUPPORTED;
        }
        b->pc = target;
        return ENTRY_DISPATCH_STEP;
    }
    /* Z set: fall through (zero branch -- the modelled path). */
    b->pc += 4u;
    return ENTRY_DISPATCH_STEP;
}

/* SVC #0x21: user-mode supervisor call at the end of the platform-init prefix.
 * Builds a real gr_svc_request_v1 and calls the HLE seam.  A refusal leaves
 * everything unchanged (PC, registers, SP, flags, memory, step count). */
/* CPU snapshot for before/after comparison across the HLE seam.
 * Captures only execution-state fields; excludes diagnostic counters that
 * legitimately change (svc_attempts, svc_record_count, svc_terminal). */
typedef struct {
    uint32_t pc;
    uint32_t r[GR_ENTRY_CPU_REGS];
    uint32_t r_known_mask;
    uint32_t cpsr_nzcv;
    uint8_t  cpsr_known;
    uint8_t  thumb;
    uint8_t  state_known;
    uint32_t steps;
    uint32_t writes;
    uint32_t bss_words_known;
    uint32_t stack_words_known;
} entry_cpu_snapshot;

static void cpu_snapshot_take(const entry_backend *b, entry_cpu_snapshot *s)
{
    s->pc = b->pc;
    memcpy(s->r, b->r, sizeof(s->r));
    s->r_known_mask = b->r_known_mask;
    s->cpsr_nzcv = b->cpsr_nzcv;
    s->cpsr_known = b->cpsr_known;
    s->thumb = b->thumb;
    s->state_known = b->state_known;
    s->steps = b->steps;
    s->writes = b->writes;
    s->bss_words_known = b->bss_words_known;
    s->stack_words_known = b->stack_words_known;
}

static int cpu_snapshot_equal(const entry_cpu_snapshot *a, const entry_cpu_snapshot *b)
{
    if (a->pc != b->pc) return 0;
    if (memcmp(a->r, b->r, sizeof(a->r)) != 0) return 0; /* uint32_t[]: no padding */
    if (a->r_known_mask != b->r_known_mask) return 0;
    if (a->cpsr_nzcv != b->cpsr_nzcv) return 0;
    if (a->cpsr_known != b->cpsr_known) return 0;
    if (a->thumb != b->thumb) return 0;
    if (a->state_known != b->state_known) return 0;
    if (a->steps != b->steps) return 0;
    if (a->writes != b->writes) return 0;
    if (a->bss_words_known != b->bss_words_known) return 0;
    if (a->stack_words_known != b->stack_words_known) return 0;
    return 1;
}

static entry_dispatch exec_svc(entry_backend *b, int *evaluated, char *why, size_t why_len)
{
    gr_svc_request_v1 req;
    uint32_t ret = GR_ENTRY_SVC_RET_CANARY;
    uint32_t ret_before;
    gr_hle_result hle;
    uint32_t k;
    entry_cpu_snapshot snap_before, snap_after;

    *evaluated = 0; /* SVC refused is NOT a completed semantic step */

    /* Verify the pinned SVC word. */
    if (!verify_word(b, b->pc, 0xef000021u, why, why_len)) {
        return ENTRY_DISPATCH_FAULT;
    }

    /* Build the v1 request with actual raw register values and real knownness. */
    gr_svc_request_v1_init(&req, GR_ENTRY_PLATFORM_SVC_NUMBER);
    for (k = 0u; k < 4u; ++k) {
        req.base.r[k] = b->r[k]; /* raw bits, not assumed zero */
    }
    req.pc = b->pc;
    req.r_known_mask = b->r_known_mask & 0xFu;
    req.have = GR_SVC_HAVE_PC | GR_SVC_HAVE_RMASK;

    /* Capture CPU state and ret-buffer value BEFORE the seam call. */
    cpu_snapshot_take(b, &snap_before);
    ret_before = ret;

    /* Call the HLE seam. */
    hle = gr_hle_invoke_v1(&req, &ret, why, why_len);

    /* Capture CPU state and ret-buffer value IMMEDIATELY AFTER the seam call. */
    cpu_snapshot_take(b, &snap_after);

    /* Record the attempt (after snapshot so attempts is excluded from compare). */
    b->svc_attempts += 1u;

    /* Record the witness entry (bounded ring). */
    if (b->svc_record_count < GR_ENTRY_SVC_WITNESS) {
        gr_entry_svc_record *rec = &b->svc_records[b->svc_record_count];

        rec->svc_number = GR_ENTRY_PLATFORM_SVC_NUMBER;
        rec->pc = b->pc;
        memcpy(rec->r, b->r, 4 * sizeof(uint32_t));
        rec->r_known_mask = b->r_known_mask & 0xFu;
        rec->hle_result = (uint32_t)hle;
        rec->ret_before = ret_before;
        rec->ret_after = ret;
        rec->ret_buffer_changed = (ret_before != ret) ? 1u : 0u;
        rec->cpu_unchanged = cpu_snapshot_equal(&snap_before, &snap_after) ? 1u : 0u;
        /* This seam really uses the local uint32 buffer, and v1 has no output
         * contract, so it never commits a register answer. */
        rec->ret_buffer_present = 1u;
        rec->committed = 0u;
        b->svc_record_count += 1u;
    }

    if (hle == GR_HLE_HANDLED) {
        /* Unexpected: no output contract exists for a handled SVC.  Fail closed
         * without modifying guest state. */
        set_why(why, why_len,
                "SVC seam returned HANDLED but no output contract exists; fail closed");
        b->svc_terminal = 1u;
        return ENTRY_DISPATCH_UNSUPPORTED;
    }

    /* Refusal (UNIMPLEMENTED or FAIL_CLOSED): guest state is unchanged. */
    b->svc_terminal = 1u;
    return ENTRY_DISPATCH_SVC_REFUSED;
}

static entry_dispatch dispatch_one(entry_backend *b, int *evaluated, char *why, size_t why_len)
{
    uint32_t literal_address;
    uint32_t value = 0u;
    gr_status status;

    /* The continuous startup stage owns EVERY dispatch once it is active: it has
     * no per-PC pin table, so it must see the fetched word instead of any of the
     * pinned cases below (and before the wrapper-stage boundary check, which is
     * already satisfied by the time this profile activates).  Only the profile's
     * own initialiser sets startup_profile, and startup_active only becomes 1 when
     * the TLS helper's real bx committed a legal ARM PC. */
    if (b->startup_profile != 0u && b->startup_active != 0u) {
        return entry_startup_step(b, evaluated, why, why_len);
    }

    /* Hard stage boundary of the opt-in arbiter-wrapper profile.  Its executable
     * stage is exactly the four pinned words after the answered svc
     * (wrapper_steps is capped at 4 by its own dispatch).  Once they are all
     * committed, NOTHING is dispatched again -- not even a PC that is an
     * otherwise supported pinned point, which is what a real LR returning into
     * the old prefix would select.  This is a stage stop, not an SVC refusal:
     * svc_terminal is deliberately left alone, *evaluated stays 0 (no slot is
     * consumed) and nothing has been fetched, so PC, registers, flags, guest
     * memory, epochs and the object registry are all exactly as they were.
     * Every other profile has wrapper_profile == 0 and is untouched.
     *
     * Two explicit opt-in stages may keep the run open after those four words:
     * the arbiter-caller stage (ENTRY_CALLER_WORDS, only after the wrapper's real
     * bx) and the arbiter-TLS helper stage (ENTRY_TLS_WORDS, only after that
     * caller stage's five words).  Each one opens only at ITS OWN pinned PCs, so a
     * finished stage can never be re-entered and its terminal PC is never
     * fetched. */
    if (b->wrapper_profile != 0u && b->wrapper_steps >= 4u) {
        int caller_open = (b->caller_profile != 0u && b->caller_stage != 0u &&
                           b->caller_steps < (uint8_t)ENTRY_CALLER_WORDS &&
                           entry_caller_pin_for(b, b->pc) != NULL);
        int tls_open = (b->tls_profile != 0u && b->tls_steps < (uint8_t)ENTRY_TLS_WORDS &&
                        entry_tls_pin_for(b, b->pc) != NULL);

        if (!caller_open && !tls_open) {
            *evaluated = 0;
            set_why(why, why_len,
                    "opt-in wrapper/caller/helper stage is finished (or not open) at PC "
                    "0x%08lx; it is not fetched or executed",
                    (unsigned long)b->pc);
            return ENTRY_DISPATCH_UNSUPPORTED;
        }
    }
    *evaluated = 1;
    if (b->mode == ENTRY_MODE_CTOR_STACK || b->mode == ENTRY_MODE_PLATFORM_SVC_PREFIX) {
        const entry_pin *pin = path_pin_for(b, b->pc);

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
        if ((b->mode == ENTRY_MODE_CTOR_STACK || b->mode == ENTRY_MODE_PLATFORM_SVC_PREFIX) &&
            pc_supported(b, b->pc)) {
            /* BX to 0x00100004 in ctor/platform mode is the next pinned BL. */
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

    /* ---- platform-init prefix mode: pinned 0x00100008 path (mode 2) ------ */
    case 0x00100008u:
        if (b->mode != ENTRY_MODE_PLATFORM_SVC_PREFIX) {
            /* Mode 0/1: 0x00100008 is the ctor stop PC, not a BL. */
            *evaluated = 0;
            set_why(why, why_len,
                    "ctor path complete: reached 0x00100008, next block unsupported");
            return ENTRY_DISPATCH_COMPLETE;
        }
        return exec_bl(b, why, why_len);

    case 0x002e5ee4u:
    case 0x0012aae0u:
    case 0x0012aac0u:
        return exec_bl(b, why, why_len);

    case 0x002e5ee0u:
    case 0x0012aadcu:
    case 0x0012aaa0u:
        return exec_push(b, why, why_len);

    case 0x0012aaa4u:
        return exec_ldr_literal(b, why, why_len);

    case 0x0012aaa8u:
        return exec_ldr_reg(b, why, why_len);

    case 0x0012aaacu:
        return exec_cmp_imm(b, why, why_len);

    case 0x0012aab0u:
        return exec_bne(b, why, why_len);

    case 0x0012aab4u:
        return exec_mov_imm(b, why, why_len);

    case 0x0012aab8u:
        return exec_str_to_stack(b, why, why_len);

    case 0x0012aabcu:
        return exec_mov_reg(b, why, why_len);

    case 0x0012b110u:
        return exec_str_preindex(b, why, why_len);

    case 0x0012b114u:
        if (b->wrapper_profile != 0u) {
            /* Opt-in wrapper profile: answer the SVC once (real Result/handle),
             * then continue with the four pinned wrapper words below. */
            return entry_wrapper_svc(b, evaluated, why, why_len);
        }
        if (b->kernel_profile != 0u) {
            /* Explicit opt-in kernel profile: the SVC is answered through the v2
             * output contract (real object + handle) or refused atomically. */
            return entry_svc_kernel(b, evaluated, why, why_len);
        }
        return exec_svc(b, evaluated, why, why_len);

    /* ---- opt-in arbiter-wrapper profile: the four original wrapper words -- */
    case 0x0012b118u:
    case 0x0012b11cu:
    case 0x0012b120u:
    case 0x0012b124u:
        /* ldr r2,[sp] / str r1,[r2] / add sp,sp,#4 / bx lr.  Every other
         * profile stops here honestly: these words are NOT executed for it. */
        return entry_wrapper_step(b, evaluated, why, why_len);

    default:
        /* The opt-in caller words and the TLS helper words have no `case` of their
         * own: only the wrapper's real bx opens the caller stage and only the
         * caller stage's five committed words open the helper stage (NULL
         * request otherwise). */
        if (entry_caller_pin_for(b, b->pc) != NULL) {
            return entry_caller_step(b, evaluated, why, why_len);
        }
        if (entry_tls_pin_for(b, b->pc) != NULL) {
            entry_dispatch tls_result = entry_tls_step(b, evaluated, why, why_len);

            /* The opt-in continuous-startup profile continues exactly where the
             * arbiter-TLS profile honestly stops.  Its helper's REAL bx already
             * committed a legal ARM PC and already retired that slot
             * (tls_bx_valid, *evaluated == 1), so the committed slot is kept and the
             * continuous stage is activated instead of stopping at the same PC.
             * Every other profile -- and a Thumb target, which the TLS stage records
             * by setting thumb -- keeps the exact previous stop. */
            if (tls_result == ENTRY_DISPATCH_UNSUPPORTED && b->startup_profile != 0u &&
                b->tls_bx_valid != 0u && b->thumb == 0u && (b->pc & 3u) == 0u) {
                entry_startup_activate(b);
                return ENTRY_DISPATCH_STEP;
            }
            return tls_result;
        }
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

/* The builtin ops identities and their trivial init adapters live in
 * backend_entry_init.c: a verbatim move of the same bodies/names that keeps this
 * translation unit under the repository's 64 KiB per-source gate.  entry_ops_step
 * above stays here because every profile shares it. */
gr_status entry_ops_step(void *self, uint32_t budget, uint32_t *executed, uint32_t *pc,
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
    if (b->svc_terminal != 0u) {
        /* Cached terminal SVC stop: do not re-dispatch the refused SVC. */
        *executed = 0u;
        *pc = b->pc;
        set_why(why, why_len, "SVC seam previously refused; cached terminal stop");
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
        if (result == ENTRY_DISPATCH_SVC_REFUSED) {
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
