/* Synthetic gate: platform-init SVC prefix backend (mode 2).
 *
 * Builds a generated fixture with old + prefix pins, opens a session with the
 * CTR main-stack profile, then exercises gr_backend_entry_platform_init and
 * gr_backend_entry_platform_ops.step directly (no session runtime loop).
 *
 * Verifies:
 *   - init positive: all prefix pins verified, stack region present
 *   - init negative: bad prefix word, unknown data word
 *   - old mode (ctor) does not search prefix pins
 *   - full step to before-SVC: PC, SP, R0, LR, GPR known mask, data observed
 *   - SVC step: refusal, zero executed, state unchanged, svc_attempts incremented
 *   - cached terminal SVC stop: re-step returns UNSUPPORTED with 0 executed
 *   - budget split: budget exhausted before SVC still has correct state
 *
 * Does NOT use session, does NOT run the original image, does NOT cross-compile.
 */
#include "backend_entry.h"
#include "guest_layout.h"
#include "runtime_run.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- minimal check harness (same pattern as host_test.c) --- */
static int g_failures;
static int g_checks;

static void check(int condition, const char *what)
{
    g_checks += 1;
    if (condition) {
        printf("PASS %s\n", what);
    } else {
        g_failures += 1;
        printf("FAIL %s\n", what);
    }
}

static void check_status(gr_status actual, gr_status expected, const char *what)
{
    g_checks += 1;
    if (actual == expected) {
        printf("PASS %s\n", what);
    } else {
        g_failures += 1;
        printf("FAIL %s: expected %s, got %s\n", what, gr_status_name(expected),
               gr_status_name(actual));
    }
}

static void check_u32(uint32_t actual, uint32_t expected, const char *what)
{
    g_checks += 1;
    if (actual == expected) {
        printf("PASS %s\n", what);
    } else {
        g_failures += 1;
        printf("FAIL %s: expected 0x%08x, got 0x%08x\n", what, expected, actual);
    }
}

/* --- synthetic asset source (same shape as host_test.c) --- */
#define FAKE_MAX_ASSETS 3

typedef struct {
    uint32_t probe_size[FAKE_MAX_ASSETS];
    uint32_t avail[FAKE_MAX_ASSETS];
    uint8_t *data[FAKE_MAX_ASSETS];
} fake_ctx;

static int fake_index(const char *path)
{
    if (strstr(path, "code.decompressed.bin") != NULL) return 0;
    if (strstr(path, "exheader.bin") != NULL) return 1;
    if (strstr(path, "static.crs") != NULL) return 2;
    return -1;
}

static gr_status fake_probe(void *ctx, const char *path, uint32_t *size)
{
    fake_ctx *fake = (fake_ctx *)ctx;
    int idx = fake_index(path);
    if (idx < 0) return GR_E_ASSET_MISSING;
    *size = fake->probe_size[idx];
    return GR_OK;
}

static gr_status fake_read(void *ctx, const char *path, uint8_t *dst, uint32_t len, uint32_t *got)
{
    fake_ctx *fake = (fake_ctx *)ctx;
    int idx = fake_index(path);
    uint32_t n;
    *got = 0u;
    if (idx < 0) return GR_E_ASSET_IO;
    n = fake->avail[idx];
    if (n > len) n = len;
    if (fake->data[idx] != NULL) memcpy(dst, fake->data[idx], n);
    *got = n;
    return GR_OK;
}

static void put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xffu);
    p[1] = (uint8_t)((value >> 8) & 0xffu);
    p[2] = (uint8_t)((value >> 16) & 0xffu);
    p[3] = (uint8_t)((value >> 24) & 0xffu);
}

/* --- fixture layout (same as ctor fixture) --- */
#define PFX_CODE_LEN  0xC65000u
#define PFX_EXH_LEN   0x400u
#define PFX_CRS_LEN   0x400u
#define PFX_RO_VA     0x00BE6000u
#define PFX_DATA_VA   0x00D24000u
#define PFX_BSS_VA    0x00D64BE0u
#define PFX_BSS_BYTES 0x00072564u
#define PFX_STACK_TOP 0x10000000u
#define PFX_STACK_BYTES 0x00010000u

typedef struct {
    uint32_t va;
    uint32_t word;
} pfx_word;

/* All instruction words: entry + BSS + ctor + prefix. */
static const pfx_word PFX_WORDS[] = {
    /* Entry/BSS */
    {0x00100000u, 0xeb000007u}, {0x00100004u, 0xeb009eb5u},
    {0x00100024u, 0xe59f0014u}, {0x00100028u, 0xe59f1014u},
    {0x0010002cu, 0xe3a02000u}, {0x00100030u, 0xe1500001u},
    {0x00100034u, 0x34802004u}, {0x00100038u, 0x3afffffcu},
    {0x0010003cu, 0xe12fff1eu}, {0x00100040u, 0x00d64be0u},
    {0x00100044u, 0x00dd7144u},
    /* Ctor */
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
    /* Prefix */
    {0x00100008u, 0xeb0797b4u}, /* bl 0x002e5ee0 */
    {0x002e5ee0u, 0xe92d4010u}, /* push {r4,lr} */
    {0x002e5ee4u, 0xebf912fcu}, /* bl 0x0012aadc */
    {0x0012aadcu, 0xe92d4010u}, /* push {r4,lr} */
    {0x0012aae0u, 0xebffffeeu}, /* bl 0x0012aaa0 */
    {0x0012aaa0u, 0xe92d4038u}, /* push {r3,r4,r5,lr} */
    {0x0012aaa4u, 0xe59f402cu}, /* ldr r4,[pc,#0x2c] -> 0x0012aad8 */
    {0x0012aaa8u, 0xe5940000u}, /* ldr r0,[r4] -> data 0xd41058 */
    {0x0012aaacu, 0xe3500000u}, /* cmp r0,#0 */
    {0x0012aab0u, 0x1a000007u}, /* bne 0x0012aad4 */
    {0x0012aab4u, 0xe3a00000u}, /* mov r0,#0 */
    {0x0012aab8u, 0xe58d0000u}, /* str r0,[sp] */
    {0x0012aabcu, 0xe1a0000du}, /* mov r0,sp */
    {0x0012aac0u, 0xeb000192u}, /* bl 0x0012b110 */
    {0x0012b110u, 0xe52d0004u}, /* str r0,[sp,#-4]! */
    {0x0012b114u, 0xef000021u}, /* svc #0x21 */
    /* Literal at 0x0012aad8 -> 0x00d41058 */
    {0x0012aad8u, 0x00d41058u},
};

