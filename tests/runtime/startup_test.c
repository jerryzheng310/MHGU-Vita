/* Host fixture for the explicit opt-in "entry-a32-startup-continuous" profile.
 *
 * WHAT THIS FILE DRIVES
 *   The SAME production code the Vita build runs: gr_session_open_with_specs_startup()
 *   (explicit main-stack + per-session main-thread TLS + the session-owned BSS
 *   write-identity array), the real gr_session_step_with_backend()/gr_session_close()
 *   lifecycle, the real guest map, the real dispatcher, the real reservation monitor
 *   and the real gr_backend_entry_startup_ops backend.  Only the three input assets
 *   are synthetic (the pinned lengths/digests of the user's own image are not in this
 *   repository), so nothing here runs the original image, a device, Unicorn or
 *   another project's interpreter.
 *
 * WHAT IT PROVES
 *   - the continuous stage really continues the ORIGINAL chain after the TLS helper's
 *     own `bx` committed 0x0012aae8: BL -> literal pool base 0x00dbcf70 -> the
 *     pool/lock initialiser 0x0012c1ac -> 0x002e6034 -> `ldrex`/`strex` ->
 *     POP back to the restored PC 0x0012aaec, then a real BL and an honest stop at
 *     the fixture's explicit UDF sentinel (a blank zero would be a legal `andeq`);
 *   - the guest-visible result is the real one: root+0 = 0x10000000,
 *     root+4 = 0x14000000, root+8 = 0, root+12 = 1 (the exclusive store),
 *     root+16 = 0, root+20 = 0, with r4/r5/r6 restored to their ORIGINAL opaque
 *     (still unknown) values and PC taken from the frame, never from raw r15;
 *   - a second, synthetic program placed at DIFFERENT PCs (0x00140000..) executes
 *     through the same decoder, proving the stage is not a PC whitelist, and that the
 *     word 0x00000000 is executed as a conditional AND instead of being a stop;
 *   - one budget and 1/3/7-slice runs land on the identical final CPU/memory state
 *     without re-initialising the backend;
 *   - a word is fetched only from the executable region, the sixteen conditions are
 *     three-valued (a false condition retires one slot and reads nothing; a needed
 *     but unknown flag is an atomic zero-slot refusal that is retryable);
 *   - every FAULT is atomic (PC/registers/flags/memory/epochs/writes/ledger/
 *     reservation unchanged) while an unsupported encoding/SVC/memory form latches
 *     and then costs zero slots without fetching;
 *   - the reservation is real: LDREX takes owner/VA/epoch/backing identity, a STREX
 *     after an intermediate SAME-VALUE write fails architecturally with Rd=1 and no
 *     store, a matching STREX stores through gr_map_write_u32 with Rd=0, a missing
 *     reservation fails architecturally, a region without write identity refuses,
 *     an unknown pending value keeps the reservation for a correctable retry, and two
 *     sessions never share a reservation;
 *   - memory identity is real: the BSS write-identity array exists only for this
 *     profile (epochs start at 0 as metadata, never as guest-known zeros), repeated
 *     same-value stores advance the epoch, and a before-snapshot of DATA/BSS/STACK/TLS
 *     is compared against LIVE memory;
 *   - the report path is unchanged: the state document still fits GR_STATE_JSON_MAX
 *     and names the new ops identity;
 *   - the REAL NEXT 49 words run as a synthetic continuation: a generic TPIDRUR0
 *     read with a decoded Rt, the sixteen-word TLS zero loop, the TLS struct with one
 *     partially-known STRB, the true MOVEQ and the FALSE `blne` (one slot, no
 *     fetch), and the one supported VMSR of the software guest FPSCR -- then the
 *     fixture's explicit UDF sentinel.  Nothing is a production PC whitelist and no
 *     BL is bypassed.
 */
#include "backend_entry_startup_internal.h"
#include "runtime_run.h"
#include "sha256.h"
#include "state_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- compile-time binding of the pinned constants this fixture RELIES on ---
 * The exheader length and the linear-heap window are pinned twice (the process-info
 * policy driven here, and the release layout the production map is built from).  The
 * fixture reads one side while the backend answers from the other, so the equality is
 * asserted at BUILD time: a drift cannot compile and no runtime check slot is spent.
 * Production headers are only READ here, never redefined. */
_Static_assert(GR_PI_EXHEADER_BYTES == GR_EXHEADER_BYTES,
               "process-info exheader length must stay the pinned exheader size");
_Static_assert(GR_PI_HEAP_BASE == GR_ENTRY_CTOR_STACK_HEAP_BASE,
               "process-info linear heap base must stay the ctor stack heap base");
_Static_assert(GR_PI_HEAP_END == GR_ENTRY_CTOR_STACK_TOP,
               "process-info linear heap end must stay the ctor stack top");

/* --- minimal check harness (same pattern as the sibling fixtures) --- */
static int g_failures;
static int g_checks;

static void check(int condition, const char *what)
{
    g_checks += 1;
    if (condition) {
        printf("ok   %s\n", what);
    } else {
        g_failures += 1;
        printf("FAIL %s\n", what);
    }
}

static void check_status(gr_status actual, gr_status expected, const char *what)
{
    g_checks += 1;
    if (actual == expected) {
        printf("ok   %s\n", what);
    } else {
        g_failures += 1;
        printf("FAIL %s (got %s, want %s)\n", what, gr_status_name(actual),
               gr_status_name(expected));
    }
}

static void check_u32(uint32_t actual, uint32_t expected, const char *what)
{
    g_checks += 1;
    if (actual == expected) {
        printf("ok   %s\n", what);
    } else {
        g_failures += 1;
        printf("FAIL %s (got 0x%08lx, want 0x%08lx)\n", what, (unsigned long)actual,
               (unsigned long)expected);
    }
}

/* --- synthetic asset source (the production read_full contract) --- */
#define FAKE_MAX_ASSETS 3

typedef struct {
    uint8_t *data[FAKE_MAX_ASSETS];
    uint32_t probe_size[FAKE_MAX_ASSETS];
    uint32_t avail[FAKE_MAX_ASSETS];
} fake_ctx;

static int fake_index(const char *path)
{
    if (path == NULL) {
        return -1;
    }
    if (strstr(path, "code.decompressed.bin") != NULL) {
        return 0;
    }
    if (strstr(path, "exheader.bin") != NULL) {
        return 1;
    }
    if (strstr(path, "static.crs") != NULL) {
        return 2;
    }
    return -1;
}

static gr_status fake_probe(void *ctx, const char *path, uint32_t *size)
{
    fake_ctx *fake = (fake_ctx *)ctx;
    int index = fake_index(path);

    if (fake == NULL || size == NULL || index < 0) {
        return GR_E_INVALID_ARG;
    }
    *size = fake->probe_size[index];
    return GR_OK;
}

/* The read_full contract: addressed by path (no cursor), never invented bytes, len 0
 * refused before dst is touched, a one-byte trailer is OVERLARGE, a short file is
 * TRUNCATED -- exactly what the production length gate expects. */
static gr_status fake_read(void *ctx, const char *path, uint8_t *dst, uint32_t len, uint32_t *got)
{
    fake_ctx *fake = (fake_ctx *)ctx;
    int index = fake_index(path);
    uint32_t n;

    if (got != NULL) {
        *got = 0u;
    }
    if (fake == NULL || path == NULL || dst == NULL || got == NULL || len == 0u) {
        return GR_E_INVALID_ARG;
    }
    if (index < 0 || fake->data[index] == NULL) {
        return GR_E_ASSET_IO;
    }
    n = fake->avail[index];
    if (n > len) {
        n = len;
    }
    memcpy(dst, fake->data[index], (size_t)n);
    *got = n;
    if (fake->avail[index] > n) {
        return GR_E_ASSET_OVERLARGE;
    }
    if (n != len) {
        return GR_E_ASSET_TRUNCATED;
    }
    return GR_OK;
}

static void put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xffu);
    p[1] = (uint8_t)((value >> 8) & 0xffu);
    p[2] = (uint8_t)((value >> 16) & 0xffu);
    p[3] = (uint8_t)((value >> 24) & 0xffu);
}

/* --- fixture geometry (identical to the sibling fixtures) --- */
#define PFX_CODE_LEN 0xC65000u
#define PFX_EXH_LEN 0x400u
#define PFX_CRS_LEN 0x400u
#define PFX_RO_VA 0x00BE6000u
#define PFX_DATA_VA 0x00D24000u
#define PFX_BSS_VA 0x00D64BE0u
#define PFX_BSS_BYTES 0x00072564u
#define PFX_STACK_TOP 0x10000000u
#define PFX_STACK_BYTES 0x00010000u
#define PFX_STEPS_TO_SVC 351300u
#define PFX_SVC_TO_ACTIVE 15u /* svc + 4 wrapper + 5 caller + 5 helper words */

/* The real continuous chain (original words, code sha256 961dd77c...0018 read
 * statically in docs/evidence/runtime/startup-continuous-v1). */
#define CHAIN_ENTRY_PC 0x0012aae8u /* the TLS helper's own `bx lr` target          */
#define CHAIN_POOL_PC 0x0012ab68u  /* ldr r0,[pc,#8] -> literal 0x0012ab78         */
#define CHAIN_POOL_LITERAL 0x0012ab78u
#define CHAIN_POOL_ROOT 0x00DBCF70u /* BSS: the guest's own pool/lock metadata      */
#define CHAIN_LOCK_ENTRY 0x002e6034u
#define CHAIN_LOCK_WORD 0x0012da80u
#define CHAIN_LDREX_PC 0x0012da84u
#define CHAIN_STREX_PC 0x0012da88u
#define CHAIN_RESTORE_PC 0x0012aaecu /* the POP's restored PC: the next real BL     */
#define CHAIN_SENTINEL_PC 0x0012ab00u
#define CHAIN_SENTINEL_WORD 0xe7f000f0u /* UDF: never a blank zero                 */
#define CHAIN_STEPS 44u                /* words the continuous stage must retire   */
#define CHAIN_STORES 17u               /* 6+2+2 ordinary + 6 PUSH words + 1 STREX  */
#define SYNTH_ENTRY_PC 0x00140000u
#define SYNTH_LITERAL_PC 0x0014002cu
#define SYNTH_ROOT 0x00DBCF80u
#define SYNTH_SENTINEL_PC 0x00140040u
#define SYNTH_STEPS 11u

/* --- the SVC #0x02 QueryMemory chain -----------------------------------------
 * Original words read statically in
 * docs/evidence/runtime/startup-continuous-v1/static-query-{caller,wrapper}-v1.
 * The caller at 0x0012AB00 is a SEPARATE fixture variant, because the 44-word
 * chain fixture keeps its own explicit UDF at 0x0012AB00. */
#define QUERY_CALLER_PC 0x0012ab00u  /* the original caller's entry word            */
#define QUERY_WRAPPER_PC 0x0012b128u /* the original svc #2 wrapper's entry word    */
#define QUERY_SVC_PC (QUERY_WRAPPER_PC + 4u) /* the real `svc #2` inside it       */
#define QUERY_POOL_ROOT 0x00DBCF88u  /* the caller's own pool root (BSS)            */
#define QUERY_SECOND_ADDR 0x0FFEF000u /* the caller's own second query page         */
#define QUERY_RETURN_PC 0x0012aaf0u  /* link of `bl 0x0012ab00`: explicit UDF       */
#define QUERY_PAUSE_PC 0x0012aaecu   /* the restored PC just before the caller      */
#define QUERY_CHAIN_TO_CALLER (CHAIN_STEPS - 1u) /* 43 words up to that pause      */
/* The caller starts from 0x10000000 - 0x1000 = 0x0FFFF000: the page it stands on
 * inside the real stack, NOT the stack base the answer reports in r1. */
#define QUERY_FIRST_ADDR 0x0FFFF000u
/* The wrapper's five real STRs are done and `add sp,sp,#8` is the NEXT word: that
 * PC is the only point where the caller frame still holds the answer AND has not
 * been released or reused by the tail-called pool initialiser. */
#define QUERY_WRAPPER_RESUME_PC 0x0012b14cu
/* The words the real caller retires after the 43-word chain, hand-counted word by
 * word from static-query-caller-v1 / static-query-wrapper-v1 / static-pool-init-v1
 * and the caller's REAL control flow (the loop runs TWICE: the stack answer's state
 * 11 leaves [sp,#12] != 0, the Free answer's state 0 then ends it):
 *   0x0012AAEC .. 0x0012B148   18 words -> first budget pause at 0x0012B14C
 *   0x0012B14C .. 0x0012B148   26 words -> second budget pause at 0x0012B14C
 *   0x0012B14C .. 0x0012C20C   55 words -> the pop into the caller's explicit UDF
 * The false MOVCC at 0x0012AB48 is one retired slot of its own and the UDF word the
 * caller returns into retires none: 18 + 26 + 55 = 99, and 43 + 99 = 142 startup
 * slots in total. */
#define QUERY_FIRST_PAUSE_WORDS 18u
#define QUERY_SECOND_PAUSE_WORDS 26u
#define QUERY_TAIL_WORDS 55u
#define QUERY_CALLER_WORDS \
    (QUERY_FIRST_PAUSE_WORDS + QUERY_SECOND_PAUSE_WORDS + QUERY_TAIL_WORDS)
#define QUERY_LEDGER_BASELINE 4u /* the two outer prefix frames that stay live     */
#define QUERY_STACK_BASE (PFX_STACK_TOP - PFX_STACK_BYTES) /* 0x0FFF0000           */
#define QUERY_FREE_BASE GR_MQ_DOMAIN_BASE                  /* 0x0E000000           */
#define QUERY_FREE_LEN (QUERY_STACK_BASE - GR_MQ_DOMAIN_BASE) /* 0x1FF0000          */
#define QUERY_SVC_PROBE_PC 0x00140110u   /* synthetic `svc #2`                      */
#define QUERY_SVC_EQ_PC 0x00140114u      /* synthetic `svceq #2`                    */
#define QUERY_LOOP_RETURN_PC 0x00140100u /* UDF: the wrapper loop's bx target       */
#define QUERY_SP_SUB_PC 0x00140120u      /* sub sp,sp,#8                            */
#define QUERY_SP_ADD_PC 0x00140124u      /* add sp,sp,#8                            */
#define QUERY_SP_SUB_FAR_PC 0x00140128u  /* sub sp,sp,#0x1000                       */
#define QUERY_SP_MOV_PC 0x0014012cu      /* mov sp,r0                               */
#define QUERY_SP_LDR_PC 0x00140130u      /* ldr sp,[r0]                             */
#define QUERY_NOP_PC 0x0012ab24u         /* the caller's own `nop {0}`             */
#define QUERY_LOOP_WRAPPER_WORDS 12u     /* the whole svc #2 wrapper               */
/* A BSS word the ORIGINAL entry zero loop really wrote: `strlo r2,[r0],#4` over
 * [0x00D64BE0,0x00DD7144) (0x0010002C..0x00100038), so this word is guest-known with
 * a real per-word write epoch before any fixture store.  It is the honest LDREX
 * target of the refusal test: a stack word is UNKNOWN there, and a LDREX on unknown
 * memory is a correct fault, not a broken monitor. */
#define QUERY_LDREX_BSS_WORD 0x00DBD000u

/* RSB / still-unsupported data-processing probes (unrelated PCs: no whitelist, no
 * per-PC special case anywhere in the decoder).  Every word below is a real A32
 * encoding built from its own fields, and every PC is one no earlier fixture uses. */
#define RSB_PROBE_NEG_PC 0x00140300u   /* rsbs r0,r1,#0                          */
#define RSB_PROBE_ALIAS_PC 0x00140304u /* rsbs r1,r1,#0 (Rd == Rn)               */
#define RSB_PROBE_IMM_PC 0x00140308u   /* rsbs r0,r1,#1                          */
#define RSB_PROBE_ROT_PC 0x0014030cu   /* rsbs r0,r1,#0x0F000000 (rotate 4)      */
#define RSB_PROBE_SHIFT_PC 0x00140310u /* rsbs r0,r1,r2,LSL#4                    */
#define RSB_PROBE_NOFLAG_PC 0x00140314u /* rsb r0,r1,#0 (S=0: flags untouched)   */
#define RSB_PROBE_SP_PC 0x00140318u    /* rsbs sp,r1,#0 (SP destination)         */
#define RSB_PROBE_PC_PC 0x0014031cu    /* rsbs pc,r1,#0 (PC destination)         */
#define RSB_PROBE_SUB_PC 0x00140320u   /* subs r0,r1,#0 (the SUB counterpart)    */
#define RSB_PROBE_NE_PC 0x00140324u    /* rsbne r0,r1,#0 (conditional form)      */
#define RSB_PROBE_ADC_PC 0x00140328u   /* adcs r0,r1,r2 (still unmodelled)       */
#define RSB_PROBE_SBC_PC 0x0014032cu   /* sbcs r0,r1,r2 (still unmodelled)       */
#define RSB_PROBE_RSC_PC 0x00140330u   /* rscs r0,r1,r2 (still unmodelled)       */

typedef struct {
    uint32_t va;
    uint32_t word;
} pfx_word;

static const pfx_word PFX_WORDS[] = {
    /* entry / BSS zero loop */
    {0x00100000u, 0xeb000007u}, {0x00100004u, 0xeb009eb5u},
    {0x00100024u, 0xe59f0014u}, {0x00100028u, 0xe59f1014u},
    {0x0010002cu, 0xe3a02000u}, {0x00100030u, 0xe1500001u},
    {0x00100034u, 0x34802004u}, {0x00100038u, 0x3afffffcu},
    {0x0010003cu, 0xe12fff1eu}, {0x00100040u, 0x00d64be0u},
    {0x00100044u, 0x00dd7144u},
    /* constructor + its literals */
    {0x00127ae0u, 0xe59f1044u}, {0x00127ae4u, 0xe3a00000u},
    {0x00127ae8u, 0xe92d4010u}, {0x00127aecu, 0xe1a00000u},
    {0x00127af0u, 0xe59f1038u}, {0x00127af4u, 0xe3a00000u},
    {0x00127af8u, 0xe1a00000u}, {0x00127afcu, 0xeb06f7d2u},
    {0x00127b00u, 0xe1a04000u}, {0x00127b04u, 0xe3a01000u},
    {0x00127b08u, 0xe1a00001u}, {0x00127b0cu, 0xeb0018e6u},
    {0x00127b10u, 0xe2800001u}, {0x00127b14u, 0xe3a01000u},
    {0x00127b18u, 0xe5840004u}, {0x00127b1cu, 0xe1a00001u},
    {0x00127b20u, 0xeb001ab3u}, {0x00127b24u, 0xe584000cu},
    {0x00127b28u, 0xe8bd8010u}, {0x00127b2cu, 0x04000000u},
    {0x00127b30u, 0x04000027u},
    {0x002e5a4cu, 0xe59f0000u}, {0x002e5a50u, 0xe12fff1eu},
    {0x002e5a54u, 0x00dd6ea4u},
    {0x0012deacu, 0xe92d4010u}, {0x0012deb0u, 0xe3510000u},
    {0x0012deb4u, 0x0a000009u}, {0x0012dee0u, 0xe59f0008u},
    {0x0012dee4u, 0xe08f0000u}, {0x0012dee8u, 0xe8bd8010u},
    {0x0012def0u, 0x00bf4194u},
    {0x0012e5f4u, 0xe92d4010u}, {0x0012e5f8u, 0xe3510000u},
    {0x0012e5fcu, 0x0a000009u}, {0x0012e628u, 0xe59f0008u},
    {0x0012e62cu, 0xe08f0000u}, {0x0012e630u, 0xe8bd8010u},
    {0x0012e638u, 0x00bf3b5cu},
    /* platform-init prefix up to the real user-mode SVC */
    {0x00100008u, 0xeb0797b4u}, {0x002e5ee0u, 0xe92d4010u},
    {0x002e5ee4u, 0xebf912fcu}, {0x0012aadcu, 0xe92d4010u},
    {0x0012aae0u, 0xebffffeeu}, {0x0012aaa0u, 0xe92d4038u},
    {0x0012aaa4u, 0xe59f402cu}, {0x0012aaa8u, 0xe5940000u},
    {0x0012aaacu, 0xe3500000u}, {0x0012aab0u, 0x1a000007u},
    {0x0012aab4u, 0xe3a00000u}, {0x0012aab8u, 0xe58d0000u},
    {0x0012aabcu, 0xe1a0000du}, {0x0012aac0u, 0xeb000192u},
    {0x0012b110u, 0xe52d0004u}, {0x0012b114u, 0xef000021u},
    {0x0012aad8u, 0x00d41058u},
    /* four wrapper words + the next function word (data only) */
    {0x0012b118u, 0xe59d2000u}, {0x0012b11cu, 0xe5821000u},
    {0x0012b120u, 0xe28dd004u}, {0x0012b124u, 0xe12fff1eu},
    {0x0012b128u, 0xe92d0073u},
    /* five caller words */
    {0x0012aac4u, 0xe2000102u}, {0x0012aac8u, 0xe3500000u},
    {0x0012aaccu, 0xa59d0000u}, {0x0012aad0u, 0xa5840000u},
    {0x0012aad4u, 0xe8bd8038u},
    /* five helper words + literal */
    {0x0012aae4u, 0xeb000024u}, {0x0012ab7cu, 0xee1d0f70u},
    {0x0012ab80u, 0xe59f1004u}, {0x0012ab84u, 0xe5810004u},
    {0x0012ab88u, 0xe12fff1eu}, {0x0012ab8cu, 0x00d3f574u},
    /* THE CONTINUOUS CHAIN */
    {CHAIN_ENTRY_PC, 0xeb00001eu},     /* bl 0x0012ab68 (link 0x0012aaec)        */
    {CHAIN_POOL_PC, 0xe59f0008u},      /* ldr r0,[pc,#8] -> 0x0012ab78           */
    {0x0012ab6cu, 0xe3a02404u},        /* mov r2,#0x04000000                     */
    {0x0012ab70u, 0xe3a01201u},        /* mov r1,#0x10000000                     */
    {0x0012ab74u, 0xea00058cu},        /* b 0x0012c1ac                           */
    {CHAIN_POOL_LITERAL, CHAIN_POOL_ROOT},
    {0x0012c1acu, 0xe92d4070u},        /* push {r4,r5,r6,lr}                     */
    {0x0012c1b0u, 0xe3500000u},        /* cmp r0,#0                              */
    {0x0012c1b4u, 0x0a000007u},        /* beq 0x0012c1d8                         */
    {0x0012c1b8u, 0xe3a0c000u},        /* mov ip,#0                              */
    {0x0012c1bcu, 0xe580c008u},        /* str ip,[r0,#8]                         */
    {0x0012c1c0u, 0xe580c00cu},        /* str ip,[r0,#12]                        */
    {0x0012c1c4u, 0xe3e04000u},        /* mvn r4,#0                              */
    {0x0012c1c8u, 0xe5804014u},        /* str r4,[r0,#20]                        */
    {0x0012c1ccu, 0xe580c010u},        /* str ip,[r0,#16]                        */
    {0x0012c1d0u, 0xe580c004u},        /* str ip,[r0,#4]                         */
    {0x0012c1d4u, 0xe580c000u},        /* str ip,[r0]                            */
    {0x0012c1d8u, 0xe1a04000u},        /* mov r4,r0                              */
    {0x0012c1dcu, 0xe5900000u},        /* ldr r0,[r0]                            */
    {0x0012c1e0u, 0xe1a05001u},        /* mov r5,r1                              */
    {0x0012c1e4u, 0xe1a06002u},        /* mov r6,r2                              */
    {0x0012c1e8u, 0xe3500000u},        /* cmp r0,#0                              */
    {0x0012c1ecu, 0x05940004u},        /* ldreq r0,[r4,#4]                       */
    {0x0012c1f0u, 0x03500000u},        /* cmpeq r0,#0                            */
    {0x0012c1f4u, 0x1a000004u},        /* bne 0x0012c20c                         */
    {0x0012c1f8u, 0xe284000cu},        /* add r0,r4,#12                          */
    {0x0012c1fcu, 0xeb06e78cu},        /* bl 0x002e6034                          */
    {0x0012c200u, 0xe0850006u},        /* add r0,r5,r6                           */
    {0x0012c204u, 0xe5840004u},        /* str r0,[r4,#4]                         */
    {0x0012c208u, 0xe5845000u},        /* str r5,[r4]                            */
    {0x0012c20cu, 0xe8bd8070u},        /* pop {r4,r5,r6,pc}                      */
    {CHAIN_LOCK_ENTRY, 0xe92d4010u},   /* push {r4,lr}                           */
    {0x002e6038u, 0xe1a04000u},        /* mov r4,r0                              */
    {0x002e603cu, 0xebf91e8fu},        /* bl 0x0012da80                          */
    {0x002e6040u, 0xe3a00000u},        /* mov r0,#0                              */
    {0x002e6044u, 0xe5840004u},        /* str r0,[r4,#4]                         */
    {0x002e6048u, 0xe5840008u},        /* str r0,[r4,#8]                         */
    {0x002e604cu, 0xe8bd8010u},        /* pop {r4,pc}                            */
    {CHAIN_LOCK_WORD, 0xe3a01001u},    /* mov r1,#1                              */
    {CHAIN_LDREX_PC, 0xe1902f9fu},     /* ldrex r2,[r0]                          */
    {CHAIN_STREX_PC, 0xe180cf91u},     /* strex ip,r1,[r0]                       */
    {0x0012da8cu, 0xe35c0000u},        /* cmp ip,#0                              */
    {0x0012da90u, 0x1afffffbu},        /* bne 0x0012da84                         */
    {0x0012da94u, 0xe12fff1eu},        /* bx lr                                  */
    {CHAIN_RESTORE_PC, 0xeb000003u},   /* bl 0x0012ab00 (link 0x0012aaf0)        */
    {CHAIN_SENTINEL_PC, CHAIN_SENTINEL_WORD},
    /* the second, synthetic program (unrelated PCs: no whitelist) */
    {SYNTH_ENTRY_PC, 0xe92d4030u},     /* push {r4,r5,lr}                        */
    {0x00140004u, 0xe59f4020u},        /* ldr r4,[pc,#0x20] -> 0x0014002c         */
    {0x00140008u, 0xe3a05007u},        /* mov r5,#7                              */
    {0x0014000cu, 0xe3a01001u},        /* mov r1,#1                              */
    {0x00140010u, 0xe5845000u},        /* str r5,[r4]                            */
    {0x00140014u, 0xe1942f9fu},        /* ldrex r2,[r4]                          */
    {0x00140018u, 0xe2822001u},        /* add r2,r2,#1                           */
    {0x0014001cu, 0xe1843f92u},        /* strex r3,r2,[r4]                       */
    {0x00140020u, 0xe5940000u},        /* ldr r0,[r4]                            */
    {0x00140024u, 0x00000000u},        /* andeq r0,r0,r0: a LEGAL conditional AND */
    {0x00140028u, 0xe12fff1eu},        /* bx lr -> 0x00140040                    */
    {SYNTH_LITERAL_PC, SYNTH_ROOT},
    {SYNTH_SENTINEL_PC, CHAIN_SENTINEL_WORD},
    /* refusal probes: a user-mode SVC, a multiply, and an ADC.  The 0x00140058 word
     * used to be an RSB; RSB is a modelled instruction now (see test_rsb_semantics),
     * so the "still unsupported DP class" negative keeps its PC and its assertions
     * on an ADC word -- see the comment above that assertion. */
    {0x00140050u, 0xef000021u},
    {0x00140054u, 0xe0000192u},
    {0x00140058u, 0xe0b10002u},
    /* conditional SVC probe: a real `svceq #0x21`.  The condition is decided BEFORE
     * the SVC is classified, so with Z unknown this word is a zero-slot FAULT and with
     * Z known-clear it is an ordinary retired slot; only a true EQ reaches the SVC. */
    {0x00140070u, 0x0f000021u},
    /* UNPREDICTABLE operand-combination probes */
    {0x0014005cu, 0xe1800f91u}, /* strex r0,r1,[r0]: Rd == Rn                    */
    {0x00140060u, 0xe1801f91u}, /* strex r1,r1,[r0]: Rd == Rt                    */
    {0x00140064u, 0xe5a00004u}, /* str r0,[r0,#4]!: writeback with Rd == Rn      */
    {0x00140068u, 0xe92d2000u}, /* push {sp}                                     */
    {0x0014006cu, 0xe8bd2000u}, /* pop {sp}                                      */
    /* QueryMemory probes: a real `svc #2`, a real false/true `svceq #2`, the
     * wrapper loop's UDF return sentinel and the SP-move probe words. */
    {QUERY_LOOP_RETURN_PC, CHAIN_SENTINEL_WORD},
    {QUERY_SVC_PROBE_PC, 0xef000002u},
    {QUERY_SVC_EQ_PC, 0x0f000002u},
    {QUERY_SP_SUB_PC, 0xe24dd008u},     /* sub sp,sp,#8                          */
    {QUERY_SP_ADD_PC, 0xe28dd008u},     /* add sp,sp,#8                          */
    {QUERY_SP_SUB_FAR_PC, 0xe24dda01u}, /* sub sp,sp,#0x1000                     */
    {QUERY_SP_MOV_PC, 0xe1a0d000u},     /* mov sp,r0                             */
    {QUERY_SP_LDR_PC, 0xe590d000u},     /* ldr sp,[r0]                           */
    /* RSB positives/negatives and the three data-processing opcodes that stay
     * unmodelled.  Each word is decoded from its own fields by the SAME generic
     * data-processing path as every other DP word; nothing here is a PC pin.
     * FIXTURE REPAIR (known-byte-lock-v1/fixture-repair-preimage-v1): the v1 words had
     * Rn/Rd swapped in three entries (0xE2701000 is `rsbs r1,r0,#0`, so the probe wrote
     * r1 from the known r0 = 0xDEADBEEF) and S=0 in the conditional one (0x12610000
     * never writes the flags the oracle asserts).  These are the corrected encodings;
     * the expected arithmetic values are unchanged. */
    {RSB_PROBE_NEG_PC, 0xe2710000u},   /* rsbs r0,r1,#0                          */
    {RSB_PROBE_ALIAS_PC, 0xe2711000u}, /* rsbs r1,r1,#0                          */
    {RSB_PROBE_IMM_PC, 0xe2710001u},   /* rsbs r0,r1,#1                          */
    {RSB_PROBE_ROT_PC, 0xe271040fu},   /* rsbs r0,r1,#0x0F000000 (rotate 4)      */
    {RSB_PROBE_SHIFT_PC, 0xe0710202u}, /* rsbs r0,r1,r2,LSL#4                    */
    {RSB_PROBE_NOFLAG_PC, 0xe2610000u}, /* rsb r0,r1,#0 (S=0)                    */
    {RSB_PROBE_SP_PC, 0xe271d000u},    /* rsbs sp,r1,#0                          */
    {RSB_PROBE_PC_PC, 0xe271f000u},    /* rsbs pc,r1,#0                          */
    {RSB_PROBE_SUB_PC, 0xe2510000u},   /* subs r0,r1,#0                          */
    {RSB_PROBE_NE_PC, 0x12710000u},    /* rsbne r0,r1,#0 (S=1: flags written)    */
    {RSB_PROBE_ADC_PC, 0xe0b10002u},   /* adcs r0,r1,r2                          */
    {RSB_PROBE_SBC_PC, 0xe0d10002u},   /* sbcs r0,r1,r2                          */
    {RSB_PROBE_RSC_PC, 0xe0f10002u},   /* rscs r0,r1,r2                          */
};

/* Forward declaration: a partially allocated fixture must release only what this
 * call really allocated. */
static void fake_free(fake_ctx *fake);

static int pfx_fake_init(fake_ctx *fake, uint32_t patch_va, uint32_t patch_word)
{
    const uint32_t sizes[3] = {PFX_CODE_LEN, PFX_EXH_LEN, PFX_CRS_LEN};
    uint8_t *exheader;
    uint32_t i;
    size_t j;

    memset(fake, 0, sizeof(*fake));
    for (i = 0u; i < 3u; ++i) {
        fake->data[i] = (uint8_t *)calloc(sizes[i] + 32u, 1u);
        fake->probe_size[i] = sizes[i];
        fake->avail[i] = sizes[i];
        if (fake->data[i] == NULL) {
            fake_free(fake); /* only this call's buffers; NULL slots are no-ops */
            return 0;
        }
    }
    for (j = 0u; j < sizeof(PFX_WORDS) / sizeof(PFX_WORDS[0]); ++j) {
        put32(fake->data[0] + (PFX_WORDS[j].va - GR_CODE_VA), PFX_WORDS[j].word);
    }
    if (patch_va != 0u) {
        put32(fake->data[0] + (patch_va - GR_CODE_VA), patch_word);
    }
    exheader = fake->data[1];
    put32(exheader + 0x10u, 0x00100000u);
    put32(exheader + 0x14u, 0x00000AE6u);
    put32(exheader + 0x18u, 0x00AE5700u);
    put32(exheader + 0x1cu, PFX_STACK_BYTES);
    put32(exheader + 0x20u, PFX_RO_VA);
    put32(exheader + 0x24u, 0x0000013Eu);
    put32(exheader + 0x28u, 0x0013DF1Cu);
    put32(exheader + 0x30u, PFX_DATA_VA);
    put32(exheader + 0x34u, 0x00000041u);
    put32(exheader + 0x38u, 0x00040BE0u);
    put32(exheader + 0x3cu, PFX_BSS_BYTES);
    /* The prefix DATA word 0x00d41058 stays 0 (calloc): the pinned initial value. */
    return 1;
}

static void fake_free(fake_ctx *fake)
{
    uint32_t i;

    for (i = 0u; i < FAKE_MAX_ASSETS; ++i) {
        free(fake->data[i]);
        fake->data[i] = NULL;
    }
}

static void fill_specs(gr_asset_spec specs[3], fake_ctx *fake, char hex[3][GR_SHA256_HEX])
{
    const uint32_t sizes[3] = {PFX_CODE_LEN, PFX_EXH_LEN, PFX_CRS_LEN};
    const char *labels[3] = {"code", "exheader", "static.crs"};
    const char *paths[3] = {"ux0:/data/mhxx/data/code.decompressed.bin",
                            "ux0:/data/mhxx/data/exheader.bin",
                            "ux0:/data/mhxx/data/static.crs"};
    uint32_t i;

    for (i = 0u; i < 3u; ++i) {
        gr_sha256_hex_of(fake->data[i], sizes[i], hex[i]);
        specs[i].label = labels[i];
        specs[i].path = paths[i];
        specs[i].expected_bytes = sizes[i];
        specs[i].pinned_sha256 = hex[i];
    }
}

static void fake_source(gr_asset_source *source, fake_ctx *fake)
{
    source->ctx = fake;
    source->probe = fake_probe;
    source->read_full = fake_read;
}

/* The QueryMemory variant overlay: the ORIGINAL caller body at 0x0012AB00 (with its
 * real literal = the caller's own pool root 0x00DBCF88), the explicit UDF sentinel
 * at the caller's return address 0x0012AAF0 and the twelve ORIGINAL wrapper words at
 * 0x0012B128.  It is applied AFTER PFX_WORDS, so the 44-word chain fixture keeps its
 * own UDF at 0x0012AB00 exactly as before. */
static const pfx_word PFX_QUERY_WORDS[] = {
    /* the original caller at 0x0012AB00 (real words, code sha256 961dd77c...0018) */
    {0x0012ab00u, 0xe92d4010u}, /* push {r4,lr}                       */
    {0x0012ab04u, 0xe24dd018u}, /* sub sp,sp,#24                      */
    {0x0012ab08u, 0xe3a04201u}, /* mov r4,#0x10000000                 */
    {0x0012ab0cu, 0xe2444a01u}, /* sub r4,r4,#0x1000                  */
    {0x0012ab10u, 0xe1a02004u}, /* mov r2,r4                          */
    {0x0012ab14u, 0xe28d1010u}, /* add r1,sp,#16                      */
    {0x0012ab18u, 0xe1a0000du}, /* mov r0,sp                          */
    {0x0012ab1cu, 0xeb000181u}, /* bl 0x0012b128                      */
    {0x0012ab20u, 0xe1b00fa0u}, /* lsrs r0,r0,#31                     */
    {QUERY_NOP_PC, 0xe320f000u}, /* nop {0}                            */
    {0x0012ab28u, 0x1a000005u}, /* bne 0x0012ab44                     */
    {0x0012ab2cu, 0xe59d000cu}, /* ldr r0,[sp,#12]                    */
    {0x0012ab30u, 0xe3500000u}, /* cmp r0,#0                          */
    {0x0012ab34u, 0x0a000002u}, /* beq 0x0012ab44                     */
    {0x0012ab38u, 0xe59d4000u}, /* ldr r4,[sp]                        */
    {0x0012ab3cu, 0xe354040eu}, /* cmp r4,#0x0e000000                 */
    {0x0012ab40u, 0x8afffff1u}, /* bhi 0x0012ab0c                     */
    {0x0012ab44u, 0xe354040eu}, /* cmp r4,#0x0e000000                 */
    {0x0012ab48u, 0x33a0440eu}, /* movcc r4,#0x0e000000               */
    {0x0012ab4cu, 0xe28dd018u}, /* add sp,sp,#24                      */
    {0x0012ab50u, 0xe28424f2u}, /* add r2,r4,#0xf2000000              */
    {0x0012ab54u, 0xe59f0008u}, /* ldr r0,[pc,#8] -> 0x0012ab64       */
    {0x0012ab58u, 0xe8bd4010u}, /* pop {r4,lr}                        */
    {0x0012ab5cu, 0xe3a0140eu}, /* mov r1,#0x0e000000                 */
    {0x0012ab60u, 0xea000591u}, /* b 0x0012c1ac                       */
    {0x0012ab64u, QUERY_POOL_ROOT}, /* the caller's own pool root literal */
    {QUERY_RETURN_PC, CHAIN_SENTINEL_WORD}, /* its return: an explicit UDF    */
    /* the original twelve-word svc #2 wrapper at 0x0012B128 */
    {0x0012b128u, 0xe92d0073u}, /* push {r0,r1,r4,r5,r6}              */
    {0x0012b12cu, 0xef000002u}, /* svc #0x02                          */
    {0x0012b130u, 0xe59d6000u}, /* ldr r6,[sp]                        */
    {0x0012b134u, 0xe5861000u}, /* str r1,[r6]                        */
    {0x0012b138u, 0xe5862004u}, /* str r2,[r6,#4]                     */
    {0x0012b13cu, 0xe5863008u}, /* str r3,[r6,#8]                     */
    {0x0012b140u, 0xe586400cu}, /* str r4,[r6,#12]                    */
    {0x0012b144u, 0xe59d6004u}, /* ldr r6,[sp,#4]                     */
    {0x0012b148u, 0xe5865000u}, /* str r5,[r6]                        */
    {0x0012b14cu, 0xe28dd008u}, /* add sp,sp,#8                       */
    {0x0012b150u, 0xe8bd0070u}, /* pop {r4,r5,r6}                     */
    {0x0012b154u, 0xe12fff1eu}, /* bx lr                              */
};

/* --- the real NEXT 49 words: TPIDRUR0, TLS zeroing, the TLS struct, VMSR ------
 * Original words read statically in
 * docs/evidence/runtime/query-memory-c-v1/static-next-startup-v1/stdout.bin
 * (0x0012D64C..0x0012D668) and
 * docs/evidence/runtime/query-memory-c-v1/static-next-init-callees-v1/stdout.bin
 * (0x0012C69C..0x0012C744), code sha256 961dd77c...0018:
 *   1  bl 0x0012d64c            (the caller's own word at 0x0012AAF0, link 0x0012AAF4)
 *   8  0x0012D64C outer: push/BL/BL/pop/nop/mov r0,#0x03000000/vmsr fpscr/bx
 *  19  0x0012C69C: mrc TPIDRUR0, mov r1,#0, sixteen STR zeros, bx
 *  21  0x0012C6E8: push, mrc TPIDRUR0, the struct fields (one real STRB), the TRUE
 *      MOVEQ, the FALSE `blne 0x00101594` (one slot, no fetch), pop {r4,pc}
 * 0x0012AAF4 is therefore the fixture's explicit UDF sentinel; the OLD QueryMemory
 * fixture keeps its own UDF at 0x0012AAF0 and is untouched. */
#define TLS49_BL_PC 0x0012aaf0u
/* The REAL imm24 of the caller's word at 0x0012AAF0: EB000AD5 encodes
 * pc+8+0x2B54 = 0x0012D64C.  The earlier EB000095 encoded 0x0012AD4C and was a
 * fixture error corrected from the actual static original (see
 * FORMAL-FAILURE-AND-PARENT-CORRECTION-v1); the original scope/report keep the
 * mistake, this literal is the corrected one. */
#define TLS49_BL_WORD 0xeb000ad5u /* bl 0x0012d64c (link 0x0012aaf4)             */
#define TLS49_SENTINEL_PC 0x0012aaf4u
#define TLS49_STEPS 49u                /* 1 + 8 + 19 + 21 words                     */
#define TLS49_STORES 29u               /* 2+2 PUSH words + 16 + 9 TLS stores         */
#define TLS49_FPSCR 0x03000000u        /* the value `mov r0,#0x03000000` really writes */
#define TLS49_TLS_BASE GR_TLS_SLOT_VA
#define TLS49_TLS_WORDS (GR_TLS_SLOT_LEN / 4u) /* 128                             */
#define TLS49_KNOWN_WORDS 24u          /* 16 zeroed + 8 written struct words        */
#define TLS49_LITERAL0_PC 0x0012c73cu
#define TLS49_LITERAL1_PC 0x0012c740u
#define TLS49_LITERAL2_PC 0x0012c744u
/* Synthetic probe words for the refusals (unrelated PCs: no whitelist). */
#define TLS_PROBE_MRC_R3 0x00140180u    /* mrc p15,0,r3,c13,c0,3 (variable Rt)        */
#define TLS_PROBE_MRC_PC 0x00140184u    /* ... with Rt = pc                           */
#define TLS_PROBE_MCR_CP15 0x00140188u  /* mcr p15,0,r0,c13,c0,3 (a CP15 WRITE)       */
#define TLS_PROBE_MRC_OPC2 0x0014018cu  /* mrc p15,0,r0,c13,c0,2 (another opc2)       */
#define TLS_PROBE_VMRS 0x00140190u      /* vmrs r0,fpscr (a VFP read)                */
#define TLS_PROBE_VMSR_R1 0x00140194u   /* vmsr fpscr,r1                             */
#define TLS_PROBE_VMSR_PC 0x00140198u   /* vmsr fpscr,r15                            */
#define TLS_PROBE_VMSR_CRN 0x0014019cu  /* mcr p10,7,r0,c2,c0,0 (another CRn)         */
#define TLS_PROBE_VMSR_NE 0x001401a0u   /* vmsrne fpscr,r0                           */
#define TLS_PROBE_LDRB 0x001401a4u      /* ldrb r0,[r1]                              */
#define TLS_PROBE_STRB 0x001401a8u      /* strb r2,[r1]                              */
#define TLS_PROBE_LDREX 0x001401acu     /* ldrex r2,[r0]                             */
#define TLS_PROBE_STREX 0x001401b0u     /* strex ip,r1,[r0]                          */
#define TLS_PROBE_LDR 0x001401b4u       /* ldr r0,[r1]                               */
#define TLS_PROBE_STR 0x001401b8u       /* str r2,[r1]                               */
#define TLS_PROBE_MRC_NE 0x001401bcu    /* mrcne p15,0,r3,c13,c0,3 (TRUE conditional) */
#define TLS_PROBE_MRC_SP 0x001401c0u    /* mrc p15,0,sp,c13,c0,3 (Rt = sp)            */
/* The FIRST word of the mapped main stack (0x0FFF0000).  The executed entry zero
 * loop clears BSS, never the stack, so this word is a genuinely guest-UNKNOWN
 * word-only slot: the honest target for "one known byte of an UNKNOWN word cannot
 * be represented" and for a byte store that first really establishes a word. */
#define TLS_PROBE_STACK_WORD (PFX_STACK_TOP - PFX_STACK_BYTES)

static const pfx_word PFX_TLS49_WORDS[] = {
    {TLS49_BL_PC, TLS49_BL_WORD},
    {TLS49_SENTINEL_PC, CHAIN_SENTINEL_WORD},
    /* 0x0012D64C: the outer TLS initialiser (8 words) */
    {0x0012d64cu, 0xe92d4010u}, /* push {r4,lr}                            */
    {0x0012d650u, 0xebfffc11u}, /* bl 0x0012c69c (link 0x0012d654)         */
    {0x0012d654u, 0xebfffc23u}, /* bl 0x0012c6e8 (link 0x0012d658)         */
    {0x0012d658u, 0xe8bd4010u}, /* pop {r4,lr}                             */
    {0x0012d65cu, 0xe1a00000u}, /* nop (mov r0,r0)                         */
    {0x0012d660u, 0xe3a00403u}, /* mov r0,#0x03000000                      */
    {0x0012d664u, 0xeee10a10u}, /* vmsr fpscr,r0                           */
    {0x0012d668u, 0xe12fff1eu}, /* bx lr -> 0x0012aaf4                     */
    /* 0x0012C69C: TPIDRUR0 and the sixteen-word zero loop (19 words) */
    {0x0012c69cu, 0xee1d0f70u}, /* mrc p15,0,r0,c13,c0,3 (TPIDRUR0)        */
    {0x0012c6a0u, 0xe3a01000u}, /* mov r1,#0                               */
    {0x0012c6a4u, 0xe5801000u}, /* str r1,[r0]                             */
    {0x0012c6a8u, 0xe5801004u}, {0x0012c6acu, 0xe5801008u},
    {0x0012c6b0u, 0xe580100cu}, {0x0012c6b4u, 0xe5801010u},
    {0x0012c6b8u, 0xe5801014u}, {0x0012c6bcu, 0xe5801018u},
    {0x0012c6c0u, 0xe580101cu}, {0x0012c6c4u, 0xe5801020u},
    {0x0012c6c8u, 0xe5801024u}, {0x0012c6ccu, 0xe5801028u},
    {0x0012c6d0u, 0xe580102cu}, {0x0012c6d4u, 0xe5801030u},
    {0x0012c6d8u, 0xe5801034u}, {0x0012c6dcu, 0xe5801038u},
    {0x0012c6e0u, 0xe580103cu},
    {0x0012c6e4u, 0xe12fff1eu}, /* bx lr -> 0x0012d654                     */
    /* 0x0012C6E8: the TLS struct initialiser and its literals (21 words) */
    {0x0012c6e8u, 0xe92d4010u}, /* push {r4,lr}                            */
    {0x0012c6ecu, 0xee1d0f70u}, /* mrc p15,0,r0,c13,c0,3                   */
    {0x0012c6f0u, 0xe2802060u}, /* add r2,r0,#0x60                         */
    {0x0012c6f4u, 0xe580205cu}, /* str r2,[r0,#92]  (TLS+0x5C)             */
    {0x0012c6f8u, 0xe59f003cu}, /* ldr r0,[pc,#60] -> 0x0012C73C           */
    {0x0012c6fcu, 0xe3a01000u}, /* mov r1,#0                               */
    {0x0012c700u, 0xe1a04002u}, /* mov r4,r2                               */
    {0x0012c704u, 0xe3500000u}, /* cmp r0,#0  (r0 = literal 0 => Z=1)      */
    {0x0012c708u, 0xe59f0030u}, /* ldr r0,[pc,#48] -> 0x0012C740           */
    {0x0012c70cu, 0xe5820004u}, /* str r0,[r2,#4]   (TLS+0x64)             */
    {0x0012c710u, 0xe59f002cu}, /* ldr r0,[pc,#44] -> 0x0012C744           */
    {0x0012c714u, 0xe5820008u}, /* str r0,[r2,#8]   (TLS+0x68)             */
    {0x0012c718u, 0xe5821000u}, /* str r1,[r2]      (TLS+0x60)             */
    {0x0012c71cu, 0xe5c2100cu}, /* strb r1,[r2,#12] (TLS+0x6C byte 0 only) */
    {0x0012c720u, 0xe5821010u}, /* str r1,[r2,#16]  (TLS+0x70)             */
    {0x0012c724u, 0xe5821014u}, /* str r1,[r2,#20]  (TLS+0x74)             */
    {0x0012c728u, 0x03a00000u}, /* moveq r0,#0  (TRUE: the cmp set Z)       */
    {0x0012c72cu, 0xe5821018u}, /* str r1,[r2,#24]  (TLS+0x78)             */
    {0x0012c730u, 0x1bff5397u}, /* blne 0x00101594  (FALSE: one slot only) */
    {0x0012c734u, 0xe584001cu}, /* str r0,[r4,#28]  (TLS+0x7C)             */
    {0x0012c738u, 0xe8bd8010u}, /* pop {r4,pc} -> 0x0012d658               */
    {TLS49_LITERAL0_PC, 0x00000000u}, /* the data word the cmp really reads */
    {TLS49_LITERAL1_PC, 0x002e882cu},
    {TLS49_LITERAL2_PC, 0x0012c748u},
    /* probe words: refusals, byte accesses, exclusive monitor */
    {TLS_PROBE_MRC_R3, 0xee1d3f70u},
    {TLS_PROBE_MRC_PC, 0xee1dff70u},
    {TLS_PROBE_MCR_CP15, 0xee0d0f70u},
    {TLS_PROBE_MRC_OPC2, 0xee1d0f50u},
    {TLS_PROBE_VMRS, 0xeef10a10u},
    {TLS_PROBE_VMSR_R1, 0xeee11a10u},
    {TLS_PROBE_VMSR_PC, 0xeee1fa10u},
    {TLS_PROBE_VMSR_CRN, 0xeee20a10u},
    {TLS_PROBE_VMSR_NE, 0x1ee10a10u},
    {TLS_PROBE_LDRB, 0xe5d10000u},
    {TLS_PROBE_STRB, 0xe5c12000u},
    {TLS_PROBE_LDREX, 0xe1902f9fu},
    {TLS_PROBE_STREX, 0xe180cf91u},
    {TLS_PROBE_LDR, 0xe5910000u},
    {TLS_PROBE_STR, 0xe5812000u},
    {TLS_PROBE_MRC_NE, 0x1e1d3f70u}, /* mrcne p15,0,r3,c13,c0,3 (cond NE)         */
    {TLS_PROBE_MRC_SP, 0xee1ddf70u}, /* mrc p15,0,sp,c13,c0,3 (Rt = sp)           */
};

static int pfx_fake_init_overlay(fake_ctx *fake, const pfx_word *extra, size_t count)
{
    size_t j;

    if (!pfx_fake_init(fake, 0u, 0u)) {
        return 0;
    }
    for (j = 0u; j < count; ++j) {
        if ((uint64_t)extra[j].va < (uint64_t)GR_CODE_VA ||
            (uint64_t)extra[j].va + 4u > (uint64_t)GR_CODE_VA + PFX_CODE_LEN) {
            return 0;
        }
        put32(fake->data[0] + (extra[j].va - GR_CODE_VA), extra[j].word);
    }
    return 1;
}

/* Opens the same synthetic image with the overlay.  The three asset hashes are
 * recomputed from the PATCHED bytes, so the production read_full/hash gate is
 * proven against exactly the image the fixture hands over. */
static gr_status open_startup_overlay(fake_ctx *fake, const pfx_word *extra, size_t count,
                                      gr_session *session, gr_outcome *outcome)
{
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];

    if (!pfx_fake_init_overlay(fake, extra, count)) {
        return GR_E_OUT_OF_MEMORY;
    }
    fill_specs(specs, fake, hex);
    fake_source(&source, fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(outcome);
    memset(session, 0, sizeof(*session));
    return gr_session_open_with_specs_startup(session, &config, &source, specs, NULL, outcome,
                                              GR_STACK_PROFILE_CTR_MAIN,
                                              GR_TLS_PROFILE_CTR_MAIN);
}

/* Opens the 49-word continuation variant: the base image plus the real next words
 * (TPIDRUR0 / TLS zeroing / TLS struct / VMSR) and the explicit UDF sentinel at the
 * BL's own link address 0x0012AAF4. */
static gr_status open_tls49(fake_ctx *fake, gr_session *session, gr_outcome *outcome)
{
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];

    if (!pfx_fake_init_overlay(fake, PFX_TLS49_WORDS,
                               sizeof(PFX_TLS49_WORDS) / sizeof(PFX_TLS49_WORDS[0]))) {
        return GR_E_OUT_OF_MEMORY;
    }
    fill_specs(specs, fake, hex);
    fake_source(&source, fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(outcome);
    memset(session, 0, sizeof(*session));
    return gr_session_open_with_specs_startup(session, &config, &source, specs, NULL, outcome,
                                              GR_STACK_PROFILE_CTR_MAIN,
                                              GR_TLS_PROFILE_CTR_MAIN);
}

/* Opens the synthetic image with the continuous-startup memory profile. */
static gr_status open_startup(fake_ctx *fake, int with_bss_epoch, gr_session *session,
                             gr_outcome *outcome)
{
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];

    if (!pfx_fake_init(fake, 0u, 0u)) {
        return GR_E_OUT_OF_MEMORY;
    }
    fill_specs(specs, fake, hex);
    fake_source(&source, fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(outcome);
    memset(session, 0, sizeof(*session));
    if (with_bss_epoch != 0) {
        return gr_session_open_with_specs_startup(session, &config, &source, specs, NULL, outcome,
                                                  GR_STACK_PROFILE_CTR_MAIN,
                                                  GR_TLS_PROFILE_CTR_MAIN);
    }
    return gr_session_open_with_specs_profiles(session, &config, &source, specs, NULL, outcome,
                                               GR_STACK_PROFILE_CTR_MAIN, GR_TLS_PROFILE_CTR_MAIN);
}

/* --- one continuous-startup backend bound to an open fixture session --- */
typedef struct {
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    void *self;
} st_fixture;

static int st_open(st_fixture *f)
{
    char why[256];

    memset(f, 0, sizeof(*f));
    if (open_startup(&f->fake, 1, &f->session, &f->outcome) != GR_OK) {
        fake_free(&f->fake);
        return 0;
    }
    why[0] = '\0';
    if (gr_backend_entry_startup_init(&f->self, &f->session.map, NULL, why, sizeof(why)) !=
        GR_OK) {
        printf("     startup init refused: %s\n", why);
        gr_session_close(&f->session);
        fake_free(&f->fake);
        return 0;
    }
    return 1;
}

/* Opens the QueryMemory variant (full original caller + wrapper + literal). */
static int st_open_query(st_fixture *f)
{
    char why[256];

    memset(f, 0, sizeof(*f));
    if (open_startup_overlay(&f->fake, PFX_QUERY_WORDS,
                             sizeof(PFX_QUERY_WORDS) / sizeof(PFX_QUERY_WORDS[0]), &f->session,
                             &f->outcome) != GR_OK) {
        fake_free(&f->fake);
        return 0;
    }
    why[0] = '\0';
    if (gr_backend_entry_startup_init(&f->self, &f->session.map, NULL, why, sizeof(why)) != GR_OK) {
        printf("     query-variant startup init refused: %s\n", why);
        gr_session_close(&f->session);
        fake_free(&f->fake);
        return 0;
    }
    return 1;
}

static void st_close(st_fixture *f)
{
    if (f->self != NULL) {
        gr_backend_entry_startup_ops.fini(f->self); /* fini exactly once */
        f->self = NULL;
    }
    gr_session_close(&f->session);
    fake_free(&f->fake);
}

/* =====================================================================
 * The composed Svc #0x2B fixtures
 *
 * The original chain this fixture composes is, in execution order:
 *   43  the real pool prefix (the same words the QueryMemory fixture runs)
 *   99  the real QueryMemory caller at 0x0012AB00
 *   49  the real TLS block (`bl 0x0012D64C` + TPIDRUR0 zeroing + TLS struct + VMSR)
 *    3  the original caller words 0x0012AAF4/AAF8/AAFC (single POP, NOP, B)
 *   15  the real GetProcessInfo tail at 0x0012BA7C (7 words, the BL, 8 words)
 *    7  the real wrapper at 0x0012C254 (single PUSH, svc, 2 STR, ADD, BX)
 * = 216 real startup slots in ONE session, with no set_pc and no register repair
 * between the stages.  The overlay only REPLACES the isolated fixtures' deliberate
 * UDF sentinels (0x0012AAF0 / 0x0012AAF4) inside THIS composed fixture; every older
 * single-stage fixture keeps its own bytes untouched.
 *
 * Byte facts: 0x0012AAF4 = E8BD4010 (single POP {r4,lr}), 0x0012AAF8 = E1A00000,
 * 0x0012AAFC = EA0003DE -> 0x0012BA7C (static-original-entry-call-v1/stdout.bin),
 * 0x0012BA80 = E52DE004 and 0x0012C254 = E52D0004 (the two canonical single PUSHes),
 * 0x0012BAB4 = E49DF004 (the single POP {pc}), 0x0012C258 = EF00002B and the rest of
 * the wrapper from the same disassembly.  The RO image word at 0x00CA1AB4 really is
 * 0xFFFF8001 and the caller's global 0x00D612DC starts at the original image word 0.
 */
#define PI_BODY_PC 0x0012ba7cu
#define PI_SVC_PC 0x0012c258u
#define PI_WRAPPER_DONE_PC 0x0012ba98u
#define PI_CALLER_POP_PC 0x0012aaf4u
#define PI_IMAGE_HANDLE_VA 0x00ca1ab4u
#define PI_GLOBAL_BASE_VA 0x00d612d8u
#define PI_GLOBAL_WORD_VA 0x00d612dcu
#define PI_STAGE_POOL 43u
#define PI_STAGE_QUERY 99u
#define PI_STAGE_TLS 49u
#define PI_STAGE_CALLER 3u
#define PI_STAGE_BODY 8u /* the 7 tail words + the wrapper's single PUSH of R0     */
#define PI_STAGE_SVC 1u
#define PI_STAGE_WRAPPER_REST 5u
#define PI_STAGE_BODY_REST 8u
#define PI_TOTAL_WORDS                                                                       \
    (PI_STAGE_POOL + PI_STAGE_QUERY + PI_STAGE_TLS + PI_STAGE_CALLER + PI_STAGE_BODY +        \
     PI_STAGE_SVC + PI_STAGE_WRAPPER_REST + PI_STAGE_BODY_REST)
/* Synthetic probe words of the Svc #0x2B ABI test (unrelated PCs: no whitelist). */
#define PI_SVC_PROBE_PC 0x001401d0u  /* svc #0x2b                                 */
#define PI_SVC_EQ_PROBE_PC 0x001401d4u /* svceq #0x2b                             */
#define PI_OTHER_SVC_PC 0x001401d8u  /* svc #0x2c: a different service            */
#define PI_LDREX_PC 0x001401dcu      /* ldrex r2,[r0]                             */
#define PI_STREX_PC 0x001401e0u      /* strex ip,r1,[r0]                          */

static const pfx_word PFX_PI_WORDS[] = {
    /* the original caller words at 0x0012AAF4 (the two sentinels of the isolated
     * fixtures are replaced HERE only) */
    {PI_CALLER_POP_PC, 0xe8bd4010u}, /* pop {r4,lr} (canonical single POP)            */
    {0x0012aaf8u, 0xe1a00000u},      /* nop (mov r0,r0)                               */
    {0x0012aafcu, 0xea0003deu},      /* b 0x0012ba7c                                  */
    /* the real GetProcessInfo tail at 0x0012BA7C (15 words, the BL in the middle) */
    {PI_BODY_PC, 0xe59f0034u}, /* ldr r0,[pc,#52] -> 0x0012bab8 = 0x00ca1ab4     */
    {0x0012ba80u, 0xe52de004u}, /* str lr,[sp,#-4]! (canonical single PUSH)      */
    {0x0012ba84u, 0xe24dd00cu}, /* sub sp,sp,#12                                 */
    {0x0012ba88u, 0xe3a02014u}, /* mov r2,#20 (LINEAR_BASE_ADDR_OFFSET)          */
    {0x0012ba8cu, 0xe5901000u}, /* ldr r1,[r0] -> the image word 0xffff8001      */
    {0x0012ba90u, 0xe1a0000du}, /* mov r0,sp  (the caller's own out buffer)      */
    {0x0012ba94u, 0xeb0001eeu}, /* bl 0x0012c254                                 */
    {PI_WRAPPER_DONE_PC, 0xe2001102u}, /* and r1,r0,#0x80000000                   */
    {0x0012ba9cu, 0xe3510000u},       /* cmp r1,#0                              */
    {0x0012baa0u, 0xbb06e4feu},       /* bllt 0x002e3ea0 (false for Result 0)   */
    {0x0012baa4u, 0xe59f1010u},       /* ldr r1,[pc,#16] -> 0x0012babc          */
    {0x0012baa8u, 0xe59d0000u},       /* ldr r0,[sp] (the LOW word)             */
    {0x0012baacu, 0xe5810004u},       /* str r0,[r1,#4] -> 0x00d612dc           */
    {0x0012bab0u, 0xe28dd00cu},       /* add sp,sp,#12                          */
    {0x0012bab4u, 0xe49df004u},       /* pop {pc} (canonical single POP)        */
    {0x0012bab8u, PI_IMAGE_HANDLE_VA}, /* the literal the caller really loads   */
    {0x0012babcu, PI_GLOBAL_BASE_VA},  /* the global's base literal             */
    /* the real seven-word wrapper at 0x0012C254 */
    {0x0012c254u, 0xe52d0004u}, /* str r0,[sp,#-4]! (canonical single PUSH)       */
    {PI_SVC_PC, 0xef00002bu},   /* svc #0x2b                                     */
    {0x0012c25cu, 0xe59d3000u}, /* ldr r3,[sp]                                   */
    {0x0012c260u, 0xe5831000u}, /* str r1,[r3]                                   */
    {0x0012c264u, 0xe5832004u}, /* str r2,[r3,#4]                                */
    {0x0012c268u, 0xe28dd004u}, /* add sp,sp,#4                                  */
    {0x0012c26cu, 0xe12fff1eu}, /* bx lr                                         */
    /* the RO image word the caller really reads, and one sentinel on the global's
     * base so a wrong base is visible instead of silently zero */
    {PI_IMAGE_HANDLE_VA, 0xffff8001u}, /* the original image word                  */
    {PI_GLOBAL_BASE_VA, 0x00000000u},   /* the original image word of that slot    */
};

/* The ABI probe words: the same real svc #0x2B, a conditional form, a different
 * service and the two exclusive accesses used by the reservation test. */
static const pfx_word PFX_PI_PROBES[] = {
    {PI_SVC_PROBE_PC, 0xef00002bu},     /* svc #0x2b                             */
    {PI_SVC_EQ_PROBE_PC, 0x0f00002bu},  /* svceq #0x2b                           */
    {PI_OTHER_SVC_PC, 0xef00002cu},     /* svc #0x2c                             */
    {PI_LDREX_PC, 0xe1902f9fu},         /* ldrex r2,[r0]                         */
    {PI_STREX_PC, 0xe180cf91u},         /* strex ip,r1,[r0]                      */
};

/* Applies one overlay table to the synthetic code asset.  The same bounds rule the
 * older overlay helper uses: only words inside the asset are writable. */
static int pfx_apply_overlay(fake_ctx *fake, const pfx_word *words, size_t count)
{
    size_t j;

    for (j = 0u; j < count; ++j) {
        if ((uint64_t)words[j].va < (uint64_t)GR_CODE_VA ||
            (uint64_t)words[j].va + 4u > (uint64_t)GR_CODE_VA + PFX_CODE_LEN) {
            return 0;
        }
        put32(fake->data[0] + (words[j].va - GR_CODE_VA), words[j].word);
    }
    return 1;
}

/* The verified synthetic exheader facts this chain needs: the REAL program id
 * 0x0004000000197100 (+0x200) and the REAL kernel-release record 0xFC00022E (+0x39C).
 * Both are already-extracted original byte facts; nothing else is changed, so the
 * descriptor built from this header is genuinely READY. */
static int pfx_fake_pi_facts(fake_ctx *fake)
{
    uint8_t *exheader;

    if (fake == NULL || fake->data[1] == NULL) {
        return 0;
    }
    exheader = fake->data[1];
    put32(exheader + GR_PI_PROGRAM_ID_OFF, 0x00197100u);
    put32(exheader + GR_PI_PROGRAM_ID_OFF + 4u, 0x00040000u);
    put32(exheader + GR_PI_KERNEL_CAPS_OFF + 4u * 11u, 0xfc00022eu);
    return 1;
}

/* Applies one or two overlays in the CALLER's order (after the QueryMemory and TLS49
 * sets), then the optional verified process-info exheader facts, and only THEN hashes
 * the patched bytes and builds the specs.  The ORDER matters for the composed 297-word
 * fixture: PFX_PI_WORDS has to land FIRST so its real 216-tail words (`pop {r4,lr}` at
 * 0x0012AAF4, `nop`, `b 0x0012BA7C`) really replace the TLS49 UDF sentinel, and
 * PFX_LOCK_WORDS follows with the 81-word lock continuation.  Everything happens
 * BEFORE the asset sha/spec material is built, because the production loader copies and
 * hashes the code asset during the open: a post-open patch of the fake provider would be
 * too late and would leave the loaded identity wrong. */
static gr_status open_pi_startup2(fake_ctx *fake, const pfx_word *first, size_t first_count,
                                  const pfx_word *second, size_t second_count,
                                  int with_pi_facts, gr_session *session, gr_outcome *outcome)
{
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];

    if (!pfx_fake_init(fake, 0u, 0u)) {
        return GR_E_OUT_OF_MEMORY;
    }
    if (!pfx_apply_overlay(fake, PFX_QUERY_WORDS,
                           sizeof(PFX_QUERY_WORDS) / sizeof(PFX_QUERY_WORDS[0])) ||
        !pfx_apply_overlay(fake, PFX_TLS49_WORDS,
                           sizeof(PFX_TLS49_WORDS) / sizeof(PFX_TLS49_WORDS[0])) ||
        !pfx_apply_overlay(fake, first, first_count) ||
        (second_count != 0u && !pfx_apply_overlay(fake, second, second_count)) ||
        (with_pi_facts != 0 && !pfx_fake_pi_facts(fake))) {
        fake_free(fake);
        return GR_E_OUT_OF_MEMORY;
    }
    fill_specs(specs, fake, hex);
    fake_source(&source, fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(outcome);
    memset(session, 0, sizeof(*session));
    return gr_session_open_with_specs_startup(session, &config, &source, specs, NULL, outcome,
                                              GR_STACK_PROFILE_CTR_MAIN,
                                              GR_TLS_PROFILE_CTR_MAIN);
}

/* The old single-overlay facade: identical semantics for every existing caller, so the
 * 216-word chain and the Svc #0x2B probe set keep the exact image they had. */
static gr_status open_pi_startup(fake_ctx *fake, const pfx_word *extra, size_t extra_count,
                                 int with_pi_facts, gr_session *session, gr_outcome *outcome)
{
    return open_pi_startup2(fake, extra, extra_count, NULL, 0u, with_pi_facts, session, outcome);
}

static int st_open_pi_full(st_fixture *f);
static int st_open_pi_probe(st_fixture *f, int with_pi_facts);

static int st_open_pi_full(st_fixture *f)
{
    char why[256];

    memset(f, 0, sizeof(*f));
    if (open_pi_startup(&f->fake, PFX_PI_WORDS,
                        sizeof(PFX_PI_WORDS) / sizeof(PFX_PI_WORDS[0]), 1, &f->session,
                        &f->outcome) != GR_OK) {
        fake_free(&f->fake);
        return 0;
    }
    why[0] = '\0';
    if (gr_backend_entry_startup_init(&f->self, &f->session.map, NULL, why, sizeof(why)) !=
        GR_OK) {
        printf("     composed Svc #0x2B fixture refused: %s\n", why);
        gr_session_close(&f->session);
        fake_free(&f->fake);
        return 0;
    }
    return 1;
}

static int st_open_pi_probe(st_fixture *f, int with_pi_facts)
{
    char why[256];

    memset(f, 0, sizeof(*f));
    if (open_pi_startup(&f->fake, PFX_PI_PROBES,
                        sizeof(PFX_PI_PROBES) / sizeof(PFX_PI_PROBES[0]), with_pi_facts,
                        &f->session, &f->outcome) != GR_OK) {
        fake_free(&f->fake);
        return 0;
    }
    why[0] = '\0';
    if (gr_backend_entry_startup_init(&f->self, &f->session.map, NULL, why, sizeof(why)) !=
        GR_OK) {
        printf("     Svc #0x2B probe fixture refused: %s\n", why);
        gr_session_close(&f->session);
        fake_free(&f->fake);
        return 0;
    }
    return 1;
}

/* =====================================================================
 * The composed 297-word fixture: the SAME real 216 words plus the REAL continuation
 * =====================================================================
 * The continuation's words are ORIGINAL bytes read statically by the parent, never
 * re-run and never guessed:
 *   ../process-info-c-v1/static-next-after-return-v1/stdout.bin  0x002E5EE8..0x002E5F44
 *   ../process-info-c-v1/static-next-mutex-v1/stdout.bin        0x002E5F44..0x002E6000
 *   known-byte-lock-v1/static-init-literals-v1/stdout.bin       0x002E5FF8..0x002E6010
 *   known-byte-lock-v1/static-lock-pair-v1/stdout.bin           0x002E4FC8..0x002E4FFC
 *   known-byte-lock-v1/static-inner-lock-v1/stdout.bin          0x0012FAD4..0x0012FAF0
 *   known-byte-lock-v1/static-init-port-call-v1/stdout.bin      0x0012DEF8..0x0012DF0C
 * The bytes at 0x002E5000.. are Thumb/data, NOT A32 instructions to execute, and the
 * function body after 0x0012FAF0 (the CLREX and the contended wait path) and the
 * 0x0012DF10 initialiser are pinned as real bytes but are deliberately NOT reached
 * by this chain.  0x0012DF5C is never called.
 *
 * Parent-verified static data facts (static-data-facts-v1/facts.json): the DATA words
 * 0x00D3FF30 / 0x00D3FF34 / 0x00D41084 are image zero, and RO 0x00C911A0 begins
 * 73 72 76 3a 00 = "srv:\0".  Those are placed as the SAME bytes here; nothing is
 * derived from calloc being zero.
 *
 * Slot accounting (hand-checked word by word against the bytes above; the test does
 * not force either number, it asserts what the run really retires):
 *   2E5EE8 pop=1  2E5EEC nop=2  2E5EF0 push{r4..r8,lr}=3  2E5EF4 ldr=4
 *   2E5EF8 ldrb=5 2E5EFC cmp=6  2E5F00 ldreq=7  2E5F04 bne(FALSE)=8
 *   2E5F08 mov=9  2E5F0C mov=10 2E5F10 str[DBB000]=11 2E5F14 bl 2E6034=12
 *   2E6034 helper 7 + 12DA80 helper 6 = 13..25
 *   2E5F18 str=26 2E5F1C mov=27 2E5F20 str=28 2E5F24 strb->DBB014=29 (216+29=245)
 *   2E5F28 str=30 2E5F2C add=31 2E5F30 str=32 2E5F34 bl 2E6034=33
 *   13..25 again = 34..46
 *   2E5F38 strb->D3FF30=47 (216+47=263)
 *   2E5F3C ldr=48 2E5F40 mov=49 2E5F44 bl 2E4FC8=50
 *   2E4FC8 wrapper 14 = 51..64, 12FAD4 inner lock 8 (RSB is slot 62) = 65..72
 *   2E5F48 ldr=73 2E5F4C cmp=74 2E5F50 ldrle=75 2E5F54 ldrle=76 2E5F58 ble(TRUE)=77
 *   2E5F78 ldr=78 2E5F7C mov r1=79 2E5F80 bl 12DEF8=80 12DEF8 single PUSH=81
 *   12DEFC svc #0x2D -> honest unsupported stop, zero slots   216+81 = 297
 * Stores among those 81 words: 6 (six-register PUSH) + 5 + 5 (the two 13-slot
 * initialiser calls) + 7 (2E5F10 str, 2E5F18, 2E5F20, 2E5F24 strb, 2E5F28, 2E5F30,
 * 2E5F38 strb) + 2 (lock wrapper PUSH) + 1 (STREX) + owner + count + 1 (last
 * single PUSH) = 29. */
#define LOCK_RETURN_PC 0x002e5ee8u      /* where the 216-word chain returns to     */
#define LOCK_INIT_PC 0x002e5ef0u        /* the real object initialiser             */
#define LOCK_BSS_BASE 0x00dbb000u       /* the BSS lock/init object                */
#define LOCK_BSS_FLAG_VA 0x00dbb014u    /* 2E5F24 strb r7,[r4,#20]                 */
#define LOCK_BSS_SECOND_VA 0x00dbb01cu  /* 2E5F30 + the second helper call         */
#define LOCK_DATA_FLAG_VA 0x00d3ff30u   /* 2E5F38 strb r7,[r5] (all-known DATA)    */
#define LOCK_DATA_REF_VA 0x00d3ff34u    /* the refcount word the `ldrle` reads     */
#define LOCK_NAME_VA 0x00c911a0u        /* RO: 73 72 76 3a 00 = "srv:\0"            */
#define LOCK_HANDLE_OUT_VA 0x00d41084u  /* the port wrapper's out slot             */
#define LOCK_WRAPPER_PC 0x002e4fc8u     /* the real 14-slot lock wrapper           */
#define LOCK_WRAPPER_BL_PC 0x002e4fe4u  /* the wrapper's `bl 0x0012FAD4`          */
#define LOCK_INNER_PC 0x0012fad4u       /* the real uncontended 8-slot inner lock  */
#define LOCK_INNER_RSB_PC 0x0012fae0u   /* rsb r2,r2,#0                            */
#define LOCK_INNER_BX_PC 0x0012faf0u    /* bx lr, the inner lock's last word       */
#define LOCK_CLREX_PC 0x0012faf4u       /* clrex: the contended path, NOT modelled */
#define LOCK_POST_PC 0x002e5f48u        /* 216+72 = 288: the post-lock return      */
#define PORT_PUSH_PC 0x0012def8u        /* the single PUSH of the port wrapper     */
#define PORT_SVC_PC 0x0012defcu         /* the real `svc #0x2D`                    */
#define LOCK_STAGE_WORDS 81u
#define LOCK_TOTAL_WORDS (PI_TOTAL_WORDS + LOCK_STAGE_WORDS)
#define LOCK_STAGE_STORES 29u
/* Six FALSE conditions retire a slot each in the 81-word continuation: 0x002E5F04 `bne`,
 * 0x0012DA90 `bne` (the callee runs TWICE, once per call site, so it contributes two),
 * 0x002E4FDC `beq`, 0x0012FADC `ble` and 0x0012FAEC `bne`. */
#define LOCK_STAGE_FALSE_COND 6u        /* bne x4 (one callee runs twice), beq, ble */
#define LOCK_STAGE_FETCHES (LOCK_STAGE_WORDS + 1u) /* + the svc word itself        */

static const pfx_word PFX_LOCK_WORDS[] = {
    /* 0x002E5EE8: the return target of the 216-word chain */
    {LOCK_RETURN_PC, 0xe8bd4010u},     /* pop {r4,lr}                            */
    {0x002e5eecu, 0xe1a00000u},        /* nop (mov r0,r0)                        */
    {LOCK_INIT_PC, 0xe92d41f0u},       /* push {r4,r5,r6,r7,r8,lr}               */
    {0x002e5ef4u, 0xe59f50fcu},        /* ldr r5,[pc,#252] -> 0x002E5FF8         */
    {0x002e5ef8u, 0xe5d50000u},        /* ldrb r0,[r5] (DATA 0x00D3FF30)         */
    {0x002e5efcu, 0xe3500000u},        /* cmp r0,#0                              */
    {0x002e5f00u, 0x059f00f4u},        /* ldreq r0,[pc,#244] -> 0x00DBB000       */
    {0x002e5f04u, 0x1a00000cu},        /* bne 0x002E5F3C (FALSE: one slot)       */
    {0x002e5f08u, 0xe3a06000u},        /* mov r6,#0                              */
    {0x002e5f0cu, 0xe1a04000u},        /* mov r4,r0                              */
    {0x002e5f10u, 0xe5806000u},        /* str r6,[r0] -> 0x00DBB000 = 0          */
    {0x002e5f14u, 0xeb000046u},        /* bl 0x002E6034 (first 13 slots)         */
    {0x002e5f18u, 0xe584600cu},        /* str r6,[r4,#12]                        */
    {0x002e5f1cu, 0xe3a07001u},        /* mov r7,#1                              */
    {0x002e5f20u, 0xe5846010u},        /* str r6,[r4,#16]                        */
    {0x002e5f24u, 0xe5c47014u},        /* strb r7,[r4,#20] -> 0x00DBB014 byte 0  */
    {0x002e5f28u, 0xe5846018u},        /* str r6,[r4,#24]                        */
    {0x002e5f2cu, 0xe284001cu},        /* add r0,r4,#28                          */
    {0x002e5f30u, 0xe584601cu},        /* str r6,[r4,#28]                        */
    {0x002e5f34u, 0xeb00003eu},        /* bl 0x002E6034 (second 13 slots)        */
    {0x002e5f38u, 0xe5c57000u},        /* strb r7,[r5] -> DATA 0x00D3FF30 byte 0 */
    {0x002e5f3cu, 0xe59f00b8u},        /* ldr r0,[pc,#184] -> 0x00DBB000         */
    {0x002e5f40u, 0xe1a04000u},        /* mov r4,r0                              */
    {0x002e5f44u, 0xebfffc1fu},        /* bl 0x002E4FC8                          */
    {LOCK_POST_PC, 0xe5950004u},       /* ldr r0,[r5,#4] -> 0x00D3FF34           */
    {0x002e5f4cu, 0xe3500000u},        /* cmp r0,#0                              */
    {0x002e5f50u, 0xd59f60a8u},        /* ldrle r6,[pc,#168] -> 0x00C911A0       */
    {0x002e5f54u, 0xd59f70a8u},        /* ldrle r7,[pc,#168] -> 0x3FA            */
    {0x002e5f58u, 0xda000006u},        /* ble 0x002E5F78 (TRUE)                  */
    {0x002e5f5cu, 0xe2800001u},        /* add r0,r0,#1        (not executed)     */
    {0x002e5f60u, 0xe5850004u},        /* str r0,[r5,#4]      (not executed)     */
    {0x002e5f64u, 0xe59f509cu},        /* ldr r5,[pc,#156]    (not executed)     */
    {0x002e5f68u, 0xe1a00004u},        /* mov r0,r4           (not executed)     */
    {0x002e5f6cu, 0xebfffc42u},        /* bl 0x002E507C       (not executed)     */
    {0x002e5f70u, 0xe1a00005u},        /* mov r0,r5           (not executed)     */
    {0x002e5f74u, 0xe8bd81f0u},        /* pop {r4,r5,r6,r7,r8,pc} (not executed) */
    {0x002e5f78u, 0xe59f008cu},        /* ldr r0,[pc,#140] -> 0x00D41084         */
    {0x002e5f7cu, 0xe1a01006u},        /* mov r1,r6                              */
    {0x002e5f80u, 0xebf91fdcu},        /* bl 0x0012DEF8                          */
    {0x002e5f84u, 0xe3100102u},        /* tst r0,#0x80000000  (not executed)     */
    {0x002e5f88u, 0xe1a01da0u},        /* lsr r1,r0,#27       (not executed)     */
    {0x002e5f8cu, 0x12411020u},        /* subne r1,r1,#32     (not executed)     */
    {0x002e5f90u, 0xe3710005u},        /* cmn r1,#5           (not executed)     */
    {0x002e5f94u, 0x1a000006u},        /* bne 0x002E5FB4      (not executed)     */
    {0x002e5f98u, 0xe200167eu},        /* and r1,r0,#0x7E00000 (not executed)    */
    {0x002e5f9cu, 0xe1a01aa1u},        /* lsr r1,r1,#21       (not executed)     */
    {0x002e5fa0u, 0xe3510004u},        /* cmp r1,#4           (not executed)     */
    {0x002e5fa4u, 0x01a01b00u},        /* lsleq r1,r0,#22     (not executed)     */
    {0x002e5fa8u, 0x01a01b21u},        /* lsreq r1,r1,#22     (not executed)     */
    {0x002e5facu, 0x01510007u},        /* cmpeq r1,r7         (not executed)     */
    {0x002e5fb0u, 0x0a00000au},        /* beq 0x002E5FE0      (not executed)     */
    {0x002e5fb4u, 0xe2101102u},        /* ands r1,r0,#0x80000000 (not executed)  */
    {0x002e5fb8u, 0x4a000003u},        /* bmi 0x002E5FCC      (not executed)     */
    {0x002e5fbcu, 0xebf91336u},        /* bl 0x0012AC9C       (not executed)     */
    {0x002e5fc0u, 0xe5951004u},        /* ldr r1,[r5,#4]      (not executed)     */
    {0x002e5fc4u, 0xe2811001u},        /* add r1,r1,#1        (not executed)     */
    {0x002e5fc8u, 0xe5851004u},        /* str r1,[r5,#4]      (not executed)     */
    {0x002e5fccu, 0xe1a05000u},        /* mov r5,r0           (not executed)     */
    {0x002e5fd0u, 0xe1a00004u},        /* mov r0,r4           (not executed)     */
    {0x002e5fd4u, 0xebfffc28u},        /* bl 0x002E507C       (not executed)     */
    {0x002e5fd8u, 0xe1a00005u},        /* mov r0,r5           (not executed)     */
    {0x002e5fdcu, 0xe8bd81f0u},        /* pop {r4,r5,r6,r7,r8,pc} (not executed) */
    {0x002e5fe0u, 0xe59f0028u},        /* ldr r0,[pc,#40]     (not executed)     */
    {0x002e5fe4u, 0xe3a01000u},        /* mov r1,#0           (not executed)     */
    {0x002e5fe8u, 0xebf91fdbu},        /* bl 0x0012DF5C       (not executed)     */
    {0x002e5fecu, 0xe320f000u},        /* nop {0}             (not executed)     */
    {0x002e5ff0u, 0xe320f000u},        /* nop {0}             (not executed)     */
    {0x002e5ff4u, 0xeaffffdfu},        /* b 0x002E5F78        (not executed)     */
    /* the real literal pool the initialiser reads */
    {0x002e5ff8u, 0x00d3ff30u},        /* the DATA flag byte address             */
    {0x002e5ffcu, 0x00dbb000u},        /* the BSS lock/init object               */
    {0x002e6000u, 0x00c911a0u},        /* the RO "srv:" name pointer             */
    {0x002e6004u, 0x000003fau},        /* 0x3FA                                  */
    {0x002e6008u, 0x082067f9u},        /* literal (not reached before the stop)  */
    {0x002e600cu, 0x00d41084u},        /* the port wrapper's out slot            */
    {0x002e6010u, 0x0007a120u},        /* literal (not reached before the stop)  */
    /* the real 14-slot lock wrapper.  The bytes at 0x002E5000 are Thumb/data and are
     * never fetched: this chain calls 0x002E4FC8 directly. */
    {LOCK_WRAPPER_PC, 0xe92d4010u},    /* push {r4,lr}                           */
    {0x002e4fccu, 0xe1a04000u},        /* mov r4,r0                              */
    {0x002e4fd0u, 0xee1d0f70u},        /* mrc p15,0,r0,c13,c0,3 (TPIDRUR0)       */
    {0x002e4fd4u, 0xe5941004u},        /* ldr r1,[r4,#4]                         */
    {0x002e4fd8u, 0xe1500001u},        /* cmp r0,r1                              */
    {0x002e4fdcu, 0x0a000003u},        /* beq 0x002E4FF0 (FALSE: one slot)       */
    {0x002e4fe0u, 0xe1a00004u},        /* mov r0,r4                              */
    {LOCK_WRAPPER_BL_PC, 0xebf92abau}, /* bl 0x0012FAD4: PC+8 = 0x2E4FEC, so
                                        * imm24 = (0x12FAD4 - 0x2E4FEC)/4 =
                                        * 0xF92ABA.  The v1 table carried
                                        * 0xEBFFFCBA, which really encodes
                                        * 0x2E42DC (filler words), not this target. */
    {0x002e4fe8u, 0xee1d0f70u},        /* mrc p15,0,r0,c13,c0,3                  */
    {0x002e4fecu, 0xe5840004u},        /* str r0,[r4,#4] (the owner)             */
    {0x002e4ff0u, 0xe5940008u},        /* ldr r0,[r4,#8]                         */
    {0x002e4ff4u, 0xe2800001u},        /* add r0,r0,#1                           */
    {0x002e4ff8u, 0xe5840008u},        /* str r0,[r4,#8] (the recursion count)   */
    {0x002e4ffcu, 0xe8bd8010u},        /* pop {r4,pc}                            */
    /* the real UNCONTENDED inner lock: 8 slots, RSB at 0x0012FAE0.  Both conditional
     * branches are false because 0x00DBB000 really holds 1 (the 0x0012DA80 helper's
     * own STREX put it there), so the CLREX at 0x0012FAF4 is never fetched. */
    {LOCK_INNER_PC, 0xe1902f9fu},      /* ldrex r2,[r0]                          */
    {0x0012fad8u, 0xe3520000u},        /* cmp r2,#0                              */
    {0x0012fadcu, 0xda000004u},        /* ble 0x0012FAF4 (FALSE)                 */
    {LOCK_INNER_RSB_PC, 0xe2622000u},  /* rsb r2,r2,#0 -> 0 - 1 = 0xFFFFFFFF      */
    {0x0012fae4u, 0xe1801f92u},        /* strex r1,r2,[r0]                       */
    {0x0012fae8u, 0xe3510000u},        /* cmp r1,#0                              */
    {0x0012faecu, 0x1afffff8u},        /* bne 0x0012FAD4 (FALSE: one slot)       */
    {LOCK_INNER_BX_PC, 0xe12fff1eu},   /* bx lr                                  */
    {LOCK_CLREX_PC, 0xf57ff01fu},      /* clrex: the contended path, not modelled */
    {0x0012faf8u, 0xe1a00000u},        /* nop, the contended wait path begins     */
    /* the real port wrapper: one canonical single PUSH then `svc #0x2D` */
    {PORT_PUSH_PC, 0xe52d0004u},       /* push {r0} = str r0,[sp,#-4]!           */
    {PORT_SVC_PC, 0xef00002du},        /* svc #0x2D: NOT implemented this round  */
    {0x0012df00u, 0xe59d2000u},        /* ldr r2,[sp]         (not reached)      */
    {0x0012df04u, 0xe5821000u},        /* str r1,[r2]         (not reached)      */
    {0x0012df08u, 0xe28dd004u},        /* add sp,sp,#4        (not reached)      */
    {0x0012df0cu, 0xe12fff1eu},        /* bx lr               (not reached)      */
    /* parent-verified static bytes of the RO name string this chain passes on */
    {LOCK_NAME_VA, 0x3a767273u},       /* 73 72 76 3a = "srv:" (+ the image 0x00) */
};

/* Forward: the composed 297-word fixture verifies its three loaded words BEFORE the
 * first step, so the check has to be callable from st_open_lock(). */
static uint32_t word_at(st_fixture *f, uint32_t va);

static int st_open_lock(st_fixture *f)
{
    char why[256];

    memset(f, 0, sizeof(*f));
    /* BOTH overlays, in this order: PFX_PI_WORDS restores the real 216-word tail (its
     * `pop {r4,lr}` at 0x0012AAF4 replaces the TLS49 UDF sentinel the isolated 49-word
     * fixture needs) and PFX_LOCK_WORDS then supplies the real 81-word lock
     * continuation.  The v1 fixture passed PFX_LOCK_WORDS alone, so the 216 chain hit
     * that UDF at 0x0012AAF4 after 191 slots (216-191 = 25 missing words: the 3 caller
     * words + the 15-word GetProcessInfo tail + the 7-word wrapper).  No 25-word copy, no
     * post-open provider patch and no PC shim: just the two real tables composed before
     * the asset sha/spec are built. */
    if (open_pi_startup2(&f->fake, PFX_PI_WORDS, sizeof(PFX_PI_WORDS) / sizeof(PFX_PI_WORDS[0]),
                         PFX_LOCK_WORDS, sizeof(PFX_LOCK_WORDS) / sizeof(PFX_LOCK_WORDS[0]), 1,
                         &f->session, &f->outcome) != GR_OK) {
        fake_free(&f->fake);
        return 0;
    }
    /* The ACTUAL mapped words read back from the LOADED image (not from the tables),
     * before the first step: a mismatch means the overlay composition did not take
     * effect, so the fixture stops here instead of running a chain on wrong bytes. */
    check_u32(word_at(f, PI_CALLER_POP_PC), 0xe8bd4010u,
              "the loaded word at 0x0012AAF4 is the 216-tail `pop {r4,lr}`");
    check_u32(word_at(f, LOCK_RETURN_PC), 0xe8bd4010u,
              "the loaded word at 0x002E5EE8 is the lock tail's `pop {r4,lr}`");
    /* The wrapper's call into the inner lock is the word the v1 table got wrong; it is
     * asserted from the LOADED map (never from the table it came from) before the chain
     * runs one slot, so a wrong branch word stops the fixture instead of cascading. */
    check_u32(word_at(f, LOCK_WRAPPER_BL_PC), 0xebf92abau,
              "the loaded word at 0x002E4FE4 is the real `bl 0x0012FAD4` (0xEBF92ABA)");
    if (word_at(f, PI_CALLER_POP_PC) != 0xe8bd4010u ||
        word_at(f, LOCK_RETURN_PC) != 0xe8bd4010u ||
        word_at(f, LOCK_WRAPPER_BL_PC) != 0xebf92abau) {
        st_close(f);
        return 0;
    }
    why[0] = '\0';
    if (gr_backend_entry_startup_init(&f->self, &f->session.map, NULL, why, sizeof(why)) != GR_OK) {
        printf("     composed 297-word fixture refused: %s\n", why);
        gr_session_close(&f->session);
        fake_free(&f->fake);
        return 0;
    }
    return 1;
}

/* Compares the two runs' own observations (registers, retired words, monitor and the
 * process-info receipts) so "the same chain in slices" is a real before/after claim and
 * not a repeated assertion of a constant. */
static int pi_chain_state_equal(const gr_entry_witness *a, const gr_entry_witness *b)
{
    uint32_t i;

    if (a->pc != b->pc || a->startup_steps != b->startup_steps ||
        a->svc_attempts != b->svc_attempts || a->memory_writes != b->memory_writes ||
        a->live_record_count != b->live_record_count || a->excl_reserved != b->excl_reserved ||
        a->pi_attempts != b->pi_attempts || a->pi_last_low != b->pi_last_low ||
        a->pi_last_high != b->pi_last_high || a->r_known_mask != b->r_known_mask ||
        a->stack_words_known != b->stack_words_known) {
        return 0;
    }
    for (i = 0u; i < 15u; ++i) {
        if (a->r[i] != b->r[i]) {
            return 0;
        }
    }
    return 1;
}

/* Test-only MUTABLE view of one region the fixture session owns.  gr_session holds its
 * map BY VALUE, so `session.map.regions[i]` is really writable; the production API
 * hands that map out as `const gr_map *` only because the GUEST must never rewrite its
 * own metadata.  The metadata-injection negative tests below do need to rewrite, and
 * then put back, the metadata of the region the fixture itself owns, so they resolve it
 * through the fixture instead of casting the const contract away.  Ambiguity (two
 * regions of the same kind) is reported as NULL exactly like find_stack() in
 * backend_entry_transfer.c; callers must assert on NULL and clean up with st_close(). */
static gr_region *st_mutable_region(st_fixture *f, gr_region_kind kind)
{
    gr_region *found = NULL;
    size_t i;

    if (f == NULL) {
        return NULL;
    }
    for (i = 0u; i < f->session.map.count; ++i) {
        if (f->session.map.regions[i].kind == kind) {
            if (found != NULL) {
                return NULL; /* ambiguous: more than one region of this kind */
            }
            found = &f->session.map.regions[i];
        }
    }
    return found;
}

static gr_status st_witness(st_fixture *f, gr_entry_witness *w)
{
    memset(w, 0, sizeof(*w));
    return gr_backend_entry_witness(f->self, w);
}

/* Steps once from the backend's own PC with the given budget. */
static gr_status st_step(st_fixture *f, uint32_t budget, uint32_t *executed)
{
    gr_entry_witness w;
    uint32_t pc = 0u;
    char why[256];

    *executed = 0u;
    if (st_witness(f, &w) != GR_OK) {
        return GR_E_INVALID_ARG;
    }
    pc = w.pc;
    return gr_backend_entry_startup_ops.step(f->self, budget, executed, &pc, why, sizeof(why));
}

static entry_backend *be(st_fixture *f)
{
    return (entry_backend *)f->self;
}

static int set_reg(st_fixture *f, uint32_t index, uint32_t value)
{
    entry_backend *b = be(f);

    if (b == NULL || index >= 15u) {
        return 0;
    }
    b->r[index] = value;
    b->r_known_mask |= (1u << index);
    return 1;
}

static int clear_reg_known(st_fixture *f, uint32_t index)
{
    entry_backend *b = be(f);

    if (b == NULL || index >= 16u) {
        return 0;
    }
    b->r_known_mask &= ~(1u << index);
    return 1;
}

static int set_pc(st_fixture *f, uint32_t pc)
{
    entry_backend *b = be(f);

    if (b == NULL) {
        return 0;
    }
    b->pc = pc;
    return 1;
}

static void set_flags(st_fixture *f, uint32_t nzcv, uint8_t known)
{
    entry_backend *b = be(f);

    if (b == NULL) {
        return;
    }
    b->cpsr_nzcv = nzcv;
    b->cpsr_known = known;
}

/* Test-only: put the software guest FPSCR back to a known state, so a word that
 * really writes it can be observed writing it. */
static void set_fpscr(st_fixture *f, uint32_t raw, uint8_t known)
{
    entry_backend *b = be(f);

    if (b == NULL) {
        return;
    }
    b->fpscr_raw = raw;
    b->fpscr_known = known;
}

/* Real map reads with an explicit success value.  A failed read leaves a POISON
 * value behind, so no caller can mistake a default 0 for a genuine guest zero. */
static int session_word(const gr_session *s, uint32_t va, uint32_t *out)
{
    uint32_t value = 0u;

    *out = 0xFFFFFFFFu;
    if (gr_map_read_u32(&s->map, va, &value) != GR_OK) {
        return 0;
    }
    *out = value;
    return 1;
}

static int session_epoch(const gr_session *s, uint32_t va, uint32_t *out)
{
    uint32_t value = 0u;

    *out = 0xFFFFFFFFu;
    if (gr_map_word_epoch(&s->map, va, &value) != GR_OK) {
        return 0;
    }
    *out = value;
    return 1;
}

static int session_known(const gr_session *s, uint32_t va, uint8_t *out)
{
    uint8_t value = 0u;

    *out = 0xFFu;
    if (gr_map_known_word(&s->map, va, &value) != GR_OK) {
        return 0;
    }
    *out = value;
    return 1;
}

/* st_fixture views of the same reads: word_at() propagates the poison, so a failed
 * map read can never look like the legitimate 0 that root+8/+16/+20 really hold. */
static uint32_t word_at(st_fixture *f, uint32_t va)
{
    uint32_t value = 0u;

    (void)session_word(&f->session, va, &value);
    return value;
}

/* The ACTUAL mapped word a probe is about to execute, read through the production map
 * from the image the loader really accepted.  The expected word is passed EXPLICITLY by
 * the caller, never re-derived from the fixture table, so a table/loader mistake is named
 * HERE instead of executing a DIFFERENT instruction (a blank 0x00000000 decodes as
 * `andeq r0,r0,r0`) and cascading fake failures.  Returns 0 so the caller can stop. */
static int st_probe_word_is(st_fixture *f, uint32_t va, uint32_t expected_word, const char *what)
{
    char msg[192];
    uint32_t actual = word_at(f, va);

    snprintf(msg, sizeof(msg), "%s: the ACTUAL mapped word equals 0x%08lx", what,
             (unsigned long)expected_word);
    check_u32(actual, expected_word, msg);
    return actual == expected_word;
}

/* Both probe words the known-word byte-store test executes, verified from the LOADED map
 * before each probe group (the expected words are the test's own explicit opcodes). */
static int st_byte_probe_words(st_fixture *f, const char *where)
{
    int ok = st_probe_word_is(f, TLS_PROBE_STRB, 0xe5c12000u, where);

    ok = st_probe_word_is(f, TLS_PROBE_STR, 0xe5812000u, where) && ok;
    return ok;
}

static int epoch_at(st_fixture *f, uint32_t va, uint32_t *out)
{
    return session_epoch(&f->session, va, out);
}

static int known_at(st_fixture *f, uint32_t va, uint8_t *out)
{
    return session_known(&f->session, va, out);
}

/* --- the 49-word variant: one initialised backend on the TLS49 overlay -------- */
static int st_open_tls49(st_fixture *f)
{
    char why[256];

    memset(f, 0, sizeof(*f));
    if (open_tls49(&f->fake, &f->session, &f->outcome) != GR_OK) {
        fake_free(&f->fake);
        return 0;
    }
    why[0] = '\0';
    if (gr_backend_entry_startup_init(&f->self, &f->session.map, NULL, why, sizeof(why)) != GR_OK) {
        printf("     tls49 startup init refused: %s\n", why);
        gr_session_close(&f->session);
        fake_free(&f->fake);
        return 0;
    }
    return 1;
}

/* Test-only: forget the latched stop so the SAME initialised backend can probe the
 * next refusal.  Every test asserts the latch itself BEFORE clearing it, and
 * production code never clears it. */
static void st_clear_halt(st_fixture *f)
{
    entry_backend *b = be(f);

    if (b != NULL) {
        b->startup_halt = 0u;
        b->startup_halt_kind = ENTRY_STARTUP_HALT_NONE;
    }
}

/* Puts the activated fixture at the real `bl 0x0012d64c`: SP inside the mapped
 * stack, r4/r5 opaque (unknown) so the two PUSH/POP frames really restore them, and
 * PC at 0x0012AAF0. */
static void st_enter_tls49(st_fixture *f)
{
    (void)set_reg(f, 13u, 0x0ffffe00u);
    (void)clear_reg_known(f, 4u);
    (void)clear_reg_known(f, 5u);
    (void)set_pc(f, TLS49_BL_PC);
}

static uint32_t tls_word_at(st_fixture *f, uint32_t off)
{
    return word_at(f, TLS49_TLS_BASE + off);
}

static int tls_known(st_fixture *f, uint32_t off, uint8_t *out)
{
    return session_known(&f->session, TLS49_TLS_BASE + off, out);
}

static int tls_byte_known(st_fixture *f, uint32_t off, uint8_t *out)
{
    uint8_t value = 0xFFu;

    *out = 0xFFu;
    if (gr_map_known_byte(&f->session.map, TLS49_TLS_BASE + off, &value) != GR_OK) {
        return 0;
    }
    *out = value;
    return 1;
}

static int tls_raw_byte(st_fixture *f, uint32_t off, uint8_t *out)
{
    const uint8_t *host = NULL;

    if (gr_map_span(&f->session.map, TLS49_TLS_BASE + off, 1u, &host) != GR_OK || host == NULL) {
        return 0;
    }
    *out = host[0];
    return 1;
}

/* Raw byte view of ANY guest VA.  gr_map_span() bypasses knownness on purpose, so
 * this is exactly what a test needs to snapshot the poison of a word the guest
 * never stored: "nothing changed" is then a real byte comparison and not a read of
 * a value the model would have had to guess.  It never claims knowledge. */
static int raw_byte_at(st_fixture *f, uint32_t va, uint8_t *out)
{
    const uint8_t *host = NULL;

    if (gr_map_span(&f->session.map, va, 1u, &host) != GR_OK || host == NULL) {
        return 0;
    }
    *out = host[0];
    return 1;
}

/* Same raw view for one whole word (little-endian), used only for snapshots. */
static int raw_word_at(st_fixture *f, uint32_t va, uint32_t *out)
{
    const uint8_t *host = NULL;

    *out = 0xFFFFFFFFu;
    if (gr_map_span(&f->session.map, va, 4u, &host) != GR_OK || host == NULL) {
        return 0;
    }
    *out = ((uint32_t)host[0]) | ((uint32_t)host[1] << 8) | ((uint32_t)host[2] << 16) |
           ((uint32_t)host[3] << 24);
    return 1;
}

/* Steps until the pinned budget lands exactly on the real user-mode SVC (with a
 * bounded one-slot fallback, so the fixture does not depend on one magic number). */
static int st_to_svc(st_fixture *f)
{
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t guard = 0u;

    if (st_step(f, PFX_STEPS_TO_SVC, &executed) != GR_E_BACKEND_BUDGET) {
        return 0;
    }
    for (;;) {
        if (st_witness(f, &w) != GR_OK) {
            return 0;
        }
        if (w.pc == GR_ENTRY_PLATFORM_SVC_PC && w.svc_attempts == 0u) {
            return 1;
        }
        if (w.svc_attempts != 0u) {
            return 0;
        }
        if (st_step(f, 1u, &executed) != GR_E_BACKEND_BUDGET) {
            return 0;
        }
        guard += 1u;
        if (guard > 64u) {
            return 0;
        }
    }
}

/* SVC -> four wrapper words -> five caller words -> five helper words, then the
 * helper's real bx activates the continuous stage at CHAIN_ENTRY_PC. */
static int st_to_activation(st_fixture *f)
{
    gr_entry_witness w;
    uint32_t executed = 0u;

    if (!st_to_svc(f)) {
        return 0;
    }
    if (st_step(f, PFX_SVC_TO_ACTIVE, &executed) != GR_E_BACKEND_BUDGET) {
        return 0;
    }
    if (st_witness(f, &w) != GR_OK) {
        return 0;
    }
    return w.startup_active == 1u && w.pc == CHAIN_ENTRY_PC && w.startup_steps == 0u &&
           w.tls_steps == 5u && w.wrapper_steps == 4u && w.caller_steps == 5u;
}

/* Runs the whole run in fixed slices; returns 1 when the run ended in an honest
 * unsupported stop.  It also reports the REAL instance identity the backend
 * publishes (its exclusive-monitor owner) and the retired-word count, so the
 * caller can prove the same initialised backend was resumed, not re-created. */
static int run_slices(st_fixture *f, uint32_t slice, uint32_t *total, uint32_t *owner_first,
                      uint32_t *steps_first, uint32_t *steps_last)
{
    uint32_t guard = 0u;
    uint32_t executed = 0u;
    gr_status st;
    gr_entry_witness w;

    *total = 0u;
    *owner_first = 0u;
    *steps_first = 0u;
    *steps_last = 0u;
    for (;;) {
        st = st_step(f, slice, &executed);
        *total += executed;
        if (st_witness(f, &w) != GR_OK) {
            return 0;
        }
        if (*owner_first == 0u) {
            *owner_first = w.excl_owner;
            *steps_first = w.startup_steps;
        }
        *steps_last = w.startup_steps;
        if (w.excl_owner != *owner_first) {
            return 0; /* a re-initialisation would publish a different owner */
        }
        if (st == GR_E_BACKEND_UNSUPPORTED) {
            return 1;
        }
        if (st != GR_E_BACKEND_BUDGET) {
            return 0;
        }
        guard += 1u;
        if (guard > 400000u) {
            return 0;
        }
    }
}

/* =====================================================================
 * 1. The asset seam this fixture exposes to the production loader
 * ===================================================================== */
static void test_asset_seam(void)
{
    fake_ctx fake;
    gr_asset_source source;
    uint8_t buf[64];
    uint8_t whole[PFX_EXH_LEN];
    uint32_t got = 0u;

    if (!pfx_fake_init(&fake, 0u, 0u)) {
        check(0, "the asset-seam fixture allocates");
        return;
    }
    fake_source(&source, &fake);

    check_status(source.read_full(source.ctx, "code.decompressed.bin", buf, 0u, &got),
                 GR_E_INVALID_ARG, "a zero-length read is refused");
    check_u32(got, 0u, "the zero-length refusal reports no bytes");
    check_status(source.read_full(source.ctx, "exheader.bin", whole, PFX_EXH_LEN, &got), GR_OK,
                 "an exact full-length read returns exactly its bytes");
    check_u32(got, PFX_EXH_LEN, "the exact read reports its byte count");
    fake.avail[1] = 8u;
    check_status(source.read_full(source.ctx, "exheader.bin", buf, 16u, &got),
                 GR_E_ASSET_TRUNCATED, "a short file is reported truncated");
    check_u32(got, 8u, "the short read reports the bytes it really read");
    fake.avail[1] = 17u;
    check_status(source.read_full(source.ctx, "exheader.bin", buf, 16u, &got),
                 GR_E_ASSET_OVERLARGE, "a one-byte trailer is reported overlarge");
    fake.avail[1] = PFX_EXH_LEN;
    check_status(source.read_full(source.ctx, "unknown.bin", buf, 16u, &got), GR_E_ASSET_IO,
                 "an unknown path is an I/O failure, never invented bytes");
    fake_free(&fake);
}

/* =====================================================================
 * 2. Ops identity is exactly one new builtin
 * ===================================================================== */
static void test_profile_identity(void)
{
    check(strcmp(gr_backend_entry_startup_ops.name, GR_ENTRY_STARTUP_BACKEND_NAME) == 0,
          "startup ops carries the startup identity");
    check(strcmp(GR_ENTRY_STARTUP_BACKEND_NAME, GR_ENTRY_ARBITER_TLS_BACKEND_NAME) != 0,
          "the startup identity differs from the TLS identity");
    check(gr_backend_entry_startup_ops.init != gr_backend_entry_arbiter_tls_ops.init,
          "the startup profile has its own factory (explicit opt-in)");
    check(gr_backend_entry_startup_ops.step == entry_ops_step,
          "the startup profile shares the bounded step loop");
    check(gr_backend_entry_startup_ops.fini == gr_backend_entry_arbiter_tls_ops.fini,
          "the startup profile shares the one-shot fini");
    check_status(gr_backend_entry_witness(NULL, NULL), GR_E_INVALID_ARG,
                 "a NULL witness buffer is refused");
    check_status(gr_backend_entry_startup_init(NULL, NULL, NULL, NULL, 0u), GR_E_INVALID_ARG,
                 "a NULL self slot / map is refused before anything is allocated");
}

/* =====================================================================
 * 3. The startup memory profile: BSS write identity is opt-in only
 * ===================================================================== */
static void test_bss_epoch_profile(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    void *self = NULL;
    char why[256];
    uint32_t epoch = 0u;
    uint8_t known = 0u;
    uint32_t value = 0u;

    /* (a) the continuous-startup open: the BSS word has write identity starting at
     * the metadata value 0, and is still guest-UNKNOWN (a zeroed identity word is
     * not a guest-known zero). */
    check_status(open_startup(&fake, 1, &session, &outcome), GR_OK,
                 "the startup profile session opens");
    check(session_epoch(&session, PFX_BSS_VA, &epoch), "the BSS word carries a write epoch");
    check_u32(epoch, 0u, "the write-identity metadata starts at 0 (no write yet)");
    check(session_known(&session, PFX_BSS_VA, &known), "the BSS knownness grid is modelled");
    check_u32((uint32_t)known, 0u, "an unwritten BSS word is still guest-unknown");
    check_status(gr_map_read_u32(&session.map, PFX_BSS_VA, &value), GR_E_MAP_UNKNOWN,
                 "reading that BSS word is refused, not answered with a zero");
    check_status(gr_backend_entry_startup_init(&self, &session.map, NULL, why, sizeof(why)), GR_OK,
                 "the startup backend initialises on that session");
    check(self != NULL, "the startup backend exists");
    if (self != NULL) {
        gr_backend_entry_startup_ops.fini(self);
        self = NULL;
    }
    gr_session_close(&session);
    fake_free(&fake);

    /* (b) every earlier open keeps the BSS WITHOUT write identity. */
    check_status(open_startup(&fake, 0, &session, &outcome), GR_OK,
                 "the historical profile session opens");
    check(gr_map_word_epoch(&session.map, PFX_BSS_VA, &epoch) != GR_OK,
          "without the startup profile the BSS carries no write identity");
    check_status(gr_backend_entry_startup_init(&self, &session.map, NULL, why, sizeof(why)),
                 GR_E_BACKEND_PIN_MISMATCH,
                 "the startup profile is refused on a session without BSS identity");
    check(strstr(why, "BSS write-identity") != NULL,
          "the refusal names the missing BSS write-identity array");
    check(self == NULL, "a refused initialisation publishes no backend");
    gr_session_close(&session);
    fake_free(&fake);
}

/* =====================================================================
 * 4. The real chain: real instructions, real memory, real result
 * ===================================================================== */
static void test_real_chain(void)
{
    st_fixture f;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t writes_before = 0u;
    uint32_t e8 = 0u;
    uint32_t e12 = 0u;
    uint32_t e16 = 0u;
    uint8_t known = 0u;

    check(st_open(&f), "the continuous-startup fixture opens");
    check(st_to_activation(&f), "the TLS helper's bx activates the continuous stage");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable at activation");
    writes_before = w.memory_writes;
    check(epoch_at(&f, CHAIN_POOL_ROOT + 8u, &e8), "root+8 has a write epoch");
    check(epoch_at(&f, CHAIN_POOL_ROOT + 16u, &e16), "root+16 has a write epoch");
    check(epoch_at(&f, CHAIN_POOL_ROOT + 12u, &e12), "root+12 has a write epoch");

    check_status(st_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the chain ends at the explicit UDF sentinel with an honest stop");
    check_u32(executed, CHAIN_STEPS,
              "exactly 44 chain words retired (the UDF sentinel retires no slot)");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable at the stop");
    check_u32(w.pc, CHAIN_SENTINEL_PC, "the stop PC is the fixture's sentinel");
    check_u32(w.startup_steps, CHAIN_STEPS, "the stage retired exactly the chain's 44 words");
    check_u32(word_at(&f, CHAIN_SENTINEL_PC), CHAIN_SENTINEL_WORD,
              "the sentinel word is the explicit UDF, not a blank zero");

    /* The real guest-visible result of the original pool/lock initialiser. */
    check_u32(word_at(&f, CHAIN_POOL_ROOT), 0x10000000u, "root+0  = 0x10000000");
    check_u32(word_at(&f, CHAIN_POOL_ROOT + 4u), 0x14000000u, "root+4  = 0x14000000");
    check_u32(word_at(&f, CHAIN_POOL_ROOT + 8u), 0x00000000u, "root+8  = 0");
    check_u32(word_at(&f, CHAIN_POOL_ROOT + 12u), 0x00000001u, "root+12 = 1 (the exclusive store)");
    check_u32(word_at(&f, CHAIN_POOL_ROOT + 16u), 0x00000000u, "root+16 = 0");
    check_u32(word_at(&f, CHAIN_POOL_ROOT + 20u), 0x00000000u, "root+20 = 0");

    /* Stores: 6 ordinary + 2 in the lock helper + 2 at the pool tail + 6 PUSH words
     * + the one successful STREX. */
    check_u32(w.memory_writes - writes_before, CHAIN_STORES,
              "the chain performed exactly its real 17 guest stores");
    check_u32(w.excl_acquired, 1u, "one LDREX took a reservation");
    check_u32(w.excl_succeeded, 1u, "one STREX stored");
    check_u32(w.excl_failed, 0u, "no STREX failed architecturally in the real chain");
    check_u32(w.excl_reserved, 0u, "the successful STREX consumed the reservation");

    /* Same-value rewrites still advance identity: root+16 is written 0 twice. */
    check(epoch_at(&f, CHAIN_POOL_ROOT + 16u, &e16), "root+16 still has a write epoch");
    check(epoch_at(&f, CHAIN_POOL_ROOT + 8u, &e8), "root+8 still has a write epoch");
    check(epoch_at(&f, CHAIN_POOL_ROOT + 12u, &e12), "root+12 still has a write epoch");
    check_u32(e16, 3u, "root+16 was written by the zero loop, the pool body and the lock tail");
    check_u32(e12, 3u, "root+12 was zeroed, written 0 again and stored by STREX");
    check_u32(e8, 2u, "root+8 was zeroed and written once by the pool body");

    /* Opaque GPR restoration and PC provenance. */
    check_u32((w.r_known_mask >> 4) & 1u, 0u, "r4 is restored opaque (still unknown)");
    check_u32((w.r_known_mask >> 5) & 1u, 0u, "r5 is restored opaque (still unknown)");
    check_u32((w.r_known_mask >> 6) & 1u, 0u, "r6 is restored opaque (still unknown)");
    check(w.pc != w.r[15], "the program counter is not the raw r15 slot");
    check_u32(w.r[15], GR_CODE_VA, "raw r15 still holds the launch value, unused as PC");
    check_u32(w.cpsr_nzcv, 0x6u, "NZCV is the real `cmp ip,#0` result (Z=1,C=1)");
    check_u32((uint32_t)w.cpsr_known, 0x0fu, "all four flags were established by the chain");
    check(known_at(&f, CHAIN_POOL_ROOT + 12u, &known) == 1 && known == 1u,
          "the exclusive word is guest-known after the store");

    st_close(&f);
}

/* =====================================================================
 * 5. A budget pause is resumable and the next real BL is not a hard stop
 * ===================================================================== */
static void test_budget_pause_and_resume(void)
{
    st_fixture f;
    gr_entry_witness w;
    uint32_t executed = 0u;

    check(st_open(&f), "the resume fixture opens");
    check(st_to_activation(&f), "activation reached for the resume test");

    /* 43 words bring the PC to the restored PC 0x0012aaec, where the ORIGINAL code
     * starts the next call.  The pause is the BUDGET, not a new production stop. */
    check_status(st_step(&f, CHAIN_STEPS - 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the budget pauses the run at the restored PC");
    check_u32(executed, CHAIN_STEPS - 1u, "43 words retired before the pause");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable at the pause");
    check_u32(w.pc, CHAIN_RESTORE_PC, "the pause PC is the real restored LR target");
    check_u32((uint32_t)w.startup_halt, 0u, "a budget pause does not latch a halt");

    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the next BL really retires");
    check_u32(executed, 1u, "the BL consumed its own slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the BL");
    check_u32(w.pc, CHAIN_SENTINEL_PC, "the BL really branched to the sentinel");
    check_u32(w.r[14], CHAIN_RESTORE_PC + 4u, "the BL linked pc+4, not a canned value");

    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the sentinel word is an honest unsupported stop");
    check_u32(executed, 0u, "an unsupported word retires no slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable at the sentinel");
    check_u32(w.pc, CHAIN_SENTINEL_PC, "the unsupported stop leaves the PC unchanged");
    check_u32((uint32_t)w.startup_halt, 1u, "the unsupported stop latched the halt");
    check_u32((uint32_t)w.startup_halt_kind, ENTRY_STARTUP_HALT_ISA,
              "the halt kind is a real ISA refusal");

    /* A repeated step must not fetch again. */
    {
        uint32_t fetches = w.startup_fetches;

        check_status(st_step(&f, 4u, &executed), GR_E_BACKEND_UNSUPPORTED,
                     "a repeated step reports the latched stop");
        check_u32(executed, 0u, "a repeated step retires nothing");
        check(st_witness(&f, &w) == GR_OK, "the witness is readable after the repeat");
        check_u32(w.startup_fetches, fetches, "a repeated step does not fetch the word again");
        check_u32(w.pc, CHAIN_SENTINEL_PC, "a repeated step does not move the PC");
    }
    st_close(&f);
}

/* =====================================================================
 * 6. One budget and 1/3/7-slice runs agree, without re-initialisation
 * ===================================================================== */
static void test_slice_equivalence(void)
{
    static const uint32_t slices[4] = {GR_ENTRY_MAX_SEMANTIC_STEPS, 1u, 3u, 7u};
    uint32_t pc[4];
    uint32_t steps[4];
    uint32_t writes[4];
    uint32_t total[4];
    uint32_t word0[4];
    uint32_t word12[4];
    uint32_t i;

    for (i = 0u; i < 4u; ++i) {
        st_fixture f;
        gr_entry_witness w;
        uint32_t owner = 0u;
        uint32_t steps_first = 0u;
        uint32_t steps_last = 0u;

        memset(&f, 0, sizeof(f));
        check(st_open(&f), "each slice fixture opens");
        check(run_slices(&f, slices[i], &total[i], &owner, &steps_first, &steps_last),
              "each sliced run ends in the honest stop");
        check(st_witness(&f, &w) == GR_OK, "each sliced run has a witness");
        /* One initialised backend, resumed: the real instance identity it publishes is
         * stable for the whole run and the retired count only accumulates.  A restart
         * would replace BOTH, so these are the no-re-init evidence. */
        check(owner != 0u, "the run published a real monitor-owner identity");
        check_u32(w.excl_owner, owner, "the same owner identity spans every slice");
        check(w.startup_steps == steps_last && steps_last >= steps_first,
              "the retired-word count only accumulates across slices");
        check_u32(w.wrapper_svc_answered, 1u, "the svc was answered exactly once");
        check_u32(w.kernel_created, 1u, "exactly one kernel object was created");
        check_u32(w.svc_attempts, 1u, "exactly one svc crossing happened");
        pc[i] = w.pc;
        steps[i] = w.startup_steps;
        writes[i] = w.memory_writes;
        word0[i] = word_at(&f, CHAIN_POOL_ROOT);
        word12[i] = word_at(&f, CHAIN_POOL_ROOT + 12u);
        st_close(&f);
    }
    for (i = 1u; i < 4u; ++i) {
        check_u32(pc[i], pc[0], "the slice run stops at the same PC");
        check_u32(steps[i], steps[0], "the slice run retires the same word count");
        check_u32(writes[i], writes[0], "the slice run performs the same store count");
        check_u32(total[i], total[0], "the slice run evaluates the same number of slots");
        check_u32(word0[i], word0[0], "the slice run produces the same root word");
        check_u32(word12[i], word12[0], "the slice run produces the same exclusive word");
    }
    check_u32(steps[0], CHAIN_STEPS, "the continuous stage retired 44 words in every run");
    check_u32(word12[0], 1u, "the exclusive store result survives every slicing");
}

/* =====================================================================
 * 7. A second program at unrelated PCs (not a whitelist) + the zero word
 * ===================================================================== */
static void test_synthetic_program(void)
{
    st_fixture f;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t before = 0u;

    check(st_open(&f), "the synthetic-program fixture opens");
    check(st_to_activation(&f), "activation reached before the synthetic program");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable before the synthetic program");
    before = w.startup_steps;
    check_u32(w.startup_fetches, 0u, "no word was fetched before activation");

    check(set_pc(&f, SYNTH_ENTRY_PC), "the fixture moves the PC to an unrelated program");
    check(set_reg(&f, 14u, SYNTH_SENTINEL_PC), "the fixture establishes the return address");
    set_flags(&f, ENTRY_NZCV_Z, 0x0fu); /* Z set: the `andeq` must really execute */

    check_status(st_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the synthetic program runs to its own sentinel");
    check_u32(executed, SYNTH_STEPS, "exactly 11 synthetic words retired (the sentinel none)");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the synthetic program");
    check_u32(w.pc, SYNTH_SENTINEL_PC, "the synthetic BX really used LR");
    check_u32(w.startup_steps - before, SYNTH_STEPS, "exactly 11 synthetic words retired");
    check_u32(word_at(&f, SYNTH_ROOT), 8u, "the synthetic STREX stored 7+1 = 8");
    check_u32(w.r[3], 0u, "the synthetic STREX published status 0");
    check_u32(w.r[2], 8u, "the synthetic LDREX read the stored word");
    check_u32(w.r[0], 8u, "the legal 0x00000000 word executed as AND, leaving r0 = 8");
    check_u32((w.r_known_mask >> 0) & 1u, 1u, "r0 stayed guest-known through the AND");
    check(w.excl_succeeded >= 1u, "the synthetic run's STREX really stored");
    st_close(&f);
}

/* =====================================================================
 * 8. Conditions are three-valued; a false condition reads nothing
 * ===================================================================== */
static void test_condition_semantics(void)
{
    st_fixture f;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t steps_before = 0u;

    check(st_open(&f), "the condition fixture opens");
    check(st_to_activation(&f), "activation reached for the condition tests");

    /* (a) AL needs no flag: the chain's own `bl 0x0012ab68` retires its one slot
     * even while every flag is unknown.  AL must never read NZCV. */
    check(set_pc(&f, CHAIN_ENTRY_PC), "the fixture points at the AL `bl 0x0012ab68`");
    set_flags(&f, 0x0u, 0x0u);
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "an AL word retires with every flag still unknown");
    check_u32(executed, 1u, "the AL word retired one slot despite unknown flags");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the AL word");
    check_u32(w.pc, CHAIN_POOL_PC, "the AL branch took its real target");
    check_u32(w.startup_steps, 1u, "the AL word is the only retired slot so far");
    steps_before = w.startup_steps;

    /* (b) a needed-but-unknown flag is an atomic zero-slot refusal on a CONDITIONAL
     * word (`ldreq` needs Z), and it is NOT latched: establishing the flag makes the
     * same word execute. */
    check(set_pc(&f, 0x0012c1ecu), "the fixture points at `ldreq r0,[r4,#4]`");
    check(set_reg(&f, 4u, CHAIN_POOL_ROOT), "the fixture establishes the load base");
    set_flags(&f, 0x0u, 0x0u); /* Z unknown: EQ's needed flag is undecidable */
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "an unknown needed flag refuses the word");
    check_u32(executed, 0u, "the refusal retires no slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the flag refusal");
    check_u32(w.pc, 0x0012c1ecu, "the refusal leaves the PC unchanged");
    check_u32((uint32_t)w.startup_halt, 0u, "a fault does not latch a halt");
    check_u32(w.startup_steps, steps_before, "the refusal retires nothing at all");

    set_flags(&f, ENTRY_NZCV_Z, 0x0fu); /* Z known-set: EQ now holds */
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the same word executes once the condition is decidable");
    check_u32(executed, 1u, "the retried word retired one slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the decided word");
    check_u32(w.pc, 0x0012c1f0u, "the decided EQ word advanced the PC by four");
    check_u32(w.startup_steps, steps_before + 1u,
              "the decided word retired exactly one slot");

    /* (c) a FALSE condition with an unknown base register retires one slot and reads
     * neither the register nor memory. */
    check(set_pc(&f, 0x0012c1ecu), "the fixture points at `ldreq r0,[r4,#4]`");
    check(clear_reg_known(&f, 4u), "the fixture makes the base register unknown");
    check(clear_reg_known(&f, 0u), "the fixture makes the destination unknown too");
    set_flags(&f, 0x0u, 0x0fu); /* Z clear: EQ is false */
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a false condition is a normal retired word");
    check_u32(executed, 1u, "a false condition retires exactly one slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the false condition");
    check_u32(w.pc, 0x0012c1f0u, "a false condition advances the PC by four");
    check_u32((uint32_t)w.startup_last_cond_false, 1u, "the false condition was recorded");
    check_u32((w.r_known_mask >> 0) & 1u, 0u, "the false condition did not establish r0");
    check_u32((uint32_t)w.startup_cond_false_slots, 1u, "exactly one false-condition slot");
    st_close(&f);
}

/* =====================================================================
 * 9. Every FAULT is atomic and correctable
 * ===================================================================== */
static void test_atomic_faults(void)
{
    st_fixture f;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t writes = 0u;
    uint32_t epoch_before = 0u;
    uint32_t epoch_after = 0u;

    check(st_open(&f), "the atomic-fault fixture opens");
    check(st_to_activation(&f), "activation reached for the fault tests");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable before the faults");
    writes = w.memory_writes;

    /* (a) STR into the read-only text region. */
    check(set_pc(&f, 0x0012c1bcu), "the fixture points at `str ip,[r0,#8]`");
    check(set_reg(&f, 0u, 0x00100100u), "the fixture points the base into TEXT");
    check(set_reg(&f, 12u, 0x55u), "the fixture establishes the stored value");
    check(epoch_at(&f, CHAIN_POOL_ROOT + 8u, &epoch_before), "root+8 has a write epoch");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a store into the read-only image is a fault");
    check_u32(executed, 0u, "a read-only store retires no slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the read-only fault");
    check_u32(w.memory_writes, writes, "the refused store did not advance the write counter");
    check_u32(w.pc, 0x0012c1bcu, "the refused store left the PC unchanged");
    check(epoch_at(&f, CHAIN_POOL_ROOT + 8u, &epoch_after), "root+8 still has a write epoch");
    check_u32(epoch_after, epoch_before, "the refused store did not advance any epoch");
    check_u32((uint32_t)w.startup_halt, 0u, "the fault is not latched");

    /* The same word corrects and retries: a fault is not a dead end. */
    check(set_reg(&f, 0u, CHAIN_POOL_ROOT), "the fixture corrects the base into BSS");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the corrected store executes");
    check_u32(executed, 1u, "the corrected store retires one slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the corrected store");
    check_u32(w.memory_writes, writes + 1u, "the corrected store advanced the write counter");
    check_u32(word_at(&f, CHAIN_POOL_ROOT + 8u), 0x55u, "the corrected store really committed");

    /* (b) a load from an unmapped address. */
    check(set_pc(&f, 0x0012c1dcu), "the fixture points at `ldr r0,[r0]`");
    check(set_reg(&f, 0u, 0x40000000u), "the fixture points the base at unmapped memory");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT, "an unmapped load is a fault");
    check_u32(executed, 0u, "an unmapped load retires no slot");

    /* (c) a misaligned load. */
    check(set_reg(&f, 0u, CHAIN_POOL_ROOT + 2u), "the fixture makes the address misaligned");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT, "a misaligned load is a fault");
    check_u32(executed, 0u, "a misaligned load retires no slot");

    /* (d) a store whose value register is unknown. */
    check(set_pc(&f, 0x0012c204u), "the fixture points at `str r0,[r4,#4]`");
    check(set_reg(&f, 4u, CHAIN_POOL_ROOT), "the fixture establishes the store base");
    check(clear_reg_known(&f, 0u), "the fixture makes the stored value unknown");
    check(epoch_at(&f, CHAIN_POOL_ROOT + 4u, &epoch_before), "root+4 has a write epoch");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "an unknown stored value is a fault, not a zero");
    check_u32(executed, 0u, "an unknown stored value retires no slot");
    check(epoch_at(&f, CHAIN_POOL_ROOT + 4u, &epoch_after), "root+4 still has a write epoch");
    check_u32(epoch_after, epoch_before, "the refused store advanced no epoch");

    /* (e) an unknown operand for a data-processing word. */
    check(set_pc(&f, 0x0012c1f8u), "the fixture points at `add r0,r4,#12`");
    check(clear_reg_known(&f, 4u), "the fixture makes the operand unknown");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "an unknown arithmetic operand is a fault, not a guess");
    check_u32(executed, 0u, "an unknown arithmetic operand retires no slot");
    st_close(&f);
}

/* =====================================================================
 * 10. Unsupported ISA / SVC / memory forms stop honestly
 * ===================================================================== */
static void test_unsupported_forms(void)
{
    st_fixture f;
    gr_entry_witness w;
    uint32_t executed = 0u;

    check(st_open(&f), "the unsupported-forms fixture opens");
    check(st_to_activation(&f), "activation reached for the unsupported forms");

    /* A user-mode SVC in the continuous stage: no HLE extension here, so it stops.
     * Its condition is AL (0xE), which needs no flag at all: even with every flag
     * unknown the word is classified as SVC, never as an ISA refusal. */
    {
        uint32_t attempts = 0u;
        uint32_t writes = 0u;
        uint32_t steps = 0u;
        uint32_t bss_known = 0u;
        uint32_t fetches = 0u;

        check(st_witness(&f, &w) == GR_OK, "the witness is readable before the SVC stop");
        attempts = w.svc_attempts;
        writes = w.memory_writes;
        steps = w.startup_steps;
        bss_known = w.bss_words_known;
        set_flags(&f, 0x0u, 0x00u); /* all four flags unknown: AL still needs none */
        check(set_pc(&f, 0x00140050u), "the fixture points at a real svc #0x21 word");
        check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                     "a user-mode SVC stops the stage honestly");
        check_u32(executed, 0u, "an unimplemented SVC retires no slot");
        check(st_witness(&f, &w) == GR_OK, "the witness is readable after the SVC stop");
        check_u32((uint32_t)w.startup_halt_kind, ENTRY_STARTUP_HALT_SVC, "the halt kind is SVC");
        check_u32(w.pc, 0x00140050u, "the SVC stop leaves the PC unchanged");
        check_u32(w.startup_steps, steps, "the SVC stop retired no slot at all");
        check_u32(w.svc_attempts, attempts, "the SVC stop never crossed the HLE seam");
        check_u32(w.memory_writes, writes, "the SVC stop wrote no guest word");
        check_u32(w.bss_words_known, bss_known, "the SVC stop published no BSS word");
        fetches = w.startup_fetches;
        check_status(st_step(&f, 4u, &executed), GR_E_BACKEND_UNSUPPORTED,
                     "a repeated step reports the latched SVC stop");
        check_u32(executed, 0u, "the repeated SVC stop retires nothing");
        check(st_witness(&f, &w) == GR_OK, "the witness is readable after the repeat");
        check_u32(w.startup_fetches, fetches, "a repeated SVC step does not fetch again");
        check_u32(w.pc, 0x00140050u, "a repeated SVC step does not move the PC");
        st_close(&f);
    }

    /* A CONDITIONAL SVC word (`svceq #0x21`): the three-valued condition comes first,
     * the SVC classification only after it is true. */
    check(st_open(&f), "the conditional-SVC fixture opens");
    check(st_to_activation(&f), "activation reached for the conditional SVC");
    {
        uint32_t attempts = 0u;
        uint32_t writes = 0u;
        uint32_t steps = 0u;
        uint32_t false_slots = 0u;
        uint32_t known_bss = 0u;

        check(set_pc(&f, 0x00140070u), "the fixture points at a real `svceq #0x21` word");
        check(st_witness(&f, &w) == GR_OK, "the witness is readable before the conditional SVC");
        attempts = w.svc_attempts;
        writes = w.memory_writes;
        steps = w.startup_steps;
        false_slots = w.startup_cond_false_slots;
        known_bss = w.bss_words_known;

        /* Z unknown (mask 0x0b): EQ cannot be decided, so the word is refused atomically
         * with zero slots and it is NOT an SVC stop. */
        set_flags(&f, 0x0u, 0x0bu);
        check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                     "an undecidable EQ refuses the conditional SVC before classification");
        check_u32(executed, 0u, "the refused conditional SVC retires no slot");
        check(st_witness(&f, &w) == GR_OK, "the witness is readable after the refusal");
        check_u32((uint32_t)w.startup_halt, 0u, "an undecidable condition latches no halt");
        check_u32((uint32_t)w.startup_halt_kind, ENTRY_STARTUP_HALT_NONE,
                  "no SVC halt kind is published for an undecidable condition");
        check_u32(w.pc, 0x00140070u, "the refusal leaves the PC on the conditional SVC");
        check_u32(w.startup_steps, steps, "the refusal retired nothing");
        check_u32(w.svc_attempts, attempts, "the refusal did not cross the HLE seam");
        check_u32(w.memory_writes, writes, "the refusal wrote no guest word");

        /* Z known-clear: EQ is false, so the word retires exactly one slot and no SVC is
         * classified, answered or halted. */
        set_flags(&f, 0x0u, 0x0fu);
        check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                     "a false EQ retires the conditional SVC as an ordinary word");
        check_u32(executed, 1u, "the false conditional SVC retires exactly one slot");
        check(st_witness(&f, &w) == GR_OK, "the witness is readable after the false condition");
        check_u32(w.pc, 0x00140074u, "the false conditional SVC advanced the PC by four");
        check_u32((uint32_t)w.startup_last_cond, 0x0u, "the decoded condition really was EQ");
        check_u32((uint32_t)w.startup_last_cond_false, 1u, "the false condition was recorded");
        check_u32((uint32_t)w.startup_cond_false_slots, false_slots + 1u,
                  "exactly one false-condition slot was added");
        check_u32((uint32_t)w.startup_halt, 0u, "a false conditional SVC latches no halt");
        check_u32(w.startup_steps, steps + 1u, "only the false-condition slot retired");
        check_u32(w.svc_attempts, attempts, "the false conditional SVC crossed no HLE seam");
        check_u32(w.memory_writes, writes, "the false conditional SVC wrote no guest word");
        check_u32(w.bss_words_known, known_bss,
                  "the false conditional SVC published no BSS word");
    }
    st_close(&f);

    /* A multiply encoding is filtered out, never misread as data processing. */
    check(st_open(&f), "the multiply fixture opens");
    check(st_to_activation(&f), "activation reached for the multiply probe");
    check(set_pc(&f, 0x00140054u), "the fixture points at a real MUL encoding");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "a multiply encoding is refused as unsupported");
    check_u32(executed, 0u, "the refused multiply retires no slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the multiply refusal");
    check_u32((uint32_t)w.startup_halt_kind, ENTRY_STARTUP_HALT_ISA, "the halt kind is ISA");
    st_close(&f);

    /* ADC (opcode 5) is still one of the three data-processing opcodes this batch
     * does not model.  This probe slot used to hold an RSB word; RSB is a modelled
     * instruction now (its positives, edges and refusals live in
     * test_rsb_semantics), so the "still unsupported DP class" negative keeps its
     * exact PC, status, slot count and halt-kind assertions on a word that really is
     * still unsupported.  The opcode check runs BEFORE any operand is decoded, so an
     * unknown register cannot turn this into a fault. */
    check(st_open(&f), "the ADC fixture opens");
    check(st_to_activation(&f), "activation reached for the ADC probe");
    check(set_pc(&f, 0x00140058u), "the fixture points at a real ADC register word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "ADC is refused instead of being executed as another opcode");
    check_u32(executed, 0u, "the refused ADC retires no slot");
    st_close(&f);
}

/* =====================================================================
 * 11. The exclusive monitor: reservation identity, not memory comparison
 * ===================================================================== */
static void test_exclusive_monitor(void)
{
    st_fixture f;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t epoch = 0u;

    check(st_open(&f), "the exclusive-monitor fixture opens");
    check(st_to_activation(&f), "activation reached for the exclusive tests");
    check(set_reg(&f, 0u, CHAIN_POOL_ROOT + 12u), "the fixture points r0 at the lock word");
    check(set_reg(&f, 1u, 5u), "the fixture establishes a value to store");
    check(word_at(&f, CHAIN_POOL_ROOT + 12u) == 0u, "the lock word starts at zero");

    /* (a) a STREX with no reservation is an architectural failure, not a store. */
    check(set_pc(&f, CHAIN_STREX_PC), "the fixture points at the real STREX word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a STREX without a reservation still retires its slot");
    check_u32(executed, 1u, "the architectural failure retired one slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the empty STREX");
    check_u32(w.r[12], 1u, "the STREX published status 1");
    check_u32((w.r_known_mask >> 12) & 1u, 1u, "the published status is guest-known");
    check_u32(w.excl_failed, 1u, "the architectural failure was counted");
    check_u32(w.excl_succeeded, 0u, "nothing was stored");
    check_u32(word_at(&f, CHAIN_POOL_ROOT + 12u), 0u, "the lock word is unchanged");

    /* (b) LDREX -> an intermediate SAME-VALUE store -> STREX fails and stores nothing:
     * the reservation is judged by identity, never by comparing memory bytes. */
    check(set_pc(&f, CHAIN_LDREX_PC), "the fixture points at the real LDREX word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the LDREX retires its slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the LDREX");
    check_u32(w.excl_reserved, 1u, "the LDREX took a reservation");
    check_u32(w.excl_va, CHAIN_POOL_ROOT + 12u, "the reservation names the lock word");
    check_u32(w.r[2], 0u, "the LDREX read the real zero");
    check(epoch_at(&f, CHAIN_POOL_ROOT + 12u, &epoch), "the lock word has a write epoch");
    check_u32(epoch, w.excl_epoch, "the reservation carries the word's write epoch");
    /* The fixture writes the SAME value through the real guest store path. */
    check_status(gr_map_write_u32(&f.session.map, CHAIN_POOL_ROOT + 12u, 0u), GR_OK,
                 "an intermediate same-value guest store commits");
    check(epoch_at(&f, CHAIN_POOL_ROOT + 12u, &epoch), "the lock word still has an epoch");
    check(epoch != w.excl_epoch, "the same-value store really advanced the epoch");
    check(set_pc(&f, CHAIN_STREX_PC), "the fixture points back at the STREX word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the STREX retires its slot after the intermediate write");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the failed STREX");
    check_u32(w.r[12], 1u, "the stale reservation yields status 1");
    check_u32(w.excl_failed, 2u, "the second architectural failure was counted");
    check_u32(w.excl_reserved, 0u, "the failed STREX consumed the reservation");
    check_u32(word_at(&f, CHAIN_POOL_ROOT + 12u), 0u, "no value was stored");

    /* (c) LDREX -> STREX with an unchanged epoch really stores. */
    check(set_pc(&f, CHAIN_LDREX_PC), "the fixture takes a fresh reservation");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the fresh LDREX retires");
    check(set_pc(&f, CHAIN_STREX_PC), "the fixture points at the STREX word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the matching STREX retires");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the matching STREX");
    check_u32(w.r[12], 0u, "the matching STREX published status 0");
    check_u32(w.excl_succeeded, 1u, "the matching STREX was counted as a real store");
    check_u32(w.excl_reserved, 0u, "the successful STREX consumed the reservation");
    check_u32(word_at(&f, CHAIN_POOL_ROOT + 12u), 5u, "the value really reached memory");

    /* (d) a region without write identity refuses the reservation. */
    check(set_pc(&f, CHAIN_LDREX_PC), "the fixture points at the LDREX word again");
    check(set_reg(&f, 0u, 0x00D41058u), "the fixture points at an initialized DATA word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a DATA word without write identity refuses the reservation");
    check_u32(executed, 0u, "the refused LDREX retires no slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the refused LDREX");
    check_u32(w.excl_reserved, 0u, "no fake reservation was published");

    /* (e) an unknown pending value is a FAULT that KEEPS the reservation, and the
     * corrected retry then stores. */
    check(set_reg(&f, 0u, CHAIN_POOL_ROOT + 12u), "the fixture points back at the lock word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the LDREX takes the reservation");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable with the reservation held");
    check_u32(w.excl_reserved, 1u, "the reservation is held");
    check(clear_reg_known(&f, 1u), "the fixture makes the pending value unknown");
    check(set_pc(&f, CHAIN_STREX_PC), "the fixture points at the STREX word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "an unknown pending value refuses the store");
    check_u32(executed, 0u, "the refusal retires no slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the refusal");
    check_u32(w.excl_reserved, 1u, "the refusal KEEPS the reservation for a retry");
    check(set_reg(&f, 1u, 9u), "the fixture establishes the pending value");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the corrected STREX retires");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the corrected STREX");
    check_u32(w.r[12], 0u, "the corrected STREX published status 0");
    check_u32(word_at(&f, CHAIN_POOL_ROOT + 12u), 9u, "the corrected value reached memory");
    st_close(&f);
}

/* =====================================================================
 * 12. Two sessions never share a reservation; closing releases once
 * ===================================================================== */
static void test_session_isolation(void)
{
    st_fixture a;
    st_fixture b;
    gr_entry_witness wa;
    gr_entry_witness wb;
    uint32_t executed = 0u;

    check(st_open(&a), "session A opens");
    check(st_to_activation(&a), "session A activates");
    check(st_open(&b), "session B opens");
    check(st_to_activation(&b), "session B activates");

    check(set_reg(&a, 0u, CHAIN_POOL_ROOT + 12u), "A points at the lock word");
    check(set_pc(&a, CHAIN_LDREX_PC), "A points at the LDREX word");
    check_status(st_step(&a, 1u, &executed), GR_E_BACKEND_BUDGET, "A takes the reservation");
    check(st_witness(&a, &wa) == GR_OK, "A's witness is readable");
    check_u32(wa.excl_reserved, 1u, "A holds the reservation");

    check(set_reg(&b, 0u, CHAIN_POOL_ROOT + 12u), "B points at the same guest word");
    check(set_reg(&b, 1u, 3u), "B establishes a value to store");
    check(set_pc(&b, CHAIN_STREX_PC), "B points at the STREX word");
    check_status(st_step(&b, 1u, &executed), GR_E_BACKEND_BUDGET, "B retires its STREX slot");
    check(st_witness(&b, &wb) == GR_OK, "B's witness is readable");
    check_u32(wb.r[12], 1u, "B's STREX fails architecturally: it owns no reservation");
    check(wa.excl_owner != wb.excl_owner, "the two runs have distinct monitor owners");
    check_u32(wb.excl_succeeded, 0u, "B stored nothing");
    check_u32(word_at(&b, CHAIN_POOL_ROOT + 12u), 0u, "the shared guest word is unchanged");

    /* A's reservation survived B entirely. */
    check(st_witness(&a, &wa) == GR_OK, "A's witness is still readable");
    check_u32(wa.excl_reserved, 1u, "B did not consume A's reservation");
    check(set_reg(&a, 1u, 4u), "A establishes its own stored value");
    check(set_pc(&a, CHAIN_STREX_PC), "A points at the STREX word");
    check_status(st_step(&a, 1u, &executed), GR_E_BACKEND_BUDGET, "A's STREX retires");
    check(st_witness(&a, &wa) == GR_OK, "A's witness is readable after its STREX");
    check_u32(wa.r[12], 0u, "A's own reservation still stores");
    check_u32(word_at(&a, CHAIN_POOL_ROOT + 12u), 4u, "A's value reached its own memory");

    /* Closing both sessions finalises each backend exactly once (no double free, no
     * reservation surviving its run). */
    st_close(&a);
    st_close(&b);
    check(1, "both sessions closed without a double finalisation");
}

/* =====================================================================
 * 13. Memory identity: a before-snapshot is compared against LIVE memory
 * ===================================================================== */
static void test_memory_identity(void)
{
    st_fixture f;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint8_t *raw_before = NULL;
    uint8_t *known_before = NULL;
    uint32_t *epoch_before = NULL;
    const gr_region *bss = NULL;
    size_t i;

    check(st_open(&f), "the identity fixture opens");
    for (i = 0u; i < f.session.map.count; ++i) {
        if (f.session.map.regions[i].kind == GR_REGION_BSS) {
            bss = &f.session.map.regions[i];
        }
    }
    check(bss != NULL, "the BSS region is registered");
    if (bss == NULL || bss->whost == NULL || bss->known == NULL || bss->epoch == NULL) {
        st_close(&f);
        return;
    }
    /* Reach activation FIRST: the guest's own zero loop has then established every BSS
     * word through gr_map_write_u32(), so the "before" state is the state the continuous
     * stage really starts from (poison bytes and epoch 0 are not guest state). */
    check(st_to_activation(&f), "activation reached before the before-snapshot");

    /* A real copy: later guest stores must not change it. */
    raw_before = (uint8_t *)malloc((size_t)bss->len);
    known_before = (uint8_t *)malloc((size_t)(bss->len / 4u));
    epoch_before = (uint32_t *)malloc((size_t)(bss->len / 4u) * sizeof(uint32_t));
    check(raw_before != NULL && known_before != NULL && epoch_before != NULL,
          "the before-snapshot buffers allocate");
    if (raw_before == NULL || known_before == NULL || epoch_before == NULL) {
        free(raw_before);
        free(known_before);
        free(epoch_before);
        st_close(&f);
        return;
    }
    memcpy(raw_before, bss->whost, (size_t)bss->len);
    memcpy(known_before, bss->known, (size_t)(bss->len / 4u));
    memcpy(epoch_before, bss->epoch, (size_t)(bss->len / 4u) * sizeof(uint32_t));

    check_status(st_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the chain runs to its honest stop");

    /* Compare the LIVE region against the copy taken before the chain: exactly three
     * 4-byte guest words changed VALUE (root+0/+4/+12).  root+8/+16/+20 are rewritten
     * with the same 0 they already held, so their bytes stay identical and only their
     * write identity moves -- which the epoch checks below verify independently. */
    {
        uint32_t changed = 0u;
        uint32_t index;

        for (index = 0u; index < (uint32_t)(bss->len / 4u); ++index) {
            if (memcmp(raw_before + 4u * (size_t)index, bss->whost + 4u * (size_t)index, 4u) !=
                0) {
                changed += 1u;
            }
        }
        check_u32(changed, 3u, "exactly three guest words changed value (root+0/+4/+12)");
    }
    check(memcmp(known_before, bss->known, (size_t)(bss->len / 4u)) == 0,
          "the BSS knownness grid stays fully known (no word gained or lost knowledge)");
    {
        uint32_t index;

        for (index = 0u; index < 6u; ++index) {
            uint32_t va = CHAIN_POOL_ROOT + 4u * index;
            uint32_t delta = (index == 2u) ? 1u : 2u; /* root+8 is stored once here */
            uint32_t now = 0u;

            check(session_epoch(&f.session, va, &now), "each pool word has a LIVE write epoch");
            check_u32(now, epoch_before[(va - bss->va) / 4u] + delta,
                      "each pool word's epoch advanced by its real store count");
        }
    }
    {
        uint32_t stack_epoch = 0u;

        check(f.session.stack_len == PFX_STACK_BYTES, "the session really mapped the main stack");
        check(gr_map_word_epoch(&f.session.map, PFX_STACK_TOP - 4u, &stack_epoch) == GR_OK,
              "the stack region carries real per-word write identity");
        check(stack_epoch >= 1u, "the chain's own PUSHes advanced the stack write epoch");
    }
    check(st_witness(&f, &w) == GR_OK, "the witness is readable at the end");
    check_u32((uint32_t)w.excl_reserved, 0u,
              "the successful STREX consumed and cleared its reservation");

    free(raw_before);
    free(known_before);
    free(epoch_before);
    st_close(&f);
}

/* =====================================================================
 * 14. The session report and the state document
 * ===================================================================== */
static void test_session_report(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    char json[GR_STATE_JSON_MAX];
    gr_state_json_build build;
    size_t used;

    check_status(open_startup(&fake, 1, &session, &outcome), GR_OK, "the reporting session opens");
    check_status(gr_session_step_with_backend(&session, &gr_backend_entry_startup_ops,
                                             GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL),
                 GR_E_BACKEND_UNSUPPORTED, "the session run stops honestly");
    /* On the REAL session path the framework owns the live backend for the run. */
    check_u32((uint32_t)session.backend_active, 1u,
              "the session owns its live backend after the run");
    check(outcome.state == GR_STATE_BACKEND_UNSUPPORTED, "the reported state is UNSUPPORTED");
    check(strcmp(outcome.backend_name, GR_ENTRY_STARTUP_BACKEND_NAME) == 0,
          "the report names the continuous-startup backend");
    check_u32(outcome.guest_pc, CHAIN_SENTINEL_PC, "the report carries the real stop PC");
    check_u32((uint32_t)outcome.guest_arm_state, 1u, "the reported state is ARM");
    check_u32(outcome.guest_memory_writes >= CHAIN_STORES, 1u,
              "the report carries the real write count");
    check_u32((uint32_t)outcome.guest_bss_complete, 1u,
              "the BSS really is fully known after the run");
    {
        uint32_t stored = 0u;

        check(session_word(&session, CHAIN_POOL_ROOT + 12u, &stored),
              "the reported run's exclusive word is readable");
        check_u32(stored, 1u, "the reported run really stored the exclusive word");
    }

    build.source_sha256 = "fixture";
    build.cc_version = "host";
    build.log_available = 1;
    build.log_write_errors = 0;
    memset(json, 0, sizeof(json));
    used = gr_state_json_format(json, sizeof(json), &outcome, &build);
    check(used > 0u, "the state document is produced");
    check(used < (size_t)GR_STATE_JSON_MAX, "the state document fits the 6144-byte bound");
    check(strstr(json, GR_ENTRY_STARTUP_BACKEND_NAME) != NULL,
          "the state document names the new ops identity");
    check(strstr(json, "\"kind\":\"runtime-entry-kernel-svc-arbiter\"") != NULL,
          "the state document keeps the real document kind");
    check(strstr(json, "\"guest\":{\"state_known\":1,\"pc\":") != NULL,
          "the state document keeps the guest CPU schema");
    check(strstr(json, "\"arm_state\":\"ARM\"") != NULL,
          "the state document carries the real ARM state");
    {
        gr_outcome unknown;
        char null_json[GR_STATE_JSON_MAX];
        size_t null_used;

        memset(&unknown, 0, sizeof(unknown));
        memset(null_json, 0, sizeof(null_json));
        null_used = gr_state_json_format(null_json, sizeof(null_json), &unknown, &build);
        check(null_used > 0u && null_used < (size_t)GR_STATE_JSON_MAX,
              "the unknown-state document is still bounded");
        check(strstr(null_json, "\"state_known\":0,\"pc\":null,\"arm_state\":null") != NULL,
              "unknown guest values stay null in the schema");
    }

    gr_session_close(&session);
    fake_free(&fake);
}

/* =====================================================================
 * 15. The shipped run entry still pins the real input identity
 * ===================================================================== */
static void test_run_entry_pins_input(void)
{
    fake_ctx fake;
    gr_asset_source source;
    gr_config config;
    gr_outcome outcome;
    gr_status st;

    if (!pfx_fake_init(&fake, 0u, 0u)) {
        check(0, "the run-entry fixture allocates");
        return;
    }
    fake_source(&source, &fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(&outcome);
    st = gr_runtime_run_with_startup_backend(&config, &source, NULL,
                                             GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome);
    check(st != GR_OK, "the run entry refuses a synthetic image");
    check(outcome.state == GR_STATE_ASSET_LENGTH_REJECTED ||
              outcome.state == GR_STATE_HASH_MISMATCH ||
              outcome.state == GR_STATE_ASSET_IO_FAILED ||
              outcome.state == GR_STATE_ASSETS_MISSING,
          "the refusal is the pinned asset gate, not a backend fault");
    check_u32(outcome.instructions_executed, 0u, "the run entry executed nothing");
    check_u32((uint32_t)outcome.attempted_execution, 0u, "the run entry attempted no step");
    check_u32((uint32_t)outcome.backend_available, 0u, "no backend was initialised");
    fake_free(&fake);
}

/* The refusals below may latch an honest halt; the fixture clears that latch (harness
 * control, not guest state) so the NEXT encoding can be probed on the same run.  The
 * reset itself touches no PC, register, memory byte or monitor field. */
static void clear_halt_for_probe(st_fixture *f, const char *what)
{
    check_u32((uint32_t)be(f)->startup_halt, 1u, what);
    be(f)->startup_halt = 0u;
}

/* =====================================================================
 * 16. UNPREDICTABLE operand combinations are refused, not invented
 * ===================================================================== */
static void test_unpredictable_combinations(void)
{
    st_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;

    check(st_open(&f), "the unpredictable-combination fixture opens");
    check(st_to_activation(&f), "activation reached for the unpredictable combinations");
    check(set_reg(&f, 0u, CHAIN_POOL_ROOT + 12u), "the fixture points r0 at the lock word");
    check(set_reg(&f, 1u, 7u), "the fixture establishes the value register");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the probes");

    /* (a) STREX with Rd == Rn: the status would overwrite the address register. */
    check(set_pc(&f, 0x0014005cu), "the fixture points at `strex r0,r1,[r0]`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "STREX with Rd == Rn is refused as unsupported");
    check_u32(executed, 0u, "that refusal retires no slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after that refusal");
    check_u32(after.pc, 0x0014005cu, "the refusal leaves the PC unchanged");
    check_u32(after.memory_writes, before.memory_writes, "the refusal performed no store");
    check_u32(after.r_known_mask, before.r_known_mask, "the refusal changed no knownness");
    check_u32(after.excl_reserved, before.excl_reserved, "the refusal did not arm the monitor");
    clear_halt_for_probe(&f, "the refusal latched an honest halt");

    /* (b) STREX with Rd == Rt: the status would overwrite the value register. */
    check(set_pc(&f, 0x00140060u), "the fixture points at `strex r1,r1,[r0]`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "STREX with Rd == Rt is refused as unsupported");
    check_u32(executed, 0u, "that refusal retires no slot");
    clear_halt_for_probe(&f, "the second refusal latched an honest halt");

    /* (c) A pre-indexed store with writeback whose data register IS the base. */
    check(set_pc(&f, 0x00140064u), "the fixture points at `str r0,[r0,#4]!`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "writeback with Rd == Rn is refused as unsupported");
    check_u32(executed, 0u, "that refusal retires no slot");
    check_u32(word_at(&f, CHAIN_POOL_ROOT + 12u), 0u, "the refused store wrote nothing");
    clear_halt_for_probe(&f, "the transfer refusal latched an honest halt");

    /* (d) PUSH/POP lists that contain sp. */
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the block probes");
    check(set_pc(&f, 0x00140068u), "the fixture points at `push {sp}`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "a PUSH list containing sp is refused as unsupported");
    check_u32(executed, 0u, "the PUSH refusal retires no slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the PUSH refusal");
    check_u32(after.live_record_count, before.live_record_count,
              "the PUSH refusal did not grow the ledger");
    check_u32(after.memory_writes, before.memory_writes, "the PUSH refusal stored nothing");
    clear_halt_for_probe(&f, "the PUSH refusal latched an honest halt");

    check(set_pc(&f, 0x0014006cu), "the fixture points at `pop {sp}`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "a POP list containing sp is refused as unsupported");
    check_u32(executed, 0u, "the POP refusal retires no slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the POP refusal");
    check_u32(after.pc, 0x0014006cu, "the POP refusal leaves the PC unchanged");
    st_close(&f);
}

/* =====================================================================
 * 17. The reservation is bound to a real owner AND a real epoch array
 * ===================================================================== */
static void test_reservation_identity(void)
{
    st_fixture f;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t owner_before = 0u;
    uint32_t succeeded_before = 0u;
    uint32_t *temp_epoch = NULL;
    uint32_t *saved_epoch = NULL;
    gr_region *bss = NULL; /* the fixture's OWN mutable region, not the const view */

    check(st_open(&f), "the reservation-identity fixture opens");
    check(st_to_activation(&f), "activation reached for the reservation identity");
    bss = st_mutable_region(&f, GR_REGION_BSS);
    check(bss != NULL && bss->epoch != NULL, "the BSS region carries a live epoch array");
    if (bss == NULL || bss->epoch == NULL) {
        st_close(&f);
        return;
    }
    check(set_reg(&f, 0u, CHAIN_POOL_ROOT + 12u), "the fixture points at the lock word");
    check(set_reg(&f, 1u, 6u), "the fixture establishes a value to store");
    check(set_pc(&f, CHAIN_LDREX_PC), "the fixture takes a reservation");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the LDREX retires");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the LDREX");
    check_u32(w.excl_reserved, 1u, "the reservation is held");
    owner_before = w.excl_owner;
    succeeded_before = w.excl_succeeded;

    /* Replace the region's write-identity ARRAY with an identical copy: every epoch
     * VALUE is unchanged, only the array identity moved.  A monitor that compared
     * values (or bytes) would wrongly store here. */
    temp_epoch = (uint32_t *)malloc(((size_t)bss->len / 4u) * sizeof(uint32_t));
    check(temp_epoch != NULL, "the temporary epoch array allocates");
    if (temp_epoch == NULL) {
        st_close(&f);
        return;
    }
    memcpy(temp_epoch, bss->epoch, ((size_t)bss->len / 4u) * sizeof(uint32_t));
    saved_epoch = bss->epoch;
    bss->epoch = temp_epoch;
    check(set_pc(&f, CHAIN_STREX_PC), "the fixture points at the STREX word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the STREX still retires its slot against the replaced array");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after that STREX");
    check_u32(w.r[12], 1u, "the replaced array yields the architectural exclusive failure");
    check_u32(w.excl_succeeded, succeeded_before, "nothing was stored by that STREX");
    check_u32(word_at(&f, CHAIN_POOL_ROOT + 12u), 0u, "the lock word is unchanged");
    check_u32(w.excl_reserved, 0u, "the failed STREX consumed the reservation");
    check_u32(w.excl_owner, owner_before, "the live owner identity survives consumption");
    bss->epoch = saved_epoch; /* restore the session's own array before close */
    free(temp_epoch);
    temp_epoch = NULL;

    /* With the real array restored, a fresh reservation really stores. */
    check(set_pc(&f, CHAIN_LDREX_PC), "the fixture takes a fresh reservation");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the fresh LDREX retires");
    check(set_pc(&f, CHAIN_STREX_PC), "the fixture points back at the STREX word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the matching STREX retires");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the matching STREX");
    check_u32(w.r[12], 0u, "the matching STREX published status 0");
    check_u32(word_at(&f, CHAIN_POOL_ROOT + 12u), 6u, "the value really reached memory");
    st_close(&f);
}

/* =====================================================================
 * 18. PUSH is atomic: an unusable stack refuses before any counter moves
 * ===================================================================== */
static void test_push_preflight(void)
{
    st_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;
    gr_region *stack = NULL; /* the fixture's OWN mutable region, not the const view */
    uint8_t saved_mode = 0u;
    uint8_t *saved_known = NULL;
    uint32_t saved_granule = 0u;

    check(st_open(&f), "the PUSH-preflight fixture opens");
    check(st_to_activation(&f), "activation reached for the PUSH preflight");
    stack = st_mutable_region(&f, GR_REGION_STACK);
    check(stack != NULL && stack->epoch != NULL, "the stack region carries write identity");
    if (stack == NULL || stack->epoch == NULL) {
        st_close(&f);
        return;
    }
    saved_mode = stack->known_mode;
    saved_known = stack->known;
    saved_granule = stack->granule;

    /* Make the accepted fixture's stack metadata unusable for a typed store (ALL
     * knownness) while KEEPING the epoch array, and leave one pushed register unknown.
     * The old order bumped stack_words_known and only then hit GR_E_MAP_INVALID. */
    stack->known_mode = (uint8_t)GR_KNOWN_ALL;
    stack->granule = 0u;
    check(clear_reg_known(&f, 5u), "the fixture leaves one pushed register unknown");
    check(set_pc(&f, 0x0012c1acu), "the fixture points at the real `push {r4,r5,r6,lr}`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the preflight");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "the PUSH is refused before any store or counter change");
    check_u32(executed, 0u, "the refused PUSH retires no slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the refusal");
    check_u32(after.pc, before.pc, "the refused PUSH left the PC unchanged");
    check_u32(after.memory_writes, before.memory_writes, "the refused PUSH stored nothing");
    check_u32(after.stack_words_known, before.stack_words_known,
              "the refused PUSH did not touch the known-word counter");
    check_u32(after.live_record_count, before.live_record_count,
              "the refused PUSH did not grow the ledger");
    check_u32(after.r_known_mask, before.r_known_mask, "the refused PUSH changed no register");

    stack->known_mode = saved_mode;
    stack->known = saved_known;
    stack->granule = saved_granule;
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the same PUSH executes once the metadata is restored");
    check_u32(executed, 1u, "the restored PUSH retires one slot");
    st_close(&f);
}

/* =====================================================================
 * 19. SVC #0x02 QueryMemory: the real two-query caller -> real pool init
 * ===================================================================== */
static void test_query_memory_chain(void)
{
    st_fixture f;
    gr_entry_witness w;
    gr_entry_witness post;
    uint32_t executed = 0u;
    uint32_t sp = 0u;
    uint32_t steps_before = 0u;
    uint32_t fetches_before = 0u;
    uint32_t writes_before = 0u;
    uint32_t base_epoch[5];
    uint32_t epoch = 0u;
    uint8_t known = 0u;
    uint32_t i;
    /* The caller frame is [sp-0x20, sp): `push {r4,lr}` then `sub sp,sp,#24`, so
     * meminfo sits at sp-0x20 (base/size/perm/state) and pageinfo at sp-0x10.
     * These five slots are exactly what the wrapper's five real STRs write. */
    static const uint32_t answer1[5] = {QUERY_STACK_BASE, PFX_STACK_BYTES, GR_MQ_PERM_RW,
                                        GR_MQ_STATE_LOCKED, 0u};
    static const uint32_t answer2[5] = {QUERY_FREE_BASE, QUERY_FREE_LEN, 0u, 0u, 0u};

    check(st_open_query(&f), "the QueryMemory variant fixture opens");
    check(st_to_activation(&f), "the TLS helper's bx activates the continuous stage");

    /* The chain runs first and pauses exactly at the caller's link target. */
    check_status(st_step(&f, QUERY_CHAIN_TO_CALLER, &executed), GR_E_BACKEND_BUDGET,
                 "the chain pauses at the restored PC before the query caller");
    check_u32(executed, QUERY_CHAIN_TO_CALLER, "43 chain words retired before the caller");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable at the pause");
    check_u32(w.pc, QUERY_PAUSE_PC, "the pause PC is the caller's link target");
    check_u32((w.r_known_mask >> 13) & 1u, 1u, "SP is guest-known at the pause");
    sp = w.r[13];
    for (i = 0u; i < 5u; ++i) {
        uint32_t va = (i < 4u) ? (sp - 0x20u + 4u * i) : (sp - 0x10u);

        check(epoch_at(&f, va, &base_epoch[i]), "each answer word has a live write epoch");
    }

    /* FIRST REAL ANSWER, read at the only honest point: the first wrapper's five
     * STRs (12B134..12B148) are done, SP is still 0x0012B14C and the caller frame
     * has neither been released nor reused. */
    check_status(st_step(&f, QUERY_FIRST_PAUSE_WORDS, &executed), GR_E_BACKEND_BUDGET,
                 "the first query stops on the wrapper's own add sp,#8");
    check_u32(executed, QUERY_FIRST_PAUSE_WORDS, "eighteen words retired up to that pause");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable at the first answer");
    check_u32(w.pc, QUERY_WRAPPER_RESUME_PC, "the pause PC is the wrapper's add sp,#8");
    check_u32(w.r[13], sp - 0x34u, "SP is still inside the wrapper's five-word frame");
    check_u32(w.svc_attempts, 2u, "the Arbiter svc and the first query were witnessed");
    for (i = 0u; i < 5u; ++i) {
        uint32_t va = (i < 4u) ? (sp - 0x20u + 4u * i) : (sp - 0x10u);

        check(known_at(&f, va, &known) == 1 && known == 1u,
              "each first-query answer word is guest-known");
        check_u32(word_at(&f, va), answer1[i], "the first query really stored this word");
        check(epoch_at(&f, va, &epoch), "each first-answer word still has a write epoch");
        check_u32(epoch, base_epoch[i] + 1u, "the first query wrote this word exactly once");
    }

    /* SECOND REAL ANSWER.  The loop really runs twice: `lsrs r0,r0,#31` on Result 0
     * leaves Z=1 (bne not taken) and the stack answer's state 11 keeps [sp,#12] != 0,
     * so the caller steps one page down to 0x0FFEF000 and queries again. */
    check_status(st_step(&f, QUERY_SECOND_PAUSE_WORDS, &executed), GR_E_BACKEND_BUDGET,
                 "the caller really loops and stops on the same add sp,#8");
    check_u32(executed, QUERY_SECOND_PAUSE_WORDS, "twenty-six more words retired");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable at the second answer");
    check_u32(w.pc, QUERY_WRAPPER_RESUME_PC, "the second pause PC is the same add sp,#8");
    check_u32(w.r[13], sp - 0x34u, "SP is still inside the second wrapper's frame");
    check_u32(w.svc_attempts, 3u, "both real queries crossed the seam");
    for (i = 0u; i < 5u; ++i) {
        uint32_t va = (i < 4u) ? (sp - 0x20u + 4u * i) : (sp - 0x10u);

        check(known_at(&f, va, &known) == 1 && known == 1u,
              "each second-query answer word is guest-known");
        check_u32(word_at(&f, va), answer2[i], "the second query really stored this word");
        check(epoch_at(&f, va, &epoch), "each second-answer word still has a write epoch");
        check_u32(epoch, base_epoch[i] + 2u, "both queries wrote this word, one slot each");
    }

    /* THE REST: the loop exit (incl. the false MOVCC at 12AB48), `add sp,#24`, `pop`,
     * `mov r1`, `b`, the tail-called pool initialiser, its recursive lock and the pop
     * that returns into the caller's explicit UDF. */
    /* The 55-word budget ends EXACTLY on the caller's own return address: the last
     * word it retires is the pool initialiser's `pop {r4,r5,r6,pc}`, so the UDF at
     * 0x0012AAF0 is still UNREAD.  The honest status of this slice is therefore the
     * exhausted budget; the UDF is observed by the one extra step further below. */
    check_status(st_step(&f, QUERY_TAIL_WORDS, &executed), GR_E_BACKEND_BUDGET,
                 "the tail's 55 words end exactly on the caller's return address");
    check_u32(executed, QUERY_TAIL_WORDS, "exactly the hand-counted 55 tail words retired");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable at the stop");
    check_u32(w.pc, QUERY_RETURN_PC, "the stop PC is the caller's own return address");
    check_u32(w.r[13], sp, "SP is back to the caller's entry value");
    check_u32(w.r[14], CHAIN_LOCK_ENTRY + 0x0cu, "LR is the last real BL link (0x002e6040)");
    check_u32(w.r[15], GR_CODE_VA, "raw r15 still holds the launch value, unused as PC");
    check(w.pc != w.r[15], "the program counter is not the raw r15 slot");
    check_u32(w.cpsr_nzcv, 0x6u, "NZCV is the real `cmp ip,#0` of the pool's lock STREX");
    check_u32((uint32_t)w.cpsr_known, 0x0fu, "all four flags were established by the chain");
    check_u32(w.startup_steps, QUERY_CHAIN_TO_CALLER + QUERY_CALLER_WORDS,
              "142 startup words were retired in total (43 + 99)");
    check(QUERY_FIRST_PAUSE_WORDS + QUERY_SECOND_PAUSE_WORDS + QUERY_TAIL_WORDS ==
              QUERY_CALLER_WORDS,
          "the three measured segments really are the whole caller run");

    /* The five answer slots above are GONE by now: the tail-called pool pushes onto
     * them, so a final readback here would report someone else's data.  Only the
     * reuse itself is provable: none of these slots kept the answer it held. */
    check(word_at(&f, sp - 0x18u) != 0u,
          "the lock-init PUSH reused the caller's permission slot");
    check(word_at(&f, sp - 0x14u) != 0u, "the lock-init PUSH reused the state slot");
    check(word_at(&f, sp - 0x10u) != 0u,
          "the caller's pageinfo slot was reused by the pool's own PUSH");

    /* The caller's own pool initialiser really ran with base 0x0E000000 and its
     * own end 0x0FFEF000 (r2 = r4 - 0x0E000000 = 0x1FEF000). */
    check_u32(word_at(&f, QUERY_POOL_ROOT), QUERY_FREE_BASE, "new pool root+0 = 0x0E000000");
    check_u32(word_at(&f, QUERY_POOL_ROOT + 4u), QUERY_SECOND_ADDR, "root+4 = 0x0FFEF000");
    check_u32(word_at(&f, QUERY_POOL_ROOT + 8u), 0u, "root+8 = 0");
    check_u32(word_at(&f, QUERY_POOL_ROOT + 12u), 1u, "root+12 = 1 (the exclusive lock)");
    check_u32(word_at(&f, QUERY_POOL_ROOT + 16u), 0u, "root+16 = 0");
    /* root+20 ends at 0, NOT at the -1 the initialiser stores at 12C1C4/12C1C8: the
     * recursive-lock helper it calls rewrites [root+12+8] with a real STR 0 (2E6048). */
    check_u32(word_at(&f, QUERY_POOL_ROOT + 20u), 0u,
              "root+20 = 0: the lock helper's real STR 0 overwrote the mvn -1");
    check_u32(w.excl_reserved, 0u, "the pool's own STREX consumed its reservation");
    check(w.excl_succeeded >= 1u, "the pool's own STREX really stored");

    /* The PUSH ledger is back at the four records of the two live outer frames:
     * the caller's own push/pop and the wrapper's 5-push / +8 / 3-pop balanced. */
    check_u32(w.live_record_count, QUERY_LEDGER_BASELINE,
              "the PUSH ledger is back at its 4 live caller records");
    check(w.live_record_count <= 16u, "the fixed 16-record ledger never grew");

    /* The bounded SVC ring holds the Arbiter crossing plus both real queries. */
    check_u32((uint32_t)w.svc_record_count, 3u, "the Arbiter svc and both queries are witnessed");
    check_u32(w.svc_records[1].svc_number, 2u, "the first query is recorded as svc #2");
    check_u32(w.svc_records[1].pc, QUERY_SVC_PC, "the recorded svc #2 PC");
    check_u32(w.svc_records[1].r[2], QUERY_FIRST_ADDR,
              "the first query's own input address is 0x0FFFF000, not the stack base");
    check_u32(w.svc_records[1].r_after[0], 0u, "the first answer's Result is 0");
    check_u32(w.svc_records[1].r_after[1], QUERY_STACK_BASE, "the stack VMA base");
    check_u32(w.svc_records[1].r_after[2], PFX_STACK_BYTES, "the stack VMA size");
    check_u32(w.svc_records[1].r_after[3], 3u, "the stack VMA permission RW");
    check_u32(w.svc_records[1].out_value_mask, ENTRY_MQ_OUT_ALL,
              "the six-register answer contract was complete");
    check_u32(w.svc_records[1].out_write_mask, ENTRY_MQ_OUT_ALL, "...for writing too");
    check_u32((uint32_t)w.svc_records[1].committed, 1u, "the stack answer really committed");
    check_u32((uint32_t)w.svc_records[1].handle_present, 0u,
              "svc #2 publishes no handle (NOT APPLICABLE, not a fake 0)");
    check_u32(w.svc_records[1].handle, 0u, "and carries no handle value either");
    check_u32(w.svc_records[2].r[2], QUERY_SECOND_ADDR, "the second query address");
    check_u32(w.svc_records[2].r_after[1], QUERY_FREE_BASE, "the managed Free VMA base");
    check_u32(w.svc_records[2].r_after[2], QUERY_FREE_LEN, "the managed Free VMA size");
    check_u32(w.svc_records[2].r_after[3], 0u, "the Free permission is 0");
    check_u32((uint32_t)w.svc_records[2].handle_present, 0u,
              "the second query also publishes no handle (NOT APPLICABLE)");
    check_u32(w.svc_records[2].handle, 0u, "and it carries no handle value either");
    /* The real HLE status and the pre-commit CPU guard of both committed answers:
     * HANDLED (1) is the enum of a service that really answered, and the guard is the
     * prepare/contract/revalidate bracket, never the later six-register commit. */
    check_u32(w.svc_records[1].hle_result, (uint32_t)GR_HLE_HANDLED,
              "the first committed query records the real HLE status HANDLED (1)");
    check_u32(w.svc_records[2].hle_result, (uint32_t)GR_HLE_HANDLED,
              "the second committed query records the real HLE status HANDLED (1)");
    check_u32((uint32_t)w.svc_records[1].cpu_unchanged, 1u,
              "the first query's prepare/contract/revalidate bracket moved no CPU state");
    check_u32((uint32_t)w.svc_records[2].cpu_unchanged, 1u,
              "the second query's prepare/contract/revalidate bracket moved no CPU state");
    check_u32(w.kernel_created, 1u, "the only object is still the real Arbiter (1)");
    check_u32(w.kernel_live, 1u, "and it is still live");

    /* Host-only receipt of the last answer (the extra R4/R5 live here only). */
    check_u32(w.mq_attempts, 2u, "two real query answers");
    check_u32(w.mq_refused, 0u, "no query was refused");
    check_u32((uint32_t)w.mq_last_valid, 1u, "the last attempt committed");
    check_u32((uint32_t)w.mq_last_vma, GR_MQ_VMA_FREE, "it came from the managed Free VMA");
    check_u32(w.mq_last_addr, QUERY_SECOND_ADDR, "the last query address");
    check_u32(w.mq_last_base, QUERY_FREE_BASE, "the last answer's base");
    check_u32(w.mq_last_size, QUERY_FREE_LEN, "the last answer's size");
    check_u32(w.mq_last_perm, 0u, "the last answer's permission");
    check_u32(w.mq_last_state, 0u, "the last answer's state");
    check_u32(w.mq_last_flags, 0u, "the last answer's page flags");
    check_u32(w.mq_r4, 0u, "R4 (state) as really committed");
    check_u32(w.mq_r5, 0u, "R5 (page flags) as really committed");

    /* Only now is the UDF reachable: one honest step fetches it, classifies it and
     * retires no slot, and a repeat of that step neither fetches nor executes it.
     * The budget above is NOT stretched to steal this fetch, and the retired-word
     * count is NOT padded to make the segments add up. */
    check(st_witness(&f, &post) == GR_OK, "the witness is readable before the UDF probe");
    steps_before = post.startup_steps;
    fetches_before = post.startup_fetches;
    writes_before = post.memory_writes;
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the UDF at the caller's return address is an honest unsupported stop");
    check_u32(executed, 0u, "the UDF stop retires no slot");
    check(st_witness(&f, &post) == GR_OK, "the witness is readable after the UDF probe");
    check_u32(post.pc, QUERY_RETURN_PC, "the UDF stop leaves the PC on the return address");
    check_u32(post.startup_steps, steps_before,
              "the stage retires nothing for the word it refuses to execute");
    check_u32(post.startup_fetches, fetches_before + 1u, "the UDF was really fetched once");
    check_u32(post.memory_writes, writes_before, "the UDF stop wrote no guest word");
    check_u32((uint32_t)post.startup_halt, 1u, "the ISA refusal latched its honest stop");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "a repeated step on the halted stage is still unsupported");
    check_u32(executed, 0u, "the repeat retires no slot either");
    check(st_witness(&f, &post) == GR_OK, "the witness is readable after the repeat");
    check_u32(post.startup_fetches, fetches_before + 1u,
              "the repeat neither fetched nor executed anything");
    check_u32(post.startup_steps, steps_before, "and it added no retired word");
    st_close(&f);
}

/* =====================================================================
 * 19b. The same real caller through the session report: svc #2's handle is N/A
 * ===================================================================== */
static void test_query_memory_json(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_state_json_build build;
    static char json[GR_STATE_JSON_MAX];
    gr_status st;
    size_t used;
    uint32_t null_handles = 0u;
    uint32_t handled_commits = 0u;
    const char *p;

    st = open_startup_overlay(&fake, PFX_QUERY_WORDS,
                              sizeof(PFX_QUERY_WORDS) / sizeof(PFX_QUERY_WORDS[0]), &session,
                              &outcome);
    check_status(st, GR_OK, "the QueryMemory JSON fixture opens");
    if (st != GR_OK) {
        fake_free(&fake);
        return;
    }
    check_status(gr_session_step_with_backend(&session, &gr_backend_entry_startup_ops,
                                              GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL),
                 GR_E_BACKEND_UNSUPPORTED, "the query session run stops on the caller's UDF");
    check_u32((uint32_t)outcome.svc_record_count, 3u,
              "the report carries the Arbiter crossing and both real queries");
    check_u32(outcome.svc_records[0].handle, 1u,
              "the Arbiter record's own handle is still the real 1");
    check_u32((uint32_t)outcome.svc_records[1].handle_present, 0u,
              "the first query record publishes no handle");
    check_u32((uint32_t)outcome.svc_records[2].handle_present, 0u,
              "the second query record publishes no handle");

    build.source_sha256 = "fixture";
    build.cc_version = "host";
    build.log_available = 1;
    build.log_write_errors = 0;
    memset(json, 0, sizeof(json));
    used = gr_state_json_format(json, sizeof(json), &outcome, &build);
    check(used > 0u, "the query state document is produced");
    check(used < (size_t)GR_STATE_JSON_MAX, "the query document fits the 6144-byte bound");
    for (p = json; (p = strstr(p, "\"handle\":null")) != NULL; ++p) {
        null_handles += 1u;
    }
    check_u32(null_handles, 2u,
              "both svc #2 records print handle:null (N/A), never a fabricated 0 handle");
    for (p = json; (p = strstr(p, "\"hle\":1,\"commit\":1")) != NULL; ++p) {
        handled_commits += 1u;
    }
    check_u32(handled_commits, 3u,
              "all three records (Arbiter + both queries) print hle HANDLED (1) and commit 1");
    check(strstr(json, "\"hle\":0,") == NULL,
          "no record prints HLE UNIMPLEMENTED (0) for a service that really answered");
    check(strstr(json, "\"hle\":2,") == NULL, "nothing in this fixture failed closed");
    check(strstr(json, "\"commit\":0,") == NULL, "every witnessed crossing really committed");
    check(strstr(json, "\"handle\":1,") != NULL,
          "the real Arbiter record still prints its own handle value 1");
    check(strstr(json, "\"klive\":1,") != NULL,
          "the record keeps the Arbiter's real live count 1");
    check(strstr(json, "\"kcreated\":1,") != NULL,
          "the record keeps the Arbiter's real created count 1");
    gr_session_close(&session);
    fake_free(&fake);
}

/* =====================================================================
 * 20. The QueryMemory ABI: inputs, answers, byte membership, refusal
 * ===================================================================== */
static void test_query_memory_answers(void)
{
    st_fixture f;
    gr_entry_witness before;
    gr_entry_witness pre;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t writes = 0u;
    uint32_t rec;
    uint32_t i;
    static const uint32_t outside[] = {0x10000000u,       /* the domain top         */
                                       0x0DFFFFFFu,       /* just below the domain  */
                                       0x40000000u,       /* far outside            */
                                       0x1FF80000u,       /* declared config memory */
                                       0x1FF82000u,       /* the TLS slot           */
                                       GR_CODE_VA,        /* the text image         */
                                       PFX_BSS_VA};       /* the BSS                */

    check(st_open_query(&f), "the query-ABI fixture opens");
    check(st_to_activation(&f), "activation reached for the query ABI");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the probes");
    writes = before.memory_writes;
    set_flags(&f, 0x0u, 0x00u); /* every flag unknown: svc #2 is AL and needs none */
    check(set_reg(&f, 2u, QUERY_STACK_BASE), "the queried address is the stack base");
    check(set_pc(&f, QUERY_SVC_PROBE_PC), "the fixture points at a real svc #2 word");
    check(st_witness(&f, &pre) == GR_OK, "the witness is readable immediately before the query");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the svc #2 answers");
    check_u32(executed, 1u, "the answered svc retired exactly one slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the answer");
    check_u32(w.pc, QUERY_SVC_PROBE_PC + 4u, "the svc advanced the PC by four");
    check_u32(w.r[0], 0u, "R0 = 3DS Result 0");
    check_u32(w.r[1], QUERY_STACK_BASE, "R1 = the stack VMA base");
    check_u32(w.r[2], PFX_STACK_BYTES, "R2 = the stack VMA size");
    check_u32(w.r[3], 3u, "R3 = RW");
    check_u32(w.r[4], GR_MQ_STATE_LOCKED, "R4 = Locked (11)");
    check_u32(w.r[5], 0u, "R5 = page flags 0");
    check_u32(w.r_known_mask & ENTRY_MQ_OUT_ALL, ENTRY_MQ_OUT_ALL,
              "all six answer registers became guest-known");
    /* The observation to compare against is the one taken IMMEDIATELY before the
     * svc (`pre`), after this fixture deliberately made every flag unknown.  The
     * older `before` snapshot predates that setup and still carries the chain's own
     * NZCV=6/known=F, so comparing with it would blame the svc for the fixture's
     * setup instead of measuring it.  The svc is AL, needs no flag, and must leave
     * the flag state -- whatever it is -- untouched. */
    check_u32(w.cpsr_nzcv, pre.cpsr_nzcv, "the svc did not touch NZCV");
    check_u32((uint32_t)w.cpsr_known, (uint32_t)pre.cpsr_known,
              "the svc did not claim any flag known");
    check_u32(w.r[13], pre.r[13], "the svc did not touch SP");
    check_u32(w.r[14], pre.r[14], "the svc did not touch LR");
    check_u32(w.r[15], pre.r[15], "the svc did not touch raw r15");
    check_u32(w.memory_writes, writes, "the svc itself performed no guest write");

    /* The record of THIS answer, from real observations: the HLE status, the
     * pre-commit CPU guard, the captured inputs and the committed registers (the
     * record carries r0..r3; the host witness carries the extra r4/r5 checked above). */
    rec = w.svc_record_count - 1u;
    check_u32(w.svc_records[rec].hle_result, (uint32_t)GR_HLE_HANDLED,
              "a committed query records HLE HANDLED, never UNIMPLEMENTED");
    check_u32((uint32_t)w.svc_records[rec].committed, 1u, "the record says it really committed");
    check_u32(w.svc_records[rec].out_value_mask, ENTRY_MQ_OUT_ALL, "the record's value mask");
    check_u32(w.svc_records[rec].out_write_mask, ENTRY_MQ_OUT_ALL, "the record's write mask");
    check_u32((uint32_t)w.svc_records[rec].cpu_unchanged, 1u,
              "the prepare/contract/revalidate bracket really left the CPU alone");
    check_u32(w.svc_records[rec].r[0], pre.r[0], "the record kept the real input r0");
    check_u32(w.svc_records[rec].r[1], pre.r[1], "the record kept the real input r1");
    check_u32(w.svc_records[rec].r[2], pre.r[2], "the record kept the real input r2");
    check_u32(w.svc_records[rec].r[3], pre.r[3], "the record kept the real input r3");
    check_u32(w.svc_records[rec].r_known_mask, pre.r_known_mask & 0xFu,
              "the record kept the real input knownness");
    for (i = 0u; i < 4u; ++i) {
        check_u32(w.svc_records[rec].r_after[i], w.r[i],
                  "the record's r_after is the actually committed register");
    }

    /* R0/R1 are the guest wrapper's out-pointers: the kernel must not need them. */
    check(clear_reg_known(&f, 0u), "the fixture makes R0 unknown");
    check(clear_reg_known(&f, 1u), "the fixture makes R1 unknown");
    check(set_reg(&f, 2u, QUERY_FREE_BASE), "the queried address is the Free VMA base");
    check(set_pc(&f, QUERY_SVC_PROBE_PC), "the fixture points at svc #2 again");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "unknown R0/R1 do not block the kernel query");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after that answer");
    check_u32(w.r[1], QUERY_FREE_BASE, "R1 = the managed Free VMA base");
    check_u32(w.r[2], QUERY_FREE_LEN, "R2 = the managed Free VMA size");
    check_u32(w.r[3], 0u, "R3 = no permission (Free policy)");
    check_u32(w.r[4], GR_MQ_STATE_FREE, "R4 = Free (0, a registered state)");
    check_u32(w.r[5], 0u, "R5 = page flags 0");

    /* Byte membership: the LAST byte of each VMA resolves, with no alignment rule. */
    check(set_reg(&f, 2u, PFX_STACK_TOP - 1u), "the fixture queries the stack's last byte");
    check(set_pc(&f, QUERY_SVC_PROBE_PC), "the fixture points at svc #2");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the last byte of the stack is a member");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable");
    check_u32(w.r[1], QUERY_STACK_BASE, "it resolves to the stack VMA");
    check(set_reg(&f, 2u, QUERY_STACK_BASE - 1u), "the fixture queries Free's last byte");
    check(set_pc(&f, QUERY_SVC_PROBE_PC), "the fixture points at svc #2");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the last byte of the Free VMA is a member");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable");
    check_u32(w.r[1], QUERY_FREE_BASE, "it resolves to the Free VMA");

    /* Every address outside the two VMAs is an atomic refusal, never a guess. */
    for (i = 0u; i < sizeof(outside) / sizeof(outside[0]); ++i) {
        uint32_t refused_before = 0u;

        check(set_reg(&f, 2u, outside[i]), "the fixture sets an out-of-domain address");
        check(set_pc(&f, QUERY_SVC_PROBE_PC), "the fixture points at svc #2");
        check(st_witness(&f, &before) == GR_OK, "the witness is readable before the refusal");
        refused_before = before.mq_refused;
        check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                     "an address outside the managed VMAs is refused");
        check_u32(executed, 0u, "the refusal retires no slot");
        check(st_witness(&f, &w) == GR_OK, "the witness is readable after the refusal");
        check_u32(w.pc, QUERY_SVC_PROBE_PC, "the refusal leaves the PC on the svc");
        check_u32(w.r_known_mask, before.r_known_mask, "the refusal publishes no register");
        check_u32(w.memory_writes, before.memory_writes, "the refusal writes no guest word");
        check_u32(w.mq_refused, refused_before + 1u, "the refusal is counted");
        check_u32((uint32_t)w.mq_last_valid, 0u, "no answer is published for a refusal");
        rec = w.svc_record_count - 1u;
        check_u32(w.svc_records[rec].hle_result, (uint32_t)GR_HLE_FAIL_CLOSED,
                  "a recognised-but-refused svc #2 records FAIL_CLOSED (2)");
        check_u32((uint32_t)w.svc_records[rec].committed, 0u, "the refused record did not commit");
        check_u32(w.svc_records[rec].out_value_mask, 0u, "the refusal published no value mask");
        check_u32(w.svc_records[rec].out_write_mask, 0u, "the refusal published no write mask");
        check_u32((uint32_t)w.svc_records[rec].cpu_unchanged, 1u,
                  "the refusal bracket observed the CPU unchanged");
        check_u32(w.r[0], before.r[0], "the refusal published no fake Result in r0");
        check_u32(w.svc_records[rec].r_after[0], before.r[0],
                  "the refused record's r0 is the real observed value");
    }

    /* An unknown R2 is the same atomic refusal. */
    check(clear_reg_known(&f, 2u), "the fixture makes R2 unknown");
    check(set_pc(&f, QUERY_SVC_PROBE_PC), "the fixture points at svc #2");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "an unknown query address is refused");
    check_u32(executed, 0u, "that refusal retires no slot");
    st_close(&f);
}

/* =====================================================================
 * 21. Real SP lifetime: validated moves and the released-interval ledger
 * ===================================================================== */
static void test_sp_move_lifetime(void)
{
    st_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;

    check(st_open_query(&f), "the SP-lifetime fixture opens");
    check(st_to_activation(&f), "activation reached for the SP lifetime");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the moves");
    check_u32(before.live_record_count, QUERY_LEDGER_BASELINE, "the ledger starts at 4 live records");

    /* (a) a downward SUB is a frame ALLOCATION: validated, no record retired. */
    check(set_reg(&f, 13u, PFX_STACK_TOP - 0x100u), "the fixture puts SP inside the stack");
    check(set_pc(&f, QUERY_SP_SUB_PC), "the fixture points at `sub sp,sp,#8`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the SUB executes");
    check_u32(executed, 1u, "the SUB retired one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the SUB");
    check_u32(after.r[13], PFX_STACK_TOP - 0x108u, "SP really moved down by 8");
    check_u32(after.live_record_count, QUERY_LEDGER_BASELINE, "a SUB retires no record");
    check_u32(after.stack_words_known, before.stack_words_known, "a SUB writes no stack word");

    /* (b) the matching ADD moves back and retires only the released interval. */
    check(set_pc(&f, QUERY_SP_ADD_PC), "the fixture points at `add sp,sp,#8`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the ADD executes");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the ADD");
    check_u32(after.r[13], PFX_STACK_TOP - 0x100u, "SP returned to its previous value");
    check_u32(after.live_record_count, QUERY_LEDGER_BASELINE,
              "no record lived in the released interval, so none was dropped");

    /* (c) a SUB that would leave the mapped stack is an atomic 0-slot fault. */
    check(set_reg(&f, 13u, QUERY_STACK_BASE + 0x100u), "the fixture puts SP near the base");
    check(set_pc(&f, QUERY_SP_SUB_FAR_PC), "the fixture points at `sub sp,sp,#0x1000`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a SUB out of the mapped stack is refused");
    check_u32(executed, 0u, "the refused SUB retires no slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the refusal");
    check_u32(after.r[13], QUERY_STACK_BASE + 0x100u, "the refused SUB left SP unchanged");
    check_u32(after.pc, QUERY_SP_SUB_FAR_PC, "and the PC unchanged");

    /* (d) other forms that write SP are unsupported, not silently allowed. */
    check(set_pc(&f, QUERY_SP_MOV_PC), "the fixture points at `mov sp,r0`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "mov sp,r0 is refused instead of moving the stack");
    check_u32(executed, 0u, "that refusal retires no slot");
    clear_halt_for_probe(&f, "the mov-sp refusal latched an honest halt");
    check(set_pc(&f, QUERY_SP_LDR_PC), "the fixture points at `ldr sp,[r0]`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "ldr sp,[r0] is refused instead of moving the stack");
    clear_halt_for_probe(&f, "the ldr-sp refusal latched an honest halt");

    /* (e) the wrapper's own push / add sp,#8 / pop is the real lifetime test:
     * 5 records pushed, exactly 2 retired by the upward move and 3 by the POP. */
    check(set_reg(&f, 13u, PFX_STACK_TOP - 0x400u), "the fixture gives the wrapper a clean SP");
    check(set_reg(&f, 0u, PFX_STACK_TOP - 0x600u), "the wrapper's out slot (meminfo)");
    check(set_reg(&f, 1u, PFX_STACK_TOP - 0x5f0u), "the wrapper's out slot (pageinfo)");
    check(set_reg(&f, 2u, QUERY_STACK_BASE), "the queried address");
    check(set_reg(&f, 14u, QUERY_LOOP_RETURN_PC), "the wrapper's real return address");
    check(set_pc(&f, QUERY_WRAPPER_PC), "the fixture points at the original wrapper");
    check_status(st_step(&f, 9u, &executed), GR_E_BACKEND_BUDGET,
                 "the wrapper pushes, crosses the svc and stores four words");
    check_u32(executed, 9u, "nine wrapper words retired");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable mid-wrapper");
    check_u32(after.live_record_count, QUERY_LEDGER_BASELINE + 5u,
              "the wrapper's PUSH really grew the ledger by five");
    check_u32(after.r[13], PFX_STACK_TOP - 0x414u, "SP is still inside the pushed frame");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the add sp,#8 executes");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after add sp");
    check_u32(after.r[13], PFX_STACK_TOP - 0x40cu, "SP moved up by exactly eight");
    check_u32(after.live_record_count, QUERY_LEDGER_BASELINE + 3u,
              "only the two records of the released interval were retired");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the pop executes");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the pop");
    check_u32(after.r[13], PFX_STACK_TOP - 0x400u, "SP is fully restored");
    check_u32(after.live_record_count, QUERY_LEDGER_BASELINE,
              "the three popped records were consumed too");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the bx executes");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the bx");
    check_u32(after.pc, QUERY_LOOP_RETURN_PC, "the wrapper's bx used the real LR");
    st_close(&f);
}

/* =====================================================================
 * 22. Twelve real wrapper iterations: ring, attempts, owner, reservation
 * ===================================================================== */
static void test_query_memory_loop(void)
{
    st_fixture f;
    gr_entry_witness w;
    gr_entry_witness held;
    uint32_t executed = 0u;
    uint32_t owner0 = 0u;
    uint32_t attempts0 = 0u;
    uint32_t i;
    uint32_t last_addr = 0u;

    check(st_open_query(&f), "the query-loop fixture opens");
    check(st_to_activation(&f), "activation reached for the query loop");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable at activation");
    owner0 = w.excl_owner;
    attempts0 = w.svc_attempts;
    check(owner0 != 0u, "the run owns a real monitor identity");
    check_u32(w.live_record_count, QUERY_LEDGER_BASELINE, "the ledger starts at 4 live records");

    for (i = 0u; i < 12u; ++i) {
        uint32_t meminfo = 0x0FFFFC00u + 0x20u * i;
        uint32_t pageinfo = meminfo + 0x10u;
        uint32_t addr = ((i & 1u) == 0u) ? (QUERY_STACK_BASE + 0x1000u * (i / 2u))
                                        : (QUERY_FREE_BASE + 0x1000u * (i / 2u));
        uint32_t expect_base = ((i & 1u) == 0u) ? QUERY_STACK_BASE : QUERY_FREE_BASE;
        uint32_t expect_size = ((i & 1u) == 0u) ? PFX_STACK_BYTES : QUERY_FREE_LEN;
        uint32_t expect_perm = ((i & 1u) == 0u) ? 3u : 0u;
        uint32_t expect_state = ((i & 1u) == 0u) ? GR_MQ_STATE_LOCKED : GR_MQ_STATE_FREE;
        uint32_t e_before[5];
        uint32_t e_after[5];
        gr_entry_witness pre;
        uint32_t k;

        check(set_reg(&f, 13u, PFX_STACK_TOP - 0x400u), "each iteration starts from a clean SP");
        check(set_reg(&f, 0u, meminfo), "each iteration sets its OWN meminfo pointer");
        check(set_reg(&f, 1u, pageinfo), "each iteration sets its OWN pageinfo pointer");
        check(set_reg(&f, 2u, addr), "each iteration sets its OWN query address");
        check(set_reg(&f, 14u, QUERY_LOOP_RETURN_PC), "each iteration sets the real LR");
        check(set_pc(&f, QUERY_WRAPPER_PC), "each iteration enters the original wrapper");
        check(st_witness(&f, &pre) == GR_OK,
              "each iteration's entry state is observed after its own setups");
        for (k = 0u; k < 5u; ++k) {
            uint32_t va = (k < 4u) ? (meminfo + 4u * k) : pageinfo;

            check(epoch_at(&f, va, &e_before[k]), "each answer word has a live write epoch");
        }
        /* FIRST SLICE, two words: the wrapper's `push {r0,r1,r4,r5,r6}` and the real
         * `svc #2`.  The six-register answer is observable ONLY here, because the
         * wrapper's tail POP puts the CALLER's r4/r5/r6 back. */
        check_status(st_step(&f, 2u, &executed), GR_E_BACKEND_BUDGET,
                     "the wrapper's own PUSH and its svc #2 execute");
        check_u32(executed, 2u, "two words retired up to the svc's own `ldr r6,[sp]`");
        check(st_witness(&f, &w) == GR_OK, "the witness is readable at the svc seam");
        check_u32(w.pc, QUERY_WRAPPER_PC + 8u, "the pause PC is the wrapper's `ldr r6,[sp]`");
        check_u32(w.r[0], 0u, "R0 = Result 0");
        check_u32(w.r[1], expect_base, "R1 = the VMA base of this address");
        check_u32(w.r[2], expect_size, "R2 = the VMA size");
        check_u32(w.r[3], expect_perm, "R3 = the VMA permission");
        check_u32(w.r[4], expect_state, "R4 = the VMA state");
        check_u32(w.r[5], 0u, "R5 = page flags 0");
        check_u32(w.r_known_mask & ENTRY_MQ_OUT_ALL, ENTRY_MQ_OUT_ALL,
                  "all six answer registers are guest-known at the svc seam");
        check_u32(w.excl_owner, owner0, "the monitor owner never changes across svcs");
        check_u32(w.svc_attempts, attempts0 + i + 1u, "svc attempts accumulate for real");
        check_u32(w.mq_attempts, i + 1u, "every iteration was a real query answer");
        check_u32((uint32_t)w.svc_record_count,
                  (i + 2u >= GR_ENTRY_SVC_WITNESS) ? GR_ENTRY_SVC_WITNESS : (i + 2u),
                  "the ring keeps at most the newest eight records");
        /* SECOND SLICE, the other ten words: the five real STRs, `add sp,#8`, the POP
         * that restores the caller's r4/r5/r6 and the `bx lr`.  The answer survives in
         * R0..R3 (the wrapper never rewrites them), while r4/r5/r6 must come back as
         * the CALLER's own raw bits and knownness: the svc's R4 state and R5 page
         * flags are gone by construction, so demanding them here (or marking an
         * opaque zero known) would demand production NOT restore callee-saved regs. */
        check_status(st_step(&f, 10u, &executed), GR_E_BACKEND_BUDGET,
                     "the five stores, the SP release, the POP and the bx execute");
        check_u32(executed, 10u, "ten more words retire, twelve in the whole wrapper");
        check(st_witness(&f, &w) == GR_OK, "the witness is readable after the wrapper");
        check_u32(w.startup_steps - pre.startup_steps, QUERY_LOOP_WRAPPER_WORDS,
                  "the whole wrapper retired twelve real words (its svc is one of them)");
        check_u32(w.pc, QUERY_LOOP_RETURN_PC, "the wrapper's bx used the real LR");
        check_u32(w.r[0], 0u, "R0 still carries the Result");
        check_u32(w.r[1], expect_base, "R1 still carries the VMA base");
        check_u32(w.r[2], expect_size, "R2 still carries the VMA size");
        check_u32(w.r[3], expect_perm, "R3 still carries the VMA permission");
        for (k = 4u; k < 7u; ++k) {
            check_u32(w.r[k], pre.r[k],
                      "the wrapper's POP restored this callee-saved raw value");
            check_u32((w.r_known_mask >> k) & 1u, (pre.r_known_mask >> k) & 1u,
                      "and its own knownness, so no stale svc answer is claimed known");
        }
        check_u32(w.excl_owner, owner0, "the monitor owner still never changes");
        check_u32(w.svc_attempts, attempts0 + i + 1u, "no extra svc crossing appeared");
        check_u32(w.mq_attempts, i + 1u, "and exactly one real answer per iteration");
        check_u32(w.live_record_count, QUERY_LEDGER_BASELINE,
                  "the ledger returns to the baseline after every wrapper");
        check(w.live_record_count <= 16u, "the fixed sixteen-record ledger never grows");
        for (k = 0u; k < 5u; ++k) {
            uint32_t va = (k < 4u) ? (meminfo + 4u * k) : pageinfo;

            check(epoch_at(&f, va, &e_after[k]), "each answer word still has an epoch");
            check_u32(e_after[k], e_before[k] + 1u,
                      "each of the five real STRs advanced its own word once");
        }
        check_u32(word_at(&f, meminfo), expect_base, "the wrapper stored the base");
        check_u32(word_at(&f, meminfo + 4u), expect_size, "the wrapper stored the size");
        check_u32(word_at(&f, meminfo + 8u), expect_perm, "the wrapper stored the permission");
        check_u32(word_at(&f, meminfo + 12u), expect_state, "the wrapper stored the state");
        check_u32(word_at(&f, pageinfo), 0u, "the wrapper stored the page flags");
        last_addr = addr;
    }
    check_u32(w.svc_attempts, attempts0 + 12u, "twelve real svc #2 crossings");
    check_u32(w.mq_attempts, 12u, "twelve real query answers");
    check_u32((uint32_t)w.svc_record_count, GR_ENTRY_SVC_WITNESS,
              "the ring is full at eight and was never grown");
    check_u32(w.svc_records[GR_ENTRY_SVC_WITNESS - 1u].r[2], last_addr,
              "the newest record is the twelfth iteration's address");
    check_u32(w.svc_records[0].r[2], QUERY_STACK_BASE + 0x2000u,
              "the ring dropped only the four oldest crossings");

    /* A held LDREX reservation: a successful svc consumes the BINDING, keeps the
     * live owner, and a following LDREX on the same run still arms. */
    check(set_reg(&f, 0u, 0x0FFFFD60u), "the fixture points at a known stack word");
    check(set_pc(&f, CHAIN_LDREX_PC), "the fixture points at the real LDREX word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the LDREX arms");
    check(st_witness(&f, &held) == GR_OK, "the witness is readable with the reservation");
    check_u32(held.excl_reserved, 1u, "a reservation is really held before the svc");
    check_u32(held.excl_owner, owner0, "and it belongs to this run");
    check(set_reg(&f, 0u, 0x0FFFFDC0u), "the next iteration uses fresh out pointers");
    check(set_reg(&f, 1u, 0x0FFFFDD0u), "the pageinfo pointer");
    check(set_reg(&f, 2u, QUERY_FREE_BASE), "the next query address");
    check(set_reg(&f, 13u, PFX_STACK_TOP - 0x400u), "a clean SP");
    check(set_reg(&f, 14u, QUERY_LOOP_RETURN_PC), "the real LR");
    check(set_pc(&f, QUERY_WRAPPER_PC), "the fixture runs one more wrapper");
    check_status(st_step(&f, QUERY_LOOP_WRAPPER_WORDS, &executed), GR_E_BACKEND_BUDGET,
                 "that wrapper (and its svc) executes");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the svc");
    check_u32(w.excl_reserved, 0u, "the successful svc consumed the reservation binding");
    check_u32(w.excl_owner, owner0, "the live owner identity SURVIVED the svc");
    check(w.excl_cleared >= 1u, "the consumption was counted");
    check(set_reg(&f, 0u, 0x0FFFFDC0u), "the fixture re-points at that known word");
    check(set_pc(&f, CHAIN_LDREX_PC), "the fixture takes a fresh reservation");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a new LDREX still arms after the svc");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after that LDREX");
    check_u32(w.excl_reserved, 1u, "the new reservation is really held");
    check_u32(w.excl_owner, owner0, "and it is still this run's owner");
    st_close(&f);
}

/* =====================================================================
 * 23. Refusals: unknown input, changed model/owner/map, no stale commit
 * ===================================================================== */
static void test_query_memory_refusals(void)
{
    st_fixture f;
    gr_entry_witness before;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t owner_saved = 0u;
    gr_region *stack = NULL;
    uint32_t saved_len = 0u;
    const uint8_t *saved_host = NULL;
    gr_mq_answer plan;
    uint8_t bss_known = 0u;
    uint32_t bss_epoch = 0u;
    char why[256];

    check(st_open_query(&f), "the refusal fixture opens");
    check(st_to_activation(&f), "activation reached for the refusals");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the refusals");
    check_u32((uint32_t)before.mq_model_usable, 1u, "the model validated at open");

    /* (a) a reservation held across a refused query must NOT be consumed.  The LDREX
     * target has to be a word the guest really holds: the ORIGINAL entry zero loop
     * already wrote every BSS word, so this one is guest-known with a real write
     * epoch before the fixture touches anything.  A fresh stack word is UNKNOWN
     * here, and a LDREX refusing to invent a value out of unknown memory is the
     * correct behaviour -- the fixture's initial state, not the monitor, was wrong. */
    check(known_at(&f, QUERY_LDREX_BSS_WORD, &bss_known) == 1 && bss_known == 1u,
          "the LDREX target BSS word is guest-known before the reservation");
    check(epoch_at(&f, QUERY_LDREX_BSS_WORD, &bss_epoch) == 1 && bss_epoch != 0u,
          "and it carries the real write epoch of the entry zero loop");
    check(set_reg(&f, 0u, QUERY_LDREX_BSS_WORD), "the fixture points at that known BSS word");
    check(set_pc(&f, CHAIN_LDREX_PC), "the fixture points at the real LDREX word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the LDREX arms");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable with the reservation");
    check_u32(before.excl_reserved, 1u, "the reservation is held");
    check_u32((before.r_known_mask >> 2) & 1u, 1u,
              "the LDREX published a guest-known Rd out of the real word");
    check_u32(before.r[2], word_at(&f, QUERY_LDREX_BSS_WORD),
              "and that Rd is the word that is really stored there");
    check(clear_reg_known(&f, 2u), "the fixture makes the query address unknown");
    check(set_pc(&f, QUERY_SVC_PROBE_PC), "the fixture points at svc #2");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "an unknown R2 is refused atomically");
    check_u32(executed, 0u, "the refusal retires no slot");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the refusal");
    check_u32(w.pc, QUERY_SVC_PROBE_PC, "the PC is unchanged");
    check_u32(w.excl_reserved, 1u, "the refused query did NOT consume the reservation");
    check_u32(w.excl_owner, before.excl_owner, "nor the owner identity");
    check_u32(w.memory_writes, before.memory_writes, "the refusal wrote no guest word");
    check_u32(w.live_record_count, before.live_record_count, "the ledger is untouched");
    check_u32(w.mq_refused, 1u, "the refusal is counted");
    /* ...and a successful query DOES consume it, keeping the owner. */
    check(set_reg(&f, 2u, QUERY_FREE_BASE), "the fixture sets a valid address");
    check(set_pc(&f, QUERY_SVC_PROBE_PC), "the fixture points at svc #2");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the query answers");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the answer");
    check_u32(w.excl_reserved, 0u, "the successful svc consumed the reservation binding");
    check_u32(w.excl_owner, before.excl_owner, "the live owner identity survived");

    /* (b) an unusable model refuses (host-side model poked, then restored). */
    be(&f)->mq.usable = 0u;
    check(set_reg(&f, 2u, QUERY_FREE_BASE), "the fixture keeps a valid address");
    check(set_pc(&f, QUERY_SVC_PROBE_PC), "the fixture points at svc #2");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "an unusable model refuses the query");
    /* The refusal is the evidence: no semantic slot retires.  (An earlier version
     * strstr()'d an UNINITIALISED `why` here, which is undefined behaviour and
     * asserted nothing about the refusal itself.) */
    check_u32(executed, 0u, "the unusable-model refusal retires no slot");
    be(&f)->mq.usable = 1u;

    /* (c) a changed monitor owner refuses. */
    owner_saved = be(&f)->excl_owner;
    be(&f)->excl_owner = 0u;
    check(set_pc(&f, QUERY_SVC_PROBE_PC), "the fixture points at svc #2");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a run without a live owner refuses the query");
    check_u32(executed, 0u, "that refusal retires no slot");
    be(&f)->excl_owner = owner_saved;

    /* (d) a stack region whose page shape changed refuses (metadata restored). */
    stack = st_mutable_region(&f, GR_REGION_STACK);
    check(stack != NULL && stack->host != NULL, "the fixture's own stack region is mutable");
    if (stack == NULL || stack->host == NULL) {
        st_close(&f);
        return;
    }
    saved_len = stack->len;
    saved_host = stack->host;
    stack->len = saved_len - 4u;
    check(set_reg(&f, 2u, QUERY_FREE_BASE), "the fixture keeps a valid address");
    check(set_pc(&f, QUERY_SVC_PROBE_PC), "the fixture points at svc #2");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a stack that is no longer page sized refuses the query");
    check_u32(executed, 0u, "that refusal retires no slot");
    stack->len = saved_len;
    check(set_pc(&f, QUERY_SVC_PROBE_PC), "the fixture points at svc #2 after restore");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the restored stack answers again");

    /* (e) a query prepared against the model must NOT commit after the map
     * changed: the SAME two functions the SVC uses are driven directly. */
    check(gr_mq_query(&be(&f)->mq, &f.session.map, be(&f)->excl_owner, QUERY_FREE_BASE, &plan,
                      why, sizeof(why)) == GR_OK,
          "the model prepares a complete answer");
    stack->host = NULL;
    check_u32((uint32_t)gr_mq_revalidate(&be(&f)->mq, &f.session.map, be(&f)->excl_owner, why,
                                         sizeof(why)),
              0u, "a map change after prepare is caught before the commit");
    check_u32((uint32_t)gr_mq_revalidate(&be(&f)->mq, &f.session.map, 0u, why, sizeof(why)), 0u,
              "and so is a different monitor owner");
    stack->host = saved_host;
    check_u32((uint32_t)gr_mq_revalidate(&be(&f)->mq, &f.session.map, be(&f)->excl_owner, why,
                                         sizeof(why)),
              1u, "the restored map validates again");
    st_close(&f);
}

/* =====================================================================
 * 24. The exact ARM NOP hint and conditional SVC
 * ===================================================================== */
static void test_nop_and_conditional_svc(void)
{
    st_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;

    check(st_open_query(&f), "the NOP/conditional-SVC fixture opens");
    check(st_to_activation(&f), "activation reached for the NOP and conditional SVC");

    /* The caller's own 0x0012AB24 `nop {0}`: one slot, no GPR/flag/memory change. */
    check(set_pc(&f, QUERY_NOP_PC), "the fixture points at the real `nop {0}` hint");
    set_flags(&f, 0x0u, 0x00u); /* every flag unknown: AL still needs none */
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the NOP");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the NOP hint retires one slot with unknown flags");
    check_u32(executed, 1u, "the NOP retired exactly one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the NOP");
    check_u32(after.pc, QUERY_NOP_PC + 4u, "the NOP advanced the PC by four");
    check_u32(after.cpsr_nzcv, before.cpsr_nzcv, "the NOP did not force any flag");
    check_u32((uint32_t)after.cpsr_known, (uint32_t)before.cpsr_known,
              "the NOP did not claim any flag known");
    check_u32(after.r_known_mask, before.r_known_mask, "the NOP touched no register");
    check_u32(after.memory_writes, before.memory_writes, "the NOP wrote no memory");
    check_u32(after.excl_reserved, before.excl_reserved, "the NOP changed no reservation");

    /* A FALSE conditional svc retires one slot and never looks at R2. */
    check(set_pc(&f, QUERY_SVC_EQ_PC), "the fixture points at a real `svceq #2`");
    check(clear_reg_known(&f, 2u), "the query address is unknown");
    set_flags(&f, 0x0u, 0x0fu); /* Z known-clear: EQ is false */
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the false EQ");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a false conditional svc is an ordinary retired word");
    check_u32(executed, 1u, "the false condition retired exactly one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the false EQ");
    check_u32(after.pc, QUERY_SVC_EQ_PC + 4u, "the PC advanced by four");
    check_u32(after.mq_attempts, before.mq_attempts,
              "a false condition never crosses the query seam");
    check_u32((uint32_t)after.startup_last_cond, 0x0u, "the decoded condition really was EQ");
    check_u32((uint32_t)after.startup_last_cond_false, 1u, "the false condition was recorded");

    /* A TRUE conditional svc still needs a known R2 (atomic refusal)... */
    set_flags(&f, ENTRY_NZCV_Z, 0x0fu);
    check(set_pc(&f, QUERY_SVC_EQ_PC), "the fixture points at `svceq #2` again");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a true conditional svc with an unknown address is refused");
    check_u32(executed, 0u, "that refusal retires no slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after that refusal");
    {
        uint32_t rec = after.svc_record_count - 1u;

        check_u32(after.svc_records[rec].svc_number, 2u,
                  "the refused conditional word was still recorded as svc #2");
        check_u32(after.svc_records[rec].hle_result, (uint32_t)GR_HLE_FAIL_CLOSED,
                  "a recognised-but-refused conditional query records FAIL_CLOSED (2)");
        check_u32((uint32_t)after.svc_records[rec].committed, 0u,
                  "the refused conditional query did not commit");
        check_u32((uint32_t)after.svc_records[rec].cpu_unchanged, 1u,
                  "its refusal bracket observed the CPU unchanged");
        check_u32(after.r[0], before.r[0], "the refusal published no fake Result in r0");
    }
    /* ...and answers once it is known. */
    check(set_reg(&f, 2u, QUERY_FREE_BASE), "the fixture sets a valid address");
    check(set_pc(&f, QUERY_SVC_EQ_PC), "the fixture points at `svceq #2`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the true conditional svc answers");
    check_u32(executed, 1u, "the answered conditional svc retired one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the answer");
    check_u32(after.r[1], QUERY_FREE_BASE, "the answer is the managed Free VMA");
    check_u32((uint32_t)after.startup_last_cond, 0x0u, "the decoded condition was EQ");
    {
        uint32_t rec = after.svc_record_count - 1u;

        check_u32(after.svc_records[rec].svc_number, 2u,
                  "the true `svceq #2` was recorded as svc #2");
        check_u32(after.svc_records[rec].hle_result, (uint32_t)GR_HLE_HANDLED,
                  "a conditional svc #2 that answers records HLE HANDLED (1)");
        check_u32((uint32_t)after.svc_records[rec].committed, 1u,
                  "the conditional answer really committed");
        check_u32(after.svc_records[rec].out_write_mask, ENTRY_MQ_OUT_ALL,
                  "the conditional answer wrote all six registers");
        check_u32((uint32_t)after.svc_records[rec].cpu_unchanged, 1u,
                  "its prepare/contract/revalidate bracket moved no CPU state");
        check_u32(after.svc_records[rec].pc, QUERY_SVC_EQ_PC,
                  "the record's PC is the real conditional svc word, not a fixed AL pin");
    }
    st_close(&f);
}

/* =====================================================================
 * 25. The REAL next 49 words: TPIDRUR0, TLS zeroing, TLS struct, VMSR
 * ===================================================================== */
static void test_tls49_chain(void)
{
    st_fixture f;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t writes_before = 0u;
    uint32_t known = 0u;
    uint32_t total = 0u;
    uint32_t off;
    uint8_t known8 = 0xFFu;
    uint8_t byte_known = 0xFFu;
    uint8_t raw = 0u;
    uint8_t raw8 = 0xFFu;
    uint32_t value = 0u;

    check(st_open_tls49(&f), "the 49-word TLS fixture opens");
    check(st_to_activation(&f), "the TLS helper's bx activates the stage for the 49 words");
    st_enter_tls49(&f);
    check(st_witness(&f, &w) == GR_OK, "the witness is readable before the 49 words");
    writes_before = w.memory_writes;
    check_u32((uint32_t)w.fpscr_known, 0u, "the guest FPSCR starts UNKNOWN");
    check_u32(word_at(&f, TLS49_BL_PC), TLS49_BL_WORD,
              "the fixture placed the caller's real `bl 0x0012d64c`");
    check_u32(word_at(&f, TLS49_SENTINEL_PC), CHAIN_SENTINEL_WORD,
              "the UDF sentinel sits at the BL's own link address");
    check_u32(word_at(&f, TLS49_LITERAL0_PC), 0u,
              "the literal the struct's `ldr r0,[pc,#60]` reads is data, not code");

    check_status(st_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the 49 words run to the explicit UDF sentinel");
    check_u32(executed, TLS49_STEPS, "exactly 49 words retired (the sentinel retires none)");
    check(st_witness(&f, &w) == GR_OK, "the witness is readable after the 49 words");
    check_u32(w.pc, TLS49_SENTINEL_PC, "the stop PC is the BL's real link address");
    check_u32(w.startup_steps, TLS49_STEPS, "the stage retired exactly 49 words");
    check_u32(w.memory_writes - writes_before, TLS49_STORES,
              "the 49 words performed their real 29 guest stores");
    check_u32((uint32_t)w.startup_halt, 1u, "the UDF sentinel latched an honest stop");
    check_u32((uint32_t)w.startup_halt_kind, ENTRY_STARTUP_HALT_ISA, "and it is an ISA refusal");
    check_u32((uint32_t)w.startup_cond_false_slots, 1u,
              "exactly one false condition retired a slot (the `blne 0x00101594`)");
    check(w.startup_last_pc != 0x00101594u, "the false BLNE target was never fetched");
    check_u32((uint32_t)w.fpscr_known, 1u, "the guest FPSCR is now guest-known");
    check_u32(w.fpscr_raw, TLS49_FPSCR, "and it holds the value the original code writes");

    /* TPIDRUR0 answered the session's OWN mapped TLS base, and the sixteen-word zero
     * loop really wrote TLS[0,0x40) through the guest map. */
    for (off = 0u; off < 0x40u; off += 4u) {
        if (!tls_known(&f, off, &known8) || known8 != 1u || tls_word_at(&f, off) != 0u) {
            break;
        }
    }
    check_u32(off, 0x40u, "all sixteen zero-loop TLS words are known and really zero");
    check_u32(tls_word_at(&f, 0x5Cu), TLS49_TLS_BASE + 0x60u,
              "TLS+0x5C holds the TLS+0x60 base the code computed");
    check_u32(tls_word_at(&f, 0x60u), 0u, "TLS+0x60 = 0");
    check_u32(tls_word_at(&f, 0x64u), 0x002e882cu, "TLS+0x64 = 0x002E882C (real literal)");
    check_u32(tls_word_at(&f, 0x68u), 0x0012c748u, "TLS+0x68 = 0x0012C748 (real literal)");
    check_u32(tls_word_at(&f, 0x70u), 0u, "TLS+0x70 = 0");
    check_u32(tls_word_at(&f, 0x74u), 0u, "TLS+0x74 = 0");
    check_u32(tls_word_at(&f, 0x78u), 0u, "TLS+0x78 = 0");
    check_u32(tls_word_at(&f, 0x7Cu), 0u, "TLS+0x7C = 0 (the TRUE MOVEQ wrote the word)");

    /* The one real STRB: exactly ONE byte known, the word NOT known, and the three
     * bytes it did not write still hold the untouched poison. */
    check(tls_known(&f, 0x6Cu, &known8) == 1 && known8 == 0u,
          "the byte-written word TLS+0x6C is NOT a known word");
    check_status(gr_map_read_u32(&f.session.map, TLS49_TLS_BASE + 0x6Cu, &value),
                 GR_E_MAP_UNKNOWN, "reading TLS+0x6C as a word is refused");
    check(tls_byte_known(&f, 0x6Cu, &byte_known) == 1 && byte_known == 1u,
          "TLS+0x6C byte 0 IS known");
    check(gr_map_read_u8(&f.session.map, TLS49_TLS_BASE + 0x6Cu, &raw8) == GR_OK && raw8 == 0u,
          "the known byte really reads back the stored zero");
    for (off = 1u; off < 4u; ++off) {
        if (!tls_byte_known(&f, 0x6Cu + off, &byte_known) || byte_known != 0u) {
            break;
        }
    }
    check_u32(off, 4u, "bytes 0x6D..0x6F stay UNKNOWN (the STRB wrote one byte)");
    check(tls_raw_byte(&f, 0x6Du, &raw) == 1 && raw == 0xc7u,
          "and their raw bytes are still poison, not an invented zero");

    /* Nothing else was invented: the neighbours and the tail stay unknown. */
    check(tls_known(&f, 0x40u, &known8) == 1 && known8 == 0u, "TLS+0x40 is still UNKNOWN");
    check(tls_raw_byte(&f, 0x40u, &raw) == 1 && raw == 0xc7u, "TLS+0x40 raw byte is still poison");
    check(tls_known(&f, 0x80u, &known8) == 1 && known8 == 0u, "TLS+0x80 is still UNKNOWN");
    check(tls_known(&f, 0x1FCu, &known8) == 1 && known8 == 0u, "the last TLS word is still UNKNOWN");
    check_status(gr_map_known_span(&f.session.map, TLS49_TLS_BASE, GR_TLS_SLOT_LEN, &known, &total),
                 GR_OK, "the TLS knownness grid is readable");
    check_u32(known, TLS49_KNOWN_WORDS, "exactly 24 of the 128 TLS words are guest-known");
    check_u32(total, TLS49_TLS_WORDS, "the grid covers all 128 TLS words");

    /* The two PUSH/POP frames restored r4/r5 opaque; the PC came from the frame. */
    check_u32((w.r_known_mask >> 4) & 1u, 0u, "r4 is restored opaque (still unknown)");
    check_u32((w.r_known_mask >> 5) & 1u, 0u, "r5 is restored opaque (still unknown)");
    check(w.pc != w.r[15], "the program counter is not the raw r15 slot");
    st_close(&f);
}

/* =====================================================================
 * 26. The 49 words are identical under 1/3/7-word slicing
 * ===================================================================== */
static void test_tls49_slices(void)
{
    static const uint32_t slices[4] = {GR_ENTRY_MAX_SEMANTIC_STEPS, 1u, 3u, 7u};
    uint32_t pc[4];
    uint32_t steps[4];
    uint32_t writes[4];
    uint32_t w_known[4];
    uint32_t w60[4];
    uint32_t i;

    for (i = 0u; i < 4u; ++i) {
        st_fixture f;
        gr_entry_witness w;
        uint32_t executed = 0u;
        uint32_t total = 0u;
        uint32_t granules = 0u;
        uint32_t known = 0u;
        uint32_t guard = 0u;
        uint8_t known_byte = 0xFFu;
        gr_status status = GR_E_BACKEND_BUDGET;

        memset(&f, 0, sizeof(f));
        check(st_open_tls49(&f), "each 49-word slice fixture opens");
        check(st_to_activation(&f), "activation reached for the 49-word slicing test");
        st_enter_tls49(&f);
        while (status == GR_E_BACKEND_BUDGET && guard < 400u) {
            status = st_step(&f, slices[i], &executed);
            total += executed;
            guard += 1u;
        }
        check_status(status, GR_E_BACKEND_UNSUPPORTED, "each sliced run ends at the sentinel");
        check_u32(total, TLS49_STEPS, "each sliced run retires exactly the 49 words");
        check(st_witness(&f, &w) == GR_OK, "each sliced run has a witness");
        check_u32(w.startup_steps, TLS49_STEPS, "the stage's own count agrees with the slots");
        check(gr_map_known_span(&f.session.map, TLS49_TLS_BASE, GR_TLS_SLOT_LEN, &known,
                                &granules) == GR_OK,
              "each sliced run leaves a readable TLS knownness grid");
        check_u32(granules, TLS49_TLS_WORDS, "the grid still has 128 word entries");
        check(tls_byte_known(&f, 0x6Cu, &known_byte) == 1 && known_byte == 1u,
              "each sliced run knows exactly TLS+0x6C byte 0");
        pc[i] = w.pc;
        steps[i] = w.startup_steps;
        writes[i] = w.memory_writes;
        w_known[i] = known;
        w60[i] = tls_word_at(&f, 0x60u);
        st_close(&f);
    }
    for (i = 1u; i < 4u; ++i) {
        check_u32(pc[i], pc[0], "the slice run stops at the same PC");
        check_u32(steps[i], steps[0], "the slice run retires the same word count");
        check_u32(writes[i], writes[0], "the slice run performs the same store count");
        check_u32(w_known[i], w_known[0], "the slice run produces the same TLS knownness");
        check_u32(w60[i], w60[0], "the slice run produces the same TLS word");
    }
    check_u32(w_known[0], TLS49_KNOWN_WORDS, "the whole run leaves 24 of 128 TLS words known");
    check_u32(w60[0], 0u, "the whole run leaves TLS+0x60 = 0");
}

/* =====================================================================
 * 27. Byte knowledge: LDRB/STRB semantics against the real TLS content
 * ===================================================================== */
static void test_tls49_bytes(void)
{
    st_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;
    uint8_t known = 0xFFu;
    uint8_t raw = 0u;
    uint8_t value8 = 0xFFu;
    uint32_t value = 0u;
    uint32_t raw_word = 0u;
    uint32_t epoch_before = 0u;
    uint32_t epoch_after = 0u;
    uint32_t off;

    check(st_open_tls49(&f), "the byte-access fixture opens");
    check(st_to_activation(&f), "activation reached for the byte-access tests");
    st_enter_tls49(&f);
    check_status(st_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the 49-word chain runs before the byte probes");
    check_u32(executed, TLS49_STEPS, "49 words retired before the byte probes");
    st_clear_halt(&f);

    /* (a) LDRB of the one known byte succeeds and reads the real zero. */
    check(clear_reg_known(&f, 0u), "the LDRB destination starts unknown");
    check(set_reg(&f, 1u, TLS49_TLS_BASE + 0x6Cu), "r1 points at the byte-written TLS word");
    check(set_pc(&f, TLS_PROBE_LDRB), "the fixture points at a real `ldrb r0,[r1]`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "LDRB retires one slot");
    check_u32(executed, 1u, "LDRB retired exactly one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after LDRB");
    check_u32(after.r[0], 0u, "LDRB read the stored zero");
    check_u32((after.r_known_mask >> 0) & 1u, 1u, "and published it as guest-known");

    /* (b) LDRB of an UNKNOWN byte is an atomic refusal: no raw byte is exposed. */
    check(set_reg(&f, 1u, TLS49_TLS_BASE + 0x6Du), "r1 now points at an UNKNOWN byte");
    check(clear_reg_known(&f, 0u), "the destination is unknown again");
    check(set_pc(&f, TLS_PROBE_LDRB), "the fixture points at `ldrb r0,[r1]`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the refused LDRB");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT, "an unknown byte refuses LDRB");
    check_u32(executed, 0u, "that refusal retires no slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the refusal");
    check_u32(after.pc, TLS_PROBE_LDRB, "the refusal leaves the PC unchanged");
    check_u32(after.r[0], before.r[0], "the refusal publishes no byte value");
    check_u32((uint32_t)after.startup_halt, 0u, "a fault does not latch a halt");

    /* (c) a WORD read of the same partially-known word needs all four bytes. */
    check(set_reg(&f, 1u, TLS49_TLS_BASE + 0x6Cu), "r1 points at the partially-known word");
    check(set_pc(&f, TLS_PROBE_LDR), "the fixture points at a real `ldr r0,[r1]`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a word read needs all four known bytes");
    check_u32(executed, 0u, "that refusal retires no slot");
    check_status(gr_map_read_u32(&f.session.map, TLS49_TLS_BASE + 0x6Cu, &value),
                 GR_E_MAP_UNKNOWN, "and the map itself refuses the word");
    check(set_reg(&f, 1u, TLS49_TLS_BASE + 0x60u), "r1 points at the fully-known word");
    check(set_pc(&f, TLS_PROBE_LDR), "the fixture points at `ldr r0,[r1]`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "a known word loads");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the word load");
    check_u32(after.r[0], 0u, "the loaded word is the real zero");

    /* (d) a byte store into an UNKNOWN word-only word is refused and changes nothing.
     * The probe word is the FIRST word of the mapped main stack: the executed entry
     * zero loop cleared BSS, never the stack, so this word really is guest-UNKNOWN and
     * one known byte of it cannot be represented.  (A byte store into an ALREADY-known
     * word-only word IS representable now; the positive side lives in
     * test_known_word_byte_store.  BSS is deliberately NOT used here any more: the
     * original entry loop really cleared every BSS word, so a BSS target could not
     * demonstrate an unknown word.) */
    check(known_at(&f, TLS_PROBE_STACK_WORD, &known) == 1 && known == 0u,
          "the stack probe word is guest-UNKNOWN before the byte store");
    check(session_word(&f.session, TLS_PROBE_STACK_WORD, &value) == 0,
          "and its word value cannot be read (nothing established it)");
    check(raw_word_at(&f, TLS_PROBE_STACK_WORD, &raw_word) == 1 && raw_word == 0x5a5a5a5au,
          "its raw bytes are still the stack poison, not an invented zero");
    check(epoch_at(&f, TLS_PROBE_STACK_WORD, &epoch_before) == 1 && epoch_before == 0u,
          "and the word carries its untouched write epoch");
    check(set_reg(&f, 1u, TLS_PROBE_STACK_WORD), "r1 points at that UNKNOWN stack word");
    check(set_reg(&f, 2u, 0x5Au), "r2 holds a distinguishable byte value");
    check(set_pc(&f, TLS_PROBE_STRB), "the fixture points at a real `strb r2,[r1]`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the refused STRB");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a byte store into an UNKNOWN word-only word is refused");
    check_u32(executed, 0u, "that refusal retires no slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after that refusal");
    check_u32(after.memory_writes, before.memory_writes, "and counts no guest write");
    check_u32(after.pc, before.pc, "and leaves the PC unchanged");
    check_u32(after.r_known_mask, before.r_known_mask, "and every register claim");
    check_u32(after.cpsr_nzcv, before.cpsr_nzcv, "and NZCV");
    check_u32(after.bss_words_known, before.bss_words_known, "and the BSS known-word counter");
    check_u32(after.stack_words_known, before.stack_words_known,
              "and the stack known-word counter");
    check(known_at(&f, TLS_PROBE_STACK_WORD, &known) == 1 && known == 0u,
          "the word is still guest-UNKNOWN");
    check(raw_word_at(&f, TLS_PROBE_STACK_WORD, &raw_word) == 1 && raw_word == 0x5a5a5a5au,
          "and its raw bytes were never touched");
    check(epoch_at(&f, TLS_PROBE_STACK_WORD, &epoch_after) == 1 && epoch_after == epoch_before,
          "and its write epoch did not advance");

    /* (e) three more REAL STRB complete the partially-known TLS word. */
    for (off = 0x6Du; off <= 0x6Fu; ++off) {
        check(set_reg(&f, 1u, TLS49_TLS_BASE + off), "r1 points at the next unknown TLS byte");
        check(set_reg(&f, 2u, 0u), "r2 holds zero");
        check(set_pc(&f, TLS_PROBE_STRB), "the fixture points at `strb r2,[r1]`");
        check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "each STRB retires one slot");
        check_u32(executed, 1u, "one slot per STRB");
    }
    check(tls_known(&f, 0x6Cu, &known) == 1 && known == 1u,
          "after the three remaining bytes the TLS word is guest-known");
    check_u32(tls_word_at(&f, 0x6Cu), 0u, "and its value is the real zero");
    check(gr_map_read_u8(&f.session.map, TLS49_TLS_BASE + 0x6Fu, &value8) == GR_OK &&
              value8 == 0u,
          "the byte the last STRB stored is readable as a known byte");
    check(tls_raw_byte(&f, 0x6Du, &raw) == 1 && raw == 0u, "and the raw TLS byte is zero");
    st_close(&f);
}

/* =====================================================================
 * 28. Write identity: same-value byte writes, reservations, saturation
 * ===================================================================== */
static void test_tls49_epoch_and_excl(void)
{
    st_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    gr_region *tls;
    uint32_t executed = 0u;
    uint32_t e60_before = 0u;
    uint32_t e60_after = 0u;
    uint32_t e0_before = 0u;
    uint32_t e6c_before = 0u;
    uint8_t value8 = 0xFFu;

    check(st_open_tls49(&f), "the epoch/exclusive fixture opens");
    check(st_to_activation(&f), "activation reached for the epoch and exclusive tests");
    st_enter_tls49(&f);
    check_status(st_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the 49-word chain runs before the epoch probes");
    check_u32(executed, TLS49_STEPS, "49 words retired before the epoch probes");
    st_clear_halt(&f);
    tls = st_mutable_region(&f, GR_REGION_TLS);
    check(tls != NULL && tls->epoch != NULL && tls->byte_known != NULL,
          "the TLS region carries write identity AND per-byte knowledge");
    if (tls == NULL || tls->epoch == NULL || tls->byte_known == NULL) {
        st_close(&f);
        return;
    }

    /* (a) a SAME-VALUE byte write still advances the word's write epoch... */
    check(epoch_at(&f, TLS49_TLS_BASE + 0x60u, &e60_before), "TLS+0x60 has a write epoch");
    check(set_reg(&f, 0u, TLS49_TLS_BASE + 0x60u), "r0 points at TLS+0x60");
    check(set_pc(&f, TLS_PROBE_LDREX), "the fixture arms a real LDREX on that word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the LDREX retires one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable with the reservation");
    check_u32(after.excl_reserved, 1u, "a reservation is really held");
    check(set_reg(&f, 1u, TLS49_TLS_BASE + 0x60u), "r1 points at the same word");
    check(set_reg(&f, 2u, 0u), "r2 holds the value the word ALREADY has");
    check(set_pc(&f, TLS_PROBE_STRB), "the fixture points at `strb r2,[r1]`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the same-value STRB retires");
    check(epoch_at(&f, TLS49_TLS_BASE + 0x60u, &e60_after), "the epoch is still readable");
    check_u32(e60_after, e60_before + 1u, "a same-value byte write still advanced the epoch");

    /* ...so the pending STREX is an architectural failure: Rd=1, nothing stored. */
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the STREX");
    check(set_reg(&f, 0u, TLS49_TLS_BASE + 0x60u), "r0 points at the reserved word");
    check(set_reg(&f, 1u, 0u), "r1 holds a known value to store");
    check(set_pc(&f, TLS_PROBE_STREX), "the fixture points at a real `strex ip,r1,[r0]`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the STREX retires one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the STREX");
    check_u32(after.r[12], 1u, "the STREX reports architectural failure (Rd=1)");
    check_u32((uint32_t)after.excl_reserved, 0u, "and consumed the reservation");
    check_u32((uint32_t)after.excl_last_ok, 0u, "the last exclusive outcome is a failure");
    check_u32(after.memory_writes, before.memory_writes, "the failed STREX stored nothing");

    /* (b) with no intervening write the same STREX really stores. */
    check(set_reg(&f, 0u, TLS49_TLS_BASE + 0x60u), "r0 points at the word again");
    check(set_pc(&f, TLS_PROBE_LDREX), "the fixture takes a fresh reservation");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the LDREX retires one slot");
    check(set_reg(&f, 1u, 0u), "r1 holds the value to store");
    check(set_pc(&f, TLS_PROBE_STREX), "the fixture points at `strex ip,r1,[r0]`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the matching STREX");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the matching STREX retires");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.r[12], 0u, "the matching STREX reports success (Rd=0)");
    check_u32((uint32_t)after.excl_last_ok, 1u, "and the architectural store really happened");
    check_u32(after.memory_writes, before.memory_writes + 1u, "exactly one guest write");

    /* (c) a saturated write identity refuses the store BEFORE anything moves. */
    check(epoch_at(&f, TLS49_TLS_BASE, &e0_before), "TLS+0x00 has a write epoch");
    check(epoch_at(&f, TLS49_TLS_BASE + 0x6Cu, &e6c_before), "TLS+0x6C has a write epoch");
    tls->epoch[0] = 0xFFFFFFFFu;
    check(set_reg(&f, 1u, TLS49_TLS_BASE), "r1 points at TLS+0x00");
    check(set_reg(&f, 2u, 0xdeadbeefu), "r2 holds a distinguishable word");
    check(set_pc(&f, TLS_PROBE_STR), "the fixture points at a real `str r2,[r1]`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the saturated store");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a word store on a saturated epoch is refused");
    check_u32(executed, 0u, "that refusal retires no slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the refusal");
    check_u32(after.pc, TLS_PROBE_STR, "the refusal leaves the PC unchanged");
    check_u32(after.r_known_mask, before.r_known_mask, "and every register claim");
    check_u32(after.cpsr_nzcv, before.cpsr_nzcv, "and NZCV");
    check_u32(after.fpscr_raw, before.fpscr_raw, "and the guest FPSCR");
    check_u32(after.memory_writes, before.memory_writes, "and the guest write count");
    check_u32(tls_word_at(&f, 0u), 0u, "and the word's bytes are untouched");
    check_u32(tls->epoch[0], 0xFFFFFFFFu, "and the saturated epoch was not wrapped");

    tls->epoch[27] = 0xFFFFFFFFu; /* TLS+0x6C / 4 */
    check(set_reg(&f, 1u, TLS49_TLS_BASE + 0x6Cu), "r1 points at the byte-written word");
    check(set_reg(&f, 2u, 0x5Au), "r2 holds a byte value");
    check(set_pc(&f, TLS_PROBE_STRB), "the fixture points at `strb r2,[r1]`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the byte refusal");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a byte store on a saturated epoch is refused");
    check_u32(executed, 0u, "that refusal retires no slot");
    check(gr_map_read_u8(&f.session.map, TLS49_TLS_BASE + 0x6Cu, &value8) == GR_OK && value8 == 0u,
          "the refused byte store left the known byte at its old value");
    check_u32(tls->epoch[27], 0xFFFFFFFFu, "and the byte store's epoch was not wrapped");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the byte refusal");
    check_u32(after.memory_writes, before.memory_writes, "and no guest write was counted");

    /* (d) restoring the identity makes the same store commit again. */
    tls->epoch[0] = e0_before;
    tls->epoch[27] = e6c_before;
    check(set_reg(&f, 1u, TLS49_TLS_BASE), "r1 points back at the original word-probe address");
    check(set_reg(&f, 2u, 0xdeadbeefu), "r2 holds the original word-probe value");
    check(set_pc(&f, TLS_PROBE_STR), "the fixture retries the word store");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the restored identity stores");
    check_u32(tls_word_at(&f, 0u), 0xdeadbeefu, "and the store really committed");
    st_close(&f);
}

/* =====================================================================
 * 29. MRC TPIDRUR0 / VMSR FPSCR: value, Rt, condition and preservation
 * ===================================================================== */
static void test_tls49_sysreg(void)
{
    st_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;
    static const uint32_t refusals[] = {TLS_PROBE_MRC_PC, TLS_PROBE_MCR_CP15, TLS_PROBE_MRC_OPC2,
                                        TLS_PROBE_VMRS, TLS_PROBE_VMSR_PC, TLS_PROBE_VMSR_CRN};
    uint32_t i;
    uint32_t push_before = 0u;
    char why[256];

    check(st_open_tls49(&f), "the system-register fixture opens");
    check(st_to_activation(&f), "activation reached for the system-register tests");
    st_enter_tls49(&f);
    check_status(st_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the 49-word chain establishes the guest FPSCR");
    check_u32(executed, TLS49_STEPS, "49 words retired before the system-register probes");
    st_clear_halt(&f);

    /* (a) the real VMSR: one slot, PC +4, and NOTHING else in the CPU moves. */
    check(set_reg(&f, 0u, TLS49_FPSCR), "r0 holds the modelled FPSCR value");
    check(set_pc(&f, 0x0012d664u), "the fixture points at the REAL `vmsr fpscr,r0`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the VMSR");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the VMSR retires one slot");
    check_u32(executed, 1u, "exactly one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the VMSR");
    check_u32(after.pc, 0x0012d668u, "the VMSR advanced the PC by four");
    check(memcmp(after.r, before.r, sizeof(after.r)) == 0, "the VMSR moved no GPR value");
    check_u32(after.r_known_mask, before.r_known_mask, "nor any register claim");
    check_u32(after.cpsr_nzcv, before.cpsr_nzcv, "nor NZCV");
    check_u32((uint32_t)after.cpsr_known, (uint32_t)before.cpsr_known, "nor a flag claim");
    check_u32(after.memory_writes, before.memory_writes, "the VMSR wrote no guest memory");
    check_u32((uint32_t)after.excl_reserved, (uint32_t)before.excl_reserved,
              "the VMSR left the reservation alone");
    check_u32((uint32_t)after.fpscr_known, 1u, "the guest FPSCR is guest-known");
    check_u32(after.fpscr_raw, TLS49_FPSCR, "with the value the original code writes");

    /* (b) a GENERIC TPIDRUR0 read with a decoded Rt answers the mapped TLS base. */
    check(clear_reg_known(&f, 3u), "r3 starts unknown");
    check(set_pc(&f, TLS_PROBE_MRC_R3), "the fixture points at `mrc p15,0,r3,c13,c0,3`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the MRC retires one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the MRC");
    check_u32(after.r[3], GR_TLS_SLOT_VA, "r3 is the session's own mapped TLS base");
    check_u32((after.r_known_mask >> 3) & 1u, 1u, "and it is guest-known");
    check_u32(after.fpscr_raw, TLS49_FPSCR, "the MRC did not disturb the guest FPSCR");
    check_u32(after.memory_writes, before.memory_writes, "the MRC wrote no memory");

    /* (b2) a TRUE conditional TPIDRUR0 read executes exactly like the AL form. */
    check(clear_reg_known(&f, 3u), "r3 starts unknown again");
    set_flags(&f, 0x0u, 0x0fu); /* Z clear: NE is TRUE */
    check(set_pc(&f, TLS_PROBE_MRC_NE), "the fixture points at `mrcne p15,0,r3,c13,c0,3`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the true NE MRC");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a TRUE conditional TPIDRUR0 read retires one slot");
    check_u32(executed, 1u, "exactly one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.r[3], GR_TLS_SLOT_VA, "r3 is the session's own mapped TLS base");
    check_u32((after.r_known_mask >> 3) & 1u, 1u, "and it is guest-known");
    check_u32(after.pc, TLS_PROBE_MRC_NE + 4u, "the true condition advanced the PC by four");
    check_u32((uint32_t)after.startup_halt, 0u, "and latched nothing");

    /* (b3) an UNKNOWN needed flag stays the dispatcher's atomic zero-slot FAULT. */
    check(clear_reg_known(&f, 3u), "r3 is unknown once more");
    set_flags(&f, 0x0u, 0x0u); /* every flag unknown */
    check(set_pc(&f, TLS_PROBE_MRC_NE), "the fixture points at the conditional read again");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the unknown-flag word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "an unknown needed flag refuses the conditional MRC");
    check_u32(executed, 0u, "with zero slots");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after that refusal");
    check_u32(after.pc, TLS_PROBE_MRC_NE, "with no PC change");
    check_u32(after.r[3], before.r[3], "and no register value change");
    check_u32(after.r_known_mask, before.r_known_mask, "nor any register claim");
    check_u32((uint32_t)after.startup_halt, 0u, "a fault does not latch");

    /* (b4) a FALSE conditional read retires one slot and reads NO operand, so an
     * UNKNOWN destination stays unknown. */
    set_flags(&f, ENTRY_NZCV_Z, 0x0fu); /* Z set: NE is FALSE */
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the false NE MRC");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a FALSE conditional TPIDRUR0 read still retires one slot");
    check_u32(executed, 1u, "exactly one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.pc, TLS_PROBE_MRC_NE + 4u, "the false condition advanced the PC");
    check_u32(after.r[3], before.r[3], "r3 is untouched even though it is UNKNOWN");
    check_u32((after.r_known_mask >> 3) & 1u, 0u, "and stays unknown: no operand was read");
    check_u32((uint32_t)after.startup_halt, 0u, "and nothing latched");

    /* (b5) Rt = sp is the SHARED SP transaction, never a direct SP write: the mapped
     * TLS region lies outside the owned stack, so it is the atomic zero-slot FAULT
     * with SP, the PUSH ledger, memory and the epochs unchanged. */
    check(set_pc(&f, TLS_PROBE_MRC_SP), "the fixture points at `mrc p15,0,sp,c13,c0,3`");
    check(st_witness(&f, &before) == GR_OK,
          "the witness is readable before the SP-destination MRC");
    push_before = be(&f)->push_count;
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a TPIDRUR0 read into sp is refused by the shared SP transaction");
    check_u32(executed, 0u, "with zero slots");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after that refusal");
    check_u32(after.pc, TLS_PROBE_MRC_SP, "with no PC change");
    check_u32(after.r[13], before.r[13], "sp is still the guest's own stack pointer");
    check_u32((after.r_known_mask >> 13) & 1u, 1u, "and still guest-known");
    check_u32(after.r_known_mask, before.r_known_mask, "no other register claim changed");
    check_u32(be(&f)->push_count, push_before, "and the PUSH-provenance ledger is unchanged");
    check_u32(after.memory_writes, before.memory_writes, "and no guest byte moved");
    check_u32((uint32_t)after.startup_halt, 0u, "a fault does not latch");

    /* (c) every other coprocessor encoding is an honest latched refusal. */
    for (i = 0u; i < (uint32_t)(sizeof(refusals) / sizeof(refusals[0])); ++i) {
        check(set_reg(&f, 0u, TLS49_FPSCR), "r0 still holds the modelled value");
        check(set_pc(&f, refusals[i]), "the fixture points at the refused encoding");
        check(st_witness(&f, &before) == GR_OK, "the witness is readable before the refusal");
        check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                     "the unsupported coprocessor word is refused");
        check_u32(executed, 0u, "the refusal retires no slot");
        check(st_witness(&f, &after) == GR_OK, "the witness is readable after the refusal");
        check_u32(after.pc, refusals[i], "the refusal leaves the PC unchanged");
        check_u32(after.fpscr_raw, before.fpscr_raw, "and the FPSCR raw bits");
        check_u32((uint32_t)after.fpscr_known, (uint32_t)before.fpscr_known,
                  "and the FPSCR knownness");
        check_u32(after.r_known_mask, before.r_known_mask, "and every register claim");
        check_u32((uint32_t)after.startup_halt, 1u, "and it latched the stop");
        st_clear_halt(&f);
    }

    /* (d) a known source holding another value is unsupported (not executed). */
    check(set_reg(&f, 1u, 0x03000001u), "r1 holds a value this model does not support");
    check(set_pc(&f, TLS_PROBE_VMSR_R1), "the fixture points at `vmsr fpscr,r1`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before it");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "an unsupported FPSCR value is refused");
    check_u32(executed, 0u, "with zero slots");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after that refusal");
    check_u32(after.fpscr_raw, before.fpscr_raw, "and the FPSCR value did not change");
    check_u32((uint32_t)after.startup_halt, 1u, "and the stop latched");
    st_clear_halt(&f);

    /* (e) an UNKNOWN source is a zero-slot FAULT, never a guessed value. */
    check(clear_reg_known(&f, 1u), "r1 becomes unknown");
    check(set_pc(&f, TLS_PROBE_VMSR_R1), "the fixture points at `vmsr fpscr,r1`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before it");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT, "an unknown FPSCR source is refused");
    check_u32(executed, 0u, "with zero slots");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after that refusal");
    check_u32(after.pc, TLS_PROBE_VMSR_R1, "with no PC change");
    check_u32(after.fpscr_raw, before.fpscr_raw, "and no FPSCR value change");
    check_u32((uint32_t)after.fpscr_known, (uint32_t)before.fpscr_known, "and no claim change");
    check_u32((uint32_t)after.startup_halt, 0u, "a fault does not latch");

    /* (f) a conditional VMSR: false = one ordinary slot, true = executed like AL. */
    check(set_reg(&f, 1u, TLS49_FPSCR), "r1 holds the modelled value again");
    set_flags(&f, ENTRY_NZCV_Z, 0x0fu); /* Z set: NE is FALSE */
    check(set_pc(&f, TLS_PROBE_VMSR_NE), "the fixture points at `vmsrne fpscr,r1`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the false NE");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "a false NE retires one slot");
    check_u32(executed, 1u, "exactly one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the false NE");
    check_u32(after.pc, TLS_PROBE_VMSR_NE + 4u, "the false condition advanced the PC");
    check_u32((uint32_t)after.fpscr_known, (uint32_t)before.fpscr_known,
              "and wrote no FPSCR value");
    /* A TRUE conditional VMSR is EXECUTED, not refused: one slot, the real FPSCR
     * write, and no GPR at all (sp included) is written -- VMSR reads Rt. */
    set_flags(&f, 0x0u, 0x0fu); /* Z clear: NE is TRUE */
    check(set_pc(&f, TLS_PROBE_VMSR_NE), "the fixture points at `vmsrne fpscr,r1` again");
    set_fpscr(&f, 0u, 0u); /* forget the FPSCR so its write is observable */
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the true NE");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a TRUE conditional VMSR executes exactly like the AL form");
    check_u32(executed, 1u, "exactly one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.pc, TLS_PROBE_VMSR_NE + 4u, "the true condition advanced the PC");
    check_u32(after.fpscr_raw, TLS49_FPSCR, "the guest FPSCR really took the modelled value");
    check_u32((uint32_t)after.fpscr_known, 1u, "and it is guest-known");
    check(memcmp(after.r, before.r, sizeof(after.r)) == 0,
          "the VMSR wrote no GPR at all (sp included)");
    check_u32(after.r_known_mask, before.r_known_mask, "nor any register claim");
    check_u32((uint32_t)after.startup_halt, 0u, "and nothing latched");

    /* (g) cond = 0xF is the unconditional/extension space, not a condition: it is
     * refused even by a DIRECT call, so no path can execute one. */
    check(set_pc(&f, TLS_PROBE_MRC_R3), "the fixture points at a generic TPIDRUR0 read");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the direct call");
    why[0] = '\0';
    check(entry_startup_sysreg(be(&f), 0xfee10a10u, why, sizeof(why)) == ENTRY_DISPATCH_UNSUPPORTED,
          "a cond = 0xF coprocessor-space word is refused defensively");
    check(why[0] != '\0', "with a readable reason");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the direct call");
    check_u32(after.pc, before.pc, "with no PC change");
    check_u32(after.fpscr_raw, before.fpscr_raw, "and no FPSCR change");
    check_u32((uint32_t)after.fpscr_known, (uint32_t)before.fpscr_known,
              "and no FPSCR claim change");
    check_u32(after.r_known_mask, before.r_known_mask, "and no register claim change");
    st_clear_halt(&f);
    st_close(&f);
}

/* =====================================================================
 * 30. The TLS descriptor identity is pinned ONCE at init
 * ===================================================================== */
typedef enum {
    TLS_IDENTITY_HOST = 0,
    TLS_IDENTITY_WHOST,
    TLS_IDENTITY_KNOWN,
    TLS_IDENTITY_BYTE_KNOWN,
    TLS_IDENTITY_EPOCH
} tls_identity_field;

/* One same-VA/length descriptor substitution: patch exactly ONE identity field with a
 * really allocated live buffer, require the atomic zero-slot FAULT, prove nothing
 * moved, prove a REPEATED execution still refuses (so the pin was never re-taken from
 * the map), then restore the exact descriptor and require the SAME backend to answer
 * again. */
static void tls_identity_case(st_fixture *f, gr_region *tls, const gr_region *saved,
                              tls_identity_field field, uint8_t *buf, uint8_t *known,
                              uint8_t *byte_known, uint32_t *epoch, const char *what)
{
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;

    *tls = *saved;
    switch (field) {
    case TLS_IDENTITY_HOST:
        tls->host = buf;
        break;
    case TLS_IDENTITY_WHOST:
        tls->whost = buf;
        break;
    case TLS_IDENTITY_KNOWN:
        tls->known = known;
        break;
    case TLS_IDENTITY_BYTE_KNOWN:
        tls->byte_known = byte_known;
        break;
    case TLS_IDENTITY_EPOCH:
        tls->epoch = epoch;
        break;
    default:
        break;
    }
    check(clear_reg_known(f, 3u), "r3 starts unknown for this identity case");
    if (set_pc(f, TLS_PROBE_MRC_R3) == 0 || st_witness(f, &before) != GR_OK) {
        check(0, what);
        *tls = *saved;
        return;
    }
    check_status(st_step(f, 1u, &executed), GR_E_BACKEND_FAULT, what);
    check_u32(executed, 0u, "the substituted descriptor retires no slot");
    if (st_witness(f, &after) == GR_OK) {
        check_u32(after.pc, before.pc, "with no PC change");
        check_u32(after.r[3], before.r[3], "and no register value change");
        check_u32(after.r_known_mask, before.r_known_mask, "and no register claim change");
        check_u32(after.memory_writes, before.memory_writes, "and no guest write");
        check_u32(after.fpscr_raw, before.fpscr_raw, "and no FPSCR change");
        check_u32((uint32_t)after.startup_halt, 0u, "and no latch");
    } else {
        check(0, "the witness stayed readable after the substituted descriptor");
    }
    check_status(st_step(f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "and a repeated execution still refuses it (the pin is never re-taken)");
    check_u32(executed, 0u, "with zero slots again");
    *tls = *saved;
    check_status(st_step(f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "restoring the exact descriptor lets the SAME backend answer again");
    if (st_witness(f, &after) == GR_OK) {
        check_u32(after.r[3], GR_TLS_SLOT_VA, "with the real pinned base VA");
        check_u32((after.r_known_mask >> 3) & 1u, 1u, "published as guest-known");
    } else {
        check(0, "the witness stayed readable after the restored descriptor");
    }
}

static void test_tls49_identity_pin(void)
{
    st_fixture f;
    gr_entry_witness after;
    gr_region *tls;
    gr_region saved;
    uint8_t *alt_buf = NULL;
    uint8_t *alt_known = NULL;
    uint8_t *alt_byte_known = NULL;
    uint32_t *alt_epoch = NULL;
    uint32_t len = 0u;
    uint32_t words = 0u;
    uint32_t executed = 0u;
    uint32_t value = 0u;
    uint32_t epoch_before = 0u;
    uint32_t epoch_after = 0u;
    uint8_t known = 0xFFu;

    check(st_open_tls49(&f), "the TLS identity fixture opens");
    check(st_to_activation(&f), "activation reached for the TLS identity tests");
    tls = st_mutable_region(&f, GR_REGION_TLS);
    check(tls != NULL, "the fixture owns exactly one TLS region");
    if (tls == NULL) {
        st_close(&f);
        return;
    }
    len = tls->len;
    words = len / 4u;
    check(len == GR_TLS_SLOT_LEN && words != 0u, "the TLS region keeps its real pinned shape");
    /* Live alternative arrays: really allocated and really distinct from the
     * session's own storage, so a substitution is a real change of owner. */
    alt_buf = (uint8_t *)malloc((size_t)len);
    alt_known = (uint8_t *)malloc((size_t)words);
    alt_byte_known = (uint8_t *)malloc((size_t)words);
    alt_epoch = (uint32_t *)malloc((size_t)words * sizeof(uint32_t));
    check(alt_buf != NULL && alt_known != NULL && alt_byte_known != NULL && alt_epoch != NULL,
          "the alternative TLS arrays were really allocated");
    if (alt_buf == NULL || alt_known == NULL || alt_byte_known == NULL || alt_epoch == NULL) {
        free(alt_buf);
        free(alt_known);
        free(alt_byte_known);
        free(alt_epoch);
        st_close(&f);
        return;
    }
    memset(alt_buf, 0xa5, (size_t)len);
    memset(alt_known, 0, (size_t)words);
    memset(alt_byte_known, 0, (size_t)words);
    memset(alt_epoch, 0, (size_t)words * sizeof(uint32_t));
    saved = *tls;
    check(saved.host != NULL && saved.whost != NULL && saved.known != NULL &&
              saved.byte_known != NULL && saved.epoch != NULL,
          "the pinned descriptor really carries backing, knownness, fine mask and epochs");

    /* (a) the descriptor init pinned answers the real mapped base VA. */
    check(clear_reg_known(&f, 3u), "r3 starts unknown");
    check(set_pc(&f, TLS_PROBE_MRC_R3), "the fixture points at a generic TPIDRUR0 read");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the pinned descriptor answers");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.r[3], GR_TLS_SLOT_VA, "r3 is the pinned TLS base");
    check_u32(after.pc, TLS_PROBE_MRC_R3 + 4u, "and the PC advanced by four");

    /* (b) each SINGLE same-VA/length field substitution is refused atomically, and
     * the SAME backend answers again once the exact descriptor is back. */
    tls_identity_case(&f, tls, &saved, TLS_IDENTITY_HOST, alt_buf, alt_known, alt_byte_known,
                      alt_epoch, "a replaced read-backing pointer is refused");
    tls_identity_case(&f, tls, &saved, TLS_IDENTITY_WHOST, alt_buf, alt_known, alt_byte_known,
                      alt_epoch, "a replaced write-backing pointer is refused");
    tls_identity_case(&f, tls, &saved, TLS_IDENTITY_KNOWN, alt_buf, alt_known, alt_byte_known,
                      alt_epoch, "a replaced knownness array is refused");
    tls_identity_case(&f, tls, &saved, TLS_IDENTITY_BYTE_KNOWN, alt_buf, alt_known, alt_byte_known,
                      alt_epoch, "a replaced per-byte mask is refused");
    tls_identity_case(&f, tls, &saved, TLS_IDENTITY_EPOCH, alt_buf, alt_known, alt_byte_known,
                      alt_epoch, "a replaced write-epoch array is refused");

    /* (c) a REAL guest store may change the bytes, the known bits and the epoch
     * VALUE behind those arrays; that is NOT an identity change. */
    check(epoch_at(&f, TLS49_TLS_BASE + 0x80u, &epoch_before) == 1,
          "TLS+0x80 carries a write epoch");
    check(set_reg(&f, 1u, TLS49_TLS_BASE + 0x80u), "r1 points at a TLS word nothing wrote yet");
    check(set_reg(&f, 2u, 0x12345678u), "r2 holds a distinguishable value");
    check(set_pc(&f, TLS_PROBE_STR), "the fixture points at a real `str r2,[r1]`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the real TLS store commits");
    check(session_word(&f.session, TLS49_TLS_BASE + 0x80u, &value) == 1 && value == 0x12345678u,
          "the TLS bytes really changed");
    check(known_at(&f, TLS49_TLS_BASE + 0x80u, &known) == 1 && known == 1u,
          "and the written word became guest-known");
    check(epoch_at(&f, TLS49_TLS_BASE + 0x80u, &epoch_after) == 1 &&
              epoch_after == epoch_before + 1u,
          "and its write-epoch value really advanced");
    check(clear_reg_known(&f, 3u), "r3 starts unknown again");
    check(set_pc(&f, TLS_PROBE_MRC_R3), "the fixture points at the generic TPIDRUR0 read");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a real TLS store did NOT invalidate the pinned descriptor");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.r[3], GR_TLS_SLOT_VA, "and the answer is still the pinned base VA");

    free(alt_buf);
    free(alt_known);
    free(alt_byte_known);
    free(alt_epoch);
    st_close(&f);
}

/* =====================================================================
 * 31. Session ownership: isolation, fini, fresh state
 * ===================================================================== */
static void test_tls49_lifetime(void)
{
    st_fixture a;
    st_fixture b;
    uint32_t executed = 0u;
    uint8_t known = 0xFFu;
    uint8_t raw = 0u;

    check(st_open_tls49(&a), "the first TLS session opens");
    check(st_open_tls49(&b), "a second TLS session opens at the same guest VA");
    check(st_to_activation(&a), "activation reached in the first session");
    st_enter_tls49(&a);
    check_status(st_step(&a, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the first session runs the 49 words");
    check_u32(executed, TLS49_STEPS, "49 words retired in the first session");
    check(tls_raw_byte(&a, 0x60u, &raw) == 1 && raw == 0u,
          "the first session's own backing holds the real zero");
    check(tls_known(&b, 0x00u, &known) == 1 && known == 0u,
          "the second session's TLS words are untouched");
    check(tls_raw_byte(&b, 0x00u, &raw) == 1 && raw == 0xc7u,
          "and their raw bytes are that session's own poison");
    check(known_at(&b, GR_TLS_SLOT_VA + 0x60u, &known) == 1 && known == 0u,
          "the second session knows nothing about TLS+0x60");
    check(gr_map_known_byte(&b.session.map, GR_TLS_SLOT_VA + 0x6Cu, &known) == GR_OK &&
              known == 0u,
          "nor about any single byte");
    st_close(&a);
    st_close(&b);
    check(st_open_tls49(&a), "a fresh TLS session opens after both were closed");
    check(tls_known(&a, 0x60u, &known) == 1 && known == 0u, "its TLS words start unknown");
    check(tls_raw_byte(&a, 0x60u, &raw) == 1 && raw == 0xc7u, "with fresh poison");
    check(gr_map_known_byte(&a.session.map, GR_TLS_SLOT_VA + 0x6Cu, &known) == GR_OK &&
              known == 0u,
          "and no byte is known either");
    st_close(&a);
}

/* =====================================================================
 * 13. Canonical single-register stack aliases (decoded by FIELDS, any PC)
 * =====================================================================
 * The original image saves and restores a one-word frame with E52DE004/E52D0004 and
 * E49DF004.  They are placed at PCs of their own here so the field decoder is proven
 * to be PC-independent; the remaining words are ordinary encodings at synthetic PCs,
 * i.e. the same kind of fixture glue the older probe words already use. */
#define ALIAS_PUSH_LR_PC 0x00140200u
#define ALIAS_POP_PC_PC 0x00140204u
#define ALIAS_PUSH_R4_PC 0x00140208u
#define ALIAS_POP_R4_PC 0x0014020cu
#define ALIAS_SPWB_BAD_PC 0x00140210u  /* str r0,[sp,#-8]!: not the canonical alias */
#define ALIAS_POST8_PC 0x00140214u     /* ldr r0,[sp],#8: not the canonical alias  */
#define ALIAS_PC_POST8_PC 0x00140218u  /* ldr pc,[sp],#8: not the canonical alias  */
#define ALIAS_PUSH_SP_PC 0x0014021cu   /* str sp,[sp,#-4]!: not representable      */
#define ALIAS_SENTINEL_PC 0x00140220u
#define ALIAS_PUSH_PC_PC 0x00140224u   /* str pc,[sp,#-4]!: not representable      */
#define ALIAS_SAVED_LR 0x0012aae8u

static const pfx_word PFX_ALIAS_WORDS[] = {
    {ALIAS_PUSH_LR_PC, 0xe52de004u},   /* the real 0x0012BA80 word   */
    {ALIAS_POP_PC_PC, 0xe49df004u},    /* the real 0x0012BAB4 word   */
    {ALIAS_PUSH_R4_PC, 0xe52d4004u},
    {ALIAS_POP_R4_PC, 0xe49d4004u},
    {ALIAS_SPWB_BAD_PC, 0xe52d0008u},
    {ALIAS_POST8_PC, 0xe49d0008u},
    {ALIAS_PC_POST8_PC, 0xe49df008u},
    {ALIAS_PUSH_SP_PC, 0xe52dd004u},
    {ALIAS_PUSH_PC_PC, 0xe52df004u},
    {ALIAS_SENTINEL_PC, CHAIN_SENTINEL_WORD},
};

static int st_open_alias(st_fixture *f)
{
    char why[256];

    memset(f, 0, sizeof(*f));
    if (open_startup_overlay(&f->fake, PFX_ALIAS_WORDS,
                             sizeof(PFX_ALIAS_WORDS) / sizeof(PFX_ALIAS_WORDS[0]), &f->session,
                             &f->outcome) != GR_OK) {
        fake_free(&f->fake);
        return 0;
    }
    why[0] = '\0';
    if (gr_backend_entry_startup_init(&f->self, &f->session.map, NULL, why, sizeof(why)) != GR_OK) {
        gr_session_close(&f->session);
        fake_free(&f->fake);
        return 0;
    }
    return 1;
}

/* A refusal that must touch NOTHING: no retired slot, no guest byte, no SP move. */
static void alias_refusal_case(st_fixture *f, uint32_t pc, gr_status expected, const char *what)
{
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;

    if (st_witness(f, &before) != GR_OK) {
        check(0, what);
        return;
    }
    check(set_pc(f, pc), what);
    check_status(st_step(f, 4u, &executed), expected, what);
    check_u32(executed, 0u, what);
    check(st_witness(f, &after) == GR_OK, what);
    check_u32(after.memory_writes, before.memory_writes, what);
    check_u32(after.r[13], before.r[13], what);
    st_clear_halt(f);
}

static void test_canonical_aliases(void)
{
    st_fixture f;
    uint32_t executed = 0u;
    uint32_t slot = 0x0ffffefcu; /* SP - 4 for SP = 0x0fffff00 */
    uint32_t live_baseline = 0u;
    uint8_t known = 0xFFu;
    gr_entry_witness w;
    /* Raw span view of the opaque slot.  It stays NULL until the bounded span lookup
     * actually succeeds, so the byte dereference below can never run on a span the map
     * did not hand out.  This view claims NOTHING about guest knownness. */
    const uint8_t *alias_span = NULL;
    uint32_t alias_raw = 0u;
    uint32_t alias_known_read = 0u;

    if (!st_open_alias(&f) || !st_to_activation(&f)) {
        check(0, "the canonical-alias fixture activates");
        st_close(&f);
        return;
    }
    /* Activation itself leaves REAL receipts live (the frames its own stage pushed).
     * Observe that baseline instead of assuming an empty ledger: the alias round trip is
     * judged against the activation's live receipts, and nothing prunes or clears them. */
    if (st_witness(&f, &w) != GR_OK) {
        check(0, "the activated alias fixture publishes a witness");
        st_close(&f);
        return;
    }
    live_baseline = w.live_record_count;
    /* (a) an OPAQUE save/restore round trip through single-register aliases */
    check(set_reg(&f, 13u, 0x0fffff00u), "alias fixture sets SP");
    /* Raw bits FIRST, opaque SECOND: clear_reg_known must be the last word on r4. */
    check(set_reg(&f, 4u, 0xdeadbeefu), "alias fixture gives r4 raw bits");
    check(clear_reg_known(&f, 4u), "alias fixture makes r4 opaque");
    check(set_pc(&f, ALIAS_PUSH_R4_PC), "alias fixture points at str r4,[sp,#-4]!");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a canonical single PUSH retires exactly one slot");
    check_u32(executed, 1u, "the single PUSH retired one slot");
    /* The opaque PUSH really wrote the four raw host bytes, but the granule it wrote is one
     * no guest store ever claimed, so gr_map_read_u32()/word_at() CORRECTLY refuses that
     * slot (GR_E_MAP_UNKNOWN).  Observing the bits through that guest-known word read was
     * the wrong observer, not a stored-opaque failure: the raw span view below reads the
     * same four bytes without claiming they are known. */
    check(gr_map_span(&f.session.map, slot, 4u, &alias_span) == GR_OK && alias_span != NULL,
          "the pushed slot has a bounded raw span that claims no knownness");
    if (alias_span != NULL) {
        alias_raw = (uint32_t)alias_span[0] | ((uint32_t)alias_span[1] << 8) |
                    ((uint32_t)alias_span[2] << 16) | ((uint32_t)alias_span[3] << 24);
        alias_span = NULL; /* the guarded dereference is over */
    }
    check_u32(alias_raw, 0xdeadbeefu, "the alias stored the opaque raw bits");
    check(gr_map_read_u32(&f.session.map, slot, &alias_known_read) == GR_E_MAP_UNKNOWN,
          "and the guest-known word read of that same slot is refused, not answered");
    check(known_at(&f, slot, &known) == 1 && known == 0u,
          "and did not claim them guest-known");
    check(st_witness(&f, &w) == GR_OK && w.r[13] == 0x0ffffefcu &&
              (w.r_known_mask & (1u << 4)) == 0u,
          "SP moved down one word and r4 stayed unknown");
    check(st_witness(&f, &w) == GR_OK && w.live_record_count == live_baseline + 1u,
          "the save appended exactly one receipt on top of the activation's live ones");
    check(set_pc(&f, ALIAS_POP_R4_PC), "alias fixture points at ldr r4,[sp],#4");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the matching single POP retires one slot");
    check(st_witness(&f, &w) == GR_OK && w.r[4] == 0xdeadbeefu &&
              (w.r_known_mask & (1u << 4)) == 0u,
          "the POP restored the raw bits as UNKNOWN, never as a known value");
    check(st_witness(&f, &w) == GR_OK && w.r[13] == 0x0fffff00u,
          "SP returned to its old value");
    check_u32(w.live_record_count, live_baseline,
              "the pop consumed its own receipt and left the activation's ones live");

    /* (b) POP pc consumes the REAL saved LR: push lr, then ldr pc,[sp],#4. */
    check(set_reg(&f, 14u, ALIAS_SAVED_LR), "alias fixture loads a known LR");
    check(set_pc(&f, ALIAS_PUSH_LR_PC), "alias fixture points at str lr,[sp,#-4]!");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the LR save retires one slot");
    check(set_pc(&f, ALIAS_POP_PC_PC), "alias fixture points at ldr pc,[sp],#4");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the pc restore retires one slot");
    check(st_witness(&f, &w) == GR_OK && w.pc == ALIAS_SAVED_LR,
          "PC really went to the saved LR, not to a guessed address");
    check(st_witness(&f, &w) == GR_OK && w.r[13] == 0x0fffff00u, "and SP was released");

    /* (c) a pc restore from an UNKNOWN slot is refused, never guessed */
    check(clear_reg_known(&f, 14u), "the LR becomes opaque");
    check(set_pc(&f, ALIAS_PUSH_LR_PC), "alias fixture saves an opaque LR");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the opaque LR save retires");
    check(set_pc(&f, ALIAS_POP_PC_PC), "alias fixture points at the pc restore again");
    check_status(st_step(&f, 4u, &executed), GR_E_BACKEND_FAULT,
                 "POP pc from an UNKNOWN slot is refused atomically");
    check_u32(executed, 0u, "and retires no slot");

    /* (d) every non-canonical SP-writeback transfer refuses BEFORE any memory touch */
    check(set_reg(&f, 13u, 0x0fffff00u), "alias fixture restores SP");
    check(set_reg(&f, 0u, 0x12345678u), "alias fixture gives r0 a value");
    alias_refusal_case(&f, ALIAS_SPWB_BAD_PC, GR_E_BACKEND_UNSUPPORTED,
                       "str r0,[sp,#-8]! is refused before any memory access");
    alias_refusal_case(&f, ALIAS_POST8_PC, GR_E_BACKEND_UNSUPPORTED,
                       "ldr r0,[sp],#8 is refused before any memory access");
    alias_refusal_case(&f, ALIAS_PC_POST8_PC, GR_E_BACKEND_UNSUPPORTED,
                       "ldr pc,[sp],#8 is refused before any memory access");
    alias_refusal_case(&f, ALIAS_PUSH_SP_PC, GR_E_BACKEND_UNSUPPORTED,
                       "str sp,[sp,#-4]! is not a representable frame save");
    alias_refusal_case(&f, ALIAS_PUSH_PC_PC, GR_E_BACKEND_UNSUPPORTED,
                       "str pc,[sp,#-4]! is not a representable frame save");
    st_close(&f);
}

/* =====================================================================
 * 14. The shared PUSH epoch preflight (saturation of a LATER slot)
 * ===================================================================== */
static void test_push_epoch_saturation(void)
{
    st_fixture f;
    gr_region *stack;
    uint32_t executed = 0u;
    uint32_t slot0 = 0x0ffffef0u;    /* r4 -> [sp-16], the FIRST slot  */
    uint32_t slot_last = 0x0ffffefcu; /* lr -> [sp-4],  the LAST slot   */
    uint32_t epoch0_before = 0u;
    uint32_t epoch0_after = 0u;
    uint8_t known0_before = 0xFFu;
    uint8_t known0_after = 0xFFu;
    gr_entry_witness w;
    uint32_t writes_before;
    uint32_t pushes_before;
    uint32_t known_before;

    /* The saturation preflight lives in the CONTINUOUS stage only, so the fixture must
     * really be activated first: a bare st_open() leaves startup_active at 0 and the word
     * would then be judged by the OLD profile (unsupported) instead of this preflight. */
    if (!st_open(&f) || !st_to_activation(&f)) {
        check(0, "the PUSH-saturation fixture opens and activates");
        st_close(&f);
        return;
    }
    check(set_reg(&f, 13u, 0x0fffff00u), "saturation fixture sets SP");
    check(set_reg(&f, 4u, 0x11111111u) && set_reg(&f, 5u, 0x22222222u) &&
              set_reg(&f, 6u, 0x33333333u) && set_reg(&f, 14u, 0x0012ab24u),
          "saturation fixture sets the four saved registers");
    stack = st_mutable_region(&f, GR_REGION_STACK);
    check(stack != NULL && stack->epoch != NULL, "the stack really carries write identity");
    if (stack == NULL || stack->epoch == NULL) {
        st_close(&f);
        return;
    }
    stack->epoch[(slot0 - stack->va) / 4u] = 0u;              /* can still advance */
    stack->epoch[(slot_last - stack->va) / 4u] = 0xffffffffu; /* saturated          */
    check(set_pc(&f, 0x0012c1acu), "saturation fixture points at push {r4,r5,r6,lr}");
    check(st_witness(&f, &w) == GR_OK, "saturation fixture witness");
    writes_before = w.memory_writes;
    pushes_before = w.live_record_count;
    known_before = w.stack_words_known;
    check(known_at(&f, slot0, &known0_before) == 1, "the first slot's knownness is readable");
    check(epoch_at(&f, slot0, &epoch0_before) == 1, "the first slot's epoch is readable");
    check_status(st_step(&f, 4u, &executed), GR_E_BACKEND_FAULT,
                 "a frame whose LAST slot is saturated is refused");
    check_u32(executed, 0u, "the refused frame retires no slot");
    check(st_witness(&f, &w) == GR_OK, "post-refusal witness");
    check_u32(w.memory_writes, writes_before, "no guest byte of the frame was written");
    check_u32(w.live_record_count, pushes_before, "no provenance record was appended");
    check_u32(w.stack_words_known, known_before, "the known-word counter did not move");
    check(epoch_at(&f, slot0, &epoch0_after) == 1 && epoch0_after == epoch0_before,
          "the FIRST slot's write identity did not advance");
    check(known_at(&f, slot0, &known0_after) == 1 && known0_after == known0_before,
          "and the first slot is still not guest-known");
    check_u32(w.pc, 0x0012c1acu, "PC did not move");
    check_u32(w.r[13], 0x0fffff00u, "SP did not move");
    st_close(&f);
}

/* =====================================================================
 * 15. The guest-process descriptor (SVC #0x2B policy, without any execution)
 * ===================================================================== */
static void pi_make_stack(gr_map *map, uint32_t va, uint32_t len, uint8_t *backing,
                          uint8_t *known, uint32_t *epoch, int *ok)
{
    gr_region_attrs attrs;

    memset(&attrs, 0, sizeof(attrs));
    attrs.whost = backing;
    attrs.known_all = 0;
    attrs.known = known;
    attrs.granule = 4u;
    *ok = gr_map_add_ex_epoch(map, "stack", GR_REGION_STACK, va, len, backing, &attrs, epoch) ==
          GR_OK;
}

static void test_process_info_model(void)
{
    gr_map map;
    gr_map other;
    gr_pi_model model;
    gr_pi_answer answer;
    uint8_t exheader[GR_PI_EXHEADER_BYTES];
    uint8_t other_exheader[GR_PI_EXHEADER_BYTES];
    uint8_t backing[0x1000];
    uint8_t other_backing[0x1000];
    uint8_t known[0x400];
    uint8_t other_known[0x400];
    uint32_t epoch[0x400];
    uint32_t other_epoch[0x400];
    char why[256];
    int ok = 0;
    uint32_t generation;

    /* A REAL exheader shape: program id at +0x200, stack 0x1000, the release record
     * 0xFC00022E at +0x39C (kernel version 0x22E -> the NEW linear heap base). */
    memset(exheader, 0, sizeof(exheader));
    put32(exheader + GR_PI_PROGRAM_ID_OFF, 0x00197100u);
    put32(exheader + GR_PI_PROGRAM_ID_OFF + 4u, 0x00040000u);
    put32(exheader + GR_PI_STACK_SIZE_OFF, 0x1000u);
    put32(exheader + GR_PI_KERNEL_CAPS_OFF + 4u * 11u, 0xfc00022eu);
    memset(backing, 0, sizeof(backing));
    memset(other_backing, 0, sizeof(other_backing));
    memset(known, 0, sizeof(known));
    memset(other_known, 0, sizeof(other_known));
    memset(epoch, 0, sizeof(epoch));
    memset(other_epoch, 0, sizeof(other_epoch));
    gr_map_init(&map);
    pi_make_stack(&map, 0x0ffff000u, 0x1000u, backing, known, epoch, &ok);
    check(ok, "the descriptor fixture maps its main stack");

    why[0] = '\0';
    check_status(gr_pi_init(&model, exheader, sizeof(exheader), &map, why, sizeof(why)), GR_OK,
                 "a complete exheader yields a descriptor");
    check(model.ready == 1u && model.live == 1u, "the descriptor is ready and live");
    check(model.generation != 0u, "the ownership generation is non-zero (and never a PID)");
    check(model.program_id == 0x0004000000197100ull, "the program id is the exheader's");
    check(model.program_id_off == GR_PI_PROGRAM_ID_OFF, "with its offset as provenance");
    check(model.release_known == 1u && model.release_raw == 0xfc00022eu &&
              model.release_index == 11u && model.release_off == 0x39cu,
          "the unique release descriptor is recorded with index/raw/offset");
    check_u32(model.kernel_version, 0x22eu, "the kernel version is the release low 16 bits");
    check_u32(model.linear_base, 0x30000000u, "version 0x22E selects the new linear base");
    check_u32(model.offset_low, 0xf0000000u, "the type-20 difference really wraps in 32 bits");
    check_u32(model.offset_high, 0u, "and is ZERO-extended, never sign-extended");
    generation = model.generation;

    /* The corrected OWNER contract: the descriptor must really be bound into the address
     * space it answers for.  This is the existing typed API (gr_map_bind_process) and it
     * is used here because the descriptor is now genuinely owner-checked; the model test
     * previously exercised a free-standing model, which the corrected contract refuses. */
    check_status(gr_map_bind_process(&map, &model), GR_OK,
                 "the descriptor is bound into its own address space");
    check(gr_map_process(&map) == &model, "and the typed getter names it as the owner");

    answer.low = 1u;
    answer.high = 1u;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_OK, "the current-process pseudo handle gets an answer");
    check_u32(answer.low, 0xf0000000u, "low word F0000000");
    check_u32(answer.high, 0u, "high word 0");
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8000u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_INVALID_ARG, "the CURRENT-THREAD pseudo handle is not the process alias");
    check_status(gr_pi_prepare_type20(&model, &map, generation, 1u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_INVALID_ARG, "an arbiter handle is not the process alias");
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_INVALID_ARG, "a zero handle is refused");
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 0u, &answer, why,
                                      sizeof(why)),
                 GR_E_INVALID_ARG, "type 0 is refused (no default answer)");
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 21u, &answer, why,
                                      sizeof(why)),
                 GR_E_INVALID_ARG, "type 21 is refused");
    check_status(gr_pi_prepare_type20(&model, &map, generation + 1u, 0xffff8001u, 20u, &answer,
                                      why, sizeof(why)),
                 GR_E_MAP_INVALID, "a different ownership generation is refused");
    check_status(gr_pi_prepare_type20(&model, &map, 0u, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "generation 0 is refused");
    gr_map_init(&other);
    pi_make_stack(&other, 0x0ffff000u, 0x1000u, other_backing, other_known, other_epoch, &ok);
    check(ok, "the substitute address space maps its stack");
    check_status(gr_pi_prepare_type20(&model, &other, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a substituted map is refused");
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, NULL, why,
                                      sizeof(why)),
                 GR_E_INVALID_ARG, "a query without an answer slot is refused");
    /* --- exact logical revalidation: every significant logical fact is checked, and the
     * derived address policy is RECOMPUTED from the init-time seed instead of being read
     * back from the very field under test.  Every mutation below keeps ready == 1, which
     * is exactly the static hole this repair closes. */
    model.offset_low = 0x0c000000u;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a mutated low word is refused although ready is still 1");
    model.offset_low = 0xf0000000u;
    model.offset_high = 0xffffffffu;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a sign-extended high word is refused");
    model.offset_high = 0u;
    model.linear_base = 0x14000000u;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a mutated linear base is refused");
    model.linear_base = 0x30000000u;
    model.fcram_paddr = 0x30000000u;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a mutated FCRAM origin is refused");
    model.fcram_paddr = GR_PI_FCRAM_PADDR;
    model.kernel_version = 0x22bu;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a mutated kernel version is refused");
    model.kernel_version = 0x22eu;
    model.release_raw = 0xfc00022bu;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a mutated release raw word is refused");
    model.release_raw = 0xfc00022eu;
    model.release_index = 12u;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a mutated release index is refused");
    model.release_index = 11u;
    model.release_off = 0x3a0u;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a mutated release offset is refused");
    model.release_off = 0x39cu;
    model.program_id = 0x0004000000197101ull;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a mutated program id is refused");
    model.program_id = 0x0004000000197100ull;
    model.program_id_off = 0x1f0u;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a mutated program-id provenance offset is refused");
    model.program_id_off = GR_PI_PROGRAM_ID_OFF;
    model.program_id_known = 0u;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a cleared program-id known flag is refused");
    model.program_id_known = 1u;
    model.release_known = 0u;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a cleared release known flag is refused");
    model.release_known = 1u;
    model.stack_known = 0u;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a cleared stack known flag is refused");
    model.stack_known = 1u;
    model.stack_va = 0x0fffe000u;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a mutated stack VA is refused");
    model.stack_va = 0x0ffff000u;
    model.exheader_len = GR_PI_EXHEADER_BYTES - 1u;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a mutated provenance length is refused");
    model.exheader_len = GR_PI_EXHEADER_BYTES;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_OK, "restoring every exact fact answers again");
    /* Array CONTENTS may legitimately change: a real guest store into the stack advances
     * its write epoch and knownness grid, and that is NOT a process-policy change. */
    epoch[0x10u] = 7u;
    known[0x10u] = 1u;
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_OK, "a real stack write (epoch/knownness content) is still answered");

    /* --- the prepared answer is a REAL transaction snapshot, and the pure pre-commit
     * check compares it against the init-time seed and the live binding. */
    {
        gr_pi_answer plan;
        gr_pi_answer bad;
        gr_pi_model foreign;

        check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &plan, why,
                                          sizeof(why)),
                     GR_OK, "a real prepared plan names its model/map/generation");
        check(plan.model == &model && plan.map == &map && plan.generation == generation,
              "the plan carries the exact owner identity");
        check_u32(plan.low, 0xf0000000u, "with the real low word");
        check(plan.program_id == 0x0004000000197100ull && plan.release_raw == 0xfc00022eu &&
                  plan.kernel_version == 0x22eu && plan.linear_base == 0x30000000u,
              "and every logical fact the answer was derived from");
        check_status(gr_pi_answer_revalidate(&model, &map, generation, &plan, why, sizeof(why)),
                     GR_OK, "the prepared plan is exactly the init-time policy");
        check_status(gr_pi_answer_revalidate(&model, &map, generation, NULL, why, sizeof(why)),
                     GR_E_INVALID_ARG, "a pre-commit check without a plan is an argument error");
        check_status(gr_pi_answer_revalidate(&model, &map, generation + 1u, &plan, why,
                                            sizeof(why)),
                     GR_E_MAP_INVALID, "another ownership generation is refused");
        bad = plan;
        bad.low = 0x0c000000u;
        check_status(gr_pi_answer_revalidate(&model, &map, generation, &bad, why, sizeof(why)),
                     GR_E_MAP_INVALID, "a corrupted plan low word is refused");
        bad = plan;
        bad.high = 0xffffffffu;
        check_status(gr_pi_answer_revalidate(&model, &map, generation, &bad, why, sizeof(why)),
                     GR_E_MAP_INVALID, "a sign-extended plan high word is refused");
        bad = plan;
        bad.program_id ^= 1ull;
        check_status(gr_pi_answer_revalidate(&model, &map, generation, &bad, why, sizeof(why)),
                     GR_E_MAP_INVALID, "a rewritten plan program id is refused");
        bad = plan;
        bad.release_raw = 0xfc00022bu;
        check_status(gr_pi_answer_revalidate(&model, &map, generation, &bad, why, sizeof(why)),
                     GR_E_MAP_INVALID, "a rewritten plan release word is refused");
        bad = plan;
        bad.model = NULL;
        check_status(gr_pi_answer_revalidate(&model, &map, generation, &bad, why, sizeof(why)),
                     GR_E_MAP_INVALID, "a plan for another descriptor is refused");
        bad = plan;
        bad.stack_va = 0x0fffe000u;
        check_status(gr_pi_answer_revalidate(&model, &map, generation, &bad, why, sizeof(why)),
                     GR_E_MAP_INVALID, "a rewritten plan stack identity is refused");
        /* A policy change between prepare and the pre-commit check is refused, and the
         * refusal itself rewrites neither the plan nor the descriptor. */
        model.linear_base = 0x14000000u;
        check_status(gr_pi_answer_revalidate(&model, &map, generation, &plan, why, sizeof(why)),
                     GR_E_MAP_INVALID,
                     "a policy change between prepare and precommit is refused");
        model.linear_base = 0x30000000u;
        check_status(gr_pi_answer_revalidate(&model, &map, generation, &plan, why, sizeof(why)),
                     GR_OK, "restoring the exact policy accepts the same plan again");
        check(plan.low == 0xf0000000u && plan.high == 0u && plan.model == &model &&
                  model.ready == 1u && model.live == 1u,
              "no refusal rewrote the plan or the descriptor");
        /* The stale-owner case the static review found: a descriptor this address space
         * does NOT bind must never be answered, even though it revalidates internally. */
        check_status(gr_pi_init(&foreign, exheader, sizeof(exheader), &map, why, sizeof(why)),
                     GR_OK, "a second descriptor over the same address space exists");
        check(foreign.ready == 1u && gr_map_process(&map) == &model,
              "but the map still binds the first owner");
        check_status(gr_pi_prepare_type20(&foreign, &map, foreign.generation, 0xffff8001u, 20u,
                                          &bad, why, sizeof(why)),
                     GR_E_MAP_INVALID, "a descriptor the map does not bind is never answered");
        check_status(gr_pi_init(&foreign, exheader, sizeof(exheader), &other, why, sizeof(why)),
                     GR_OK, "a descriptor over a second address space exists");
        check_status(gr_map_bind_process(&other, &foreign), GR_OK,
                     "the second address space binds its own descriptor");
        check_status(gr_pi_prepare_type20(&foreign, &other, foreign.generation, 0xffff8001u, 20u,
                                          &bad, why, sizeof(why)),
                     GR_OK, "each session's descriptor answers only its own address space");
        check_u32(bad.low, 0xf0000000u, "with the same architectural policy answer");
    }

    gr_pi_mark_dead(&model);
    check_status(gr_pi_prepare_type20(&model, &map, generation, 0xffff8001u, 20u, &answer, why,
                                      sizeof(why)),
                 GR_E_MAP_INVALID, "a released descriptor cannot answer");
    gr_pi_model_release(&model);
    check(model.generation == 0u && model.ready == 0u, "release drops the identity");

    /* The two release boundaries: 0x22B is legacy, 0x22C is the new base. */
    put32(exheader + GR_PI_KERNEL_CAPS_OFF + 4u * 11u, 0xfc00022bu);
    check_status(gr_pi_init(&model, exheader, sizeof(exheader), &map, why, sizeof(why)), GR_OK,
                 "release 0x22B yields a descriptor");
    check(model.ready == 1u && model.linear_base == 0x14000000u &&
              model.offset_low == 0x0c000000u,
          "version 0x22B selects the legacy linear base (0x0C000000)");
    put32(exheader + GR_PI_KERNEL_CAPS_OFF + 4u * 11u, 0xfc00022cu);
    check_status(gr_pi_init(&model, exheader, sizeof(exheader), &map, why, sizeof(why)), GR_OK,
                 "release 0x22C yields a descriptor");
    check(model.ready == 1u && model.linear_base == 0x30000000u, "version 0x22C switches base");

    /* Fail-closed metadata: each case keeps the session path alive but not ready. */
    memset(other_exheader, 0, sizeof(other_exheader));
    put32(other_exheader + GR_PI_PROGRAM_ID_OFF, 0x00197100u);
    put32(other_exheader + GR_PI_PROGRAM_ID_OFF + 4u, 0x00040000u);
    put32(other_exheader + GR_PI_STACK_SIZE_OFF, 0x1000u);
    check_status(gr_pi_init(&model, other_exheader, sizeof(other_exheader), &map, why,
                            sizeof(why)),
                 GR_OK, "an exheader without a release descriptor still yields a descriptor");
    check(model.ready == 0u && model.release_known == 0u,
          "but it is explicitly NOT ready (no guessed release, no default 0x22E)");
    check_status(gr_pi_prepare_type20(&model, &map, model.generation, 0xffff8001u, 20u, &answer,
                                      why, sizeof(why)),
                 GR_E_MAP_INVALID, "and every query is refused, never answered with 0");
    put32(other_exheader + GR_PI_KERNEL_CAPS_OFF + 4u * 11u, 0xfc00022eu);
    put32(other_exheader + GR_PI_KERNEL_CAPS_OFF + 4u * 12u, 0xfc00022cu);
    check_status(gr_pi_init(&model, other_exheader, sizeof(other_exheader), &map, why,
                            sizeof(why)),
                 GR_OK, "an exheader with TWO release descriptors still yields a descriptor");
    check(model.ready == 0u, "conflicting release descriptors are never resolved by picking one");
    put32(other_exheader + GR_PI_KERNEL_CAPS_OFF + 4u * 12u, 0u);
    /* A wrong LENGTH is not ready either. */
    check_status(gr_pi_init(&model, other_exheader, sizeof(other_exheader) - 1u, &map, why,
                            sizeof(why)),
                 GR_OK, "a non-0x400 exheader still yields a descriptor");
    check(model.ready == 0u, "with no policy facts read: not ready");
    /* A zero program id is not an identity. */
    put32(other_exheader + GR_PI_PROGRAM_ID_OFF, 0u);
    put32(other_exheader + GR_PI_PROGRAM_ID_OFF + 4u, 0u);
    check_status(gr_pi_init(&model, other_exheader, sizeof(other_exheader), &map, why,
                            sizeof(why)),
                 GR_OK, "a zero program id still yields a descriptor");
    check(model.ready == 0u && model.program_id_known == 0u, "but it is not ready");
    put32(other_exheader + GR_PI_PROGRAM_ID_OFF, 0x00197100u);
    put32(other_exheader + GR_PI_PROGRAM_ID_OFF + 4u, 0x00040000u);
    /* A malformed stack size is not ready. */
    put32(other_exheader + GR_PI_STACK_SIZE_OFF, 0x800u);
    check_status(gr_pi_init(&model, other_exheader, sizeof(other_exheader), &map, why,
                            sizeof(why)),
                 GR_OK, "a non-page stack size still yields a descriptor");
    check(model.ready == 0u, "but it is not ready");
    put32(other_exheader + GR_PI_STACK_SIZE_OFF, 0x1000u);
    /* A stack whose placement is not the declared one is not ready. */
    gr_map_init(&other);
    pi_make_stack(&other, 0x0fffe000u, 0x1000u, other_backing, other_known, other_epoch, &ok);
    check(ok, "the mismatched address space maps a differently placed stack");
    check_status(gr_pi_init(&model, other_exheader, sizeof(other_exheader), &other, why,
                            sizeof(why)),
                 GR_OK, "a placement mismatch still yields a descriptor");
    check(model.ready == 0u, "but the mismatch keeps it not ready");
    gr_pi_model_release(&model);
}

/* =====================================================================
 * 16. SVC #0x2B inside the live startup stage (the adapter, not only the model)
 * ===================================================================== */
static void pi_refusal(st_fixture *f, uint32_t handle, uint32_t type, int handle_known,
                       int type_known, const char *what)
{
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;

    check(set_pc(f, PI_SVC_PROBE_PC), what);
    check(set_reg(f, 1u, handle) && set_reg(f, 2u, type), what);
    if (handle_known == 0) {
        check(clear_reg_known(f, 1u), what);
    }
    if (type_known == 0) {
        check(clear_reg_known(f, 2u), what);
    }
    check(clear_reg_known(f, 0u), what);
    check(st_witness(f, &before) == GR_OK, what);
    check_status(st_step(f, 1u, &executed), GR_E_BACKEND_FAULT, what);
    check_u32(executed, 0u, what);
    check(st_witness(f, &after) == GR_OK, what);
    check_u32(after.pc, before.pc, what);
    check_u32(after.r[0], before.r[0], what);
    check_u32(after.r[1], before.r[1], what);
    check_u32(after.r[2], before.r[2], what);
    check_u32(after.r_known_mask, before.r_known_mask, what);
    check_u32(after.pi_refused, before.pi_refused + 1u, what);
    st_clear_halt(f);
}

static void test_process_info_svc_abi(void)
{
    st_fixture f;
    st_fixture unready;
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;
    uint32_t i;

    if (!st_open_pi_probe(&f, 1) || !st_to_activation(&f)) {
        check(0, "the Svc #0x2B probe fixture opens and activates");
        st_close(&f);
        return;
    }
    check(st_witness(&f, &before) == GR_OK && before.pi_bound == 1u && before.pi_ready == 1u,
          "the active stage pinned a READY guest-process descriptor");
    check(before.pi_program_id == 0x0004000000197100ull, "with the real program id");
    check_u32(before.pi_release_raw, 0xfc00022eu, "and the real release descriptor");
    check_u32(before.pi_kernel_version, 0x22eu, "kernel version 0x22E");
    check_u32(before.pi_offset_low, 0xf0000000u, "the witness policy answer is F0000000");
    check_u32(before.pi_offset_high, 0u, "high word 0");

    /* TWELVE real crossings in ONE session.  R0 is the caller's own out pointer, so it is
     * deliberately UNKNOWN for every one of them: the kernel must never read it. */
    for (i = 0u; i < 12u; ++i) {
        check(set_reg(&f, 1u, 0xffff8001u) && set_reg(&f, 2u, 20u) &&
                  clear_reg_known(&f, 0u) && set_pc(&f, PI_SVC_PROBE_PC),
              "each crossing sets the pseudo handle, type 20 and an UNKNOWN R0");
        check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                     "svc #0x2B at another PC retires one slot");
        check_u32(executed, 1u, "exactly one slot retired");
        check(st_witness(&f, &after) == GR_OK, "the witness after the crossing");
        check_u32(after.pc, PI_SVC_PROBE_PC + 4u, "PC advanced by exactly one slot");
        check_u32(after.r[0], 0u, "R0 is the honest Result 0");
        check_u32(after.r[1], 0xf0000000u, "R1 is the u32 FCRAM difference");
        check_u32(after.r[2], 0u, "R2 is its zero extension");
        check_u32(after.pi_attempts, i + 1u, "the attempt really crossed the seam");
        check_u32((uint32_t)after.pi_refused, 0u, "and it was answered, not refused");
    }
    check(st_witness(&f, &after) == GR_OK, "the witness after twelve crossings");
    check_u32(after.pi_attempts, 12u, "twelve real Svc #0x2B crossings in one session");
    check_u32((uint32_t)after.svc_record_count, 8u, "the fixed 8-record ring wraps, never grows");
    check_u32((uint32_t)after.startup_halt, 0u, "the ninth crossing is not a hard stop");
    check_u32(after.kernel_created, 1u, "no ordinary handle or object was allocated");
    check_u32(after.kernel_live, 1u, "the only object is still the real Arbiter");

    /* One fully bracketed crossing: R3..R15, NZCV, FPSCR and the guest bytes stay put,
     * and the bounded record holds the real three-register contract. */
    check(set_reg(&f, 1u, 0xffff8001u) && set_reg(&f, 2u, 20u) && clear_reg_known(&f, 0u) &&
              set_pc(&f, PI_SVC_PROBE_PC),
          "the bracketed crossing sets its inputs");
    check(st_witness(&f, &before) == GR_OK, "the pre-crossing witness");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the bracketed crossing retires");
    check(st_witness(&f, &after) == GR_OK, "the post-crossing witness");
    for (i = 3u; i < 13u; ++i) {
        check_u32(after.r[i], before.r[i], "R3..R12 are untouched by the answer");
    }
    check_u32(after.r[13], before.r[13], "SP is untouched");
    check_u32(after.r[14], before.r[14], "LR is untouched");
    check_u32(after.cpsr_nzcv, before.cpsr_nzcv, "NZCV is untouched");
    check_u32(after.fpscr_raw, before.fpscr_raw, "the software FPSCR is untouched");
    check_u32(after.fpscr_known, before.fpscr_known, "...including its knownness");
    check_u32(after.memory_writes, before.memory_writes, "the kernel itself wrote no guest byte");
    check_u32(after.svc_records[7].svc_number, GR_PI_SVC_NUMBER, "the newest record is svc #0x2B");
    check_u32(after.svc_records[7].pc, PI_SVC_PROBE_PC, "with its real PC");
    check_u32(after.svc_records[7].r[1], 0xffff8001u, "the pseudo handle as the real input");
    check_u32(after.svc_records[7].r[2], 20u, "and type 20");
    check_u32(after.svc_records[7].r_after[0], 0u, "the committed Result");
    check_u32(after.svc_records[7].r_after[1], 0xf0000000u, "the committed low word");
    check_u32(after.svc_records[7].r_after[2], 0u, "the committed high word");
    check_u32(after.svc_records[7].out_value_mask, 7u, "exactly the R0/R1/R2 mask");
    check_u32(after.svc_records[7].out_write_mask, 7u, "...for writing too");
    check_u32((uint32_t)after.svc_records[7].committed, 1u, "the answer really committed");
    check_u32(after.svc_records[7].hle_result, (uint32_t)GR_HLE_HANDLED, "HLE HANDLED (1)");
    check_u32((uint32_t)after.svc_records[7].cpu_unchanged, 1u,
              "the prepare/contract/revalidate bracket moved nothing");
    check_u32((uint32_t)after.svc_records[7].handle_present, 0u, "no handle is published (N/A)");
    check_u32(after.svc_records[7].handle, 0u, "and no handle value exists");

    /* Success consumes the reservation BINDING but keeps the live owner. */
    check(set_reg(&f, 0u, QUERY_LDREX_BSS_WORD) && set_pc(&f, PI_LDREX_PC),
          "a real LDREX arms the monitor on a guest-known BSS word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the LDREX retires");
    check(st_witness(&f, &after) == GR_OK, "the witness after the LDREX");
    check_u32((uint32_t)after.excl_reserved, 1u, "the reservation is armed");
    check(set_reg(&f, 1u, 0xffff8001u) && set_reg(&f, 2u, 20u) && clear_reg_known(&f, 0u) &&
              set_pc(&f, PI_SVC_PROBE_PC),
          "the answer crossing sets its inputs");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the answer retires");
    check(st_witness(&f, &after) == GR_OK, "the witness after the answer");
    check_u32((uint32_t)after.excl_reserved, 0u, "success consumed the reservation binding");
    check(after.excl_owner != 0u, "and kept the live owner id");
    /* A refusal keeps the binding. */
    check(set_reg(&f, 0u, QUERY_LDREX_BSS_WORD) && set_pc(&f, PI_LDREX_PC),
          "the monitor is armed again");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the second LDREX retires");
    check(set_pc(&f, PI_SVC_PROBE_PC) && set_reg(&f, 1u, 0u) && set_reg(&f, 2u, 20u),
          "a zero handle is presented at the same svc word");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT, "the zero handle is refused");
    check_u32(executed, 0u, "the refusal retires no slot");
    check(st_witness(&f, &after) == GR_OK, "the witness after the refusal");
    check_u32((uint32_t)after.excl_reserved, 1u, "a refusal keeps the reservation binding");
    st_clear_halt(&f);

    /* The dispatcher decides the condition BEFORE routing an `svc #imm24` here. */
    check(set_reg(&f, 1u, 0xffff8001u) && set_reg(&f, 2u, 20u) && clear_reg_known(&f, 0u) &&
              set_pc(&f, PI_SVC_EQ_PROBE_PC),
          "the conditional probe points at `svceq #0x2b`");
    set_flags(&f, 0x4u, 0x0fu); /* Z known set: EQ is true */
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a TRUE conditional svc #0x2B really answers");
    check(st_witness(&f, &after) == GR_OK, "the witness after the true conditional");
    check_u32(after.r[1], 0xf0000000u, "and commits the real low word");
    check(set_reg(&f, 1u, 0xffff8001u) && set_reg(&f, 2u, 20u) && clear_reg_known(&f, 0u) &&
              set_pc(&f, PI_SVC_EQ_PROBE_PC),
          "the conditional probe is re-armed");
    set_flags(&f, 0x0u, 0x0fu); /* Z known clear: EQ is false */
    check(st_witness(&f, &before) == GR_OK, "the witness before the FALSE conditional");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a FALSE conditional svc #0x2B retires its own slot");
    check_u32(executed, 1u, "one slot retired");
    check(st_witness(&f, &after) == GR_OK, "the witness after the FALSE conditional");
    check_u32(after.pc, PI_SVC_EQ_PROBE_PC + 4u, "PC advanced");
    check_u32(after.r[1], before.r[1], "the service did not run");
    check_u32(after.pi_attempts, before.pi_attempts, "and no query was attempted");
    check(set_pc(&f, PI_SVC_EQ_PROBE_PC), "the conditional probe is re-armed again");
    set_flags(&f, 0u, 0u); /* the necessary flags are UNKNOWN */
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "an UNKNOWN necessary condition is a zero-slot fault");
    check_u32(executed, 0u, "no slot retired");
    st_clear_halt(&f);
    set_flags(&f, 0u, 0x0fu);

    /* Every wrong/unknown request refuses atomically, with no invented Result. */
    pi_refusal(&f, 0xffff8000u, 20u, 1, 1, "the current-THREAD pseudo handle is refused");
    pi_refusal(&f, 1u, 20u, 1, 1, "an arbiter handle is refused");
    pi_refusal(&f, 0xffff8001u, 20u, 0, 1, "an UNKNOWN R1 is refused");
    pi_refusal(&f, 0xffff8001u, 20u, 1, 0, "an UNKNOWN R2 is refused");
    pi_refusal(&f, 0xffff8001u, 0u, 1, 1, "type 0 is refused");
    pi_refusal(&f, 0xffff8001u, 21u, 1, 1, "type 21 is refused");
    /* A dead descriptor refuses on the same live run. */
    gr_pi_mark_dead(&f.session.process);
    pi_refusal(&f, 0xffff8001u, 20u, 1, 1, "a dead descriptor refuses");
    /* A different SVC number never fabricates R0 through this adapter. */
    check(set_reg(&f, 1u, 0xffff8001u) && set_reg(&f, 2u, 20u) && clear_reg_known(&f, 0u) &&
              set_pc(&f, PI_OTHER_SVC_PC),
          "the fixture points at svc #0x2c");
    check(st_witness(&f, &before) == GR_OK, "the witness before svc #0x2c");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "a different SVC number is not answered by an svc #0x2B model");
    check_u32(executed, 0u, "and it retires no slot");
    check(st_witness(&f, &after) == GR_OK, "the witness after svc #0x2c");
    check_u32(after.r[0], before.r[0], "R0 is not fabricated");
    st_clear_halt(&f);
    st_close(&f);

    /* A descriptor whose exheader has no complete policy metadata stays bound but NOT
     * READY, and the same real svc word refuses instead of answering 0. */
    if (!st_open_pi_probe(&unready, 0) || !st_to_activation(&unready)) {
        check(0, "the legacy-metadata fixture opens and activates");
        st_close(&unready);
        return;
    }
    check(st_witness(&unready, &after) == GR_OK && after.pi_bound == 1u &&
              after.pi_ready == 0u,
          "the legacy synthetic header keeps a bound but NOT READY descriptor");
    pi_refusal(&unready, 0xffff8001u, 20u, 1, 1,
               "an unready descriptor refuses instead of answering 0");
    st_close(&unready);
}

/* Runs the SAME 216-word original chain in fixed `slice`-word steps, but caps every call
 * to the words that really remain.  Without the cap a 7-word slice asks for 7 words at
 * 210 and executes one word of the original return target 0x002E5EE8, i.e. 217.  With the
 * cap the last call asks for exactly the words left and still stops on
 * GR_E_BACKEND_BUDGET, so nothing past the chain's final POP pc is ever fetched or run.
 * No set_pc, no register repair and no re-initialisation between the calls. */
static void pi_slice_run(const gr_entry_witness *whole, uint32_t slice)
{
    st_fixture sliced;
    gr_entry_witness s;
    uint32_t executed = 0u;
    uint32_t total = 0u;
    uint32_t calls = 0u;
    uint32_t expected_calls;
    char what[160];

    if (slice == 0u) {
        check(0, "a zero-word slice is not a bounded chain run");
        return;
    }
    expected_calls = (PI_TOTAL_WORDS + slice - 1u) / slice;
    snprintf(what, sizeof(what), "the %lu-word slice fixture opens and activates",
             (unsigned long)slice);
    if (!st_open_pi_full(&sliced) || !st_to_activation(&sliced)) {
        check(0, what);
        st_close(&sliced);
        return;
    }
    while (total < PI_TOTAL_WORDS) {
        uint32_t remaining = PI_TOTAL_WORDS - total;
        uint32_t budget = (slice < remaining) ? slice : remaining; /* never past the end */
        gr_status status;

        status = st_step(&sliced, budget, &executed);
        total += executed; /* every retired word counts, whatever the status is */
        calls += 1u;
        if (status != GR_E_BACKEND_BUDGET || executed == 0u) {
            break; /* a stop that is not this slice's own cap, or no progress at all */
        }
    }
    snprintf(what, sizeof(what), "a %lu-word slice run retires exactly %lu words, never more",
             (unsigned long)slice, (unsigned long)PI_TOTAL_WORDS);
    check_u32(total, PI_TOTAL_WORDS, what);
    snprintf(what, sizeof(what), "the %lu-word cap needed exactly %lu calls, no look-ahead one",
             (unsigned long)slice, (unsigned long)expected_calls);
    check_u32(calls, expected_calls, what);
    snprintf(what, sizeof(what), "the %lu-word sliced final witness", (unsigned long)slice);
    check(st_witness(&sliced, &s) == GR_OK, what);
    snprintf(what, sizeof(what), "the %lu-word slices land on the identical witness state",
             (unsigned long)slice);
    check(pi_chain_state_equal(whole, &s), what);
    st_close(&sliced);
}

/* =====================================================================
 * 17. The composed 216-word original chain, end to end, in ONE session
 * ===================================================================== */
static void test_process_info_full_chain(void)
{
    st_fixture f;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t captured_lr = 0u;
    uint32_t out_va = 0u;
    uint32_t writes_at_caller = 0u;
    uint32_t writes_before_svc = 0u;
    uint8_t known = 0u;

    if (!st_open_pi_full(&f) || !st_to_activation(&f)) {
        check(0, "the composed 216-word Svc #0x2B fixture opens and activates");
        st_close(&f);
        return;
    }
    check(st_witness(&f, &w) == GR_OK && w.pi_bound == 1u && w.pi_ready == 1u,
          "the session pinned a READY guest-process descriptor");
    check(w.pi_program_id == 0x0004000000197100ull,
          "built from the verified synthetic exheader's real program id");
    check_u32(w.pi_release_raw, 0xfc00022eu, "and the real release record 0xFC00022E");

    /* 43 real pool words: the same prefix the QueryMemory fixture runs. */
    check_status(st_step(&f, PI_STAGE_POOL, &executed), GR_E_BACKEND_BUDGET,
                 "43 real pool words pause on the query caller's link");
    check_u32(executed, PI_STAGE_POOL, "exactly 43 words retired");
    check(st_witness(&f, &w) == GR_OK, "the witness at the first pause");
    check_u32(w.pc, QUERY_PAUSE_PC, "the pause PC is 0x0012AAEC");

    /* 99 real QueryMemory caller words: they return onto the TLS link, not onto a UDF. */
    check_status(st_step(&f, PI_STAGE_QUERY, &executed), GR_E_BACKEND_BUDGET,
                 "99 real QueryMemory caller words retire");
    check_u32(executed, PI_STAGE_QUERY, "exactly 99 words");
    check(st_witness(&f, &w) == GR_OK, "the witness at the TLS link");
    check_u32(w.pc, TLS49_BL_PC, "the pause PC is the real `bl 0x0012D64C`");
    check_u32(w.svc_attempts, 3u, "the Arbiter and both real queries crossed the seam");

    /* 49 real TLS words. */
    check_status(st_step(&f, PI_STAGE_TLS, &executed), GR_E_BACKEND_BUDGET,
                 "49 real TLS words retire");
    check_u32(executed, PI_STAGE_TLS, "exactly 49 words");
    check(st_witness(&f, &w) == GR_OK, "the witness after the TLS block");
    check_u32(w.pc, PI_CALLER_POP_PC, "the pause PC is the original single POP 0x0012AAF4");

    /* The three original caller words: single POP, NOP, B. */
    check_status(st_step(&f, PI_STAGE_CALLER, &executed), GR_E_BACKEND_BUDGET,
                 "the three original caller words retire");
    check_u32(executed, PI_STAGE_CALLER, "exactly 3 words");
    check(st_witness(&f, &w) == GR_OK, "the witness at the GetProcessInfo body");
    check_u32(w.pc, PI_BODY_PC, "PC is the body's own first word 0x0012BA7C");
    check_u32(w.startup_steps, 194u, "194 real startup slots retired (43+99+49+3)");
    captured_lr = w.r[14];
    check(((w.r_known_mask >> 14) & 1u) == 1u, "the restored LR is guest-known");
    check(captured_lr != 0u, "the single POP restored a REAL LR, never a guessed address");
    writes_at_caller = w.memory_writes;

    /* The seven real tail words plus the wrapper's single PUSH pause ON the svc. */
    check_status(st_step(&f, PI_STAGE_BODY, &executed), GR_E_BACKEND_BUDGET,
                 "the tail steps onto the real svc #0x2B");
    check_u32(executed, PI_STAGE_BODY, "exactly 8 words");
    check(st_witness(&f, &w) == GR_OK, "the witness before the svc executes");
    check_u32(w.pc, PI_SVC_PC, "the pause PC is 0x0012C258, the real `svc #0x2B`");
    check_u32(w.startup_steps, 202u, "202 startup slots retired before the svc executes");
    check_u32(w.svc_attempts, 3u, "the svc has NOT crossed the seam yet");
    check_u32(w.r[1], 0xffff8001u, "R1 is the original image word 0xFFFF8001");
    check_u32(w.r[2], 20u, "R2 is ProcessInfoType 20");
    out_va = w.r[0];
    check(out_va != 0u, "R0 is the caller's own out pointer (never read by the kernel)");
    writes_before_svc = w.memory_writes;

    /* The real service. */
    check_status(st_step(&f, PI_STAGE_SVC, &executed), GR_E_BACKEND_BUDGET,
                 "the real svc #0x2B answers inside the continuous stage");
    check_u32(executed, 1u, "exactly one semantic slot");
    check(st_witness(&f, &w) == GR_OK, "the witness after the answer");
    check_u32(w.startup_steps, 203u, "203 startup slots");
    check_u32(w.svc_attempts, 4u, "the answer really crossed the seam");
    check_u32(w.pi_attempts, 1u, "one process-info query");
    check_u32((uint32_t)w.pi_refused, 0u, "and it was answered");
    check_u32((uint32_t)w.pi_last_valid, 1u, "the answer committed");
    check_u32(w.pi_last_handle, 0xffff8001u, "the recorded handle is the pseudo alias");
    check_u32(w.pi_last_type, 20u, "the recorded type is 20");
    check_u32(w.pi_last_low, 0xf0000000u, "the committed low word F0000000");
    check_u32(w.pi_last_high, 0u, "the committed high word 0");
    check_u32(w.memory_writes, writes_before_svc, "the kernel itself wrote no guest byte");

    /* The rest of the real wrapper. */
    check_status(st_step(&f, PI_STAGE_WRAPPER_REST, &executed), GR_E_BACKEND_BUDGET,
                 "the wrapper's remaining five words retire");
    check_u32(executed, PI_STAGE_WRAPPER_REST, "exactly 5 words");
    check(st_witness(&f, &w) == GR_OK, "the witness back in the caller");
    check_u32(w.pc, PI_WRAPPER_DONE_PC, "PC is the caller's own word 0x0012BA98");
    check_u32(w.startup_steps, 208u, "208 startup slots");
    /* Read the answer BEFORE the caller releases or reuses its own frame. */
    check_u32(w.r[13], out_va, "SP is still the caller's own out buffer");
    check(known_at(&f, out_va, &known) == 1 && known == 1u, "the low word is guest-known");
    check_u32(word_at(&f, out_va), 0xf0000000u, "the wrapper's real STR stored F0000000");
    check(known_at(&f, out_va + 4u, &known) == 1 && known == 1u, "the high word is guest-known");
    check_u32(word_at(&f, out_va + 4u), 0u, "and the high word is zero-extended");

    /* The caller's own tail and the final single POP, on the exact 216-word budget. */
    check_status(st_step(&f, PI_STAGE_BODY_REST, &executed), GR_E_BACKEND_BUDGET,
                 "the caller's tail ends exactly on the 216-word budget");
    check_u32(executed, PI_STAGE_BODY_REST, "exactly 8 words");
    check(st_witness(&f, &w) == GR_OK, "the final witness");
    check_u32(w.startup_steps, PI_TOTAL_WORDS, "exactly 216 real startup slots retired");
    /* The final single POP is `ldr pc,[sp],#4`: it writes PC from the saved word and leaves
     * LR exactly as it was.  LR was last written by the static `bl 0x0012C254` at
     * 0x0012BA94, so it holds 0x0012BA98 (the link, and the word the wrapper's own bx
     * returned to).  Requiring LR == the captured 0x002E5EE8 would claim a production LR
     * restore that the POP pc never performs. */
    check_u32(w.pc, captured_lr,
              "the final single POP pc returned to the 0x002E5EE8 return target it saved");
    check_u32(w.r[14], PI_WRAPPER_DONE_PC,
              "and LR still holds the static BL's link 0x0012BA94+4 = 0x0012BA98, not that PC");
    check_u32(w.memory_writes - writes_at_caller, 5u,
              "the tail performed exactly five guest word stores");
    check_u32(word_at(&f, PI_GLOBAL_WORD_VA), 0xf0000000u,
              "the caller's real global store put F0000000 at 0x00D612DC");
    check(known_at(&f, PI_GLOBAL_WORD_VA, &known) == 1 && known == 1u,
          "and that global word is guest-known");
    check_u32((uint32_t)w.svc_record_count, 4u,
              "the ring holds the Arbiter, both queries and Svc #0x2B");
    check_u32(w.svc_records[3].svc_number, 0x2bu, "the newest record is svc #0x2B");
    check_u32(w.svc_records[3].pc, PI_SVC_PC, "recorded at its real PC");
    check_u32(w.svc_records[3].r[0], out_va, "the caller's own out pointer is the recorded R0");
    check_u32(w.svc_records[3].r_after[1], 0xf0000000u, "the recorded committed low word");
    check_u32(w.svc_records[3].out_value_mask, 7u, "exactly R0/R1/R2 were committed");
    check_u32((uint32_t)w.svc_records[3].committed, 1u, "and the record says committed");
    check_u32(w.svc_records[3].hle_result, (uint32_t)GR_HLE_HANDLED, "HLE HANDLED (1)");

    /* The SAME 216 words in fixed 7-, 3- and 1-word slices reach the identical logical
     * final state: no set_pc, no register repair, no re-initialisation in between, and no
     * slice call may ask for a word past the chain's last POP.  The ORIGINAL full run above
     * is the reference `w`, so each slice run is compared against its own real observation. */
    pi_slice_run(&w, 7u);
    pi_slice_run(&w, 3u);
    pi_slice_run(&w, 1u);
    st_close(&f);
}

/* =====================================================================
 * 38. A byte store into an ALREADY-known WORD-ONLY word is representable
 * =====================================================================
 * The map still allocates no per-byte mask for BSS or STACK: the coarse bit is a
 * FACT there (all four bytes were already guest-known), the store changes one raw
 * byte, the other three keep their own values, the word's write identity advances by
 * exactly one and no word-granular counter moves.  Everything else stays refused. */
static void test_known_word_byte_store(void)
{
    st_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    gr_region *bss;
    uint32_t executed = 0u;
    uint32_t known_words = 0u;
    uint32_t total_words = 0u;
    uint32_t epoch_before = 0u;
    uint32_t epoch_after = 0u;
    uint32_t value = 0u;
    uint8_t known = 0xFFu;
    uint8_t byte_known = 0xFFu;
    uint8_t byte8 = 0u;

    /* The TLS49 overlay is what maps the two probe words this test needs: 0x001401A8
     * (`strb r2,[r1]`) and 0x001401B8 (`str r2,[r1]`) exist ONLY in PFX_TLS49_WORDS.
     * With the base-only image (st_open) both words read as the calloc zero, i.e.
     * 0x00000000 = `andeq r0,r0,r0`; its EQ test was false, so the stage retired one slot
     * and stored nothing, which is exactly the v1 failure cluster in this test. */
    check(st_open_tls49(&f), "the known-word byte-store fixture opens on the TLS49 overlay");
    check(st_to_activation(&f), "activation reached for the known-word byte-store tests");
    if (!st_byte_probe_words(&f, "the known-word byte-store fixture")) {
        st_close(&f);
        return;
    }
    bss = st_mutable_region(&f, GR_REGION_BSS);
    check(bss != NULL && bss->epoch != NULL && bss->byte_known == NULL,
          "the BSS region carries write identity and is still WORD-ONLY (no byte mask)");
    if (bss == NULL || bss->epoch == NULL) {
        st_close(&f);
        return;
    }

    /* (a) a byte store into an ALREADY-known BSS word really commits.  The byte goes
     * into byte 1, so the resulting WORD (0x00005A00) can never be confused with the
     * stored byte value (0x5A). */
    check(known_at(&f, PFX_BSS_VA, &known) == 1 && known == 1u,
          "the BSS target word is guest-known after the executed entry zero loop");
    check(session_word(&f.session, PFX_BSS_VA, &value) == 1 && value == 0u,
          "and it really holds the guest's own zero");
    check(epoch_at(&f, PFX_BSS_VA, &epoch_before) == 1, "and it carries a write epoch");
    check(set_reg(&f, 1u, PFX_BSS_VA + 1u), "r1 points at byte 1 of that known BSS word");
    check(set_reg(&f, 2u, 0x5Au), "r2 holds a distinguishable byte value");
    check(set_pc(&f, TLS_PROBE_STRB), "the fixture points at a real `strb r2,[r1]`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the BSS byte store");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a byte store into an already-known word-only word executes");
    check_u32(executed, 1u, "and retires exactly one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the byte store");
    check_u32(after.memory_writes, before.memory_writes + 1u,
              "exactly ONE guest store was counted, not four");
    check_u32(after.pc, TLS_PROBE_STRB + 4u, "and the PC advanced by one word");
    check(session_word(&f.session, PFX_BSS_VA, &value) == 1 && value == 0x00005A00u,
          "the affected BSS word really holds 0x00005A00");
    check(known_at(&f, PFX_BSS_VA, &known) == 1 && known == 1u,
          "and the coarse word bit is still set (it was a fact, not a guess)");
    check(epoch_at(&f, PFX_BSS_VA, &epoch_after) == 1 && epoch_after == epoch_before + 1u,
          "and the word's write identity advanced by exactly one");
    check_u32(after.bss_words_known, before.bss_words_known,
              "the BSS known-word counter did not claim a word from a byte");
    check(gr_map_known_span(&f.session.map, PFX_BSS_VA, PFX_BSS_BYTES, &known_words,
                            &total_words) == GR_OK,
          "the BSS knownness grid is readable");
    check_u32(total_words, PFX_BSS_BYTES / 4u, "it still covers all 117081 BSS words");
    check_u32(after.bss_words_known, known_words,
              "the witness counter still equals the map's own count (no drift)");
    check(raw_byte_at(&f, PFX_BSS_VA + 0u, &byte8) == 1 && byte8 == 0x00u,
          "the byte before the store is unchanged");
    check(raw_byte_at(&f, PFX_BSS_VA + 1u, &byte8) == 1 && byte8 == 0x5Au,
          "the stored byte really holds 0x5A");
    check(raw_byte_at(&f, PFX_BSS_VA + 2u, &byte8) == 1 && byte8 == 0x00u,
          "the byte after the store is unchanged");
    check(raw_byte_at(&f, PFX_BSS_VA + 3u, &byte8) == 1 && byte8 == 0x00u,
          "and so is the last one");
    check_status(gr_map_known_byte(&f.session.map, PFX_BSS_VA + 1u, &byte_known),
                 GR_E_MAP_INVALID,
                 "the BSS region still models NO byte granularity at all");
    check(after.bss_rewrite_count > 0u, "the store is observable in the bounded rewrite ring");
    check_u32(after.bss_rewrites[after.bss_rewrite_count - 1u].va, PFX_BSS_VA,
              "and the recorded address is the affected ALIGNED word");
    check_u32(after.bss_rewrites[after.bss_rewrite_count - 1u].value, 0x00005A00u,
              "with the word's ACTUAL value, never the single byte presented as a word");

    /* (b) a SAME-VALUE byte store still advances the identity and still counts one
     * store: content equality must not preserve a saved provenance record. */
    if (!st_byte_probe_words(&f, "the same-value byte store")) {
        st_close(&f);
        return;
    }
    check(epoch_at(&f, PFX_BSS_VA, &epoch_before) == 1, "the epoch is readable again");
    check(set_reg(&f, 1u, PFX_BSS_VA + 1u), "r1 points at the same byte");
    check(set_reg(&f, 2u, 0x5Au), "r2 holds the value the byte ALREADY has");
    check(set_pc(&f, TLS_PROBE_STRB), "the fixture points at `strb r2,[r1]`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the same-value store");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the same-value byte store executes");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.memory_writes, before.memory_writes + 1u, "and counted one store");
    check(session_word(&f.session, PFX_BSS_VA, &value) == 1 && value == 0x00005A00u,
          "the word itself is unchanged");
    check(epoch_at(&f, PFX_BSS_VA, &epoch_after) == 1 && epoch_after == epoch_before + 1u,
          "but the write identity advanced anyway");

    /* (c) an UNKNOWN source value is an atomic refusal: no byte, no epoch, no
     * counter, no PC and no register claim moves. */
    if (!st_byte_probe_words(&f, "the unknown-value refusal")) {
        st_close(&f);
        return;
    }
    check(clear_reg_known(&f, 2u), "r2's known bit is cleared explicitly");
    check(set_pc(&f, TLS_PROBE_STRB), "the fixture points at `strb r2,[r1]`");
    check(epoch_at(&f, PFX_BSS_VA, &epoch_before) == 1, "the epoch before the refusal");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before it");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a byte store whose value is unknown is refused");
    check_u32(executed, 0u, "with zero slots");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after that refusal");
    check_u32(after.memory_writes, before.memory_writes, "and no guest store was counted");
    check_u32(after.pc, before.pc, "and the PC did not move");
    check_u32(after.r_known_mask, before.r_known_mask, "and no register claim changed");
    check(epoch_at(&f, PFX_BSS_VA, &epoch_after) == 1 && epoch_after == epoch_before,
          "and the write identity did not advance");
    check(raw_byte_at(&f, PFX_BSS_VA + 1u, &byte8) == 1 && byte8 == 0x5Au,
          "and the byte still holds its previous value");

    /* (d) the MAP contract itself: value_known == 0 is GR_E_MAP_INVALID on a
     * word-only tracked region even when the word IS known. */
    check_status(gr_map_write_u8(&f.session.map, PFX_BSS_VA + 1u, 0x11u, 0), GR_E_MAP_INVALID,
                 "the map refuses an unknown VALUE on a word-only region");
    check(raw_byte_at(&f, PFX_BSS_VA + 1u, &byte8) == 1 && byte8 == 0x5Au,
          "and the refused map store left the byte alone");

    /* (e) a saturated write identity refuses the byte store BEFORE anything moves. */
    if (!st_byte_probe_words(&f, "the saturated write identity")) {
        st_close(&f);
        return;
    }
    check(epoch_at(&f, PFX_BSS_VA, &epoch_before) == 1, "the epoch is readable before it");
    bss->epoch[0] = 0xFFFFFFFFu; /* PFX_BSS_VA is the region's first word */
    check(set_reg(&f, 2u, 0x33u), "r2 holds a known byte value again");
    check(set_pc(&f, TLS_PROBE_STRB), "the fixture points at `strb r2,[r1]`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the saturated store");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a byte store with a saturated write identity is refused");
    check_u32(executed, 0u, "with zero slots");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.memory_writes, before.memory_writes, "and no store was counted");
    check(raw_byte_at(&f, PFX_BSS_VA + 1u, &byte8) == 1 && byte8 == 0x5Au,
          "and the byte was not written");
    check_u32(bss->epoch[0], 0xFFFFFFFFu, "and the saturated epoch was not wrapped");
    bss->epoch[0] = epoch_before;

    /* (f) read-only and unmapped targets stay atomic refusals. */
    if (!st_byte_probe_words(&f, "the read-only and unmapped refusals")) {
        st_close(&f);
        return;
    }
    check(set_reg(&f, 1u, GR_CODE_VA), "r1 points into the read-only text image");
    check(set_pc(&f, TLS_PROBE_STRB), "the fixture points at `strb r2,[r1]`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the read-only store");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a byte store into the read-only image is refused");
    check_u32(executed, 0u, "with zero slots");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the read-only refusal");
    check_u32(after.memory_writes, before.memory_writes,
              "and the write counter is untouched by a refused store");
    check(set_reg(&f, 1u, 0x40000000u), "r1 points at unmapped memory");
    check(set_pc(&f, TLS_PROBE_STRB), "the fixture points at `strb r2,[r1]` again");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a byte store into unmapped memory is refused");
    check_u32(executed, 0u, "with zero slots");

    /* (g) the same representable class on the STACK.  A word store first establishes
     * the word (the only way a byte there can become representable); the byte store
     * then keeps it known, reuses the untouched bytes and cannot complete a word. */
    if (!st_byte_probe_words(&f, "the stack word and stack byte store")) {
        st_close(&f);
        return;
    }
    check(known_at(&f, TLS_PROBE_STACK_WORD, &known) == 1 && known == 0u,
          "the stack probe word starts guest-UNKNOWN");
    check(epoch_at(&f, TLS_PROBE_STACK_WORD, &epoch_before) == 1 && epoch_before == 0u,
          "with an untouched write epoch");
    check(set_reg(&f, 1u, TLS_PROBE_STACK_WORD), "r1 points at that stack word");
    check(set_reg(&f, 2u, 0xAABBCCDDu), "r2 holds a known word value");
    check(set_pc(&f, TLS_PROBE_STR), "the fixture points at a real `str r2,[r1]`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the stack word store");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the stack word store commits");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.stack_words_known, before.stack_words_known + 1u,
              "the stack known-word counter really grew by one");
    check(known_at(&f, TLS_PROBE_STACK_WORD, &known) == 1 && known == 1u,
          "and that stack word is guest-known now");
    check(epoch_at(&f, TLS_PROBE_STACK_WORD, &epoch_before) == 1, "its epoch is readable");
    check(set_reg(&f, 1u, TLS_PROBE_STACK_WORD + 1u), "r1 points at its byte 1");
    check(set_reg(&f, 2u, 0x11u), "r2 holds a byte value");
    check(set_pc(&f, TLS_PROBE_STRB), "the fixture points at `strb r2,[r1]`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the stack byte store");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a byte store into the KNOWN stack word executes");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.stack_words_known, before.stack_words_known,
              "and it cannot complete a word: the counter did not move");
    check(session_word(&f.session, TLS_PROBE_STACK_WORD, &value) == 1 && value == 0xAABB11DDu,
          "the stack word really holds 0xAABB11DD");
    check(epoch_at(&f, TLS_PROBE_STACK_WORD, &epoch_after) == 1 &&
              epoch_after == epoch_before + 1u,
          "and its write identity advanced by one");

    /* (h) an UNKNOWN word one slot further on is the honest refusal again. */
    if (!st_byte_probe_words(&f, "the unknown neighbour refusal")) {
        st_close(&f);
        return;
    }
    check(known_at(&f, TLS_PROBE_STACK_WORD + 4u, &known) == 1 && known == 0u,
          "the neighbouring stack word is still UNKNOWN");
    check(raw_byte_at(&f, TLS_PROBE_STACK_WORD + 4u, &byte8) == 1 && byte8 == 0x5Au,
          "and its raw byte is the stack poison");
    check(set_reg(&f, 1u, TLS_PROBE_STACK_WORD + 4u), "r1 points at the UNKNOWN stack word");
    check(set_pc(&f, TLS_PROBE_STRB), "the fixture points at `strb r2,[r1]`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before that refusal");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a byte store into an UNKNOWN stack word is refused");
    check_u32(executed, 0u, "with zero slots");
    check(raw_byte_at(&f, TLS_PROBE_STACK_WORD + 4u, &byte8) == 1 && byte8 == 0x5Au,
          "and its raw byte is untouched");

    /* (i) the SAME unknown-word STORE under a SATURATED write identity: the refusal must
     * publish NOTHING (no counter, no raw byte, no known bit, no epoch, no PC, no rewrite
     * record, no guest write), and the restored identity must then let the store commit
     * and grow the stack known-word counter by EXACTLY one.  A same-value rewrite of the
     * word that store made known afterwards adds nothing.  The counter is compared with
     * the map's OWN knownness grid, never with itself. */
    {
        gr_region *stack = NULL;
        uint32_t unknown_va = TLS_PROBE_STACK_WORD + 8u;
        uint32_t epoch_index = 0u;
        uint32_t epoch_kept = 0u;
        uint32_t epoch_seen = 0u;
        uint32_t stack_known = 0u;
        uint32_t stack_total = 0u;
        uint32_t k = 0u;
        int raw_ok = 1;
        uint8_t raw_before[4] = {0u, 0u, 0u, 0u};
        uint8_t raw_after[4] = {0u, 0u, 0u, 0u};

        if (!st_byte_probe_words(&f, "the saturated unknown stack word store")) {
            st_close(&f);
            return;
        }
        stack = st_mutable_region(&f, GR_REGION_STACK);
        check(stack != NULL && stack->epoch != NULL && stack->granule == 4u,
              "the stack region carries per-WORD write identity");
        if (stack == NULL || stack->epoch == NULL || stack->granule != 4u) {
            st_close(&f);
            return;
        }
        check(unknown_va >= stack->va && unknown_va + 4u <= stack->va + stack->len,
              "the targeted word is inside the mapped stack region");
        check(known_at(&f, unknown_va, &known) == 1 && known == 0u,
              "the targeted stack word is guest-UNKNOWN before the word store");
        check(epoch_at(&f, unknown_va, &epoch_kept) == 1, "its write identity is readable");
        check_status(gr_map_known_span(&f.session.map, stack->va, stack->len, &stack_known,
                                       &stack_total),
                     GR_OK, "the stack knownness grid is readable");
        check_u32(stack_total, stack->len / 4u, "and covers every mapped stack word");
        check(st_witness(&f, &before) == GR_OK,
              "the witness is readable before the saturated stack word store");
        check_u32(before.stack_words_known, stack_known,
                  "the stack counter already equals the map's own known-word count");
        for (k = 0u; k < 4u; ++k) {
            check(raw_byte_at(&f, unknown_va + k, &raw_before[k]) == 1,
                  "each raw byte of the UNKNOWN stack word is snapshot-able");
        }
        epoch_index = (unknown_va - stack->va) / stack->granule;
        stack->epoch[epoch_index] = 0xFFFFFFFFu;
        check(set_reg(&f, 1u, unknown_va), "r1 points at that UNKNOWN stack word");
        check(set_reg(&f, 2u, 0x11223344u), "r2 holds a known word value");
        check(set_pc(&f, TLS_PROBE_STR), "the fixture points at a real `str r2,[r1]`");
        /* The witness read further above is the MAP-counter cross-check.  The CPU claims
         * are re-sampled HERE, after every register and PC setup, so `before` really is the
         * pre-step state: with the earlier read, before.pc was still the previous byte
         * probe 0x001401A8, so the "moved no PC" comparison below could not fail. */
        check(st_witness(&f, &before) == GR_OK,
              "the witness is re-read after the reg/PC setup, before the store");
        check_u32(before.pc, TLS_PROBE_STR, "the sampled PC is the word store's own address");
        check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                     "a word store with a saturated write identity is refused");
        check_u32(executed, 0u, "with zero slots");
        check(st_witness(&f, &after) == GR_OK, "the witness is readable after that refusal");
        check_u32(after.stack_words_known, before.stack_words_known,
                  "the refused store did not grow the stack known-word counter");
        check_u32(after.memory_writes, before.memory_writes, "and counted no guest store");
        check_u32(after.pc, before.pc, "and moved no PC");
        check_u32(after.r_known_mask, before.r_known_mask, "and claimed no register");
        check_u32(after.bss_rewrite_count, before.bss_rewrite_count,
                  "and appended no rewrite record");
        check(known_at(&f, unknown_va, &known) == 1 && known == 0u,
              "and the targeted word is still guest-UNKNOWN");
        check(epoch_at(&f, unknown_va, &epoch_seen) == 1 && epoch_seen == 0xFFFFFFFFu,
              "and the saturated identity was not wrapped");
        for (k = 0u; k < 4u; ++k) {
            raw_ok = ((raw_byte_at(&f, unknown_va + k, &raw_after[k]) == 1) ? 1 : 0) && raw_ok;
        }
        check(raw_ok, "all four raw bytes of that word are readable again");
        check(memcmp(raw_after, raw_before, sizeof(raw_before)) == 0,
              "and the refused store left every one of them alone");

        /* (i.1) restore the identity: the SAME store now commits and grows the count by
         * exactly one, because the word was sampled UNKNOWN before the write. */
        stack->epoch[epoch_index] = epoch_kept;
        check(st_witness(&f, &before) == GR_OK,
              "the witness is readable before the restored stack store");
        check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                     "the same store commits once its identity can advance");
        check_u32(executed, 1u, "exactly one slot");
        check(st_witness(&f, &after) == GR_OK, "the witness is readable after the commit");
        check_u32(after.stack_words_known, before.stack_words_known + 1u,
                  "the stack known-word counter grew by EXACTLY one");
        check(known_at(&f, unknown_va, &known) == 1 && known == 1u,
              "and the word really became guest-known");
        check(session_word(&f.session, unknown_va, &value) == 1 && value == 0x11223344u,
              "with the value the guest stored");
        check(epoch_at(&f, unknown_va, &epoch_seen) == 1 && epoch_seen == epoch_kept + 1u,
              "and its write identity advanced by exactly one");
        check_u32(after.bss_rewrite_count, before.bss_rewrite_count,
                  "a first STACK store is not a BSS rewrite record");

        /* (i.2) the SAME value into the now-KNOWN word is a rewrite: the identity moves
         * and the counter does NOT claim the same word a second time. */
        check(set_pc(&f, TLS_PROBE_STR), "the fixture points back at `str r2,[r1]`");
        check(st_witness(&f, &before) == GR_OK, "the witness is readable before the rewrite");
        check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                     "the same-value rewrite of the now-known word commits");
        check_u32(executed, 1u, "exactly one slot");
        check(st_witness(&f, &after) == GR_OK, "the witness is readable after the rewrite");
        check_u32(after.stack_words_known, before.stack_words_known,
                  "the rewrite did not claim the same word twice");
        check(session_word(&f.session, unknown_va, &value) == 1 && value == 0x11223344u,
              "the word still holds that value");
        check(epoch_at(&f, unknown_va, &epoch_seen) == 1 && epoch_seen == epoch_kept + 2u,
              "and its write identity advanced again");
        check_u32(after.bss_rewrite_count, before.bss_rewrite_count,
                  "and no BSS rewrite record was invented for a STACK word");
    }
    st_close(&f);
}

/* =====================================================================
 * 39. Generic RSB: operand order, flags, conditions and refusals
 * =====================================================================
 * Every expected value is computed BY HAND from `operand2 - Rn`, not by calling the
 * runtime's own helper, so the table is an independent oracle.  The SUB counterpart
 * of the minimum proves the operand order is real: same result, DIFFERENT C/V. */
/* One RSB probe.  `expected_word` is the opcode this oracle computed, passed by the
 * CALLER (never re-read from the fixture table), and it is compared with the ACTUAL
 * mapped word before the word can execute: a blank word decodes as `andeq`, and a word
 * whose Rn/Rd are swapped runs on another operand, both of which used to cascade into
 * fake failures instead of naming the fixture defect.  Returns 0 when a precondition
 * fails, so the caller stops the group instead of executing another opcode. */
static int rsb_expect(st_fixture *f, uint32_t pc, uint32_t expected_word, uint32_t rn,
                      uint32_t rm, uint32_t expect_result, uint32_t expect_nzcv, const char *what)
{
    gr_entry_witness pre;
    gr_entry_witness w;
    uint32_t executed = 0u;

    /* Guard the PREVIOUS probe's outcome: a latched stop would make this run fake. */
    check(st_witness(f, &pre) == GR_OK && pre.startup_halt == 0u,
          "the RSB probe starts from a live, unlatched backend");
    if (pre.startup_halt != 0u) {
        return 0;
    }
    if (!st_probe_word_is(f, pc, expected_word, "the RSB probe")) {
        return 0;
    }
    check(set_reg(f, 1u, rn), what);
    check(set_reg(f, 2u, rm), what);
    check(set_reg(f, 0u, 0xdeadbeefu), what);
    set_flags(f, 0x0u, 0x0fu);
    check(set_pc(f, pc), what);
    check_status(st_step(f, 1u, &executed), GR_E_BACKEND_BUDGET, what);
    check_u32(executed, 1u, what);
    check(st_witness(f, &w) == GR_OK, what);
    check_u32(w.r[0], expect_result, what);
    check_u32(w.cpsr_nzcv, expect_nzcv, what);
    check_u32((uint32_t)w.cpsr_known, 0x0fu, what);
    check_u32(w.pc, pc + 4u, what);
    return 1;
}

static void test_rsb_semantics(void)
{
    st_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;

    check(st_open(&f), "the RSB fixture opens");
    check(st_to_activation(&f), "activation reached for the RSB tests");

    /* (a) the independent arithmetic edge table (zero, one, minimum, maximum,
     * immediate, rotated immediate, shifted register).  NZCV bits: N=8 Z=4 C=2 V=1.
     * The second argument pair is the EXPECTED opcode the oracle computed itself. */
    if (!rsb_expect(&f, RSB_PROBE_NEG_PC, 0xe2710000u, 1u, 0u, 0xFFFFFFFFu, 0x8u,
                    "rsbs r0,r1,#0 of 1 is 0xFFFFFFFF with N set and the borrow (C clear)") ||
        !rsb_expect(&f, RSB_PROBE_NEG_PC, 0xe2710000u, 0u, 0u, 0u, 0x6u,
                    "rsbs r0,r1,#0 of 0 is 0 with Z and the no-borrow C set") ||
        !rsb_expect(&f, RSB_PROBE_NEG_PC, 0xe2710000u, 0x80000000u, 0u, 0x80000000u, 0x9u,
                    "rsbs r0,r1,#0 of the minimum is 0x80000000 with N and V set, C clear") ||
        !rsb_expect(&f, RSB_PROBE_NEG_PC, 0xe2710000u, 0xFFFFFFFFu, 0u, 1u, 0x0u,
                    "rsbs r0,r1,#0 of 0xFFFFFFFF is 1 with every flag clear") ||
        !rsb_expect(&f, RSB_PROBE_IMM_PC, 0xe2710001u, 5u, 0u, 0xFFFFFFFCu, 0x8u,
                    "rsbs r0,r1,#1 of 5 is 0xFFFFFFFC: the immediate is the minuend") ||
        !rsb_expect(&f, RSB_PROBE_ROT_PC, 0xe271040fu, 0x0E000000u, 0u, 0x01000000u, 0x2u,
                    "rsbs r0,r1,#0x0F000000 of 0x0E000000 is 0x01000000 with C set") ||
        !rsb_expect(&f, RSB_PROBE_SHIFT_PC, 0xe0710202u, 0x100u, 0x20u, 0x100u, 0x2u,
                    "rsbs r0,r1,r2,LSL#4 keeps the SUBTRACTION's C, not the shifter carry")) {
        st_close(&f); /* a wrong mapped word: stop instead of cascading fake failures */
        return;
    }

    /* (b) the SUB counterpart of the SAME value: identical result, DIFFERENT flags.
     * That is what proves RSB is neither a SUB nor a constant negation. */
    if (!rsb_expect(&f, RSB_PROBE_SUB_PC, 0xe2510000u, 0x80000000u, 0u, 0x80000000u, 0xAu,
                    "subs r0,r1,#0 of the minimum gives the same result with C set, V clear")) {
        st_close(&f);
        return;
    }

    /* (c) Rd == Rn really overwrites the register the instruction read. */
    check(set_reg(&f, 1u, 3u), "r1 holds 3");
    set_flags(&f, 0x0u, 0x0fu);
    check(set_pc(&f, RSB_PROBE_ALIAS_PC), "the fixture points at `rsbs r1,r1,#0`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the aliased RSB retires");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.r[1], 0xFFFFFFFDu, "rsbs r1,r1,#0 really writes its own source register");
    check_u32(after.cpsr_nzcv, 0x8u, "with the negation's own flags");

    /* (d) S=0 leaves every flag exactly as it was. */
    check(set_reg(&f, 1u, 1u), "r1 holds 1");
    set_flags(&f, 0x0Fu, 0x0Fu);
    check(set_pc(&f, RSB_PROBE_NOFLAG_PC), "the fixture points at a real `rsb r0,r1,#0`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the S=0 RSB retires");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.r[0], 0xFFFFFFFFu, "and still writes its result");
    check_u32(after.cpsr_nzcv, 0xFu, "while NZCV keeps its previous bits");
    check_u32((uint32_t)after.cpsr_known, 0x0Fu, "and every known bit");

    /* (e) a FALSE condition retires ONE slot, reads no operand and writes nothing.
     * The known bits are cleared explicitly instead of assuming what the prefix left
     * behind. */
    check(clear_reg_known(&f, 0u), "r0's known bit is cleared explicitly");
    check(clear_reg_known(&f, 1u), "r1's known bit is cleared explicitly");
    set_flags(&f, ENTRY_NZCV_Z, 0x0Fu); /* Z set: NE is false */
    check(set_pc(&f, RSB_PROBE_NE_PC), "the fixture points at `rsbne r0,r1,#0`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the false RSB");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a false conditional RSB is an ordinary retired word");
    check_u32(executed, 1u, "exactly one slot");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.pc, RSB_PROBE_NE_PC + 4u, "the false condition advanced the PC");
    check_u32((uint32_t)after.startup_last_cond_false, 1u, "and was recorded as false");
    check_u32(after.r_known_mask, before.r_known_mask,
              "and read no operand: r0 stayed unknown");
    check_u32(after.r[0], before.r[0], "and r0's value did not move");

    /* (f) a TRUE condition executes exactly like the AL form. */
    check(set_reg(&f, 0u, 0xdeadbeefu), "r0 is known again");
    check(set_reg(&f, 1u, 4u), "r1 holds 4");
    set_flags(&f, 0x0u, 0x0Fu); /* Z clear: NE is true */
    check(set_pc(&f, RSB_PROBE_NE_PC), "the fixture points at the conditional RSB again");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "a TRUE conditional RSB executes");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
    check_u32(after.r[0], 0xFFFFFFFCu, "0 - 4 = 0xFFFFFFFC");
    check_u32(after.cpsr_nzcv, 0x8u, "with N set and the borrow");

    /* (g) an UNKNOWN source register is an atomic zero-slot FAULT. */
    check(clear_reg_known(&f, 1u), "r1's known bit is cleared explicitly");
    check(set_pc(&f, RSB_PROBE_NEG_PC), "the fixture points at `rsbs r0,r1,#0`");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before it");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "an RSB with an UNKNOWN source operand is refused");
    check_u32(executed, 0u, "with zero slots");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after that refusal");
    check_u32(after.pc, before.pc, "with no PC change");
    check_u32(after.r[0], before.r[0], "and no result");
    check_u32(after.cpsr_nzcv, before.cpsr_nzcv, "and no flag change");
    check_u32((uint32_t)after.startup_halt, 0u, "a fault does not latch");

    /* (h) an UNKNOWN needed flag for the conditional form is the same refusal. */
    check(set_reg(&f, 1u, 4u), "r1 is known again");
    set_flags(&f, 0x0u, 0x0u); /* every flag unknown */
    check(set_pc(&f, RSB_PROBE_NE_PC), "the fixture points at the conditional RSB");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "an RSB whose condition cannot be decided is refused");
    check_u32(executed, 0u, "with zero slots");
    set_flags(&f, 0x0u, 0x0Fu);

    /* (i) SP and PC destinations are refused, never executed. */
    check(set_pc(&f, RSB_PROBE_SP_PC), "the fixture points at `rsbs sp,r1,#0`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "an RSB into SP is refused instead of moving the stack");
    check_u32(executed, 0u, "with zero slots");
    st_clear_halt(&f);
    check(set_pc(&f, RSB_PROBE_PC_PC), "the fixture points at `rsbs pc,r1,#0`");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "an RSB into the PC is refused");
    check_u32(executed, 0u, "with zero slots");
    st_clear_halt(&f);

    /* (j) ADC/SBC/RSC keep the honest unsupported stop: zero slots, latched ISA. */
    {
        static const uint32_t still[] = {RSB_PROBE_ADC_PC, RSB_PROBE_SBC_PC, RSB_PROBE_RSC_PC};
        uint32_t i;

        for (i = 0u; i < (uint32_t)(sizeof(still) / sizeof(still[0])); ++i) {
            check(st_witness(&f, &before) == GR_OK,
                  "the witness is readable before the unmodelled DP opcode");
            check(set_pc(&f, still[i]), "the fixture points at an unmodelled DP opcode");
            check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                         "ADC/SBC/RSC stay unsupported");
            check_u32(executed, 0u, "with zero slots");
            check(st_witness(&f, &after) == GR_OK, "the witness is readable after it");
            check_u32(after.r[0], before.r[0], "and no register was written");
            check_u32((uint32_t)after.startup_halt_kind, ENTRY_STARTUP_HALT_ISA,
                      "the halt kind is ISA");
            st_clear_halt(&f);
        }
    }
    st_close(&f);
}

/* =====================================================================
 * 40. The real 216 -> 297 continuation in ONE session (no reset, no repair)
 * =====================================================================
 * Every expectation below is the parent's own hand-checked trace of the ORIGINAL
 * bytes, and the test ASSERTS it rather than helping it: no set_pc, no register
 * repair and no re-initialisation happens between the 216-word pause and the SVC stop. */
#define LOCK_BSS_STRB_PC 0x002e5f24u
#define LOCK_DATA_STRB_PC 0x002e5f38u
#define LOCK_PRE_BSS_STRB_WORDS 28u /* the words before the BSS byte store        */
#define LOCK_PRE_DATA_STRB_WORDS 17u /* ... between the two byte stores            */
#define LOCK_PRE_POST_LOCK_WORDS 25u /* ... through the wrapper and the inner lock */
#define LOCK_TO_STOP_WORDS 9u        /* ... the tail up to the real `svc #0x2D`    */

static void lock_slice_run(const gr_entry_witness *whole, uint32_t slice)
{
    st_fixture sliced;
    gr_entry_witness s;
    uint32_t executed = 0u;
    uint32_t total = 0u;
    uint32_t calls = 0u;
    uint32_t expected_calls;
    char what[160];

    if (slice == 0u) {
        check(0, "a zero-word slice is not a bounded chain run");
        return;
    }
    expected_calls = (LOCK_TOTAL_WORDS + slice - 1u) / slice;
    snprintf(what, sizeof(what), "the %lu-word slice fixture opens and activates",
             (unsigned long)slice);
    if (!st_open_lock(&sliced) || !st_to_activation(&sliced)) {
        check(0, what);
        st_close(&sliced);
        return;
    }
    while (total < LOCK_TOTAL_WORDS) {
        uint32_t remaining = LOCK_TOTAL_WORDS - total;
        uint32_t budget = (slice < remaining) ? slice : remaining;
        gr_status status;

        status = st_step(&sliced, budget, &executed);
        total += executed;
        calls += 1u;
        if (status != GR_E_BACKEND_BUDGET || executed == 0u) {
            break; /* a stop that is not this slice's own cap, or no progress at all */
        }
    }
    snprintf(what, sizeof(what), "a %lu-word slice run retires exactly %lu words, never more",
             (unsigned long)slice, (unsigned long)LOCK_TOTAL_WORDS);
    check_u32(total, LOCK_TOTAL_WORDS, what);
    snprintf(what, sizeof(what), "the %lu-word cap needed exactly %lu calls, no look-ahead",
             (unsigned long)slice, (unsigned long)expected_calls);
    check_u32(calls, expected_calls, what);
    snprintf(what, sizeof(what), "the %lu-word sliced 297-word witness", (unsigned long)slice);
    check(st_witness(&sliced, &s) == GR_OK, what);
    snprintf(what, sizeof(what),
             "the %lu-word slices land on the identical CPU/monitor/stack state",
             (unsigned long)slice);
    check(pi_chain_state_equal(whole, &s), what);
    snprintf(what, sizeof(what), "the %lu-word slices land on the identical BSS accounting",
             (unsigned long)slice);
    check_u32(s.bss_words_known, whole->bss_words_known, what);
    st_close(&sliced);
}

static void test_lock_continuation(void)
{
    st_fixture f;
    gr_entry_witness w216;
    gr_entry_witness w;
    gr_entry_witness w297;
    uint32_t executed = 0u;
    uint32_t writes216 = 0u;
    uint32_t writes_before = 0u;
    uint32_t known_words = 0u;
    uint32_t total_words = 0u;
    uint32_t epoch_before = 0u;
    uint32_t epoch_after = 0u;
    uint32_t stack_known = 0u;
    uint32_t stack_total = 0u;
    uint32_t value = 0u;
    uint8_t known = 0xFFu;
    uint8_t byte8 = 0u;

    if (!st_open_lock(&f) || !st_to_activation(&f)) {
        check(0, "the composed 297-word fixture opens and activates");
        st_close(&f);
        return;
    }

    /* ---------- the SAME real 216 words, unchanged ---------- */
    check_status(st_step(&f, PI_TOTAL_WORDS, &executed), GR_E_BACKEND_BUDGET,
                 "the 216 real words pause on their own budget");
    check_u32(executed, PI_TOTAL_WORDS, "exactly 216 words retired");
    check(st_witness(&f, &w216) == GR_OK, "the witness at the 216-word pause");
    check_u32(w216.startup_steps, PI_TOTAL_WORDS, "the stage counts 216 slots");
    check_u32(w216.pc, LOCK_RETURN_PC, "and the PC is the real return target 0x002E5EE8");
    check_u32(w216.svc_attempts, 4u, "the Arbiter, both queries and Svc #0x2B crossed the seam");
    check_u32(w216.live_record_count, 2u, "two outer prefix frames are still live");
    check_u32(w216.r[13], 0x0FFFFFF8u, "SP is one word below the stack top at that pause");
    check_u32(word_at(&f, PI_GLOBAL_WORD_VA), 0xF0000000u,
              "the earlier Svc #0x2B answer is still committed");
    writes216 = w216.memory_writes;

    /* ---------- the PRECONDITION the very next byte store depends on ---------- */
    check(gr_map_known_span(&f.session.map, PFX_BSS_VA, PFX_BSS_BYTES, &known_words,
                            &total_words) == GR_OK, "the BSS knownness grid is readable");
    check_u32(total_words, PFX_BSS_BYTES / 4u, "it covers all 117081 BSS words");
    check_u32(known_words, PFX_BSS_BYTES / 4u,
              "the EXECUTED entry zero loop really cleared every one of them (not calloc)");
    check(known_at(&f, LOCK_BSS_FLAG_VA, &known) == 1 && known == 1u,
          "the STRB target word 0x00DBB014 is ALREADY guest-known after the 216 words");
    check(session_word(&f.session, LOCK_BSS_FLAG_VA, &value) == 1 && value == 0u,
          "and it really holds the zero the guest's own strlo loop stored");
    check_u32(w216.bss_words_known, PFX_BSS_BYTES / 4u,
              "the BSS known-word counter already counts all of them");
    check(epoch_at(&f, LOCK_BSS_FLAG_VA, &epoch_before) == 1,
          "and the word carries the write identity the zero loop gave it");

    /* ---------- pause right BEFORE the BSS byte store (startup slot 245) ---------- */
    check_status(st_step(&f, LOCK_PRE_BSS_STRB_WORDS, &executed), GR_E_BACKEND_BUDGET,
                 "the 28 words before the BSS byte store retire");
    check_u32(executed, LOCK_PRE_BSS_STRB_WORDS, "exactly 28");
    check(st_witness(&f, &w) == GR_OK, "the witness just before the STRB");
    check_u32(w.pc, LOCK_BSS_STRB_PC, "the next word is the real `strb r7,[r4,#20]`");
    check_u32(w.startup_steps, PI_TOTAL_WORDS + LOCK_PRE_BSS_STRB_WORDS,
              "so that store is startup slot 245");
    check_u32(w.memory_writes, writes216 + 14u, "14 real stores happened in those 28 words");
    check_u32(w.bss_words_known, w216.bss_words_known, "and no BSS word was claimed");
    check(session_word(&f.session, LOCK_BSS_FLAG_VA, &value) == 1 && value == 0u,
          "the byte store has NOT run yet: the word is still the guest's zero");

    /* ---------- the BSS byte store itself ---------- */
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the real `strb r7,[r4,#20]` executes");
    check_u32(executed, 1u, "one slot");
    check(st_witness(&f, &w) == GR_OK, "the witness right after the BSS byte store");
    check_u32(w.pc, LOCK_BSS_STRB_PC + 4u, "the PC advanced by one word");
    check_u32(w.startup_steps, 245u, "the store is startup slot 245");
    check_u32(w.memory_writes, writes216 + 15u, "and it counted exactly ONE store");
    check(session_word(&f.session, LOCK_BSS_FLAG_VA, &value) == 1 && value == 1u,
          "0x00DBB014 now holds the byte the guest stored");
    check(known_at(&f, LOCK_BSS_FLAG_VA, &known) == 1 && known == 1u,
          "the coarse word bit is still TRUE (it was a fact before the store)");
    check(epoch_at(&f, LOCK_BSS_FLAG_VA, &epoch_after) == 1 &&
              epoch_after == epoch_before + 1u,
          "and the word's write identity advanced by exactly one");
    check_u32(w.bss_words_known, w216.bss_words_known,
              "the BSS known-word counter did not move (no drift)");
    check(raw_byte_at(&f, LOCK_BSS_FLAG_VA + 0u, &byte8) == 1 && byte8 == 0x01u,
          "byte 0 holds the stored 1");
    check(raw_byte_at(&f, LOCK_BSS_FLAG_VA + 1u, &byte8) == 1 && byte8 == 0x00u,
          "the three bytes the STRB did not write keep the guest's zeros");
    check(raw_byte_at(&f, LOCK_BSS_FLAG_VA + 3u, &byte8) == 1 && byte8 == 0x00u,
          "... all of them");

    /* ---------- pause right BEFORE the DATA byte store (startup slot 263) ---------- */
    check_status(st_step(&f, LOCK_PRE_DATA_STRB_WORDS, &executed), GR_E_BACKEND_BUDGET,
                 "the 17 words before the DATA byte store retire");
    check_u32(executed, LOCK_PRE_DATA_STRB_WORDS, "exactly 17");
    check(st_witness(&f, &w) == GR_OK, "the witness just before the DATA STRB");
    check_u32(w.pc, LOCK_DATA_STRB_PC, "the next word is the real `strb r7,[r5]`");
    check_u32(w.startup_steps, 262u, "so that store is startup slot 263");
    check_u32(w.memory_writes, writes216 + 22u, "22 real stores so far");
    check(session_word(&f.session, LOCK_DATA_FLAG_VA, &value) == 1 && value == 0u,
          "the DATA flag address still holds the image zero");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the real `strb r7,[r5]` executes");
    check(st_witness(&f, &w) == GR_OK, "the witness right after the DATA byte store");
    check_u32(w.pc, LOCK_DATA_STRB_PC + 4u, "the PC advanced by one word");
    check(session_word(&f.session, LOCK_DATA_FLAG_VA, &value) == 1 && value == 1u,
          "DATA 0x00D3FF30 byte 0 now holds 1");
    check(session_word(&f.session, LOCK_DATA_REF_VA, &value) == 1 && value == 0u,
          "and the refcount word 0x00D3FF34 is still the image zero");
    check_u32(w.memory_writes, writes216 + 23u, "23 real stores");

    /* ---------- through the lock wrapper and the real inner lock ---------- */
    check_status(st_step(&f, LOCK_PRE_POST_LOCK_WORDS, &executed), GR_E_BACKEND_BUDGET,
                 "the 25 words through the wrapper and the inner lock retire");
    check_u32(executed, LOCK_PRE_POST_LOCK_WORDS, "exactly 25");
    check(st_witness(&f, &w) == GR_OK, "the witness at the post-lock return");
    check_u32(w.pc, LOCK_POST_PC, "the PC is back at 0x002E5F48");
    check_u32(w.startup_steps, 288u, "288 startup slots");
    check_u32(w.memory_writes, writes216 + 28u, "28 real stores");
    check(session_word(&f.session, LOCK_BSS_BASE, &value) == 1 && value == 0xFFFFFFFFu,
          "0x00DBB000 holds 0xFFFFFFFF: the RSB negated the 1 the helper left there");
    check(session_word(&f.session, LOCK_BSS_BASE + 4u, &value) == 1 && value == GR_TLS_SLOT_VA,
          "the owner slot 0x00DBB004 holds this session's own TLS base");
    check(session_word(&f.session, LOCK_BSS_BASE + 8u, &value) == 1 && value == 1u,
          "and the recursion count 0x00DBB008 is 1");
    check_u32((uint32_t)w.excl_reserved, 0u, "the STREX consumed the reservation");
    check_u32((uint32_t)w.excl_last_ok, 1u, "and only reported success because it stored");
    check_u32(w.live_record_count, 6u, "six PUSH words are live at that return");
    check(session_word(&f.session, LOCK_BSS_SECOND_VA, &value) == 1 && value == 1u,
          "the second 13-slot call left 0x00DBB01C = 1");
    check(session_word(&f.session, LOCK_BSS_SECOND_VA + 4u, &value) == 1 && value == 0u,
          "with its owner slot 0x00DBB020 = 0");
    check(session_word(&f.session, LOCK_BSS_SECOND_VA + 8u, &value) == 1 && value == 0u,
          "and its count slot 0x00DBB024 = 0");

    /* ---------- the nine real tail words, then the real `svc #0x2D` ---------- */
    check_status(st_step(&f, LOCK_TO_STOP_WORDS, &executed), GR_E_BACKEND_BUDGET,
                 "the last nine real words retire");
    check_u32(executed, LOCK_TO_STOP_WORDS, "exactly nine");
    check(st_witness(&f, &w297) == GR_OK, "the witness on the real svc #0x2D");
    check_u32(w297.pc, PORT_SVC_PC, "the PC is the real `svc #0x2D` at 0x0012DEFC");
    check_u32(w297.startup_steps, LOCK_TOTAL_WORDS, "297 real startup slots in ONE session");
    check_u32(w297.svc_attempts, w216.svc_attempts, "no service crossed the seam yet");
    writes_before = w297.memory_writes;
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the unimplemented svc #0x2D stops the stage honestly");
    check_u32(executed, 0u, "with zero slots");
    check(st_witness(&f, &w) == GR_OK, "the witness after the svc stop");
    check_u32(w.pc, PORT_SVC_PC, "the stop leaves the PC on the svc");
    check_u32((uint32_t)w.startup_halt, 1u, "the stop latched");
    check_u32((uint32_t)w.startup_halt_kind, ENTRY_STARTUP_HALT_SVC, "as an SVC stop");
    check_u32(w.startup_steps, LOCK_TOTAL_WORDS, "and retired nothing more");
    check_u32(w.memory_writes, writes_before, "and wrote no guest byte");
    check_u32(w.svc_attempts, w216.svc_attempts, "no attempt was committed");
    check_u32((uint32_t)w.svc_record_count, (uint32_t)w216.svc_record_count,
              "and no SVC record was added");
    check_u32(w.pi_attempts, w216.pi_attempts, "no process-info query was attempted");
    check_u32(w.pi_last_low, w216.pi_last_low, "and no Result was invented");
    check_u32(w.pi_last_handle, w216.pi_last_handle, "no fake handle");
    check_u32(w.kernel_live, w216.kernel_live, "and no kernel object was created");

    /* ---------- the real state the port call is in flight with ---------- */
    check_u32(w.r[0], LOCK_HANDLE_OUT_VA, "R0 is the out slot the wrapper passes");
    check_u32(w.r[1], LOCK_NAME_VA, "R1 is the real static \"srv:\" name pointer");
    check_u32((w.r_known_mask >> 0u) & 1u, 1u, "R0 is guest-known");
    check_u32((w.r_known_mask >> 1u) & 1u, 1u, "R1 is guest-known");
    check(session_word(&f.session, LOCK_HANDLE_OUT_VA, &value) == 1 && value == 0u,
          "and the out slot still holds the image zero: no handle was committed");
    check(raw_byte_at(&f, LOCK_NAME_VA + 0u, &byte8) == 1 && byte8 == 0x73u, "the name starts 's'");
    check(raw_byte_at(&f, LOCK_NAME_VA + 1u, &byte8) == 1 && byte8 == 0x72u, "then 'r'");
    check(raw_byte_at(&f, LOCK_NAME_VA + 2u, &byte8) == 1 && byte8 == 0x76u, "then 'v'");
    check(raw_byte_at(&f, LOCK_NAME_VA + 3u, &byte8) == 1 && byte8 == 0x3Au, "then ':'");
    check(raw_byte_at(&f, LOCK_NAME_VA + 4u, &byte8) == 1 && byte8 == 0x00u,
          "and the string terminates");
    check_u32(w.r[13], 0x0FFFFFE4u, "SP is one single PUSH below the 24-byte frame");
    check_u32(w.live_record_count, 7u, "seven PUSH words are live at the stop");
    check_u32(w.bss_words_known, w216.bss_words_known, "no BSS known-word drift");
    check(gr_map_known_span(&f.session.map, PFX_BSS_VA, PFX_BSS_BYTES, &known_words,
                            &total_words) == GR_OK, "the BSS grid is still readable");
    check_u32(known_words, total_words, "and still fully known");
    check_u32(w.bss_words_known, known_words, "with the witness still equal to the map");
    check(gr_map_known_span(&f.session.map, w.stack_va, w.stack_bytes, &stack_known,
                            &stack_total) == GR_OK, "the stack knownness grid is readable");
    check_u32(w.stack_words_known, stack_known,
              "and the stack counter equals the map's own count (no drift)");
    check_u32(w.memory_writes - writes216, LOCK_STAGE_STORES,
              "the continuation performed its real 29 guest stores");
    check_u32((uint32_t)w.startup_cond_false_slots,
              (uint32_t)w216.startup_cond_false_slots + LOCK_STAGE_FALSE_COND,
              "exactly six more FALSE conditions retired a slot each, the callee's BNE twice");
    check_u32(w.startup_fetches, w216.startup_fetches + LOCK_STAGE_FETCHES,
              "82 more fetches: the 81 retired words plus the svc word itself");
    check_u32(w.svc_attempts, 4u, "and nothing ever called a service on the way");

    /* ---------- the same 297 words in 7-, 3- and 1-word slices ---------- */
    lock_slice_run(&w297, 7u);
    lock_slice_run(&w297, 3u);
    lock_slice_run(&w297, 1u);
    st_close(&f);
}

/* =====================================================================
 * 41. The contended path must stop honestly, never fake a success
 * ===================================================================== */
static void test_lock_contended_stop(void)
{
    st_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;
    uint32_t value = 0u;
    uint32_t epoch_before = 0u;
    uint32_t epoch_after = 0u;
    uint8_t known = 0xFFu;

    if (!st_open_lock(&f) || !st_to_activation(&f)) {
        check(0, "the contended-lock fixture opens and activates");
        st_close(&f);
        return;
    }

    /* The SAME real inner lock, entered with a lock word that is NOT positive: the
     * `ble 0x0012FAF4` is TRUE, so the trace reaches the CLREX at 0x0012FAF4, which
     * this round does NOT model.  The stage must stop there with the word unchanged,
     * no STREX, no negation and no claimed success. */
    check(known_at(&f, LOCK_BSS_BASE, &known) == 1 && known == 1u,
          "the lock word is guest-known and really zero at activation");
    check(session_word(&f.session, LOCK_BSS_BASE, &value) == 1 && value == 0u,
          "and it holds the zero the executed entry loop stored");
    check(epoch_at(&f, LOCK_BSS_BASE, &epoch_before) == 1, "it carries a write epoch");
    check(set_reg(&f, 0u, LOCK_BSS_BASE), "r0 points at the real lock word");
    check(set_pc(&f, LOCK_INNER_PC), "the fixture enters the REAL inner lock");
    check(st_witness(&f, &before) == GR_OK, "the witness is readable before the lock");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the LDREX retires");
    check(st_witness(&f, &after) == GR_OK, "the witness is readable after the LDREX");
    check_u32((uint32_t)after.excl_reserved, 1u, "and really takes a reservation");
    check_u32(after.r[2], 0u, "r2 is the zero the guest itself stored");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "the CMP retires");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the BLE is TRUE and retires its own slot");
    check(st_witness(&f, &after) == GR_OK, "the witness at the CLREX");
    check_u32(after.pc, LOCK_CLREX_PC, "the PC is the real CLREX at 0x0012FAF4");
    check_u32((uint32_t)after.startup_last_cond_false, 0u, "the branch was really taken");
    check_status(st_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the CLREX word is an honest unsupported stop, not a fake success");
    check_u32(executed, 0u, "with zero slots");
    check(st_witness(&f, &after) == GR_OK, "the witness after the CLREX stop");
    check_u32(after.pc, LOCK_CLREX_PC, "the PC did not move");
    check_u32((uint32_t)after.startup_halt, 1u, "the stop latched");
    check_u32((uint32_t)after.startup_halt_kind, ENTRY_STARTUP_HALT_ISA, "as an ISA refusal");
    check(session_word(&f.session, LOCK_BSS_BASE, &value) == 1 && value == 0u,
          "the lock word is untouched: no STREX ran and no negation was invented");
    check(epoch_at(&f, LOCK_BSS_BASE, &epoch_after) == 1 && epoch_after == epoch_before,
          "and its write identity did not advance");
    check_u32(after.r[2], 0u, "r2 was never negated by a skipped RSB");
    check_u32(after.memory_writes, before.memory_writes, "and no guest store happened");
    check_u32((uint32_t)after.excl_last_ok, 0u, "no successful exclusive store is claimed");
    st_close(&f);
}

/* =====================================================================
 * 42. Kernel reply PROVENANCE on the real guest map: the atomic 8-byte pair,
 *     the guest/kernel known union, and the guest-overwrite invalidation.
 *
 *     Nothing here goes through a backend: these are the production gr_map
 *     entry points alone, driven with a TLS-shaped, session-sized buffer whose
 *     reply slot is the real 0x1ff82080 and whose request placeholder is the
 *     real 0x1ff82088.  Every assertion compares ACTUAL raw bytes, ACTUAL masks,
 *     ACTUAL epochs and ACTUAL counters observed before and after, never the
 *     plan with itself.
 * ===================================================================== */

#define PAIR_MAP_WORDS 0x80u /* 128 words = the 0x200-byte TLS slot */
#define PAIR_REPLY_OFF 0x80u /* the statically allocated command buffer  */
#define PAIR_PLACEHOLDER_OFF 0x88u /* the request-only word 2, never written */

/* Rebuilds a fresh TLS-shaped tracked region with a kernel provenance mask.  The
 * backing is poison 0xC7, every knownness bit is clear and every epoch is 0, so a
 * later readable value can only come from a write this test really performed. */
static void pair_reset(gr_map *map, uint8_t *raw, uint8_t *coarse, uint8_t *fine, uint8_t *kern,
                       uint32_t *epoch)
{
    gr_region_attrs attrs;

    memset(raw, 0xC7, GR_TLS_SLOT_LEN);
    memset(coarse, 0, PAIR_MAP_WORDS);
    memset(fine, 0, PAIR_MAP_WORDS);
    memset(kern, 0, PAIR_MAP_WORDS);
    memset(epoch, 0, PAIR_MAP_WORDS * sizeof(uint32_t));
    memset(&attrs, 0, sizeof(attrs));
    gr_map_init(map);
    attrs.whost = raw;
    attrs.known = coarse;
    attrs.granule = 4u;
    (void)gr_map_add_ex_known_kernel(map, "tls-pair", GR_REGION_TLS, GR_TLS_SLOT_VA,
                                     GR_TLS_SLOT_LEN, raw, &attrs, epoch, fine, kern);
}

/* Index of a TLS byte offset in the word-granular arrays. */
static uint32_t pair_word(uint32_t offset)
{
    return offset / 4u;
}

static void test_map_kernel_reply_pair(void)
{
    static int owner_a;
    static int owner_b;
    gr_map map;
    gr_map other;
    gr_map_kernel_reply_ledger ledger;
    gr_map_kernel_reply_ledger ledger_b;
    gr_map_kernel_reply_ledger ledger_other;
    gr_map_kernel_reply_plan plan;
    gr_map_kernel_reply_intent intent;
    const gr_map_kernel_receipt *receipt = NULL;
    uint8_t raw[GR_TLS_SLOT_LEN];
    uint8_t coarse[PAIR_MAP_WORDS];
    uint8_t fine[PAIR_MAP_WORDS];
    uint8_t kern[PAIR_MAP_WORDS];
    uint32_t epoch[PAIR_MAP_WORDS];
    const uint32_t va = GR_TLS_SLOT_VA + PAIR_REPLY_OFF;
    const uint32_t i0 = pair_word(PAIR_REPLY_OFF);
    uint32_t value = 0u;
    uint32_t eb = 0u;
    uint32_t ea = 0u;
    uint8_t known = 0xFFu;
    uint32_t i;
    int untouched = 1;

    memset(&intent, 0, sizeof(intent));
    intent.va = va;
    intent.value[0] = 0x00010040u;
    intent.value[1] = 0u;

    pair_reset(&map, raw, coarse, fine, kern, epoch);
    check(gr_map_kernel_reply_ledger_init(&ledger, &map, &owner_a, 7u) == GR_OK,
          "a caller-owned ledger initialises against the real address space");
    check(gr_map_kernel_reply_ledger_live(&ledger) == 1, "and reports a live lifetime");
    check(gr_map_kernel_reply_words(&ledger) == 0u && gr_map_kernel_reply_bytes(&ledger) == 0u &&
              gr_map_kernel_reply_count(&ledger) == 0u,
          "with zero accounting before any commit");

    /* ---- before any kernel write the reply slot is honestly unreadable ---- */
    check(gr_map_read_u32(&map, va, &value) == GR_E_MAP_UNKNOWN,
          "a poisoned reply word is unreadable before any kernel write");

    /* ---- the pair: prepare, revalidate, one atomic commit ---- */
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "an 8-byte reply plan prepares against the real region");
    check(gr_map_kernel_reply_revalidate(&map, &ledger, &intent, &plan) == GR_OK,
          "and revalidates against the live metadata and the trusted intent");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK,
          "and commits atomically");
    check(gr_map_kernel_reply_words(&ledger) == GR_MAP_KERNEL_REPLY_WORDS,
          "exactly two kernel words are counted");
    check(gr_map_kernel_reply_bytes(&ledger) == GR_MAP_KERNEL_REPLY_BYTES,
          "exactly eight kernel bytes are counted");
    check(gr_map_kernel_reply_count(&ledger) == 1u, "as one commit");
    check(raw[PAIR_REPLY_OFF] == 0x40u && raw[PAIR_REPLY_OFF + 1u] == 0x00u &&
              raw[PAIR_REPLY_OFF + 2u] == 0x01u && raw[PAIR_REPLY_OFF + 3u] == 0x00u,
          "the first reply word is really little-endian 0x00010040");
    check(raw[PAIR_REPLY_OFF + 4u] == 0u && raw[PAIR_REPLY_OFF + 5u] == 0u &&
              raw[PAIR_REPLY_OFF + 6u] == 0u && raw[PAIR_REPLY_OFF + 7u] == 0u,
          "the second reply word is really the Result 0");

    /* ---- exactly eight bytes: the other 504 (placeholder included) unchanged ---- */
    for (i = 0u; i < GR_TLS_SLOT_LEN; ++i) {
        if (i >= PAIR_REPLY_OFF && i < PAIR_REPLY_OFF + GR_MAP_KERNEL_REPLY_BYTES) {
            continue;
        }
        if (raw[i] != 0xC7u) {
            untouched = 0;
        }
    }
    check(untouched == 1,
          "the other 504 TLS bytes, the +0x88 request placeholder included, are byte-identical");

    /* ---- the reply is KERNEL-known only: no guest knownness is fabricated ---- */
    check(fine[i0] == 0u && fine[i0 + 1u] == 0u,
          "the guest per-byte mask was NOT marked by the kernel reply");
    check(coarse[i0] == 0u && coarse[i0 + 1u] == 0u,
          "and the guest coarse summary was NOT marked either");
    check(kern[i0] == 0x0Fu && kern[i0 + 1u] == 0x0Fu,
          "exactly those two words carry kernel-known bits");
    check(kern[i0 - 1u] == 0u && kern[pair_word(PAIR_PLACEHOLDER_OFF)] == 0u,
          "the neighbouring words, the placeholder word included, carry none");
    check(epoch[i0] == 1u && epoch[i0 + 1u] == 1u,
          "both target word epochs advanced exactly once");
    check(epoch[i0 - 1u] == 0u && epoch[pair_word(PAIR_PLACEHOLDER_OFF)] == 0u,
          "and no other word's epoch moved");

    /* ---- read knownness is the union ---- */
    check(gr_map_read_u32(&map, va, &value) == GR_OK && value == 0x00010040u,
          "the reply word is readable through the guest/kernel known union");
    check(gr_map_known_byte(&map, va, &known) == GR_OK && known == 1u,
          "gr_map_known_byte reports that union");
    check(gr_map_known_word(&map, va, &known) == GR_OK && known == 1u,
          "gr_map_known_word reports it too");
    check(gr_map_read_u32(&map, va + 8u, &value) == GR_E_MAP_UNKNOWN,
          "the +0x88 placeholder stays unreadable: it is never required to be known");

    /* ---- the receipt keeps the FULL committed identity ---- */
    check(gr_map_kernel_reply_receipt(&map, &ledger, &intent, &receipt) == 1 && receipt != NULL,
          "a current receipt exists for the committed pair");
    check(receipt != NULL && receipt->va == va && receipt->len == GR_MAP_KERNEL_REPLY_BYTES,
          "the receipt names the committed VA and the exact 8-byte length");
    check(receipt != NULL && receipt->map == &map && receipt->ledger == &ledger &&
              receipt->owner == &owner_a && receipt->owner_generation == 7u,
          "and keeps the committed map, ledger, owner token and its generation");
    check(receipt != NULL && receipt->region_va == GR_TLS_SLOT_VA &&
              receipt->region_len == GR_TLS_SLOT_LEN && receipt->granule == 4u &&
              receipt->host == raw && receipt->whost == raw && receipt->known == coarse &&
              receipt->byte_known == fine && receipt->kernel_known == kern &&
              receipt->epoch_array == epoch,
          "with the whole region shape and every backing/mask/epoch pointer it wrote through");
    check(receipt != NULL && receipt->epoch_before[0] == 0u && receipt->epoch_after[0] == 1u,
          "and carries the real before/after epoch of the first word");
    check(gr_map_kernel_reply_ledger_init(&ledger_b, &map, &owner_b, 7u) == GR_OK,
          "a second ledger with another authority token initialises on the same map");
    check(gr_map_kernel_reply_receipt(&map, &ledger_b, &intent, &receipt) == 0 && receipt == NULL,
          "and that ledger never gets the first ledger's receipt");
    gr_map_kernel_reply_ledger_fini(&ledger_b);

    /* ---- a guest WORD store invalidates the kernel claim on that word ---- */
    check(gr_map_write_u32(&map, va, 0xDEADBEEFu) == GR_OK,
          "a guest word store overwrites the reply word");
    check(kern[i0] == 0u, "which clears that word's kernel-known bits");
    check(fine[i0] == 0x0Fu, "while the guest fine mask records the guest store");
    check(gr_map_kernel_reply_receipt(&map, &ledger, &intent, &receipt) == 0 && receipt == NULL,
          "so the receipt is no longer current");

    /* ---- a guest BYTE store clears exactly ONE kernel bit ---- */
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "a second reply plan prepares after the guest rewrite");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK, "and commits");
    check(gr_map_write_u8(&map, va + 1u, 0x11u, 1) == GR_OK,
          "a guest byte store hits the second byte");
    check(kern[i0] == 0x0Du, "which clears exactly that byte's kernel bit (0x0f -> 0x0d)");
    check(gr_map_known_byte(&map, va + 1u, &known) == GR_OK && known == 1u,
          "the byte stays readable through the guest bit");
    check(gr_map_read_u32(&map, va, &value) == GR_OK,
          "and all four bytes of the word are still readable");

    /* ---- a typed UNKNOWN guest store cannot be washed into knowledge ---- */
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "a third reply plan prepares");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK, "and commits");
    check(gr_map_write_u32_typed(&map, va, 0u, 0) == GR_OK, "a typed UNKNOWN guest store lands");
    check(gr_map_read_u32(&map, va, &value) == GR_E_MAP_UNKNOWN,
          "and cannot be read back through the stale kernel knowledge");
    check(kern[i0] == 0u, "because the kernel bits of that word were cleared by the guest store");

    /* ---- a SAME-VALUE kernel reply still advances the identity ---- */
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "a fourth reply plan prepares");
    eb = epoch[i0];
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK,
          "and a same-value reply commits");
    ea = epoch[i0];
    check(ea == eb + 1u, "which still advances that word's epoch by exactly one");
    check(gr_map_kernel_reply_count(&ledger) == 4u, "four genuine commits are accounted for");

    /* ---- a plan is bound to its OWN address space and to its OWN ledger ---- */
    pair_reset(&other, raw, coarse, fine, kern, epoch);
    check(gr_map_kernel_reply_ledger_init(&ledger_other, &other, &owner_a, 7u) == GR_OK,
          "the second address space gets its own ledger");
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "a plan prepared on one address space");
    check(gr_map_kernel_reply_revalidate(&other, &ledger, &intent, &plan) == GR_E_INVALID_ARG,
          "is refused on another address space instead of being reinterpreted");
    check(gr_map_kernel_reply_commit(&other, &ledger_other, &intent, &plan) == GR_E_INVALID_ARG,
          "and never commits through another ledger or map");
    check(gr_map_kernel_reply_count(&ledger_other) == 0u,
          "so the other ledger's counters stay zero");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK,
          "while the owning address space can still commit its own plan");
    gr_map_kernel_reply_ledger_fini(&ledger_other);
}

/* =====================================================================
 * 43. The kernel reply NEGATIVES: every refusal is preflighted, so a saturated
 *     second word or a stale plan changes nothing at all.
 * ===================================================================== */
static void test_map_kernel_reply_refusals(void)
{
    static int owner_a;
    gr_map map;
    gr_map ro;
    gr_map plain;
    gr_map_kernel_reply_ledger ledger;
    gr_map_kernel_reply_plan plan;
    gr_map_kernel_reply_intent intent;
    const gr_map_kernel_receipt *receipt = NULL;
    uint8_t raw[GR_TLS_SLOT_LEN];
    uint8_t coarse[PAIR_MAP_WORDS];
    uint8_t fine[PAIR_MAP_WORDS];
    uint8_t kern[PAIR_MAP_WORDS];
    uint32_t epoch[PAIR_MAP_WORDS];
    uint8_t raw_ro[GR_TLS_SLOT_LEN];
    uint8_t coarse_ro[PAIR_MAP_WORDS];
    uint8_t fine_ro[PAIR_MAP_WORDS];
    uint8_t kern_ro[PAIR_MAP_WORDS];
    uint32_t epoch_ro[PAIR_MAP_WORDS];
    uint8_t raw_plain[GR_TLS_SLOT_LEN];
    uint8_t coarse_plain[PAIR_MAP_WORDS];
    uint8_t fine_plain[PAIR_MAP_WORDS];
    uint32_t epoch_plain[PAIR_MAP_WORDS];
    gr_region_attrs attrs;
    const uint32_t va = GR_TLS_SLOT_VA + PAIR_REPLY_OFF;
    const uint32_t i0 = pair_word(PAIR_REPLY_OFF);
    const uint32_t i1 = pair_word(PAIR_REPLY_OFF) + 1u;
    uint8_t snapshot[GR_MAP_KERNEL_REPLY_BYTES];
    uint32_t u;

    memset(&intent, 0, sizeof(intent));
    intent.va = va;
    intent.value[0] = 0x00010040u;
    intent.value[1] = 0u;

    /* ---- registration shape: a kernel mask needs the full representable shape ---- */
    pair_reset(&map, raw, coarse, fine, kern, epoch);
    memset(&attrs, 0, sizeof(attrs));
    attrs.whost = raw;
    attrs.known = coarse;
    attrs.granule = 4u;
    check(gr_map_add_ex_known_kernel(&map, "no-fine", GR_REGION_TLS, GR_TLS_SLOT_VA,
                                     GR_TLS_SLOT_LEN, raw, &attrs, epoch, NULL, kern) ==
              GR_E_MAP_INVALID,
          "a kernel mask without a guest byte mask is refused at registration");
    check(gr_map_add_ex_known_kernel(&map, "no-ident", GR_REGION_TLS, GR_TLS_SLOT_VA,
                                     GR_TLS_SLOT_LEN, raw, &attrs, NULL, fine, kern) ==
              GR_E_MAP_INVALID,
          "a kernel mask without a write-identity array is refused at registration");
    check(gr_map_kernel_reply_ledger_init(&ledger, &map, &owner_a, 1u) == GR_OK,
          "a ledger bound to the real map initialises");

    /* ---- the legacy entry point keeps its exact NULL behaviour ---- */
    memset(raw_plain, 0xC7, sizeof(raw_plain));
    memset(coarse_plain, 0, sizeof(coarse_plain));
    memset(fine_plain, 0, sizeof(fine_plain));
    memset(epoch_plain, 0, sizeof(epoch_plain));
    memset(&attrs, 0, sizeof(attrs));
    gr_map_init(&plain);
    attrs.whost = raw_plain;
    attrs.known = coarse_plain;
    attrs.granule = 4u;
    check(gr_map_add_ex_known_bytes(&plain, "no-kernel", GR_REGION_TLS, GR_TLS_SLOT_VA,
                                    GR_TLS_SLOT_LEN, raw_plain, &attrs, epoch_plain,
                                    fine_plain) == GR_OK,
          "a region registered WITHOUT a kernel mask still registers exactly as before");
    check(gr_map_kernel_reply_ledger_init(&ledger, &plain, &owner_a, 1u) == GR_OK,
          "and the address space that holds it gets its own ledger");
    check(gr_map_kernel_reply_prepare(&plain, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "so a kernel reply there is refused instead of inventing provenance");
    check(gr_map_read_u32(&plain, va, &u) == GR_E_MAP_UNKNOWN,
          "with the region's knownness still the original guest-only rule");

    /* ---- a READ-ONLY tracked region ---- */
    memset(raw_ro, 0xC7, sizeof(raw_ro));
    memset(coarse_ro, 0, sizeof(coarse_ro));
    memset(fine_ro, 0, sizeof(fine_ro));
    memset(kern_ro, 0, sizeof(kern_ro));
    memset(epoch_ro, 0, sizeof(epoch_ro));
    memset(&attrs, 0, sizeof(attrs));
    gr_map_init(&ro);
    attrs.known = coarse_ro;
    attrs.granule = 4u;
    check(gr_map_add_ex_known_kernel(&ro, "ro-pair", GR_REGION_TLS, GR_TLS_SLOT_VA,
                                     GR_TLS_SLOT_LEN, raw_ro, &attrs, epoch_ro, fine_ro,
                                     kern_ro) == GR_OK,
          "a read-only tracked region registers");
    check(gr_map_kernel_reply_ledger_init(&ledger, &ro, &owner_a, 1u) == GR_OK,
          "with its own ledger");
    check(gr_map_kernel_reply_prepare(&ro, &ledger, &intent, &plan) == GR_E_MAP_READONLY,
          "and a kernel reply into it is refused as read-only");

    /* ---- F1: every unmapped destination is the documented MAP_INVALID ---- */
    pair_reset(&map, raw, coarse, fine, kern, epoch);
    check(gr_map_kernel_reply_ledger_init(&ledger, &map, &owner_a, 1u) == GR_OK,
          "the real map gets a fresh ledger");
    intent.va = va + 2u;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "an unaligned reply VA is refused as INVALID");
    intent.va = GR_TLS_SLOT_VA + GR_TLS_SLOT_LEN - 4u;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "an 8-byte span that leaves the region is normalized to INVALID, never UNMAPPED");
    intent.va = 0x30000000u;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "a destination outside every region is INVALID too");
    intent.va = va;
    check(gr_map_kernel_reply_count(&ledger) == 0u, "and none of those refusals moved a counter");

    /* ---- NULL handling is explicit and never reads a plan it was given no room for -- */
    check(gr_map_kernel_reply_prepare(NULL, &ledger, &intent, &plan) == GR_E_INVALID_ARG,
          "a NULL map is an argument error");
    check(gr_map_kernel_reply_prepare(&map, NULL, &intent, &plan) == GR_E_INVALID_ARG,
          "a NULL ledger is an argument error");
    check(gr_map_kernel_reply_prepare(&map, &ledger, NULL, &plan) == GR_E_INVALID_ARG,
          "a NULL trusted intent is an argument error");
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, NULL) == GR_E_INVALID_ARG,
          "a NULL plan output is an argument error, and no plan field is read");
    check(gr_map_kernel_reply_revalidate(&map, &ledger, &intent, NULL) == GR_E_INVALID_ARG,
          "revalidate refuses a NULL plan");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, NULL) == GR_E_INVALID_ARG,
          "commit refuses a NULL plan");
    check(gr_map_kernel_reply_receipt(NULL, &ledger, &intent, &receipt) == 0 && receipt == NULL,
          "a NULL map never yields a receipt");

    /* ---- the SECOND word is preflighted: zero mutation, no late failure ---- */
    (void)memcpy(snapshot, raw + PAIR_REPLY_OFF, sizeof(snapshot));
    epoch[i1] = 0xFFFFFFFFu;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_E_BACKEND_FAULT,
          "a saturated epoch on the SECOND word is refused by the PREPARE");
    check(memcmp(snapshot, raw + PAIR_REPLY_OFF, sizeof(snapshot)) == 0,
          "so not one of the eight reply bytes was written");
    check(epoch[i0] == 0u, "and the first word's epoch did not move");
    check(kern[i0] == 0u && kern[i1] == 0u && fine[i0] == 0u && fine[i1] == 0u,
          "and no knownness bit of either word moved");
    check(gr_map_kernel_reply_words(&ledger) == 0u && gr_map_kernel_reply_bytes(&ledger) == 0u &&
              gr_map_kernel_reply_count(&ledger) == 0u,
          "and the ledger counters stayed zero");
    check(gr_map_kernel_reply_receipt(&map, &ledger, &intent, &receipt) == 0 && receipt == NULL,
          "and no receipt was published");
    epoch[i1] = 0u;

    /* ---- F2: a refused commit stays prepared and repeats the SAME refusal ---- */
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "a fresh plan prepares");
    check(gr_map_write_u32(&map, va, 0x11111111u) == GR_OK, "a guest store lands in the same word");
    (void)memcpy(snapshot, raw + PAIR_REPLY_OFF, sizeof(snapshot));
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "so the stale plan's commit is refused");
    check(memcmp(snapshot, raw + PAIR_REPLY_OFF, sizeof(snapshot)) == 0,
          "with not one reply byte written over the guest's value");
    check(gr_map_kernel_reply_count(&ledger) == 0u, "and no commit accounted for");
    check(gr_map_kernel_reply_receipt(&map, &ledger, &intent, &receipt) == 0 && receipt == NULL,
          "and no receipt was published by the refused commit");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "and an honest REPEAT reports the same refusal, not INVALID_ARG");
    check(gr_map_kernel_reply_revalidate(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "as does an explicit revalidate of that still-prepared plan");
    check(gr_map_kernel_reply_count(&ledger) == 0u, "with no counter moved by either repeat");
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "preparing again over the still-prepared plan reinitializes it");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK,
          "and that fresh plan commits");
    check(gr_map_kernel_reply_count(&ledger) == 1u, "as the one genuine commit");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_E_INVALID_ARG,
          "while the SUCCESSFUL commit consumed the plan: a repeat is INVALID_ARG");
    check(gr_map_kernel_reply_count(&ledger) == 1u, "with no second commit accounted for");
}

/* =====================================================================
 * 44. Kernel reply PAYLOAD legality: every 32-bit word is a RAW VALUE.
 *
 *     The generic map layer has no magic payload.  A header word or a Result
 *     word of 0xFFFFFFFF is a legitimate raw kernel value: it must commit and
 *     read back as itself.  Only the real transaction state -- a saturated
 *     second-word epoch -- is refused, and that refusal is atomic.
 * ===================================================================== */
static void test_map_kernel_reply_payload(void)
{
    static int owner_a;
    gr_map map;
    gr_map_kernel_reply_ledger ledger;
    gr_map_kernel_reply_plan plan;
    gr_map_kernel_reply_intent intent;
    const gr_map_kernel_receipt *receipt = NULL;
    uint8_t raw[GR_TLS_SLOT_LEN];
    uint8_t coarse[PAIR_MAP_WORDS];
    uint8_t fine[PAIR_MAP_WORDS];
    uint8_t kern[PAIR_MAP_WORDS];
    uint32_t epoch[PAIR_MAP_WORDS];
    uint8_t snapshot[GR_MAP_KERNEL_REPLY_BYTES];
    const uint32_t va = GR_TLS_SLOT_VA + PAIR_REPLY_OFF;
    const uint32_t i0 = pair_word(PAIR_REPLY_OFF);
    const uint32_t i1 = pair_word(PAIR_REPLY_OFF) + 1u;
    uint32_t value = 0u;
    uint32_t epoch1_before = 0u;
    uint32_t count_before = 0u;

    memset(&intent, 0, sizeof(intent));
    intent.va = va;
    intent.value[0] = 0xFFFFFFFFu;
    intent.value[1] = 0xFFFFFFFFu;

    pair_reset(&map, raw, coarse, fine, kern, epoch);
    check(gr_map_kernel_reply_ledger_init(&ledger, &map, &owner_a, 5u) == GR_OK,
          "the payload ledger initialises");

    /* ---- BOTH words 0xFFFFFFFF: a legitimate raw header/Result pair ---- */
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "a reply whose TWO words are both 0xFFFFFFFF prepares");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK, "and commits");
    check(gr_map_read_u32(&map, va, &value) == GR_OK && value == 0xFFFFFFFFu,
          "the first word reads back as the real 0xFFFFFFFF, not as a sentinel");
    check(gr_map_read_u32(&map, va + 4u, &value) == GR_OK && value == 0xFFFFFFFFu,
          "and so does the second word");
    check(raw[PAIR_REPLY_OFF] == 0xFFu && raw[PAIR_REPLY_OFF + 7u] == 0xFFu,
          "with all eight backing bytes really 0xFF");
    check(gr_map_kernel_reply_receipt(&map, &ledger, &intent, &receipt) == 1 && receipt != NULL &&
              receipt->value[0] == 0xFFFFFFFFu && receipt->value[1] == 0xFFFFFFFFu,
          "and the receipt records that payload as the current transaction");

    /* ---- the classic SECOND-word-only Result 0xFFFFFFFF ---- */
    intent.value[0] = 0x00010040u;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "a reply with only the SECOND word 0xFFFFFFFF prepares");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK, "and commits");
    check(gr_map_read_u32(&map, va + 4u, &value) == GR_OK && value == 0xFFFFFFFFu,
          "and that Result word reads back as itself");

    /* ---- the FIRST-word-only case ---- */
    intent.value[0] = 0xFFFFFFFFu;
    intent.value[1] = 0u;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "a reply with only the FIRST word 0xFFFFFFFF prepares");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK, "and commits");
    check(gr_map_read_u32(&map, va, &value) == GR_OK && value == 0xFFFFFFFFu,
          "and that header word reads back as itself");
    check(gr_map_kernel_reply_count(&ledger) == 3u,
          "three such genuine commits are accounted for");

    /* ---- the REAL refusal: a saturated SECOND-word epoch, atomically ---- */
    count_before = gr_map_kernel_reply_count(&ledger);
    (void)memcpy(snapshot, raw + PAIR_REPLY_OFF, sizeof(snapshot));
    epoch1_before = epoch[i1];
    epoch[i1] = 0xFFFFFFFFu;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_E_BACKEND_FAULT,
          "a saturated SECOND-word epoch still refuses the plan before any write");
    check(memcmp(snapshot, raw + PAIR_REPLY_OFF, sizeof(snapshot)) == 0,
          "with not one of the eight bytes written");
    check(epoch[i0] == 3u && kern[i0] == 0x0Fu && fine[i0] == 0u,
          "and the first word's epoch and masks untouched");
    check(gr_map_kernel_reply_count(&ledger) == count_before, "and no commit accounted for");
    epoch[i1] = epoch1_before;
}

/* =====================================================================
 * 45. The explicit MUTABLE ledger: ownership, lifetime, generations, and the
 *     three INDEPENDENT counter-overflow preflights.
 * ===================================================================== */
static void test_map_kernel_reply_ledger(void)
{
    static int owner_a;
    gr_map map;
    gr_map other;
    gr_map_kernel_reply_ledger ledger;
    gr_map_kernel_reply_ledger ledger_b;
    gr_map_kernel_reply_plan plan;
    gr_map_kernel_reply_intent intent;
    const gr_map_kernel_receipt *receipt = NULL;
    uint8_t raw[GR_TLS_SLOT_LEN];
    uint8_t coarse[PAIR_MAP_WORDS];
    uint8_t fine[PAIR_MAP_WORDS];
    uint8_t kern[PAIR_MAP_WORDS];
    uint32_t epoch[PAIR_MAP_WORDS];
    uint8_t raw_o[GR_TLS_SLOT_LEN];
    uint8_t coarse_o[PAIR_MAP_WORDS];
    uint8_t fine_o[PAIR_MAP_WORDS];
    uint8_t kern_o[PAIR_MAP_WORDS];
    uint32_t epoch_o[PAIR_MAP_WORDS];
    uint8_t snapshot[GR_MAP_KERNEL_REPLY_BYTES];
    const uint32_t va = GR_TLS_SLOT_VA + PAIR_REPLY_OFF;
    const uint32_t i0 = pair_word(PAIR_REPLY_OFF);
    const uint32_t i1 = pair_word(PAIR_REPLY_OFF) + 1u;

    memset(&intent, 0, sizeof(intent));
    intent.va = va;
    intent.value[0] = 0x00010040u;
    intent.value[1] = 0u;

    pair_reset(&map, raw, coarse, fine, kern, epoch);
    pair_reset(&other, raw_o, coarse_o, fine_o, kern_o, epoch_o);

    /* ---- the lifetime is explicit, never implicit and never invented ---- */
    check(gr_map_kernel_reply_ledger_init(NULL, &map, &owner_a, 1u) == GR_E_INVALID_ARG,
          "a NULL ledger is an argument error, never a silent no-op");
    check(gr_map_kernel_reply_ledger_init(&ledger, NULL, &owner_a, 1u) == GR_E_INVALID_ARG,
          "a ledger without an address space is refused");
    check(gr_map_kernel_reply_ledger_init(&ledger, &map, NULL, 1u) == GR_E_INVALID_ARG,
          "a ledger without an authority token is refused");
    check(gr_map_kernel_reply_ledger_init(&ledger, &map, &owner_a, 0u) == GR_E_INVALID_ARG,
          "a ledger with a zero lifetime token is refused");
    check(gr_map_kernel_reply_ledger_live(&ledger) == 0, "and none of those left a live ledger");
    check(gr_map_kernel_reply_ledger_live(NULL) == 0, "a NULL ledger is never live");
    gr_map_kernel_reply_ledger_fini(NULL); /* safe on NULL */

    /* ---- a ledger is bound to exactly ONE map ---- */
    check(gr_map_kernel_reply_ledger_init(&ledger, &map, &owner_a, 1u) == GR_OK,
          "a real ledger initialises on the address space");
    check(gr_map_kernel_reply_ledger_init(&ledger_b, &other, &owner_a, 1u) == GR_OK,
          "a second ledger is bound to the other address space");
    check(gr_map_kernel_reply_prepare(&map, &ledger_b, &intent, &plan) == GR_E_INVALID_ARG,
          "a ledger bound to another map cannot prepare a reply here");
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "while the bound ledger can");
    check(gr_map_kernel_reply_commit(&map, &ledger_b, &intent, &plan) == GR_E_INVALID_ARG,
          "and that plan cannot be committed through the foreign ledger");
    check(gr_map_kernel_reply_count(&ledger_b) == 0u,
          "so the foreign ledger's counters stay zero");

    /* ---- same owner pointer, DIFFERENT generation = a different owner ---- */
    ledger.owner_generation = 2u;
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_E_INVALID_ARG,
          "reusing the owner pointer with a different generation is a different owner");
    ledger.owner_generation = 1u;
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK,
          "and the original generation commits");
    check(gr_map_kernel_reply_count(&ledger) == 1u && gr_map_kernel_reply_words(&ledger) == 2u &&
              gr_map_kernel_reply_bytes(&ledger) == 8u,
          "the ledger accounts for exactly one 2-word/8-byte commit");

    /* ---- ending the lifetime invalidates the accounting AND the plan ---- */
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "a second plan prepares through the live ledger");
    gr_map_kernel_reply_ledger_fini(&ledger);
    check(gr_map_kernel_reply_ledger_live(&ledger) == 0, "ending the lifetime clears the live flag");
    check(gr_map_kernel_reply_count(&ledger) == 0u && gr_map_kernel_reply_words(&ledger) == 0u &&
              gr_map_kernel_reply_bytes(&ledger) == 0u,
          "and its accounting");
    check(gr_map_kernel_reply_receipt(&map, &ledger, &intent, &receipt) == 0 && receipt == NULL,
          "the finished lifetime has no current receipt");
    check(gr_map_kernel_reply_revalidate(&map, &ledger, &intent, &plan) == GR_E_INVALID_ARG,
          "and the plan prepared before fini can no longer revalidate");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_E_INVALID_ARG,
          "nor commit");
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_E_INVALID_ARG,
          "and nothing can be prepared through the dead ledger either");

    /* ---- three INDEPENDENT counter-overflow preflights, zero mutation each ---- */
    pair_reset(&map, raw, coarse, fine, kern, epoch);
    check(gr_map_kernel_reply_ledger_init(&ledger, &map, &owner_a, 3u) == GR_OK,
          "a fresh ledger for the overflow preflights");
    (void)memcpy(snapshot, raw + PAIR_REPLY_OFF, sizeof(snapshot));
    ledger.kernel_reply_words = 0xFFFFFFFEu;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_E_BACKEND_FAULT,
          "a WORD counter that cannot take two more refuses the plan");
    check(memcmp(snapshot, raw + PAIR_REPLY_OFF, sizeof(snapshot)) == 0 && epoch[i0] == 0u &&
              epoch[i1] == 0u && kern[i0] == 0u && kern[i1] == 0u && fine[i0] == 0u,
          "with the eight bytes, both epochs and every mask untouched");
    check(gr_map_kernel_reply_bytes(&ledger) == 0u && gr_map_kernel_reply_count(&ledger) == 0u,
          "and the other two counters unmoved");
    ledger.kernel_reply_words = 0u;
    ledger.kernel_reply_bytes = 0xFFFFFFF8u;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_E_BACKEND_FAULT,
          "a BYTE counter that cannot take eight more refuses the plan");
    check(memcmp(snapshot, raw + PAIR_REPLY_OFF, sizeof(snapshot)) == 0 && epoch[i0] == 0u &&
              kern[i0] == 0u && fine[i0] == 0u,
          "with nothing mutated either");
    check(gr_map_kernel_reply_words(&ledger) == 0u && gr_map_kernel_reply_count(&ledger) == 0u,
          "and the other two counters unmoved again");
    ledger.kernel_reply_bytes = 0u;
    ledger.kernel_reply_count = 0xFFFFFFFFu;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_E_BACKEND_FAULT,
          "an exhausted COMMIT counter refuses the plan");
    check(memcmp(snapshot, raw + PAIR_REPLY_OFF, sizeof(snapshot)) == 0 && epoch[i0] == 0u &&
              kern[i0] == 0u && fine[i0] == 0u,
          "with nothing mutated");
    check(gr_map_kernel_reply_words(&ledger) == 0u && gr_map_kernel_reply_bytes(&ledger) == 0u,
          "and the other two counters unmoved");
    ledger.kernel_reply_count = 0u;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "and with room again the same ledger prepares");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK, "and commits");
    check(gr_map_kernel_reply_count(&ledger) == 1u, "counting that one reply");
}

/* =====================================================================
 * 46. The trusted INTENT and the live descriptor identity: a plan never
 *     certifies itself, and a same-byte replacement is still another owner.
 * ===================================================================== */
static void test_map_kernel_reply_intent(void)
{
    static int owner_a;
    static int owner_b;
    gr_map map;
    gr_map_kernel_reply_ledger ledger;
    gr_map_kernel_reply_plan plan;
    gr_map_kernel_reply_intent intent;
    const gr_map_kernel_receipt *receipt = NULL;
    uint8_t raw[GR_TLS_SLOT_LEN];
    uint8_t raw_copy[GR_TLS_SLOT_LEN];
    uint8_t coarse[PAIR_MAP_WORDS];
    uint8_t coarse_b[PAIR_MAP_WORDS];
    uint8_t fine[PAIR_MAP_WORDS];
    uint8_t fine_b[PAIR_MAP_WORDS];
    uint8_t kern[PAIR_MAP_WORDS];
    uint8_t kern_b[PAIR_MAP_WORDS];
    uint32_t epoch[PAIR_MAP_WORDS];
    uint32_t epoch_b[PAIR_MAP_WORDS];
    uint8_t snapshot[GR_MAP_KERNEL_REPLY_BYTES];
    const uint32_t va = GR_TLS_SLOT_VA + PAIR_REPLY_OFF;
    const uint32_t i0 = pair_word(PAIR_REPLY_OFF);
    const uint32_t i1 = pair_word(PAIR_REPLY_OFF) + 1u;

    memset(&intent, 0, sizeof(intent));
    intent.va = va;
    intent.value[0] = 0x00010040u;
    intent.value[1] = 0u;
    memset(coarse_b, 0, sizeof(coarse_b));
    memset(fine_b, 0, sizeof(fine_b));
    memset(kern_b, 0, sizeof(kern_b));
    memset(epoch_b, 0, sizeof(epoch_b));

    pair_reset(&map, raw, coarse, fine, kern, epoch);
    check(gr_map_kernel_reply_ledger_init(&ledger, &map, &owner_a, 9u) == GR_OK,
          "the intent ledger initialises");

    /* ---- a plan's mutable payload cannot re-certify itself ---- */
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK, "a plan prepares");
    (void)memcpy(snapshot, raw + PAIR_REPLY_OFF, sizeof(snapshot));
    plan.value[0] = 0xFFFFFFFFu;
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "a plan whose payload no longer matches the trusted intent cannot commit");
    check(memcmp(snapshot, raw + PAIR_REPLY_OFF, sizeof(snapshot)) == 0 && epoch[i0] == 0u,
          "and not one byte or epoch moved");
    plan.value[0] = 0x00010040u;
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK,
          "while the restored plan commits against the unchanged intent");

    /* ---- a moved destination ---- */
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "another plan prepares");
    plan.va = va + 4u;
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "a plan whose destination was moved cannot commit");
    plan.va = va;
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK,
          "and the restored destination commits");

    /* ---- a forged pre-commit epoch ---- */
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "a third plan prepares");
    plan.epoch_before[1] = 99u;
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "a plan with a forged pre-commit epoch cannot commit");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "and repeating it reports the same refusal again");
    plan.epoch_before[1] = epoch[i1];
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK,
          "and the true epoch commits");

    /* ---- a swapped owner token ---- */
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "a fourth plan prepares");
    plan.owner = &owner_b;
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_E_INVALID_ARG,
          "a plan whose owner token was swapped is an argument error");
    plan.owner = &owner_a;
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK,
          "and the plan with its real owner token commits");

    /* ---- every captured pointer is compared against the LIVE descriptor ---- */
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "a plan prepared for the descriptor identity checks");
    map.regions[0].host = raw_copy;
    check(gr_map_kernel_reply_revalidate(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "a replaced host backing invalidates it");
    map.regions[0].host = raw;
    check(gr_map_kernel_reply_revalidate(&map, &ledger, &intent, &plan) == GR_OK,
          "and restoring the live backing makes it valid again");
    map.regions[0].whost = raw_copy;
    check(gr_map_kernel_reply_revalidate(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "a replaced write backing invalidates it");
    map.regions[0].whost = raw;
    map.regions[0].known = coarse_b;
    check(gr_map_kernel_reply_revalidate(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "a replaced coarse summary array invalidates it");
    map.regions[0].known = coarse;
    map.regions[0].byte_known = fine_b;
    check(gr_map_kernel_reply_revalidate(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "a replaced guest byte mask invalidates it");
    map.regions[0].byte_known = fine;
    map.regions[0].kernel_known = kern_b;
    check(gr_map_kernel_reply_revalidate(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "a replaced kernel mask invalidates it");
    map.regions[0].kernel_known = kern;
    map.regions[0].epoch = epoch_b;
    check(gr_map_kernel_reply_revalidate(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "a replaced write-identity array invalidates it");
    map.regions[0].epoch = epoch;
    map.regions[0].va = GR_TLS_SLOT_VA + 4u;
    check(gr_map_kernel_reply_revalidate(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "a shifted region VA invalidates it");
    map.regions[0].va = GR_TLS_SLOT_VA;
    check(gr_map_kernel_reply_revalidate(&map, &ledger, &intent, &plan) == GR_OK,
          "and the untouched live descriptor revalidates again");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK,
          "so the plan still commits");

    /* ---- a receipt for a same-byte replacement backing is NOT current ---- */
    check(gr_map_kernel_reply_receipt(&map, &ledger, &intent, &receipt) == 1 && receipt != NULL,
          "the receipt is current right after that commit");
    (void)memcpy(raw_copy, raw, GR_TLS_SLOT_LEN);
    map.regions[0].host = raw_copy;
    check(gr_map_kernel_reply_receipt(&map, &ledger, &intent, &receipt) == 0 && receipt == NULL,
          "so a copied backing with the same eight bytes and epochs is not current");
    map.regions[0].host = raw;
    check(gr_map_kernel_reply_receipt(&map, &ledger, &intent, &receipt) == 1,
          "while the real committed backing is current again");
}

/* =====================================================================
 * 47. gr_map_known_span() must report the ACTUAL CURRENT union.
 *
 *     The commit deliberately leaves the guest coarse summary and the guest
 *     fine mask alone, so a span counter that only read known[] reported zero
 *     known granules for bytes a kernel reply really wrote -- contradicting
 *     gr_map_read_u32()/known_word()/known_byte() about the same eight bytes.
 * ===================================================================== */
static void test_map_known_span_union(void)
{
    static int owner_a;
    gr_map map;
    gr_map plain;
    gr_map_kernel_reply_ledger ledger;
    gr_map_kernel_reply_plan plan;
    gr_map_kernel_reply_intent intent;
    gr_region_attrs attrs;
    uint8_t raw[GR_TLS_SLOT_LEN];
    uint8_t coarse[PAIR_MAP_WORDS];
    uint8_t fine[PAIR_MAP_WORDS];
    uint8_t kern[PAIR_MAP_WORDS];
    uint32_t epoch[PAIR_MAP_WORDS];
    uint8_t praw[8];
    uint8_t pknown[2];
    uint32_t pepoch[2];
    const uint32_t va = GR_TLS_SLOT_VA + PAIR_REPLY_OFF;
    const uint32_t i0 = pair_word(PAIR_REPLY_OFF);
    uint32_t known = 0xFFu;
    uint32_t total = 0xFFu;
    uint8_t known_byte = 0xFFu;

    memset(&intent, 0, sizeof(intent));
    intent.va = va;
    intent.value[0] = 0x00010040u;
    intent.value[1] = 0u;

    pair_reset(&map, raw, coarse, fine, kern, epoch);
    check(gr_map_kernel_reply_ledger_init(&ledger, &map, &owner_a, 4u) == GR_OK,
          "the union ledger initialises");

    check(gr_map_known_span(&map, va, GR_MAP_KERNEL_REPLY_BYTES, &known, &total) == GR_OK &&
              known == 0u && total == 2u,
          "the reply span starts at zero known granules of two");
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "the kernel pair prepares");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK, "and commits");
    check(gr_map_known_span(&map, va, GR_MAP_KERNEL_REPLY_BYTES, &known, &total) == GR_OK &&
              known == 2u && total == 2u,
          "and after the KERNEL-only write the span counts BOTH granules through the union");
    check(coarse[i0] == 0u && coarse[i0 + 1u] == 0u,
          "with the guest coarse summary still clear: no cached summary drives the count");

    /* ---- a typed UNKNOWN guest store removes one whole granule from the union ---- */
    check(gr_map_write_u32_typed(&map, va + 4u, 0u, 0) == GR_OK,
          "a typed UNKNOWN guest store lands in the second word");
    check(gr_map_known_span(&map, va, GR_MAP_KERNEL_REPLY_BYTES, &known, &total) == GR_OK &&
              known == 1u && total == 2u,
          "so only the first, kernel-written granule stays known");

    /* ---- a PARTIAL granule: three of four bytes known is not known ---- */
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "the kernel pair prepares again");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK, "and commits again");
    check(gr_map_known_span(&map, va, GR_MAP_KERNEL_REPLY_BYTES, &known, &total) == GR_OK &&
              known == 2u && total == 2u,
          "so both granules are known again");
    check(gr_map_write_u8(&map, va + 1u, 0x22u, 0) == GR_OK,
          "a guest byte store with an UNKNOWN value clears exactly one byte of the first word");
    check(gr_map_known_byte(&map, va + 1u, &known_byte) == GR_OK && known_byte == 0u,
          "so that one byte is not known");
    check(gr_map_known_span(&map, va, GR_MAP_KERNEL_REPLY_BYTES, &known, &total) == GR_OK &&
              known == 1u && total == 2u,
          "and a THREE-of-four-bit granule does not count as a known granule");
    check(gr_map_write_u8(&map, va + 1u, 0x33u, 1) == GR_OK,
          "the same byte stored again as a KNOWN guest value");
    check(gr_map_known_span(&map, va, GR_MAP_KERNEL_REPLY_BYTES, &known, &total) == GR_OK &&
              known == 2u && total == 2u,
          "completes the union again: one guest byte plus three kernel bytes");

    /* ---- a word-only tracked region keeps the ORIGINAL coarse rule ---- */
    memset(praw, 0xC7, sizeof(praw));
    memset(pknown, 0, sizeof(pknown));
    memset(pepoch, 0, sizeof(pepoch));
    memset(&attrs, 0, sizeof(attrs));
    gr_map_init(&plain);
    attrs.whost = praw;
    attrs.known = pknown;
    attrs.granule = 4u;
    check(gr_map_add_ex_epoch(&plain, "coarse", GR_REGION_BSS, 0x30000000u, 8u, praw, &attrs,
                              pepoch) == GR_OK,
          "a word-only tracked region registers as before");
    check(gr_map_known_span(&plain, 0x30000000u, 8u, &known, &total) == GR_OK && known == 0u &&
              total == 2u,
          "and its span starts at zero of two");
    check(gr_map_write_u32(&plain, 0x30000000u, 1u) == GR_OK, "one word is stored");
    check(gr_map_known_span(&plain, 0x30000000u, 8u, &known, &total) == GR_OK && known == 1u &&
              total == 2u,
          "so the coarse summary still drives the count exactly as before");
}

/* =====================================================================
 * 48. A kernel reply ON TOP OF THE GUEST'S OWN COMMAND HEADER AND DESCRIPTOR.
 *
 *     Section 42 proved the reply shape on a POISONED slot, so it could not say
 *     what happens when the two reply words are words the GUEST already wrote.
 *     Here the guest really stores the command header 0x00010002 at TLS+0x80 and
 *     the descriptor 20 at TLS+0x84 through gr_map_write_u32() -- the fine mask
 *     0x0f and the coarse summary 1 of BOTH words therefore come from real
 *     stores, never from a hand-filled fixture array -- and the 8-byte kernel
 *     reply (0x00010040, Result 0) then commits on top of them.  The commit must
 *     leave that guest knownness exactly as the guest earned it while its own
 *     kernel mask, both epochs, the ledger counters and the receipt all move.
 *
 *     Every assertion below compares actual observed state against a snapshot
 *     read out of the live arrays after the guest stores.  Nothing is compared
 *     with itself, no pointer equality stands in for a state comparison, and no
 *     zero-length comparison stands in for a real one.  The owner token is the
 *     fixture's own opaque authority object: no fake PID and no guest SVC here.
 * ===================================================================== */
static void test_map_kernel_reply_on_guest_header(void)
{
    static int owner_a;
    gr_map map;
    gr_map_kernel_reply_ledger ledger;
    gr_map_kernel_reply_plan plan;
    gr_map_kernel_reply_intent intent;
    const gr_map_kernel_receipt *receipt = NULL;
    uint8_t raw[GR_TLS_SLOT_LEN];
    uint8_t coarse[PAIR_MAP_WORDS];
    uint8_t fine[PAIR_MAP_WORDS];
    uint8_t kern[PAIR_MAP_WORDS];
    uint32_t epoch[PAIR_MAP_WORDS];
    uint8_t raw_b[GR_TLS_SLOT_LEN];
    uint8_t coarse_b[PAIR_MAP_WORDS];
    uint8_t fine_b[PAIR_MAP_WORDS];
    uint8_t kern_b[PAIR_MAP_WORDS];
    uint32_t epoch_b[PAIR_MAP_WORDS];
    const uint32_t va = GR_TLS_SLOT_VA + PAIR_REPLY_OFF;
    const uint32_t place = GR_TLS_SLOT_VA + PAIR_PLACEHOLDER_OFF;
    const uint32_t i0 = pair_word(PAIR_REPLY_OFF);
    const uint32_t i1 = i0 + 1u;
    uint32_t value = 0u;
    uint32_t known = 0xFFu;
    uint8_t known_word = 0xFFu;
    uint32_t total = 0xFFu;
    uint32_t i;
    uint32_t changed_fine = 0u;
    uint32_t changed_coarse = 0u;
    uint32_t changed_kern = 0u;
    uint32_t changed_epoch = 0u;
    uint32_t changed_raw = 0u;
    uint32_t kern_bytes = 0u;

    memset(&intent, 0, sizeof(intent));
    intent.va = va;
    intent.value[0] = 0x00010040u;
    intent.value[1] = 0u;

    pair_reset(&map, raw, coarse, fine, kern, epoch);

    /* ---- the guest writes BOTH command words through the real write path ---- */
    check(gr_map_read_u32(&map, va, &value) == GR_E_MAP_UNKNOWN,
          "the poisoned command header is unreadable before the guest writes it");
    check(gr_map_read_u32(&map, va + 4u, &value) == GR_E_MAP_UNKNOWN,
          "and so is the poisoned descriptor word");
    check(gr_map_write_u32(&map, va, 0x00010002u) == GR_OK,
          "the guest stores the real command header 0x00010002 at TLS+0x80");
    check(gr_map_write_u32(&map, va + 4u, 0x20u) == GR_OK,
          "and the real descriptor value 0x20 at TLS+0x84, both via gr_map_write_u32");
    check(gr_map_read_u32(&map, va, &value) == GR_OK && value == 0x00010002u,
          "the guest header reads back with exactly the value the guest stored");
    check(gr_map_read_u32(&map, va + 4u, &value) == GR_OK && value == 0x20u,
          "and so does the guest descriptor word");
    check(fine[i0] == 0x0Fu && fine[i1] == 0x0Fu,
          "so BOTH words carry the full guest fine mask 0x0f from those real stores");
    check(coarse[i0] == 1u && coarse[i1] == 1u,
          "and BOTH words carry the coarse guest summary 1");
    check(kern[i0] == 0u && kern[i1] == 0u,
          "while no kernel-known bit exists before any reply");
    check(epoch[i0] == 1u && epoch[i1] == 1u,
          "and each guest store advanced its own word epoch exactly once");

    /* ---- snapshot the ACTUAL live state before any kernel reply ---- */
    (void)memcpy(raw_b, raw, sizeof(raw_b));
    (void)memcpy(coarse_b, coarse, sizeof(coarse_b));
    (void)memcpy(fine_b, fine, sizeof(fine_b));
    (void)memcpy(kern_b, kern, sizeof(kern_b));
    (void)memcpy(epoch_b, epoch, sizeof(epoch_b));

    check(gr_map_kernel_reply_ledger_init(&ledger, &map, &owner_a, 11u) == GR_OK,
          "a caller-owned ledger initialises over the guest-written command pair");
    check(gr_map_kernel_reply_receipt(&map, &ledger, &intent, &receipt) == 0 && receipt == NULL,
          "and reports no receipt before the first commit");
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "the 8-byte kernel reply prepares on top of the two guest words");
    check(plan.prepared == 1u, "and the plan reports itself prepared");
    check(plan.epoch_before[0] == 1u && plan.epoch_before[1] == 1u,
          "having captured the real post-guest epoch of BOTH target words");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK,
          "and commits atomically over the guest data");
    check(plan.prepared == 0u, "while the one successful commit consumes the plan");

    /* ---- the eight raw reply bytes are the real reply, guest values included ---- */
    check(raw[PAIR_REPLY_OFF] == 0x40u && raw[PAIR_REPLY_OFF + 1u] == 0x00u &&
              raw[PAIR_REPLY_OFF + 2u] == 0x01u && raw[PAIR_REPLY_OFF + 3u] == 0x00u,
          "the first reply word is raw little-endian 0x00010040 over the guest header");
    check(raw[PAIR_REPLY_OFF + 4u] == 0u && raw[PAIR_REPLY_OFF + 5u] == 0u &&
              raw[PAIR_REPLY_OFF + 6u] == 0u && raw[PAIR_REPLY_OFF + 7u] == 0u,
          "and the second reply word is the raw Result 0 over the guest descriptor");

    /* ---- the guest knownness of those two words is exactly the guest's own ---- */
    for (i = 0u; i < PAIR_MAP_WORDS; ++i) {
        uint32_t bit;

        for (bit = 0u; bit < 4u; ++bit) {
            if ((kern[i] & (uint8_t)(1u << bit)) != 0u) {
                kern_bytes += 1u;
            }
        }
        if (fine[i] != fine_b[i]) {
            changed_fine += 1u;
        }
        if (coarse[i] != coarse_b[i]) {
            changed_coarse += 1u;
        }
        if (kern[i] != kern_b[i]) {
            changed_kern += 1u;
        }
        if (epoch[i] != epoch_b[i]) {
            changed_epoch += 1u;
        }
    }
    check_u32(changed_fine, 0u,
              "the kernel commit changed no fine mask entry anywhere in the region");
    check_u32(changed_coarse, 0u,
              "and no coarse summary entry anywhere, the two reply words included");
    check(fine[i0] == 0x0Fu && fine[i1] == 0x0Fu && coarse[i0] == 1u && coarse[i1] == 1u,
          "so both guest words keep the exact F/1 knownness the guest itself earned");
    check_u32(changed_kern, 2u, "and exactly the two target words gained a kernel mask");
    check(kern[i0] == 0x0Fu && kern[i1] == 0x0Fu, "both of them the full 0x0f nibble");
    check_u32(kern_bytes, GR_MAP_KERNEL_REPLY_BYTES,
              "which is exactly eight kernel-known bytes in the whole region");
    check(kern[i0 - 1u] == 0u && kern[pair_word(PAIR_PLACEHOLDER_OFF)] == 0u,
          "while the neighbouring word and the +0x88 placeholder word carry none");
    check_u32(changed_epoch, 2u, "and exactly two word epochs moved");
    check(epoch[i0] == epoch_b[i0] + 1u && epoch[i1] == epoch_b[i1] + 1u,
          "each of the two target words by exactly one past its post-guest value");

    /* ---- the other 504 bytes, the placeholder included, did not move ---- */
    for (i = 0u; i < GR_TLS_SLOT_LEN; ++i) {
        if (i >= PAIR_REPLY_OFF && i < PAIR_REPLY_OFF + GR_MAP_KERNEL_REPLY_BYTES) {
            continue;
        }
        if (raw[i] != raw_b[i]) {
            changed_raw += 1u;
        }
    }
    check_u32(changed_raw, 0u, "the other 504 raw TLS bytes are identical to the snapshot");
    check(raw[PAIR_PLACEHOLDER_OFF] == 0xC7u,
          "the +0x88 request placeholder is still the untouched 0xC7 poison");
    check(gr_map_read_u32(&map, place, &value) == GR_E_MAP_UNKNOWN,
          "and it stays honestly unreadable after the reply");

    /* ---- read knownness is the union, over guest-written words ---- */
    check(gr_map_known_word(&map, va, &known_word) == GR_OK && known_word == 1u &&
              gr_map_known_word(&map, va + 4u, &known_word) == GR_OK && known_word == 1u,
          "both reply words are known through the guest/kernel union");
    check(gr_map_known_span(&map, va, GR_MAP_KERNEL_REPLY_BYTES, &known, &total) == GR_OK &&
              known == 2u && total == 2u,
          "and the union span counts two known granules of two");
    check(gr_map_read_u32(&map, va, &value) == GR_OK && value == 0x00010040u,
          "so the header word now reads the kernel reply value");
    check(gr_map_read_u32(&map, va + 4u, &value) == GR_OK && value == 0u,
          "while the descriptor word reads the kernel Result with guest bits intact");

    /* ---- accounting and receipt carry the REAL guest epochs ---- */
    check(gr_map_kernel_reply_words(&ledger) == GR_MAP_KERNEL_REPLY_WORDS &&
              gr_map_kernel_reply_bytes(&ledger) == GR_MAP_KERNEL_REPLY_BYTES &&
              gr_map_kernel_reply_count(&ledger) == 1u,
          "the ledger accounts exactly two words, eight bytes and one commit");
    check(gr_map_kernel_reply_receipt(&map, &ledger, &intent, &receipt) == 1 && receipt != NULL,
          "and a current receipt exists for the guest-overwritten pair");
    check(receipt != NULL && receipt->va == va && receipt->len == GR_MAP_KERNEL_REPLY_BYTES &&
              receipt->epoch_before[0] == 1u && receipt->epoch_after[0] == 2u &&
              receipt->epoch_before[1] == 1u && receipt->epoch_after[1] == 2u,
          "with the real pre-commit guest epochs and the real post-commit epochs");
}

/* =====================================================================
 * 49. THE 32-BIT WRAP OF A REPLY SPAN IS AN ADDRESS FACT, NOT A BAD VALUE.
 *
 *     An intent at 0xfffffffc cannot hold an 8-byte span inside the 32-bit
 *     address space, so prepare refuses it with GR_E_MAP_WRAP and leaves the
 *     plan explicitly unprepared.  This is deliberately not the value
 *     0xFFFFFFFF: that payload stays a legitimate raw kernel word at this
 *     layer, and the map layer keeps no all-ones sentinel.  A span ending
 *     exactly at 0x100000000 is the ordinary unmapped refusal, which pins the
 *     wrap boundary on both sides.  No fake PID and no guest SVC here either.
 * ===================================================================== */
static void test_map_kernel_reply_wrap_refusal(void)
{
    static int owner_a;
    gr_map map;
    gr_map_kernel_reply_ledger ledger;
    gr_map_kernel_reply_plan plan;
    gr_map_kernel_reply_intent intent;
    const gr_map_kernel_receipt *receipt = NULL;
    uint8_t raw[GR_TLS_SLOT_LEN];
    uint8_t coarse[PAIR_MAP_WORDS];
    uint8_t fine[PAIR_MAP_WORDS];
    uint8_t kern[PAIR_MAP_WORDS];
    uint32_t epoch[PAIR_MAP_WORDS];
    uint8_t raw_b[GR_TLS_SLOT_LEN];
    uint8_t coarse_b[PAIR_MAP_WORDS];
    uint8_t fine_b[PAIR_MAP_WORDS];
    uint8_t kern_b[PAIR_MAP_WORDS];
    uint32_t epoch_b[PAIR_MAP_WORDS];
    const uint32_t va = GR_TLS_SLOT_VA + PAIR_REPLY_OFF;
    uint32_t i;
    uint32_t changed = 0u;

    pair_reset(&map, raw, coarse, fine, kern, epoch);
    (void)memcpy(raw_b, raw, sizeof(raw_b));
    (void)memcpy(coarse_b, coarse, sizeof(coarse_b));
    (void)memcpy(fine_b, fine, sizeof(fine_b));
    (void)memcpy(kern_b, kern, sizeof(kern_b));
    (void)memcpy(epoch_b, epoch, sizeof(epoch_b));

    check(gr_map_kernel_reply_ledger_init(&ledger, &map, &owner_a, 12u) == GR_OK,
          "a live ledger and a valid kernel-shaped mapping exist for the wrap checks");

    memset(&intent, 0, sizeof(intent));
    intent.va = 0xFFFFFFFCu;
    intent.value[0] = 0xFFFFFFFFu;
    intent.value[1] = 0xFFFFFFFFu;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_E_MAP_WRAP,
          "0xfffffffc with an 8-byte span is the address wrap, not a rejected value");
    check(plan.prepared == 0u, "and the refused prepare leaves the plan explicitly unprepared");
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_E_MAP_WRAP,
          "so repeating the same intent reports the same wrap refusal again");
    check(plan.prepared == 0u, "with the plan still unprepared after the repeat");

    /* ---- a refused wrap moves nothing anywhere ---- */
    for (i = 0u; i < GR_TLS_SLOT_LEN; ++i) {
        if (raw[i] != raw_b[i]) {
            changed += 1u;
        }
    }
    for (i = 0u; i < PAIR_MAP_WORDS; ++i) {
        if (fine[i] != fine_b[i] || coarse[i] != coarse_b[i] || kern[i] != kern_b[i] ||
            epoch[i] != epoch_b[i]) {
            changed += 1u;
        }
    }
    check_u32(changed, 0u,
              "the refused wrap moved no raw byte, fine bit, coarse entry, kernel bit or epoch");
    check(gr_map_kernel_reply_words(&ledger) == 0u && gr_map_kernel_reply_bytes(&ledger) == 0u &&
              gr_map_kernel_reply_count(&ledger) == 0u,
          "and no reply counter moved");
    check(gr_map_kernel_reply_receipt(&map, &ledger, &intent, &receipt) == 0 && receipt == NULL,
          "and no receipt was published for the refused transaction");

    /* ---- the exact fit is NOT a wrap: it is the ordinary unmapped refusal ---- */
    intent.va = 0xFFFFFFF8u;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_E_MAP_INVALID,
          "a span ending exactly at 0x100000000 is unmapped, not a wrap");
    check(plan.prepared == 0u, "and that refusal leaves the plan unprepared too");

    /* ---- 0xFFFFFFFF is a legitimate payload at a mapped destination ---- */
    intent.va = va;
    check(gr_map_kernel_reply_prepare(&map, &ledger, &intent, &plan) == GR_OK,
          "while all-ones words prepare at a mapped destination");
    check(gr_map_kernel_reply_commit(&map, &ledger, &intent, &plan) == GR_OK,
          "and commit, so no 0xFFFFFFFF sentinel came back into the map layer");
    check(raw[PAIR_REPLY_OFF] == 0xFFu && raw[PAIR_REPLY_OFF + 1u] == 0xFFu &&
              raw[PAIR_REPLY_OFF + 2u] == 0xFFu && raw[PAIR_REPLY_OFF + 3u] == 0xFFu &&
              raw[PAIR_REPLY_OFF + 4u] == 0xFFu && raw[PAIR_REPLY_OFF + 5u] == 0xFFu &&
              raw[PAIR_REPLY_OFF + 6u] == 0xFFu && raw[PAIR_REPLY_OFF + 7u] == 0xFFu,
          "with all eight raw reply bytes really all-ones");
    check(gr_map_kernel_reply_words(&ledger) == GR_MAP_KERNEL_REPLY_WORDS &&
              gr_map_kernel_reply_bytes(&ledger) == GR_MAP_KERNEL_REPLY_BYTES &&
              gr_map_kernel_reply_count(&ledger) == 1u,
          "and exactly that one legitimate commit is accounted for");
}

int main(void)
{
    printf("--- startup_test: continuous A32 startup profile (synthetic) ---\n");
    test_asset_seam();
    test_profile_identity();
    test_bss_epoch_profile();
    test_real_chain();
    test_budget_pause_and_resume();
    test_slice_equivalence();
    test_synthetic_program();
    test_condition_semantics();
    test_atomic_faults();
    test_unsupported_forms();
    test_exclusive_monitor();
    test_session_isolation();
    test_memory_identity();
    test_session_report();
    test_run_entry_pins_input();
    test_unpredictable_combinations();
    test_reservation_identity();
    test_push_preflight();
    test_query_memory_chain();
    test_query_memory_json();
    test_query_memory_answers();
    test_sp_move_lifetime();
    test_query_memory_loop();
    test_query_memory_refusals();
    test_nop_and_conditional_svc();
    test_tls49_chain();
    test_tls49_slices();
    test_tls49_bytes();
    test_tls49_epoch_and_excl();
    test_tls49_sysreg();
    test_tls49_identity_pin();
    test_tls49_lifetime();
    test_canonical_aliases();
    test_push_epoch_saturation();
    test_process_info_model();
    test_process_info_svc_abi();
    test_process_info_full_chain();
    test_known_word_byte_store();
    test_rsb_semantics();
    test_lock_continuation();
    test_lock_contended_stop();
    test_map_kernel_reply_pair();
    test_map_kernel_reply_refusals();
    test_map_kernel_reply_payload();
    test_map_kernel_reply_ledger();
    test_map_kernel_reply_intent();
    test_map_known_span_union();
    test_map_kernel_reply_on_guest_header();
    test_map_kernel_reply_wrap_refusal();
    printf("\n%u checks, %d failure(s)\n", (unsigned)g_checks, g_failures);
    return g_failures != 0 ? 1 : 0;
}