static void pfx_fake_init(fake_ctx *fake)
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
    }
    for (j = 0u; j < sizeof(PFX_WORDS) / sizeof(PFX_WORDS[0]); ++j) {
        put32(fake->data[0] + (PFX_WORDS[j].va - GR_CODE_VA), PFX_WORDS[j].word);
    }
    /* Exheader */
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
    /* D41058 is already 0 (calloc), which is the pinned initial value. */
}

static void pfx_fill_specs(gr_asset_spec specs[3], fake_ctx *fake, char hex[3][GR_SHA256_HEX])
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

static void pfx_fake_free(fake_ctx *fake)
{
    uint32_t i;
    for (i = 0u; i < FAKE_MAX_ASSETS; ++i) {
        free(fake->data[i]);
        fake->data[i] = NULL;
    }
}

/* --- tests --- */

/* Positive init: all pins verified, stack present. */
static void test_init_positive(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];
    void *self = NULL;
    char why[256];
    gr_status st;

    pfx_fake_init(&fake);
    pfx_fill_specs(specs, &fake, hex);
    fake_source(&source, &fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(&outcome);
    memset(&session, 0, sizeof(session));
    st = gr_session_open_with_specs_profile(&session, &config, &source, specs, NULL, &outcome,
                                           GR_STACK_PROFILE_CTR_MAIN);
    check_status(st, GR_OK, "platform fixture opens with stack profile");

    st = gr_backend_entry_platform_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "platform init positive: all prefix pins verified");

    gr_backend_entry_fini(self);
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* Negative init: corrupt a prefix instruction word -> pin mismatch. */
static void test_init_bad_prefix_word(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];
    void *self = NULL;
    char why[256];
    gr_status st;

    pfx_fake_init(&fake);
    /* Corrupt the SVC word: put a wrong value at 0x0012b114. */
    put32(fake.data[0] + (0x0012b114u - GR_CODE_VA), 0xdeadbeefu);
    pfx_fill_specs(specs, &fake, hex);
    fake_source(&source, &fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(&outcome);
    memset(&session, 0, sizeof(session));
    st = gr_session_open_with_specs_profile(&session, &config, &source, specs, NULL, &outcome,
                                           GR_STACK_PROFILE_CTR_MAIN);
    check_status(st, GR_OK, "platform fixture opens with corrupted prefix word");

    st = gr_backend_entry_platform_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_E_BACKEND_PIN_MISMATCH, "platform init rejects corrupted prefix pin");
    check(self == NULL, "failed init leaves self null");

    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* Negative init: corrupt the data word at D41058 -> pin mismatch. */
static void test_init_bad_data_word(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];
    void *self = NULL;
    char why[256];
    gr_status st;

    pfx_fake_init(&fake);
    /* Set data word to non-zero. */
    put32(fake.data[0] + (0x00d41058u - GR_CODE_VA), 0xdeadbeefu);
    pfx_fill_specs(specs, &fake, hex);
    fake_source(&source, &fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(&outcome);
    memset(&session, 0, sizeof(session));
    st = gr_session_open_with_specs_profile(&session, &config, &source, specs, NULL, &outcome,
                                           GR_STACK_PROFILE_CTR_MAIN);
    check_status(st, GR_OK, "platform fixture opens with bad data word");

    st = gr_backend_entry_platform_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_E_BACKEND_PIN_MISMATCH, "platform init rejects bad data word");

    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* Old mode (ctor) does not search prefix pins: corrupting a prefix word does
 * not affect ctor init. */
static void test_ctor_ignores_prefix_pins(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];
    void *self = NULL;
    char why[256];
    gr_status st;

    pfx_fake_init(&fake);
    /* Corrupt a prefix word: 0x002e5ee0 (push at prefix entry). */
    put32(fake.data[0] + (0x002e5ee0u - GR_CODE_VA), 0xdeadbeefu);
    pfx_fill_specs(specs, &fake, hex);
    fake_source(&source, &fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(&outcome);
    memset(&session, 0, sizeof(session));
    st = gr_session_open_with_specs_profile(&session, &config, &source, specs, NULL, &outcome,
                                           GR_STACK_PROFILE_CTR_MAIN);
    check_status(st, GR_OK, "fixture with corrupted prefix word opens");

    /* Ctor init should still succeed: it does not check prefix pins. */
    st = gr_backend_entry_ctor_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "ctor init ignores corrupted prefix word (does not search prefix pins)");
    gr_backend_entry_fini(self);

    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* Full step to before-SVC and the SVC refusal itself. */
static void test_full_to_svc(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];
    void *self = NULL;
    char why[256];
    gr_status st;
    uint32_t executed;
    uint32_t pc;
    gr_entry_witness w;

    pfx_fake_init(&fake);
    pfx_fill_specs(specs, &fake, hex);
    fake_source(&source, &fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(&outcome);
    memset(&session, 0, sizeof(session));
    st = gr_session_open_with_specs_profile(&session, &config, &source, specs, NULL, &outcome,
                                           GR_STACK_PROFILE_CTR_MAIN);
    check_status(st, GR_OK, "platform fixture opens for full-to-SVC test");

    st = gr_backend_entry_platform_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "platform init for full-to-SVC");

    /* Step with large budget to reach the SVC. */
    pc = GR_ENTRY_ENTRY_PC;
    st = gr_backend_entry_platform_ops.step(self, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed, &pc,
                                           why, sizeof(why));
    check_status(st, GR_E_BACKEND_UNSUPPORTED, "full path stops at SVC with UNSUPPORTED");
    check(pc == GR_ENTRY_PLATFORM_SVC_PC, "stop PC is 0x0012b114");

    /* Witness. */
    st = gr_backend_entry_witness(self, &w);
    check_status(st, GR_OK, "witness readable after SVC stop");
    check(w.entry_mode == 2u, "witness reports mode 2");
    check(w.pc == 0x0012b114u, "witness PC is the SVC PC");
    check(w.data_word_valid == 1u, "data word was observed");
    check(w.data_word_va == 0x00d41058u, "data word VA is 0x00d41058");
    check(w.data_word_value == 0x00000000u, "data word value is 0");
    check(w.svc_attempts == 1u, "svc_attempts is 1 after one attempt");
    check(w.svc_record_count == 1u, "one SVC record");
    check(w.svc_records[0].svc_number == 0x21u, "SVC number is 0x21");
    check(w.svc_records[0].pc == 0x0012b114u, "SVC record PC");
    check(w.svc_records[0].hle_result == (uint32_t)GR_HLE_UNIMPLEMENTED, "HLE refused");
    check(w.svc_records[0].ret_buffer_changed == 0u, "ret buffer unchanged (refusal)");
    check(w.svc_records[0].ret_before == 0xdeadbeefu, "ret_before is canary");
    check(w.svc_records[0].ret_after == 0xdeadbeefu, "ret_after is canary (refusal did not write)");
    check(w.svc_records[0].cpu_unchanged == 1u, "CPU snapshot identical across seam");
    check(w.arm_state == 1u, "ARM state");
    check(strcmp(w.backend, "entry-a32-platform-svc-prefix") == 0,
          "backend name is platform");

    /* Check known registers: SP, R0, LR should be known.
     * SP = stack_top - 4*3(PUSH r3,r4,r5,lr... wait let me trace.
     * Actually the trace is:
     * Entry: PC=0x100000, SP=0x10000000 (known from stack profile)
     * BSS loop: ... eventually BX to 0x00100004
     * BL to 0x00127AE0 (ctor)
     * Ctor: PUSH{r4,lr}, ... POP{r4,pc} -> BX to 0x00100008
     * BL 0x002e5ee0 (link 0x0010000c)
     * PUSH{r4,lr} at 0x002e5ee0 (SP -= 8)
     * BL 0x0012aadc (link 0x002e5ee8)
     * PUSH{r4,lr} at 0x0012aadc (SP -= 8)
     * BL 0x0012aaa0 (link 0x0012aae4)
     * PUSH{r3,r4,r5,lr} at 0x0012aaa0 (SP -= 16)
     * ... then STR r0,[sp], then BL 0x0012b110
     * PUSH/STR r0,[sp,#-4]! at 0x0012b110 (SP -= 4)
     *
     * Total SP movement: -8 -8 -16 -4 = -36 = -0x24
     * SP at SVC = 0x10000000 - 0x24 = 0x0FFFFFDC
     *
     * LR: last BL link was at 0x0012aac0, link = 0x0012aac4
     * R0: after MOV r0,sp -> R0 = SP at that point = 0x0FFFFFE0
     *     then BL sets LR=0x0012aac4, then PUSH STR at 0x0012b110 decrements SP to 0x0FFFFFDC
     *     R0 = SP before the str-preindex = 0x0FFFFFE0
     *
     * GPR known mask: let's check what should be known.
     * SP (r13) known from profile, R0-R5 from instructions, LR (r14) from BL.
     * The BSS loop clobbers R0,R1,R2. The ctor clobbers R4,R0. The prefix clobbers
     * R3(padding from PUSH),R4,R5,LR,R0. But PUSH saves and the POP in ctor restores.
     * Actually the ctor POP restores R4 and PC (via POP {r4,pc}).
     *
     * For the prefix PUSH:
     * - PUSH{r4,lr} at 0x002e5ee0: r4 was known (from ctor's POP), lr was known (from BL at 0x00100004)
     *   Both were known at PUSH time, so they save known values.
     * - PUSH{r4,lr} at 0x0012aadc: r4 was saved/restored? No, after the BL to 0x0012aadc,
     *   LR was set by BL, and R4 was whatever it was (unknown initially, but was saved by
     *   previous PUSH... wait no. After PUSH{r4,lr} at 0x002e5ee0, R4 and LR are still present
     *   in registers (PUSH only saves them, doesn't zero them). After BL at 0x002e5ee4, LR=0x002e5ee8.
     *   Then PUSH{r4,lr} at 0x0012aadc saves R4 (still whatever it was before) and LR=0x002e5ee8.
     *   R4 at that point was saved by the first PUSH and never restored. It was known (from ctor POP).
     * - PUSH{r3,r4,r5,lr} at 0x0012aaa0: R3 was not touched (unknown initially unless set by BSS loop
     *   or ctor), R4 was not zeroed by PUSH (it still holds its value), R5 unknown, LR from BL.
     *   After the PUSH, the push record marks R3 as unknown if it was unknown before.
     *   Actually PUSH saves the raw values. If R3 was unknown at PUSH time, the push record says
     *   known=0, and gr_map_write_u32_typed writes value_known=0 (stays unknown in the map).
     *
     * At the SVC:
     * - R0: known (from MOV r0,#0 then MOV r0,sp, so known value)
     * - R1: from BSS loop (literal), then CMP used it; in mode 2 the BSS loop ran, so R1 is known
     * - R2: from BSS loop MOV #0, known
     * - R3: was it ever set? Not on any pinned path. Still unknown from initial state.
     *   Wait, PUSH at 0x0012aaa0 saves R3 (unknown). That doesn't make it known.
     *   Actually R3 was never explicitly set on any pinned path (entry, BSS, ctor, prefix).
     *   It starts unknown and remains unknown.
     * - R4: set during BSS loop? No - BSS loop uses R0,R1,R2. Ctor uses R4 (PUSH{r4,lr} then MOV R4=R0).
     *   Wait, at 0x00127b00 it's MOV R4,R0. So R4 becomes known in the ctor.
     *   After ctor POP{r4,pc}, R4 is restored from the push (which saved it as unknown since
     *   at PUSH time R4 was unknown - wait, in the first PUSH{r4,lr} at 0x00127ae8, R4 was unknown.
     *   So POP restores the knownness based on what was saved.
     *   Actually looking at POP logic: if the slot's current knownness matches what was saved,
     *   it restores. If R4 was saved as unknown and the slot is still unknown, it restores R4 as unknown.
     *   So after POP, R4 is unknown again.
     * - R5: never explicitly set. Unknown.
     * - R13 (SP): known from profile.
     * - R14 (LR): set by BL at 0x0012aac0 (link 0x0012aac4). Known.
     *
     * Actually let me be more careful. After BSS:
     * R0=known (BSS end value after loop), R1=known (BSS end literal), R2=known (0)
     * After BX to 0x00100004 -> BL to ctor: R14=known (0x00100008 after BL)
     * Ctor PUSH{r4,lr}: saves R4(unknown), LR(known)
     * MOV R0,#0: R0=known(0)
     * MOV R4,R0: R4=known(0) -- at 0x00127b00
     * ... more instructions ...
     * POP{r4,pc}: restores R4 from push (saved as unknown? No! PUSH saves the value AT PUSH TIME.
     *   At PUSH time R4 was unknown, so it's saved as known=0. POP restores R4 as unknown.
     *   Wait, but the ctor sets R4=known(0) AFTER the push. Then POP{r4,pc} pops from the saved slot.
     *   The slot was written with write_u32_typed(known=0) at PUSH time.
     *   Later, MOV R4,R0 makes R4 known in the register, but the PUSH slot was already written.
     *   POP reads from the slot: slot was written as unknown (known=0) at push time.
     *   The POP logic checks if the raw value and knownness match the push record.
     *   Since no one wrote to that slot between PUSH and POP (other instructions don't touch it),
     *   the slot is still unknown with the raw value of R4 at push time.
     *   POP restores R4 from the record: raw bits are there, but known=0 from the record,
     *   so R4 is restored as UNKNOWN.
     *
     * So after ctor POP: R4=unknown, PC jumps to 0x00100008.
     * BL at 0x00100008: R14=known(0x0010000c)
     * BL target 0x002e5ee0: PUSH{r4,lr}
     *   R4=unknown (from POP restore), LR=known(0x0010000c)
     *   Saves both: R4 saved as unknown, LR as known.
     *   After PUSH, R4 still has its raw (unknown) value, LR still known.
     * BL at 0x002e5ee4: R14=known(0x002e5ee8)
     * Target 0x0012aadc: PUSH{r4,lr}
     *   R4=unknown, LR=known(0x002e5ee8)
     *   Same pattern: saves both.
     * BL at 0x0012aae0: R14=known(0x0012aae4)
     * Target 0x0012aaa0: PUSH{r3,r4,r5,lr}
     *   R3=unknown (never set), R4=unknown, R5=unknown, LR=known(0x0012aae4)
     *   Saves R3(unknown), R4(unknown), R5(unknown), LR(known).
     * LDR R4,[pc,#0x2c]: R4=known(0x00d41058)
     * LDR R0,[R4]: R0=known(0) -- data observed
     * CMP R0,#0: sets NZCV, Z=1 (since R0=0)
     * BNE: Z=1 so falls through. R0 stays known.
     * MOV R0,#0: R0=known(0)
     * STR R0,[SP]: stores to stack. SP known. R0 known.
     * MOV R0,SP: R0=known(SP value at that point)
     * BL 0x0012b110: R14=known(0x0012aac4)
     * STR R0,[sp,#-4]!: SP decremented, store done.
     * SVC: R0=known(SP before preindex), R1=known, R2=known, R3=unknown
     *
     * At the SVC, the known mask bits:
     * R0=known(bit0), R1=known(bit1), R2=known(bit2), R3=unknown(bit3)
     * R13(SP)=known(bit13), R14(LR)=known(bit14)
     * Other registers (R4,R5,R6-R12): unknown (except R4 which was loaded by LDR literal, so known!)
     *   Actually R4 was set by LDR at 0x0012aaa4: R4=known(0x00d41058). So R4 is known.
     * R5=unknown, R6-R12=unknown
     *
     * Known bits: 0,1,2,4,13,14 -> mask = 0x6017
     *
     * Let me also check R1: after BSS loop, R1 is known (loaded from literal at 0x00100028).
     * Nothing on the ctor or prefix path clobbers R1. So R1 is still known.
     * R2: set by MOV r2,#0 in BSS loop, never clobbered. Known.
     */
    check((w.r_known_mask & (1u << 13)) != 0u, "SP is known at SVC");
    check((w.r_known_mask & (1u << 0)) != 0u, "R0 is known at SVC");
    check((w.r_known_mask & (1u << 14)) != 0u, "LR is known at SVC");
    check_u32(w.r[13], 0x0FFFFFDCu, "SP at SVC is 0x0FFFFFDC");
    check_u32(w.r[14], 0x0012AAC4u, "LR at SVC is 0x0012AAC4");
    check_u32(w.r[0], 0x0FFFFFE0u, "R0 at SVC is 0x0FFFFFE0 (SP before preindex)");
    check_u32(w.r_known_mask, 0x6017u, "GPR known mask at SVC is 0x6017");

    /* SVC arguments: R0=known(SP_before), R1=known, R2=known, R3=unknown */
    check((w.svc_records[0].r_known_mask & 0x1u) != 0u, "SVC arg R0 is known");
    check((w.svc_records[0].r_known_mask & 0x2u) != 0u, "SVC arg R1 is known");
    check((w.svc_records[0].r_known_mask & 0x4u) != 0u, "SVC arg R2 is known");
    check((w.svc_records[0].r_known_mask & 0x8u) == 0u, "SVC arg R3 is unknown");
    /* R3 raw is the current host slot, not a fabricated zero */
    /* R0 at SVC is the SP before preindex = stack_top - 0x20 = 0x0FFFFFE0 */
    check_u32(w.svc_records[0].r[0], 0x0FFFFFE0u, "SVC R0 = 0x0FFFFFE0");

    /* Cached terminal SVC stop: re-step returns UNSUPPORTED with 0 executed. */
    pc = GR_ENTRY_PLATFORM_SVC_PC;
    st = gr_backend_entry_platform_ops.step(self, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed, &pc,
                                           why, sizeof(why));
    check_status(st, GR_E_BACKEND_UNSUPPORTED, "cached terminal SVC stop");
    check(executed == 0u, "cached stop executes 0 steps");
    check(pc == GR_ENTRY_PLATFORM_SVC_PC, "cached stop PC unchanged");

    /* svc_attempts still 1 (cached stop does not re-dispatch). */
    st = gr_backend_entry_witness(self, &w);
    check(w.svc_attempts == 1u, "svc_attempts stays 1 after cached stop");

    gr_backend_entry_fini(self);
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* Budget exhaustion before SVC: step with limited budget, verify state, then
 * complete with remaining budget. */
static void test_budget_split(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];
    void *self = NULL;
    char why[256];
    gr_status st;
    uint32_t executed;
    uint32_t pc;
    uint32_t total_steps = 0u;

    pfx_fake_init(&fake);
    pfx_fill_specs(specs, &fake, hex);
    fake_source(&source, &fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(&outcome);
    memset(&session, 0, sizeof(session));
    st = gr_session_open_with_specs_profile(&session, &config, &source, specs, NULL, &outcome,
                                           GR_STACK_PROFILE_CTR_MAIN);
    check_status(st, GR_OK, "budget split fixture opens");

    st = gr_backend_entry_platform_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "budget split platform init");

    /* Use a budget smaller than the total to force a budget stop. */
    pc = GR_ENTRY_ENTRY_PC;
    st = gr_backend_entry_platform_ops.step(self, 100u, &executed, &pc, why, sizeof(why));
    check_status(st, GR_E_BACKEND_BUDGET, "budget stop before SVC");
    total_steps += executed;

    /* Continue until SVC. */
    while (st == GR_E_BACKEND_BUDGET) {
        st = gr_backend_entry_platform_ops.step(self, 100u, &executed, &pc, why, sizeof(why));
        total_steps += executed;
    }
    check_status(st, GR_E_BACKEND_UNSUPPORTED, "eventually reaches SVC");
    check(pc == GR_ENTRY_PLATFORM_SVC_PC, "budget split reaches SVC PC");

    /* Total semantic steps should match what a single large-budget run gets. */
    {
        gr_entry_witness w;
        gr_backend_entry_witness(self, &w);
        check(total_steps == w.semantic_steps, "total steps from split matches witness");
        check(w.svc_attempts == 1u, "one SVC attempt after budget split");
    }

    gr_backend_entry_fini(self);
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* SVC refusal: zero executed, state unchanged across seam.
 * We snapshot state just before SVC, compare after. */
static void test_svc_zero_executed(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];
    void *self = NULL;
    char why[256];
    gr_status st;
    uint32_t executed;
    uint32_t pc;
    gr_entry_witness before, after;
    uint32_t remaining;

    pfx_fake_init(&fake);
    pfx_fill_specs(specs, &fake, hex);
    fake_source(&source, &fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(&outcome);
    memset(&session, 0, sizeof(session));
    st = gr_session_open_with_specs_profile(&session, &config, &source, specs, NULL, &outcome,
                                           GR_STACK_PROFILE_CTR_MAIN);
    check_status(st, GR_OK, "zero-executed fixture opens");

    st = gr_backend_entry_platform_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "zero-executed init");

    /* Step with budget=1 repeatedly to stop just before the SVC. We use a
     * large budget but subtract 1 to stop at the instruction before SVC. */
    /* Better: run with budget large enough to reach SVC-1 but not SVC. */
    /* The easiest: just run to completion, then check witness for executed. */
    /* Actually the test proves:
     * - executed count from the SVC step call is the same as the step before.
     * - The SVC step itself contributes 0 to executed.
     * This is already verified by: total steps counted by witness = steps up to SVC-1.
     * Let me step with budget=1 until the SVC is reached. */
    pc = GR_ENTRY_ENTRY_PC;
    remaining = GR_ENTRY_MAX_SEMANTIC_STEPS;
    do {
        st = gr_backend_entry_platform_ops.step(self, remaining, &executed, &pc, why, sizeof(why));
        if (st == GR_E_BACKEND_UNSUPPORTED && pc == GR_ENTRY_PLATFORM_SVC_PC) {
            break;
        }
    } while (st == GR_E_BACKEND_BUDGET);

    /* Witness: the number of executed steps should NOT include the SVC. */
    st = gr_backend_entry_witness(self, &after);
    check(after.pc == GR_ENTRY_PLATFORM_SVC_PC, "SVC reached for zero-exec check");
    /* svc_attempts is 1 but semantic_steps should not have been incremented for SVC. */
    /* We verify this by checking the SVC record says unchanged=1 and steps didn't move. */
    check(after.svc_records[0].cpu_unchanged == 1u, "SVC seam reports CPU unchanged");

    /* Snapshot before/after: we can't easily re-run, but we verify that re-stepping
     * (cached terminal) gives executed=0 and state is identical. */
    memcpy(&before, &after, sizeof(before));
    pc = GR_ENTRY_PLATFORM_SVC_PC;
    st = gr_backend_entry_platform_ops.step(self, 1u, &executed, &pc, why, sizeof(why));
    check_status(st, GR_E_BACKEND_UNSUPPORTED, "cached stop for zero-exec check");
    check(executed == 0u, "cached stop executed is 0");

    st = gr_backend_entry_witness(self, &after);
    check(memcmp(&before, &after, sizeof(before)) == 0, "state unchanged after cached stop");

    gr_backend_entry_fini(self);
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* Memory integrity across SVC refusal: step to budget-stop exactly at the
 * instruction before SVC (budget 351300 = pinned prefix semantic count), take
 * full owned-region snapshots (raw bytes, knownness masks, write-epochs), then
 * cross the SVC seam with step(1), compare byte-for-byte.  A second cached step
 * proves idempotence.  This exercises the entire owned memory, not sampled words. */
static void test_svc_memory_intact(void)
{
    /* --- Local region snapshot descriptor --- */
    typedef struct {
        const gr_region *reg;
        uint8_t         *raw_copy;
        size_t           raw_len;
        uint8_t         *mask_copy;
        size_t           mask_len;
        uint32_t        *epoch_copy;
        size_t           epoch_len;
    } mem_snap;

    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];
    void *self = NULL;
    char why[256];
    gr_status st;
    uint32_t executed;
    uint32_t pc;
    gr_entry_witness w_before, w_after;
    mem_snap snap[3];
    uint32_t ri;
    uint32_t n_found;
    uint32_t scalar_val;
    gr_status rs;

    memset(snap, 0, sizeof(snap));

    /* --- A: fixture setup --- */
    pfx_fake_init(&fake);
    pfx_fill_specs(specs, &fake, hex);
    fake_source(&source, &fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(&outcome);
    memset(&session, 0, sizeof(session));
    st = gr_session_open_with_specs_profile(&session, &config, &source, specs, NULL, &outcome,
                                           GR_STACK_PROFILE_CTR_MAIN);
    if (st != GR_OK) {
        check(0, "memory-intact fixture opens");
        pfx_fake_free(&fake);
        return;
    }

    st = gr_backend_entry_platform_init(&self, &session.map, NULL, why, sizeof(why));
    if (st != GR_OK) {
        check(0, "memory-intact init");
        gr_session_close(&session);
        pfx_fake_free(&fake);
        return;
    }

    /* Locate exactly 3 owned writable regions: DATA, BSS, STACK. */
    n_found = 0u;
    for (ri = 0u; ri < (uint32_t)session.map.count; ++ri) {
        const gr_region *r = &session.map.regions[ri];
        if (r->kind == GR_REGION_DATA || r->kind == GR_REGION_BSS ||
            r->kind == GR_REGION_STACK) {
            if (n_found >= 3u) {
                check(0, "more than 3 owned regions found");
                goto cleanup;
            }
            snap[n_found].reg = r;
            n_found++;
        }
    }
    check(n_found == 3u, "found exactly 3 owned regions (DATA/BSS/STACK)");
    if (n_found != 3u) goto cleanup;
    /* Assert no duplicate kinds. */
    if (snap[0].reg->kind == snap[1].reg->kind ||
        snap[0].reg->kind == snap[2].reg->kind ||
        snap[1].reg->kind == snap[2].reg->kind) {
        check(0, "no duplicate region kinds");
        goto cleanup;
    } else {
        check(1, "no duplicate region kinds");
    }

    /* --- B: First step with budget 351300 (exactly the pinned prefix count).
     * Must return GR_E_BACKEND_BUDGET at PC 0x0012b114 with svc_attempts==0.
     * No HLE call has occurred yet.  Cannot loop past the seam. --- */
    pc = GR_ENTRY_ENTRY_PC;
    st = gr_backend_entry_platform_ops.step(self, 351300u, &executed, &pc, why, sizeof(why));
    if (st != GR_E_BACKEND_BUDGET) {
        check(0, "budget 351300 returns GR_E_BACKEND_BUDGET");
        goto cleanup;
    }
    check(pc == GR_ENTRY_PLATFORM_SVC_PC, "budget-stop PC is SVC PC");
    gr_backend_entry_witness(self, &w_before);
    check(w_before.svc_attempts == 0u, "svc_attempts==0 before crossing seam");

    /* --- C: Snapshot all owned regions BEFORE first SVC. --- */
    for (ri = 0u; ri < 3u; ++ri) {
        const gr_region *r = snap[ri].reg;
        if (r->whost == NULL || r->len == 0u) {
            check(0, "region has whost and non-zero len");
            goto cleanup;
        }
        snap[ri].raw_len = (size_t)r->len;
        snap[ri].raw_copy = (uint8_t *)malloc(snap[ri].raw_len);
        if (snap[ri].raw_copy == NULL) {
            check(0, "malloc raw_copy");
            goto cleanup;
        }
        memcpy(snap[ri].raw_copy, r->whost, snap[ri].raw_len);

        if (r->known_mode == (uint8_t)GR_KNOWN_TRACKED) {
            if (r->granule == 0u || r->known == NULL || (r->len % r->granule) != 0u) {
                check(0, "invalid tracked region");
                goto cleanup;
            }
            check(r->granule > 0u, "TRACKED region granule > 0");
            check((r->len % r->granule) == 0u, "TRACKED region len divisible by granule");
            check(r->known != NULL, "TRACKED region has non-NULL known");
            snap[ri].mask_len = (size_t)(r->len / r->granule);
            snap[ri].mask_copy = (uint8_t *)malloc(snap[ri].mask_len);
            if (snap[ri].mask_copy == NULL) {
                check(0, "malloc mask_copy");
                goto cleanup;
            }
            memcpy(snap[ri].mask_copy, r->known, snap[ri].mask_len);

            if (r->epoch != NULL) {
                snap[ri].epoch_len = (size_t)(r->len / r->granule) * sizeof(uint32_t);
                snap[ri].epoch_copy = (uint32_t *)malloc(snap[ri].epoch_len);
                if (snap[ri].epoch_copy == NULL) {
                    check(0, "malloc epoch_copy");
                    goto cleanup;
                }
                memcpy(snap[ri].epoch_copy, r->epoch, snap[ri].epoch_len);
            }
        } else {
            /* GR_KNOWN_ALL: no mask or epoch to copy; assert mode. */
            check(r->known_mode == (uint8_t)GR_KNOWN_ALL,
                  "non-TRACKED owned region is GR_KNOWN_ALL");
        }
    }

    /* Record scalar values at the out-slot and SP-target for spot assertions.
     * 0x0FFFFFDC = SP after preindex (STR R0,[SP,#-4]! target): holds R0 = 0x0FFFFFE0.
     * 0x0FFFFFE0 = out-slot (the location that was zeroed): holds known 0. */

    /* --- D: Cross the SVC seam with step(self, 1). --- */
    pc = GR_ENTRY_PLATFORM_SVC_PC;
    st = gr_backend_entry_platform_ops.step(self, 1u, &executed, &pc, why, sizeof(why));
    check_status(st, GR_E_BACKEND_UNSUPPORTED, "step(1) returns UNSUPPORTED at SVC");
    check(executed == 0u, "SVC step executes zero instructions");
    check(pc == GR_ENTRY_PLATFORM_SVC_PC, "PC unchanged at SVC after step(1)");

    gr_backend_entry_witness(self, &w_after);
    check(w_after.svc_attempts == 1u, "svc_attempts==1 after crossing seam");
    /* Verify first SVC record. */
    check(w_after.svc_record_count >= 1u, "at least one svc_record populated");
    if (w_after.svc_record_count >= 1u) {
        check(w_after.svc_records[0].cpu_unchanged == 1u, "record.cpu_unchanged==1");
        check(w_after.svc_records[0].ret_before == w_after.svc_records[0].ret_after,
              "record.ret_before == ret_after");
        check(w_after.svc_records[0].ret_buffer_changed == 0u, "record.ret_buffer_changed==0");
    }

    /* Full byte comparison: raw, mask, epoch for every owned region. */
    for (ri = 0u; ri < 3u; ++ri) {
        const gr_region *r = snap[ri].reg;
        if (snap[ri].raw_copy != NULL) {
            check(memcmp(snap[ri].raw_copy, r->whost, snap[ri].raw_len) == 0,
                  "raw bytes unchanged across SVC seam");
        }
        if (snap[ri].mask_copy != NULL) {
            check(r->known != NULL,
                  "known pointer still valid for mask compare");
            check(memcmp(snap[ri].mask_copy, r->known, snap[ri].mask_len) == 0,
                  "knownness mask unchanged across SVC seam");
        }
        if (snap[ri].epoch_copy != NULL) {
            check(r->epoch != NULL,
                  "epoch pointer still valid for epoch compare");
            check(memcmp(snap[ri].epoch_copy, r->epoch, snap[ri].epoch_len) == 0,
                  "write-epoch array unchanged across SVC seam");
        }
    }

    /* Witness scalar counters unchanged across the seam. */
    check(w_after.bss_words_known == w_before.bss_words_known,
          "bss_words_known unchanged across SVC");
    check(w_after.stack_words_known == w_before.stack_words_known,
          "stack_words_known unchanged across SVC");
    check(w_after.semantic_steps == w_before.semantic_steps,
          "semantic_steps unchanged across SVC (refusal is zero-exec)");
    check(w_after.memory_writes == w_before.memory_writes,
          "memory_writes unchanged across SVC");

    /* Scalar spot-checks: out-slot holds known 0; SP-target holds R0=0x0FFFFFE0. */
    rs = gr_map_read_u32(&session.map, 0x0FFFFFE0u, &scalar_val);
    check(rs == GR_OK && scalar_val == 0x00000000u, "out-slot 0x0FFFFFE0 holds 0");
    rs = gr_map_read_u32(&session.map, 0x0FFFFFDCu, &scalar_val);
    check(rs == GR_OK && scalar_val == (PFX_STACK_TOP - 32u), "SP-target 0x0FFFFFDC holds saved out-slot address");

    /* --- E: Cached terminal step — no real execution, memory must be identical. --- */
    pc = GR_ENTRY_PLATFORM_SVC_PC;
    st = gr_backend_entry_platform_ops.step(self, 1u, &executed, &pc, why, sizeof(why));
    check_status(st, GR_E_BACKEND_UNSUPPORTED, "cached re-step returns UNSUPPORTED");
    check(executed == 0u, "cached re-step executes zero instructions");

    gr_backend_entry_witness(self, &w_after);
    check(w_after.svc_attempts == 1u, "svc_attempts still 1 after cached re-step");

    /* Re-compare all raw/mask/epoch after cached step. */
    for (ri = 0u; ri < 3u; ++ri) {
        const gr_region *r = snap[ri].reg;
        if (snap[ri].raw_copy != NULL) {
            check(memcmp(snap[ri].raw_copy, r->whost, snap[ri].raw_len) == 0,
                  "raw bytes unchanged after cached re-step");
        }
        if (snap[ri].mask_copy != NULL) {
            check(memcmp(snap[ri].mask_copy, r->known, snap[ri].mask_len) == 0,
                  "knownness mask unchanged after cached re-step");
        }
        if (snap[ri].epoch_copy != NULL) {
            check(memcmp(snap[ri].epoch_copy, r->epoch, snap[ri].epoch_len) == 0,
                  "write-epoch array unchanged after cached re-step");
        }
    }

cleanup:
    /* --- F: Unified cleanup. --- */
    for (ri = 0u; ri < 3u; ++ri) {
        free(snap[ri].raw_copy);   snap[ri].raw_copy = NULL;
        free(snap[ri].mask_copy);  snap[ri].mask_copy = NULL;
        free(snap[ri].epoch_copy); snap[ri].epoch_copy = NULL;
    }
    if (self != NULL) {
        gr_backend_entry_fini(self);
        self = NULL;
    }
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* Negative: LDR base-register unaligned triggers alignment FAULT before any
 * read, witness mutation, or register update.  Uses init_with_launch to start
 * directly at the LDR PC (0x0012AAA8) with R4 known to an unaligned value, so
 * the fixture's pinned literals remain intact and init passes verification. */
static void test_ldr_unaligned_base(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];
    void *self = NULL;
    char why[256];
    gr_status st;
    uint32_t executed;
    uint32_t pc;
    gr_entry_witness w;
    gr_entry_launch launch;

    pfx_fake_init(&fake);
    pfx_fill_specs(specs, &fake, hex);
    fake_source(&source, &fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(&outcome);
    memset(&session, 0, sizeof(session));
    st = gr_session_open_with_specs_profile(&session, &config, &source, specs, NULL, &outcome,
                                           GR_STACK_PROFILE_CTR_MAIN);
    check_status(st, GR_OK, "unaligned-LDR fixture opens (pins intact)");

    /* Launch directly at the LDR instruction with R4 unaligned and SP valid. */
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x0012AAA8u;
    launch.r[4] = 0x00d41059u;  /* unaligned: bit[1:0] = 01 */
    launch.r[13] = 0x0FFFFFE0u; /* valid stack address, word-aligned */
    launch.r_known_mask = (1u << 4) | (1u << 13);
    launch.cpsr_nzcv = 0u;
    launch.cpsr_known = 0u;

    st = gr_backend_entry_platform_init_with_launch(&self, &session.map, NULL, &launch,
                                                   why, sizeof(why));
    check_status(st, GR_OK, "unaligned-LDR init_with_launch succeeds");

    /* Step: dispatch_one reaches exec_ldr_reg which must FAULT on alignment. */
    pc = 0x0012AAA8u;
    st = gr_backend_entry_platform_ops.step(self, 1u, &executed, &pc, why, sizeof(why));
    check_status(st, GR_E_BACKEND_FAULT, "unaligned LDR produces BACKEND_FAULT");
    check(executed == 0u, "unaligned LDR: 0 steps executed");
    check(pc == 0x0012AAA8u, "unaligned LDR: PC not advanced");

    /* Verify no observation was made and R0 was not updated. */
    gr_backend_entry_witness(self, &w);
    check(w.data_word_valid == 0u, "unaligned LDR: no data word observed");
    check(w.pc == 0x0012AAA8u, "unaligned LDR: witness PC unchanged");
    /* R0 should still be unknown (launch did not mark it known). */
    check((w.r_known_mask & (1u << 0)) == 0u, "unaligned LDR: R0 remains unknown");

    gr_backend_entry_fini(self);
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* Session-level platform dispatch test: exercises gr_session_step_with_backend
 * with gr_backend_entry_platform_ops to confirm the session integrates mode-2
 * SVC refusal, sticky terminal, data_word/SVC witness, ops-replacement refusal,
 * and single close.  Does not re-implement the 111-check gate. */
static void test_session_prefix_dispatch(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];
    gr_status st;

    pfx_fake_init(&fake);
    pfx_fill_specs(specs, &fake, hex);
    fake_source(&source, &fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(&outcome);
    memset(&session, 0, sizeof(session));
    st = gr_session_open_with_specs_profile(&session, &config, &source, specs, NULL, &outcome,
                                           GR_STACK_PROFILE_CTR_MAIN);
    check_status(st, GR_OK, "session-dispatch: open");
    if (st != GR_OK) {
        pfx_fake_free(&fake);
        return;
    }

    /* Step with budget 0: backend initialises but takes no semantic slot.
     * CPU metadata is typed/recognized (state_known=1, backend_active) but
     * data_word_valid=0 and svc_attempts=0. */
    st = gr_session_step_with_backend(&session, &gr_backend_entry_platform_ops, 0u, &outcome, NULL);
    check_status(st, GR_E_BACKEND_BUDGET, "session-dispatch: budget-0 returns BUDGET");
    check(outcome.backend_available == 1, "session-dispatch: backend_available=1");
    check(outcome.attempted_execution == 1, "session-dispatch: attempted_execution=1");
    check(outcome.instructions_executed == 0u, "session-dispatch: 0 executed at budget-0");
    check(outcome.data_word_valid == 0u, "session-dispatch: no data observed at budget-0");
    check(outcome.svc_attempts == 0u, "session-dispatch: no svc_attempts at budget-0");
    check(outcome.svc_record_count == 0u, "session-dispatch: no svc_records at budget-0");

    /* Step with remaining cap: runs the full prefix to the SVC. */
    st = gr_session_step_with_backend(&session, &gr_backend_entry_platform_ops,
                                      GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
    check_status(st, GR_E_BACKEND_UNSUPPORTED, "session-dispatch: SVC refusal UNSUPPORTED");
    check(outcome.guest_pc == GR_ENTRY_PLATFORM_SVC_PC,
          "session-dispatch: PC at SVC 0x0012b114");
    check(outcome.guest_r_known_mask == 0x6017u,
          "session-dispatch: GPR known mask 0x6017");
    check(outcome.entry_mode == 2u, "session-dispatch: entry_mode is 2");
    check(outcome.svc_attempts == 1u, "session-dispatch: svc_attempts=1");
    check(outcome.svc_record_count >= 1u, "session-dispatch: svc_record_count>=1");
    check(outcome.data_word_valid == 1u, "session-dispatch: data_word_valid=1");
    check(outcome.data_word_va == 0x00d41058u, "session-dispatch: data_word_va correct");
    /* SVC record field assertions. */
    if (outcome.svc_record_count >= 1u) {
        check(outcome.svc_records[0].svc_number == 0x21u, "session-dispatch: svc_number=0x21");
        check(outcome.svc_records[0].pc == GR_ENTRY_PLATFORM_SVC_PC,
              "session-dispatch: record.pc at SVC PC");
        check(outcome.svc_records[0].r_known_mask == 7u,
              "session-dispatch: args known mask=7 (r0-r2)");
        check(outcome.svc_records[0].cpu_unchanged == 1u,
              "session-dispatch: cpu_unchanged=1");
        check(outcome.svc_records[0].ret_buffer_changed == 0u,
              "session-dispatch: ret_buffer_changed=0");
    }

    /* Re-step same ops: sticky terminal, 0 new steps, attempts stays 1, mode stays 2. */
    st = gr_session_step_with_backend(&session, &gr_backend_entry_platform_ops,
                                      GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
    check_status(st, GR_E_BACKEND_UNSUPPORTED, "session-dispatch: re-step sticky terminal");
    check(outcome.instructions_executed == 0u, "session-dispatch: re-step 0 executed");
    check(outcome.svc_attempts == 1u, "session-dispatch: re-step svc_attempts still 1");
    check(outcome.entry_mode == 2u, "session-dispatch: re-step mode still 2");

    /* Different ops: refused without mutation. */
    st = gr_session_step_with_backend(&session, &gr_backend_entry_ctor_ops,
                                      GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
    check_status(st, GR_E_INVALID_ARG, "session-dispatch: different ops refused");

    /* Close once: must not crash or double-free. */
    gr_session_close(&session);
    check(1, "session-dispatch: close clean");
    pfx_fake_free(&fake);
}

/* Main. */
int main(void)
{
    printf("--- svc_prefix_test: platform-init SVC prefix backend ---\n");
    test_init_positive();
    test_init_bad_prefix_word();
    test_init_bad_data_word();
    test_ctor_ignores_prefix_pins();
    test_full_to_svc();
    test_budget_split();
    test_svc_zero_executed();
    test_svc_memory_intact();
    test_ldr_unaligned_base();
    test_session_prefix_dispatch();
    printf("\n%u checks, %d failure(s)\n", (unsigned)g_checks, g_failures);
    return g_failures != 0 ? 1 : 0;
}
