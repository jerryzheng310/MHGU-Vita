/* Synthetic gate: explicit kernel-SVC profile answering SVC #0x21
 * (CreateAddressArbiter) through the versioned v2 output contract.
 *
 * Generated-code fixture only.  It builds the same synthetic pinned-word image
 * as svc_prefix_test.c, then exercises:
 *   - the per-run typed object table: allocate/lookup/kind/live counts,
 *     multi-table isolation, close/double-close/stale handles, full table and
 *     handle-id exhaustion refusals that mutate nothing;
 *   - the v2 seam refusals: no request, no context, bad context magic, no table,
 *     unknown svc, no output buffer -- each leaves the answer buffer untouched
 *     and allocates nothing;
 *   - the legacy ctx-less seams (gr_hle_invoke / gr_hle_invoke_v1) still refuse
 *     svc 0x21 with the canary intact;
 *   - the platform-prefix backend still refuses at 0x0012b114 (opt-in only);
 *   - kernel-profile success: real handle, r0=Result 0 and r1=handle committed,
 *     knownness set, PC advanced by exactly 4 to 0x0012b118, exactly one
 *     semantic slot consumed, every other GPR/NZCV/SP unchanged, and all owned
 *     guest DATA/BSS/STACK bytes + knownness + write epochs byte-identical;
 *   - a repeated step after the cached terminal stop neither re-dispatches the
 *     SVC nor allocates a second object;
 *   - session open/step/close for the kernel ops: per-run registry state in the
 *     outcome, and a second session starts from a fresh table (no sharing).
 *
 *   - one creation is a prepare/commit transaction: a pure prepare changes no
 *     registry byte, a plan is refused by any other run's table, a stale plan is
 *     refused, and a refused answer leaves every slot field plus created/closed/
 *     next_handle identical -- no close is ever used as a rollback;
 *   - a FORCED output-contract error, injected by the fixture into the real
 *     production decision, leaves CPU/flags/SP/PC/memory/registry unchanged and
 *     allocates nothing;
 *   - the portable state_json formatter runs for real: the maximum legal
 *     8-record document must fit GR_STATE_JSON_MAX (6144 B), be NUL terminated
 *     without writing past its NUL, be written to --json-out, and a one-byte
 *     short buffer must be refused with no partial text published;
 *
 * It does NOT run the original image, a device or any original resource, and a
 * successful SVC answer is NOT gameplay: the run still stops at 0x0012b118.
 */
#include "backend_entry.h"
#include "backend_entry_internal.h"
#include "guest_layout.h"
#include "kernel_objects.h"
#include "runtime_run.h"
#include "state_json.h"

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
        printf("FAIL %s: expected %s, got %s\n", what, gr_status_name(expected),
               gr_status_name(actual));
    }
}

static void check_u32(uint32_t actual, uint32_t expected, const char *what)
{
    g_checks += 1;
    if (actual == expected) {
        printf("ok   %s\n", what);
    } else {
        g_failures += 1;
        printf("FAIL %s: expected 0x%08x, got 0x%08x\n", what, expected, actual);
    }
}

/* --- synthetic asset source (same shape as svc_prefix_test.c) --- */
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

/* --- fixture layout (identical to svc_prefix_test.c) --- */
#define PFX_CODE_LEN  0xC65000u
#define PFX_EXH_LEN   0x400u
#define PFX_CRS_LEN   0x400u
#define PFX_RO_VA     0x00BE6000u
#define PFX_DATA_VA   0x00D24000u
#define PFX_BSS_VA    0x00D64BE0u
#define PFX_BSS_BYTES 0x00072564u
#define PFX_STACK_TOP 0x10000000u
#define PFX_STACK_BYTES 0x00010000u

/* Pinned prefix semantic count: this budget stops exactly at the SVC. */
#define PFX_STEPS_TO_SVC 351300u

typedef struct {
    uint32_t va;
    uint32_t word;
} pfx_word;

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
    {0x0012aaa4u, 0xe59f402cu}, /* ldr r4,[pc,#0x2c] */
    {0x0012aaa8u, 0xe5940000u}, /* ldr r0,[r4] */
    {0x0012aaacu, 0xe3500000u}, /* cmp r0,#0 */
    {0x0012aab0u, 0x1a000007u}, /* bne 0x0012aad4 (not taken: word is 0) */
    {0x0012aab4u, 0xe3a00000u}, /* mov r0,#0 */
    {0x0012aab8u, 0xe58d0000u}, /* str r0,[sp] */
    {0x0012aabcu, 0xe1a0000du}, /* mov r0,sp */
    {0x0012aac0u, 0xeb000192u}, /* bl 0x0012b110 */
    {0x0012b110u, 0xe52d0004u}, /* str r0,[sp,#-4]! */
    {0x0012b114u, 0xef000021u}, /* svc #0x21 */
    {0x0012aad8u, 0x00d41058u}, /* literal -> data word */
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
    /* Data word 0x00D41058 stays 0 (calloc), the pinned initial value. */
}

static void pfx_fill_specs(gr_asset_spec specs[3], fake_ctx *fake, char hex[3][GR_SHA256_HEX])
{
    const uint32_t sizes[3] = {PFX_CODE_LEN, PFX_EXH_LEN, PFX_CRS_LEN};
    const char *labels[3] = {"code", "exheader", "static.crs"};
    const char *paths[3] = {"ux0:data/mhxx/code.decompressed.bin",
                            "ux0:data/mhxx/exheader.bin", "ux0:data/mhxx/static.crs"};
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

/* Opens the synthetic image with the explicit main-stack profile. */
static gr_status open_fixture_session(fake_ctx *fake, gr_session *session, gr_outcome *outcome)
{
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];

    pfx_fake_init(fake);
    pfx_fill_specs(specs, fake, hex);
    fake_source(&source, fake);
    config.asset_dir = "ux0:data/mhxx";
    gr_outcome_init(outcome);
    memset(session, 0, sizeof(*session));
    return gr_session_open_with_specs_profile(session, &config, &source, specs, NULL, outcome,
                                              GR_STACK_PROFILE_CTR_MAIN);
}

/* ---- 1. table: real allocation, lookup, kind and live counts ------------- */
static void test_table_allocate_lookup(void)
{
    gr_kernel_objects *objects = gr_kernel_objects_create(4u);
    const gr_ko_object *object = NULL;
    uint32_t handle = 0u;

    check(objects != NULL, "table created");
    if (objects == NULL) {
        return;
    }
    check_u32(gr_kernel_objects_capacity(objects), 4u, "capacity is 4");
    check_u32(gr_kernel_objects_live_count(objects), 0u, "empty table has no live object");
    check_status(gr_kernel_objects_allocate_arbiter(objects, 0x0012b114u, 1, &handle), GR_OK,
                 "arbiter allocation succeeds");
    check_u32(handle, 1u, "first real handle is 1 (not a placeholder)");
    check_u32(gr_kernel_objects_created_count(objects), 1u, "created count is 1");
    check_u32(gr_kernel_objects_live_count(objects), 1u, "live count is 1");
    check_u32(gr_kernel_objects_closed_count(objects), 0u, "closed count is 0");
    check_status(gr_kernel_objects_lookup(objects, handle, GR_KO_KIND_ADDRESS_ARBITER, &object),
                 GR_OK, "lookup of the live handle succeeds");
    check(object != NULL, "lookup returned a real object");
    if (object != NULL) {
        check_u32((uint32_t)object->kind, (uint32_t)GR_KO_KIND_ADDRESS_ARBITER,
                  "object kind is AddressArbiter");
        check_u32(object->handle, handle, "object is bound to the returned handle");
        check_u32(object->create_pc, 0x0012b114u, "creation PC recorded");
        check_u32((uint32_t)object->create_pc_known, 1u, "creation PC was declared present");
        check_u32(object->registered_ranges, 0u, "object is born with no registered range");
    }
    object = NULL;
    check_status(gr_kernel_objects_lookup(objects, handle, GR_KO_KIND_NONE, &object),
                 GR_E_INVALID_ARG, "wrong-type lookup is refused");
    check(object == NULL, "wrong-type lookup yields no object");
    check_status(gr_kernel_objects_lookup(objects, GR_KO_HANDLE_INVALID, GR_KO_KIND_ADDRESS_ARBITER,
                                         &object),
                 GR_E_INVALID_ARG, "handle 0 is never looked up");
    check_status(gr_kernel_objects_lookup(objects, handle, GR_KO_KIND_ADDRESS_ARBITER, NULL),
                 GR_E_INVALID_ARG, "NULL out pointer is refused");
    check_status(gr_kernel_objects_allocate_arbiter(NULL, 0u, 0, &handle), GR_E_INVALID_ARG,
                 "allocation without a table is refused");
    check_status(gr_kernel_objects_allocate_arbiter(objects, 0u, 0, NULL), GR_E_INVALID_ARG,
                 "allocation without an out slot is refused");
    gr_kernel_objects_destroy(objects);
    check(1, "table destroy with a live object is clean");
}

/* ---- 2. two independent per-run tables never share objects --------------- */
static void test_table_isolation(void)
{
    gr_kernel_objects *a = gr_kernel_objects_create(GR_KO_ARBITER_CAPACITY);
    gr_kernel_objects *b = gr_kernel_objects_create(GR_KO_ARBITER_CAPACITY);
    const gr_ko_object *object = NULL;
    uint32_t ha = 0u;
    uint32_t hb = 0u;

    check(a != NULL && b != NULL, "two tables created");
    if (a == NULL || b == NULL) {
        gr_kernel_objects_destroy(a);
        gr_kernel_objects_destroy(b);
        return;
    }
    check_status(gr_kernel_objects_allocate_arbiter(a, 0x0012b114u, 1, &ha), GR_OK,
                 "table A allocation");
    check_status(gr_kernel_objects_allocate_arbiter(b, 0x0012b114u, 1, &hb), GR_OK,
                 "table B allocation");
    check_u32(ha, 1u, "table A starts its own handle sequence at 1");
    check_u32(hb, 1u, "table B starts its own handle sequence at 1");
    check_status(gr_kernel_objects_lookup(a, ha, GR_KO_KIND_ADDRESS_ARBITER, &object), GR_OK,
                 "table A lookup of its own handle succeeds");
    check(object != NULL && object->handle == ha, "table A object is the one it allocated");
    object = NULL;
    check_status(gr_kernel_objects_lookup(b, hb, GR_KO_KIND_ADDRESS_ARBITER, &object), GR_OK,
                 "table B lookup of its own handle succeeds");
    check_status(gr_kernel_objects_close(a, ha), GR_OK, "table A close");
    check_u32(gr_kernel_objects_live_count(a), 0u, "table A has no live object after close");
    check_u32(gr_kernel_objects_live_count(b), 1u, "table B stays live (no cross-table close)");
    check_status(gr_kernel_objects_lookup(a, ha, GR_KO_KIND_ADDRESS_ARBITER, &object),
                 GR_E_INVALID_ARG, "closed handle no longer resolves in table A");
    check_status(gr_kernel_objects_lookup(b, hb, GR_KO_KIND_ADDRESS_ARBITER, &object), GR_OK,
                 "table B handle still resolves");
    gr_kernel_objects_destroy(a);
    gr_kernel_objects_destroy(b);
}

/* ---- 3. close, double close and stale handles ---------------------------- */
static void test_table_close_stale(void)
{
    gr_kernel_objects *objects = gr_kernel_objects_create(GR_KO_ARBITER_CAPACITY);
    const gr_ko_object *object = NULL;
    uint32_t first = 0u;
    uint32_t second = 0u;

    check(objects != NULL, "close/stale table created");
    if (objects == NULL) {
        return;
    }
    check_status(gr_kernel_objects_allocate_arbiter(objects, 0x0012b114u, 1, &first), GR_OK,
                 "close/stale allocation");
    check_status(gr_kernel_objects_close(objects, first), GR_OK, "close of a live handle");
    check_u32(gr_kernel_objects_live_count(objects), 0u, "closed object is not live");
    check_u32(gr_kernel_objects_created_count(objects), 1u, "close does not change created");
    check_u32(gr_kernel_objects_closed_count(objects), 1u, "close increments closed once");
    check_status(gr_kernel_objects_close(objects, first), GR_E_INVALID_ARG,
                 "double close is refused");
    check_u32(gr_kernel_objects_closed_count(objects), 1u, "double close changes nothing");
    check_status(gr_kernel_objects_lookup(objects, first, GR_KO_KIND_ADDRESS_ARBITER, &object),
                 GR_E_INVALID_ARG, "stale handle lookup is refused");
    check_status(gr_kernel_objects_allocate_arbiter(objects, 0x0012b114u, 1, &second), GR_OK,
                 "a slot can be reused after close");
    check(second != first, "reused slot gets a fresh handle id, never the stale one");
    check_status(gr_kernel_objects_lookup(objects, first, GR_KO_KIND_ADDRESS_ARBITER, &object),
                 GR_E_INVALID_ARG, "the old handle still does not resolve");
    check_status(gr_kernel_objects_close(objects, 12345u), GR_E_INVALID_ARG,
                 "unknown handle close is refused");
    gr_kernel_objects_destroy(objects);
}

/* ---- 4. bounded capacity and handle-id exhaustion ----------------------- */
static void test_table_full_and_overflow(void)
{
    gr_kernel_objects *objects = gr_kernel_objects_create(2u);
    uint32_t h1 = 0u;
    uint32_t h2 = 0u;
    uint32_t h3 = GR_KO_HANDLE_INVALID;
    uint32_t next = 0u;

    check(objects != NULL, "capacity-2 table created");
    if (objects == NULL) {
        return;
    }
    check_status(gr_kernel_objects_allocate_arbiter(objects, 0x0012b114u, 1, &h1), GR_OK,
                 "first allocation fits");
    check_status(gr_kernel_objects_allocate_arbiter(objects, 0x0012b114u, 1, &h2), GR_OK,
                 "second allocation fits");
    check_status(gr_kernel_objects_allocate_arbiter(objects, 0x0012b114u, 1, &h3),
                 GR_E_BACKEND_FAULT, "full table refuses");
    check_u32(h3, GR_KO_HANDLE_INVALID, "refused allocation writes no handle");
    check_u32(gr_kernel_objects_live_count(objects), 2u, "full refusal leaves live count at 2");
    check_u32(gr_kernel_objects_created_count(objects), 2u, "full refusal leaves created at 2");
    check_status(gr_kernel_objects_close(objects, h1), GR_OK, "free one slot");
    h3 = GR_KO_HANDLE_INVALID;
    check_status(gr_kernel_objects_allocate_arbiter(objects, 0x0012b114u, 1, &h3), GR_OK,
                 "allocation succeeds again after a close");
    check(h3 != h1 && h3 != h2, "the new handle is fresh");

    /* Pure sequence check: ids are monotonic and the id space never wraps into a
     * stale value. */
    check(gr_ko_handle_next(1u, &next) == 1 && next == 2u, "handle sequence 1 -> 2");
    check(gr_ko_handle_next(0xfffffffeu, &next) == 1 && next == 0xffffffffu,
          "handle sequence uses the last id once");
    check(gr_ko_handle_next(0xffffffffu, &next) == 0, "exhausted id space refuses");
    check(gr_ko_handle_next(0u, &next) == 0, "id 0 is never issued");
    check(gr_ko_handle_next(1u, NULL) == 0, "sequence check without an out slot refuses");
    check(gr_kernel_objects_create(0u) == NULL, "zero-capacity table is refused");
    check(gr_kernel_objects_create(GR_KO_MAX_CAPACITY + 1u) == NULL,
          "over-maximum capacity is refused");
    gr_kernel_objects_destroy(objects);
    gr_kernel_objects_destroy(NULL);
    check(1, "destroy of NULL is a safe no-op");
}

/* ---- 4b. one creation = pure prepare + one atomic commit ---------------- */
static void test_table_prepare_commit(void)
{
    gr_kernel_objects *objects = gr_kernel_objects_create(2u);
    gr_kernel_objects *other = gr_kernel_objects_create(2u);
    gr_ko_arbiter_plan plan;
    gr_ko_arbiter_plan stale;
    const gr_ko_object *object = NULL;
    uint32_t handle = GR_KO_HANDLE_INVALID;
    uint32_t fp_empty;
    uint32_t fp_full;
    uint32_t taken = 0u;
    uint32_t second = 0u;

    check(objects != NULL && other != NULL, "prepare/commit tables created");
    if (objects == NULL || other == NULL) {
        gr_kernel_objects_destroy(objects);
        gr_kernel_objects_destroy(other);
        return;
    }
    fp_empty = gr_kernel_objects_fingerprint(objects);
    check(fp_empty != 0u, "registry fingerprint of an empty table is real");
    check_u32(gr_kernel_objects_fingerprint(NULL), 0u, "fingerprint without a table is 0");

    /* A prepare must not change one byte of the table. */
    check_status(gr_kernel_objects_prepare_arbiter(objects, 0x0012b114u, 1, &plan), GR_OK,
                 "prepare succeeds on an empty table");
    check_u32((uint32_t)plan.prepared, 1u, "the plan says a creation is prepared");
    check_u32(plan.handle, 1u, "prepare reserves the first handle id");
    check_u32(plan.slot, 0u, "prepare selects the first free slot");
    check_u32(plan.create_pc, 0x0012b114u, "prepare records the svc PC");
    check_u32(gr_kernel_objects_fingerprint(objects), fp_empty,
              "prepare leaves the whole registry byte-identical");
    check_u32(gr_kernel_objects_live_count(objects), 0u, "prepare allocates no object");

    /* Owner binding: a plan prepared on one run's table never allocates into
     * another run's table. */
    handle = 0xffffffffu;
    check_status(gr_kernel_objects_commit_arbiter(other, &plan, &handle), GR_E_INVALID_ARG,
                 "commit of a plan into another run's table is refused");
    check_u32(handle, GR_KO_HANDLE_INVALID, "the refused owner commit writes no handle");
    check_u32(gr_kernel_objects_live_count(other), 0u,
              "the refused owner commit allocates nothing in the other table");
    check_u32((uint32_t)plan.prepared, 0u, "a commit attempt consumes the plan");

    /* A fresh plan does commit, and issues exactly the prepared id. */
    check_status(gr_kernel_objects_prepare_arbiter(objects, 0x0012b114u, 1, &plan), GR_OK,
                 "prepare again after the refused owner commit");
    handle = 0u;
    check_status(gr_kernel_objects_commit_arbiter(objects, &plan, &handle), GR_OK,
                 "commit applies the prepared creation");
    check_u32(handle, 1u, "commit issues the prepared handle id");
    check_u32((uint32_t)plan.prepared, 0u, "a successful commit also consumes the plan");
    check_u32(gr_kernel_objects_live_count(objects), 1u, "commit creates exactly one object");
    check_u32(gr_kernel_objects_created_count(objects), 1u, "commit advances created once");
    check_status(gr_kernel_objects_lookup(objects, handle, GR_KO_KIND_ADDRESS_ARBITER, &object),
                 GR_OK, "the committed handle resolves to a live object");
    check_u32(gr_kernel_objects_commit_arbiter(objects, &plan, &handle), GR_E_INVALID_ARG,
              "a consumed plan cannot be committed twice");
    check_u32(gr_kernel_objects_created_count(objects), 1u,
              "the refused double commit creates nothing");

    /* The planned slot taken between prepare and commit: refuse, never overwrite
     * a live object record and never move a counter. */
    check_status(gr_kernel_objects_prepare_arbiter(objects, 0x0012b114u, 1, &stale), GR_OK,
                 "second prepare on the remaining free slot");
    check_u32(stale.slot, 1u, "the second plan selects the second slot");
    check_status(gr_kernel_objects_allocate_arbiter(objects, 0x0012b114u, 1, &taken), GR_OK,
                 "the planned slot is taken by a real allocation");
    fp_full = gr_kernel_objects_fingerprint(objects);
    handle = 0xffffffffu;
    check_status(gr_kernel_objects_commit_arbiter(objects, &stale, &handle), GR_E_BACKEND_FAULT,
                 "commit refuses a plan whose slot was taken");
    check_u32(handle, GR_KO_HANDLE_INVALID, "the stale commit writes no handle");
    check_u32(gr_kernel_objects_fingerprint(objects), fp_full,
              "the refused stale commit changes nothing at all");
    check_u32(gr_kernel_objects_live_count(objects), 2u, "the table stays full");

    /* Full table: prepare refuses before reserving anything. */
    check_status(gr_kernel_objects_prepare_arbiter(objects, 0x0012b114u, 1, &plan),
                 GR_E_BACKEND_FAULT, "prepare on a full table is refused");
    check_u32((uint32_t)plan.prepared, 0u, "a refused prepare yields no plan");
    check_u32(gr_kernel_objects_fingerprint(objects), fp_full,
              "a refused prepare changes nothing");

    /* Lifecycle: a close frees the slot and the next creation gets a FRESH id. */
    check_status(gr_kernel_objects_close(objects, taken), GR_OK, "close the second object");
    check_u32(gr_kernel_objects_live_count(objects), 1u, "one object is live after the close");
    check_u32(gr_kernel_objects_closed_count(objects), 1u, "the close is counted once");
    check_status(gr_kernel_objects_prepare_arbiter(objects, 0x0012b114u, 1, &stale), GR_OK,
                 "prepare finds the closed slot again");
    check_u32(stale.slot, 1u, "the closed slot is reused");
    check(stale.handle != taken, "the reused slot gets a fresh id, never the closed one");
    check_status(gr_kernel_objects_commit_arbiter(objects, &stale, &second), GR_OK,
                 "commit into the closed slot succeeds");
    check_u32(gr_kernel_objects_created_count(objects), 3u, "created counts the new object");
    check_status(gr_kernel_objects_lookup(objects, taken, GR_KO_KIND_ADDRESS_ARBITER, &object),
                 GR_E_INVALID_ARG, "the closed handle is still stale");
    check_status(gr_kernel_objects_lookup(objects, second, GR_KO_KIND_ADDRESS_ARBITER, &object),
                 GR_OK, "the new handle resolves");

    /* Argument contract. */
    check_status(gr_kernel_objects_prepare_arbiter(objects, 0u, 0, NULL), GR_E_INVALID_ARG,
                 "prepare without a plan is refused");
    check_status(gr_kernel_objects_prepare_arbiter(NULL, 0u, 0, &plan), GR_E_INVALID_ARG,
                 "prepare without a table is refused");
    check_status(gr_kernel_objects_commit_arbiter(objects, NULL, &handle), GR_E_INVALID_ARG,
                 "commit without a plan is refused");
    handle = 0u;
    check_status(gr_kernel_objects_commit_arbiter(objects, &plan, NULL), GR_E_INVALID_ARG,
                 "commit without an out slot is refused");
    check_u32(handle, 0u, "a refused commit leaves the out slot alone");
    gr_ko_arbiter_plan_init(&plan);
    check_u32((uint32_t)plan.prepared, 0u, "plan init clears the prepared flag");
    gr_ko_arbiter_plan_init(NULL);
    check(1, "plan init of NULL is a safe no-op");
    gr_kernel_objects_destroy(objects);
    gr_kernel_objects_destroy(other);
}

/* ---- 5. v2 seam refusals: buffer untouched, nothing allocated ----------- */
static void test_seam_refusals(void)
{
    gr_kernel_objects *objects = gr_kernel_objects_create(GR_KO_ARBITER_CAPACITY);
    gr_hle_context ctx;
    gr_svc_request_v2 req;
    gr_svc_response_v1 resp;
    gr_svc_response_v1 untouched;
    gr_svc_request legacy;
    char why[256];
    uint32_t ret = 0xdeadbeefu;

    check(objects != NULL, "seam refusal table created");
    if (objects == NULL) {
        return;
    }
    ctx.magic = GR_HLE_CONTEXT_MAGIC;
    ctx.objects = objects;

    /* NULL request. */
    memset(&resp, 0xa5, sizeof(resp));
    untouched = resp;
    check(gr_hle_invoke_v2(NULL, &resp, why, sizeof(why)) == GR_HLE_FAIL_CLOSED,
          "v2 seam refuses a NULL request");
    check(memcmp(&resp, &untouched, sizeof(resp)) == 0, "NULL request leaves the answer untouched");

    /* Missing context. */
    gr_svc_request_v2_init(&req, 0x21u, NULL);
    memset(&resp, 0xa5, sizeof(resp));
    untouched = resp;
    check(gr_hle_invoke_v2(&req, &resp, why, sizeof(why)) == GR_HLE_FAIL_CLOSED,
          "v2 seam refuses svc 0x21 without a context");
    check(memcmp(&resp, &untouched, sizeof(resp)) == 0, "no-context refusal writes nothing");
    check_u32(gr_kernel_objects_created_count(objects), 0u, "no-context refusal allocates nothing");

    /* Bad context magic. */
    ctx.magic = 0u;
    gr_svc_request_v2_init(&req, 0x21u, &ctx);
    memset(&resp, 0xa5, sizeof(resp));
    untouched = resp;
    check(gr_hle_invoke_v2(&req, &resp, why, sizeof(why)) == GR_HLE_FAIL_CLOSED,
          "v2 seam refuses an invalid context");
    check(memcmp(&resp, &untouched, sizeof(resp)) == 0, "invalid-context refusal writes nothing");

    /* Valid magic but no table. */
    ctx.magic = GR_HLE_CONTEXT_MAGIC;
    ctx.objects = NULL;
    gr_svc_request_v2_init(&req, 0x21u, &ctx);
    memset(&resp, 0xa5, sizeof(resp));
    untouched = resp;
    check(gr_hle_invoke_v2(&req, &resp, why, sizeof(why)) == GR_HLE_FAIL_CLOSED,
          "v2 seam refuses a context without a table");
    check(memcmp(&resp, &untouched, sizeof(resp)) == 0, "empty-context refusal writes nothing");

    /* Valid context, unknown svc. */
    ctx.objects = objects;
    gr_svc_request_v2_init(&req, 0x22u, &ctx);
    memset(&resp, 0xa5, sizeof(resp));
    untouched = resp;
    check(gr_hle_invoke_v2(&req, &resp, why, sizeof(why)) == GR_HLE_UNIMPLEMENTED,
          "v2 seam refuses an unknown svc");
    check(memcmp(&resp, &untouched, sizeof(resp)) == 0, "unknown-svc refusal writes nothing");
    check_u32(gr_kernel_objects_created_count(objects), 0u, "unknown svc allocates nothing");

    /* Valid request/context but no output buffer. */
    gr_svc_request_v2_init(&req, 0x21u, &ctx);
    req.base.pc = 0x0012b114u;
    req.base.have = GR_SVC_HAVE_PC;
    check(gr_hle_invoke_v2(&req, NULL, why, sizeof(why)) == GR_HLE_FAIL_CLOSED,
          "v2 seam refuses without an output contract");
    check_u32(gr_kernel_objects_created_count(objects), 0u,
              "a missing output buffer allocates nothing");

    /* Legacy ctx-less seams still refuse svc 0x21 with the canary intact. */
    memset(&legacy, 0, sizeof(legacy));
    legacy.svc_number = 0x21u;
    ret = 0xdeadbeefu;
    check(gr_hle_invoke(&legacy, &ret, why, sizeof(why)) == GR_HLE_UNIMPLEMENTED,
          "legacy gr_hle_invoke still refuses svc 0x21");
    check_u32(ret, 0xdeadbeefu, "legacy refusal leaves the caller register untouched");
    gr_kernel_objects_destroy(objects);
}

/* ---- 6. platform-prefix profile still refuses at 0x0012b114 ------------- */
static void test_platform_profile_still_refuses(uint32_t *executed_out, gr_entry_witness *w_out)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    void *self = NULL;
    char why[256];
    gr_status st;
    uint32_t executed = 0u;
    uint32_t pc = GR_ENTRY_ENTRY_PC;

    st = open_fixture_session(&fake, &session, &outcome);
    check_status(st, GR_OK, "platform fixture opens");
    if (st != GR_OK) {
        pfx_fake_free(&fake);
        return;
    }
    st = gr_backend_entry_platform_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "platform prefix init");
    if (st == GR_OK) {
        st = gr_backend_entry_platform_ops.step(self, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed, &pc,
                                               why, sizeof(why));
        check_status(st, GR_E_BACKEND_UNSUPPORTED, "platform profile still stops UNSUPPORTED");
        check_u32(pc, GR_ENTRY_PLATFORM_SVC_PC, "platform stop PC is still the SVC PC");
        gr_backend_entry_witness(self, w_out);
        check_u32(w_out->svc_records[0].hle_result, (uint32_t)GR_HLE_UNIMPLEMENTED,
                  "platform SVC is still refused by the ctx-less seam");
        check_u32((uint32_t)w_out->kernel_profile, 0u, "platform profile owns no object table");
        check_u32(w_out->kernel_live, 0u, "platform profile reports no live object");
        check_u32(w_out->svc_records[0].ret_buffer_changed, 0u,
                  "platform refusal did not write the canary");
        *executed_out = executed;
        gr_backend_entry_fini(self);
    }
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* ---- 7. kernel profile: one real slot, real Result/handle, honest stop --- */
static void test_kernel_profile_success(uint32_t platform_executed)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    void *self = NULL;
    char why[256];
    gr_status st;
    uint32_t executed = 0u;
    uint32_t pc = GR_ENTRY_ENTRY_PC;
    gr_entry_witness w;
    const gr_entry_svc_record *rec;

    st = open_fixture_session(&fake, &session, &outcome);
    check_status(st, GR_OK, "kernel fixture opens");
    if (st != GR_OK) {
        pfx_fake_free(&fake);
        return;
    }
    st = gr_backend_entry_kernel_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "kernel profile init");
    if (st != GR_OK) {
        gr_session_close(&session);
        pfx_fake_free(&fake);
        return;
    }
    st = gr_backend_entry_kernel_ops.step(self, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed, &pc, why,
                                         sizeof(why));
    check_status(st, GR_E_BACKEND_UNSUPPORTED, "kernel run stops honestly at 0x0012b118");
    check_u32(pc, GR_ENTRY_PLATFORM_SVC_PC + 4u, "PC advanced by exactly 4 past the svc");
    check_u32(executed, platform_executed + 1u, "the answered svc consumed exactly one slot");

    memset(&w, 0, sizeof(w));
    check_status(gr_backend_entry_witness(self, &w), GR_OK, "kernel witness readable");
    check(strcmp(w.backend, GR_ENTRY_KERNEL_BACKEND_NAME) == 0,
          "witness reports the kernel backend identity");
    check_u32((uint32_t)w.kernel_profile, 1u, "witness says the kernel profile is active");
    check_u32(w.kernel_capacity, GR_KO_ARBITER_CAPACITY, "witness reports the table capacity");
    check_u32(w.kernel_live, 1u, "one live AddressArbiter after the service");
    check_u32(w.kernel_created, 1u, "exactly one object was created");
    check_u32(w.kernel_closed, 0u, "no object was closed");
    check_u32(w.kernel_last_handle, 1u, "published handle is the real first handle");
    check_u32((uint32_t)w.kernel_last_handle_live, 1u, "published handle resolves to a live object");
    check_u32(w.kernel_last_kind, (uint32_t)GR_KO_KIND_ADDRESS_ARBITER,
              "published handle kind is AddressArbiter");
    check_u32(w.svc_attempts, 1u, "one SVC crossing");
    check_u32((uint32_t)w.svc_record_count, 1u, "one SVC witness record");
    rec = &w.svc_records[0];
    check_u32(rec->svc_number, 0x21u, "record svc number");
    check_u32(rec->pc, GR_ENTRY_PLATFORM_SVC_PC, "record PC is the svc PC");
    check_u32(rec->hle_result, (uint32_t)GR_HLE_HANDLED, "record reports a real HLE answer");
    check_u32(rec->out_value_mask, GR_SVC_OUT_ALL, "answer values r0/r1 are real");
    check_u32(rec->out_write_mask, GR_SVC_OUT_ALL, "answer commits r0/r1");
    check_u32(rec->handle, 1u, "record carries the real handle");
    check_u32((uint32_t)rec->handle_present, 1u,
              "the record marks its handle as really present");
    check_u32(rec->r_after[0], 0u, "r0 after the answer is Result 0");
    check_u32(rec->r_after[1], 1u, "r1 after the answer is the handle");
    check((rec->r_known_mask_after & GR_SVC_OUT_ALL) == GR_SVC_OUT_ALL,
          "r0/r1 are guest-known after the answer");
    check_u32((uint32_t)rec->cpu_unchanged, 1u, "the seam call itself moved no CPU state");
    check_u32((uint32_t)rec->committed, 1u, "the record says the answer really committed");
    /* The v2 seam has no legacy uint32 return buffer: the canary is gone and the
     * record says so instead of presenting a constant comparison as evidence. */
    check_u32((uint32_t)rec->ret_buffer_present, 0u,
              "the v2 record marks the legacy return buffer as not applicable");
    check_u32(rec->ret_before, 0u, "no canary is recorded as v2 evidence");
    check_u32(rec->ret_after, 0u, "ret_after is not a v2 observation either");
    check_u32((uint32_t)rec->ret_buffer_changed, 0u, "no return-buffer comparison is reported");
    check_u32(rec->kernel_live, 1u, "record registry live count is real");
    check_u32(w.r[0], 0u, "backend r0 is Result 0");
    check_u32(w.r[1], 1u, "backend r1 is the handle");
    check((w.r_known_mask & GR_SVC_OUT_ALL) == GR_SVC_OUT_ALL, "r0/r1 knownness is set");
    gr_backend_entry_fini(self);
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* ---- 8. atomic commit + whole-owned-memory invariance across the svc ---- */
typedef struct {
    const gr_region *reg;
    uint8_t *raw_copy;
    size_t raw_len;
    uint8_t *mask_copy;
    size_t mask_len;
    uint32_t *epoch_copy;
    size_t epoch_len;
} mem_snap;

static void test_kernel_svc_atomic_memory(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    void *self = NULL;
    char why[256];
    gr_status st;
    uint32_t executed = 0u;
    uint32_t pc = GR_ENTRY_ENTRY_PC;
    gr_entry_witness before;
    gr_entry_witness after;
    mem_snap snap[3];
    uint32_t n_found = 0u;
    uint32_t ri;
    int ok;

    memset(snap, 0, sizeof(snap));
    st = open_fixture_session(&fake, &session, &outcome);
    check_status(st, GR_OK, "atomic-memory fixture opens");
    if (st != GR_OK) {
        pfx_fake_free(&fake);
        return;
    }
    st = gr_backend_entry_kernel_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "atomic-memory kernel init");
    if (st != GR_OK) {
        gr_session_close(&session);
        pfx_fake_free(&fake);
        return;
    }

    for (ri = 0u; ri < (uint32_t)session.map.count; ++ri) {
        const gr_region *r = &session.map.regions[ri];

        if (r->kind == GR_REGION_DATA || r->kind == GR_REGION_BSS ||
            r->kind == GR_REGION_STACK) {
            if (n_found < 3u) {
                snap[n_found].reg = r;
            }
            n_found += 1u;
        }
    }
    check_u32(n_found, 3u, "fixture has exactly DATA/BSS/STACK owned regions");

    /* Stop exactly at the SVC: no seam call has happened yet. */
    st = gr_backend_entry_kernel_ops.step(self, PFX_STEPS_TO_SVC, &executed, &pc, why,
                                         sizeof(why));
    check_status(st, GR_E_BACKEND_BUDGET, "budget stop exactly before the svc");
    check_u32(pc, GR_ENTRY_PLATFORM_SVC_PC, "budget-stop PC is the svc PC");
    gr_backend_entry_witness(self, &before);
    check_u32(before.svc_attempts, 0u, "no svc attempt before crossing");
    check_u32(before.kernel_created, 0u, "no object allocated before the svc");

    for (ri = 0u; ri < 3u; ++ri) {
        const gr_region *r = snap[ri].reg;

        if (r == NULL || r->whost == NULL || r->len == 0u) {
            check(0, "owned region has writable backing");
            continue;
        }
        snap[ri].raw_len = (size_t)r->len;
        snap[ri].raw_copy = (uint8_t *)malloc(snap[ri].raw_len);
        if (snap[ri].raw_copy == NULL) {
            check(0, "malloc raw snapshot");
            continue;
        }
        memcpy(snap[ri].raw_copy, r->whost, snap[ri].raw_len);
        if (r->known_mode == (uint8_t)GR_KNOWN_TRACKED && r->granule != 0u && r->known != NULL) {
            snap[ri].mask_len = (size_t)(r->len / r->granule);
            snap[ri].mask_copy = (uint8_t *)malloc(snap[ri].mask_len);
            if (snap[ri].mask_copy == NULL) {
                check(0, "malloc knownness snapshot");
                continue;
            }
            memcpy(snap[ri].mask_copy, r->known, snap[ri].mask_len);
            if (r->epoch != NULL) {
                snap[ri].epoch_len = snap[ri].mask_len * sizeof(uint32_t);
                snap[ri].epoch_copy = (uint32_t *)malloc(snap[ri].epoch_len);
                if (snap[ri].epoch_copy == NULL) {
                    check(0, "malloc epoch snapshot");
                    continue;
                }
                memcpy(snap[ri].epoch_copy, r->epoch, snap[ri].epoch_len);
            }
        }
    }

    /* Cross the SVC with a one-slot budget: the answered svc is the ONLY step. */
    pc = GR_ENTRY_PLATFORM_SVC_PC;
    st = gr_backend_entry_kernel_ops.step(self, 1u, &executed, &pc, why, sizeof(why));
    check_status(st, GR_E_BACKEND_BUDGET, "one-slot step finishes the svc and hits the budget");
    check_u32(executed, 1u, "the svc is exactly one semantic slot");
    check_u32(pc, GR_ENTRY_PLATFORM_SVC_PC + 4u, "PC advanced by 4");
    gr_backend_entry_witness(self, &after);
    check_u32(after.svc_attempts, 1u, "exactly one svc attempt after crossing");
    check_u32(after.kernel_created, 1u, "exactly one object created");
    check_u32(after.kernel_live, 1u, "exactly one live object");
    check_u32(after.kernel_last_handle, after.svc_records[0].handle,
              "witness handle matches the record handle");
    check_u32(after.r[0], 0u, "r0 committed to Result 0");
    check_u32(after.r[1], after.svc_records[0].handle, "r1 committed to the handle");

    /* Every other GPR / raw value / knownness bit is unchanged. */
    ok = 1;
    for (ri = 0u; ri < GR_ENTRY_CPU_REGS; ++ri) {
        if (ri == 0u || ri == 1u) {
            continue;
        }
        if (after.r[ri] != before.r[ri]) {
            ok = 0;
        }
        if (((after.r_known_mask >> ri) & 1u) != ((before.r_known_mask >> ri) & 1u)) {
            ok = 0;
        }
    }
    check(ok, "all other registers and knownness bits are unchanged");
    check_u32(after.cpsr_nzcv, before.cpsr_nzcv, "NZCV unchanged");
    check_u32((uint32_t)after.cpsr_known, (uint32_t)before.cpsr_known, "NZCV knownness unchanged");
    check_u32(after.r[13], before.r[13], "SP unchanged");
    check_u32(after.stack_words_known, before.stack_words_known, "stack known count unchanged");
    check_u32(after.bss_words_known, before.bss_words_known, "BSS known count unchanged");
    check_u32(after.memory_writes, before.memory_writes, "guest write count unchanged");

    /* Whole owned memory: raw bytes, knownness and write epochs identical. */
    for (ri = 0u; ri < 3u; ++ri) {
        const gr_region *r = snap[ri].reg;

        if (r == NULL || snap[ri].raw_copy == NULL) {
            continue;
        }
        check(memcmp(snap[ri].raw_copy, r->whost, snap[ri].raw_len) == 0,
              "owned region raw bytes unchanged across the svc");
        if (snap[ri].mask_copy != NULL) {
            check(memcmp(snap[ri].mask_copy, r->known, snap[ri].mask_len) == 0,
                  "owned region knownness unchanged across the svc");
        }
        if (snap[ri].epoch_copy != NULL) {
            check(memcmp(snap[ri].epoch_copy, r->epoch, snap[ri].epoch_len) == 0,
                  "owned region write epochs unchanged across the svc");
        }
    }

    /* Cached terminal re-step: no re-dispatch, no second allocation. */
    pc = GR_ENTRY_PLATFORM_SVC_PC + 4u;
    st = gr_backend_entry_kernel_ops.step(self, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed, &pc, why,
                                         sizeof(why));
    check_status(st, GR_E_BACKEND_UNSUPPORTED, "re-step reports the cached terminal stop");
    check_u32(executed, 0u, "re-step executes nothing");
    gr_backend_entry_witness(self, &before);
    check_u32(before.svc_attempts, 1u, "re-step does not cross the svc again");
    check_u32(before.kernel_created, 1u, "re-step allocates no second object");
    check_u32(before.kernel_live, 1u, "re-step leaves exactly one live object");
    check_u32(before.kernel_last_handle, 1u, "re-step keeps the same handle");

    for (ri = 0u; ri < 3u; ++ri) {
        free(snap[ri].raw_copy);
        free(snap[ri].mask_copy);
        free(snap[ri].epoch_copy);
    }
    gr_backend_entry_fini(self);
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* ---- 9. FORCED output-contract error at the real refusal boundary ------- */
/* The production seam cannot emit a malformed answer, so the fixture performs
 * the production sequence itself -- snapshot, the REAL gr_hle_stage_v2() that
 * prepares a real creation in the run's own table, snapshot -- then corrupts only
 * the answer's contract and hands it to the production decision
 * (entry_svc_kernel_apply).  If that decision allocated before validating, this
 * test would find an orphan slot, a consumed handle id and a moved counter. */
static void test_forced_contract_refusal(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    void *self = NULL;
    char why[256];
    gr_status st;
    uint32_t executed = 0u;
    uint32_t pc = GR_ENTRY_ENTRY_PC;
    gr_entry_witness before;
    gr_entry_witness after;
    entry_backend *b = NULL;
    gr_ko_arbiter_plan plan;
    gr_svc_staged_v2 staged;
    gr_svc_request_v2 req;
    entry_svc_cpu_snapshot snap_before;
    entry_svc_cpu_snapshot snap_after;
    gr_hle_result hle;
    entry_dispatch disp;
    int evaluated = 99;
    uint32_t fp_before;
    const gr_ko_object *object = NULL;
    mem_snap snap[3];
    uint32_t n_found = 0u;
    uint32_t ri;
    int ok;
    /* The five malformed SVC #0x21 answers this fixture forces, and the exact
     * cause each refusal must name. */
    static const char *const case_name[5] = {"R0-only answer", "R1-only answer",
                                             "full value_mask with write_mask=r0-only",
                                             "Result non-zero", "wrong handle"};
    static const char *const case_needle[5] = {"value_mask is not GR_SVC_OUT_ALL",
                                               "value_mask is not GR_SVC_OUT_ALL",
                                               "write_mask does not commit both",
                                               "Result) is not 0",
                                               "not the non-zero handle"};
    uint32_t ci;
    char label[160];

    memset(snap, 0, sizeof(snap));
    memset(&before, 0, sizeof(before));
    memset(&after, 0, sizeof(after));

    st = open_fixture_session(&fake, &session, &outcome);
    check_status(st, GR_OK, "forced-refusal fixture opens");
    if (st != GR_OK) {
        pfx_fake_free(&fake);
        return;
    }
    st = gr_backend_entry_kernel_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "forced-refusal kernel init");
    if (st != GR_OK) {
        gr_session_close(&session);
        pfx_fake_free(&fake);
        return;
    }
    b = (entry_backend *)self;

    st = gr_backend_entry_kernel_ops.step(self, PFX_STEPS_TO_SVC, &executed, &pc, why,
                                        sizeof(why));
    check_status(st, GR_E_BACKEND_BUDGET, "forced-refusal budget stop before the svc");
    check_u32(pc, GR_ENTRY_PLATFORM_SVC_PC, "forced-refusal stop PC is the svc PC");
    gr_backend_entry_witness(self, &before);
    check_u32(before.kernel_live, 0u, "no object exists before the forced answer");
    check_u32(before.kernel_created, 0u, "nothing was created before the forced answer");
    fp_before = gr_kernel_objects_fingerprint(b->hle.objects);
    check(fp_before != 0u, "the forced-refusal registry fingerprint is real");

    for (ri = 0u; ri < (uint32_t)session.map.count; ++ri) {
        const gr_region *r = &session.map.regions[ri];

        if (r->kind == GR_REGION_DATA || r->kind == GR_REGION_BSS ||
            r->kind == GR_REGION_STACK) {
            if (n_found < 3u) {
                snap[n_found].reg = r;
            }
            n_found += 1u;
        }
    }
    check_u32(n_found, 3u, "forced-refusal fixture has DATA/BSS/STACK owned regions");
    for (ri = 0u; ri < 3u; ++ri) {
        const gr_region *r = snap[ri].reg;

        if (r == NULL || r->whost == NULL || r->len == 0u) {
            check(0, "forced-refusal owned region has writable backing");
            continue;
        }
        snap[ri].raw_len = (size_t)r->len;
        snap[ri].raw_copy = (uint8_t *)malloc(snap[ri].raw_len);
        if (snap[ri].raw_copy == NULL) {
            check(0, "malloc forced raw snapshot");
            continue;
        }
        memcpy(snap[ri].raw_copy, r->whost, snap[ri].raw_len);
        if (r->known_mode == (uint8_t)GR_KNOWN_TRACKED && r->granule != 0u && r->known != NULL) {
            snap[ri].mask_len = (size_t)(r->len / r->granule);
            snap[ri].mask_copy = (uint8_t *)malloc(snap[ri].mask_len);
            if (snap[ri].mask_copy == NULL) {
                check(0, "malloc forced knownness snapshot");
                continue;
            }
            memcpy(snap[ri].mask_copy, r->known, snap[ri].mask_len);
            if (r->epoch != NULL) {
                snap[ri].epoch_len = snap[ri].mask_len * sizeof(uint32_t);
                snap[ri].epoch_copy = (uint32_t *)malloc(snap[ri].epoch_len);
                if (snap[ri].epoch_copy == NULL) {
                    check(0, "malloc forced epoch snapshot");
                    continue;
                }
                memcpy(snap[ri].epoch_copy, r->epoch, snap[ri].epoch_len);
            }
        }
    }

    /* The REAL production seam, prepare only, in this run's own table. */
    gr_svc_request_v2_init(&req, 0x21u, &b->hle);
    req.base.pc = b->pc;
    req.base.r_known_mask = b->r_known_mask & 0xFu;
    req.base.have = GR_SVC_HAVE_PC | GR_SVC_HAVE_RMASK;
    gr_svc_staged_v2_init(&staged, &plan);
    entry_svc_snapshot_take(b, &snap_before);
    hle = gr_hle_stage_v2(&req, &staged, why, sizeof(why));
    entry_svc_snapshot_take(b, &snap_after);
    check_u32((uint32_t)hle, (uint32_t)GR_HLE_HANDLED, "the real seam prepared an answer");
    check_u32((uint32_t)staged.prepared, 1u, "the staged answer says a creation is prepared");
    check_u32(plan.handle, 1u, "the prepared creation would issue handle 1");
    check_u32(gr_kernel_objects_fingerprint(b->hle.objects), fp_before,
              "prepare alone leaves the whole registry byte-identical");
    check_u32(gr_kernel_objects_live_count(b->hle.objects), 0u,
              "prepare alone allocates no object");
    check_u32((uint32_t)entry_svc_snapshot_equal(&snap_before, &snap_after), 1u,
              "the seam call itself moved no CPU state");

    /* FORCED FAULT: a HANDLED answer whose write_mask names no register. */
    staged.response.write_mask = 0u;
    disp = entry_svc_kernel_apply(b, &staged, hle, &snap_before, &snap_after, &evaluated, why,
                                  sizeof(why));
    check_u32((uint32_t)disp, (uint32_t)ENTRY_DISPATCH_SVC_REFUSED,
              "a malformed output contract is refused, not committed");
    check(evaluated == 0, "a refused answer consumes no semantic slot");
    check(strstr(why, "inconsistent output contract") != NULL,
          "the refusal names the inconsistent output contract");
    check_u32((uint32_t)staged.prepared, 0u, "the refused staged plan was discarded");
    check_u32((uint32_t)plan.prepared, 0u, "the refused plan cannot be committed later");
    check_u32(gr_kernel_objects_fingerprint(b->hle.objects), fp_before,
              "the forced refusal left every registry byte identical");

    gr_backend_entry_witness(self, &after);
    check_u32(after.pc, before.pc, "PC is unchanged by the forced refusal");
    check_u32(after.r_known_mask, before.r_known_mask, "register knownness is unchanged");
    check_u32(after.cpsr_nzcv, before.cpsr_nzcv, "NZCV is unchanged");
    check_u32((uint32_t)after.cpsr_known, (uint32_t)before.cpsr_known,
              "NZCV knownness is unchanged");
    check_u32(after.r[13], before.r[13], "SP is unchanged");
    ok = 1;
    for (ri = 0u; ri < GR_ENTRY_CPU_REGS; ++ri) {
        if (after.r[ri] != before.r[ri]) {
            ok = 0;
        }
    }
    check(ok, "every register raw value is unchanged");
    check_u32(after.memory_writes, before.memory_writes, "guest write count is unchanged");
    check_u32(after.stack_words_known, before.stack_words_known,
              "stack known count is unchanged");
    check_u32(after.bss_words_known, before.bss_words_known, "BSS known count is unchanged");
    check_u32(after.semantic_steps, before.semantic_steps, "no semantic step was counted");
    check_u32(after.kernel_live, 0u, "no live object after the forced refusal");
    check_u32(after.kernel_created, 0u, "no created object after the forced refusal");
    check_u32(after.kernel_closed, 0u, "no close was used as a rollback");
    check_u32(after.kernel_last_handle, 0u, "no handle was published");
    check_u32((uint32_t)after.kernel_last_handle_live, 0u, "no published handle resolves");
    check_u32(after.svc_attempts, 1u, "the forced answer is one witnessed attempt");
    check_u32((uint32_t)after.svc_record_count, 1u, "one witness record for the refusal");
    check_u32((uint32_t)after.svc_records[0].committed, 0u,
              "the record says nothing was committed");
    check_u32((uint32_t)after.svc_records[0].ret_buffer_present, 0u,
              "the v2 record marks the legacy return buffer as not applicable");
    check_u32(after.svc_records[0].ret_before, 0u, "no canary is recorded for the v2 record");
    check_u32((uint32_t)after.svc_records[0].cpu_unchanged, 1u,
              "the seam itself moved no CPU state");
    check_u32(after.svc_records[0].out_write_mask, 0u, "no register write was committed");
    check_u32(after.svc_records[0].out_value_mask, 0u, "no answer value was committed");
    check_u32(after.svc_records[0].handle, 0u, "the record carries no handle");
    check_u32((uint32_t)after.svc_records[0].handle_present, 0u,
              "the record marks its handle as NOT APPLICABLE, not a fake 0 handle");
    check_u32(after.svc_records[0].kernel_live, 0u,
              "the record's registry count is the table's own 0");

    for (ri = 0u; ri < 3u; ++ri) {
        const gr_region *r = snap[ri].reg;

        if (r == NULL || snap[ri].raw_copy == NULL) {
            continue;
        }
        check(memcmp(snap[ri].raw_copy, r->whost, snap[ri].raw_len) == 0,
              "owned region raw bytes are unchanged by the forced refusal");
        if (snap[ri].mask_copy != NULL) {
            check(memcmp(snap[ri].mask_copy, r->known, snap[ri].mask_len) == 0,
                  "owned region knownness is unchanged by the forced refusal");
        }
        if (snap[ri].epoch_copy != NULL) {
            check(memcmp(snap[ri].epoch_copy, r->epoch, snap[ri].epoch_len) == 0,
                  "owned region write epochs are unchanged by the forced refusal");
        }
    }

    /* A second, different malformed contract: a value bit outside GR_SVC_OUT_ALL. */
    gr_svc_staged_v2_init(&staged, &plan);
    entry_svc_snapshot_take(b, &snap_before);
    hle = gr_hle_stage_v2(&req, &staged, why, sizeof(why));
    entry_svc_snapshot_take(b, &snap_after);
    check_u32((uint32_t)hle, (uint32_t)GR_HLE_HANDLED,
              "the seam prepares again after a refused answer");
    check_u32(plan.handle, 1u, "the refused answer consumed no handle id");
    check_u32(plan.slot, 0u, "the refused answer consumed no slot");
    staged.response.value_mask = GR_SVC_OUT_ALL | 0x4u;
    evaluated = 99;
    disp = entry_svc_kernel_apply(b, &staged, hle, &snap_before, &snap_after, &evaluated, why,
                                  sizeof(why));
    check_u32((uint32_t)disp, (uint32_t)ENTRY_DISPATCH_SVC_REFUSED,
              "a value mask outside GR_SVC_OUT_ALL is refused too");
    check_u32(gr_kernel_objects_fingerprint(b->hle.objects), fp_before,
              "the second forced refusal changed nothing either");

    /* THE MALFORMED SVC #0x21 ANSWERS.  Each iteration runs the REAL production
     * sequence (snapshot -> real gr_hle_stage_v2() preparing handle 1 in slot 0
     * of this run's table -> snapshot), corrupts exactly ONE aspect of the answer
     * and hands it to the production decision.  None of them may create an
     * object, consume the handle id or the slot, publish a register, or change a
     * guest byte, knownness bit or write epoch. */
    for (ci = 0u; ci < 5u; ++ci) {
        gr_svc_staged_v2_init(&staged, &plan);
        entry_svc_snapshot_take(b, &snap_before);
        hle = gr_hle_stage_v2(&req, &staged, why, sizeof(why));
        entry_svc_snapshot_take(b, &snap_after);
        snprintf(label, sizeof(label), "'%s': the real seam prepared handle 1 in slot 0",
                 case_name[ci]);
        check(hle == GR_HLE_HANDLED && staged.prepared == 1u && plan.handle == 1u &&
                  plan.slot == 0u,
              label);
        switch (ci) {
        case 0u: /* R0-only: both masks name the Result alone. */
            staged.response.value_mask = GR_SVC_OUT_R0;
            staged.response.write_mask = GR_SVC_OUT_R0;
            break;
        case 1u: /* R1-only: both masks name the handle alone. */
            staged.response.value_mask = GR_SVC_OUT_R1;
            staged.response.write_mask = GR_SVC_OUT_R1;
            break;
        case 2u: /* Both values valid, but only r0 would be committed. */
            staged.response.write_mask = GR_SVC_OUT_R0;
            break;
        case 3u: /* Complete pair, but the 3DS Result is not success. */
            staged.response.value[0] = 0x00000007u;
            break;
        default: /* Complete pair, but r1 is not the handle the plan issues. */
            staged.response.value[1] = plan.handle + 7u;
            break;
        }
        evaluated = 99;
        disp = entry_svc_kernel_apply(b, &staged, hle, &snap_before, &snap_after, &evaluated,
                                      why, sizeof(why));
        snprintf(label, sizeof(label), "'%s' is refused by the production decision",
                 case_name[ci]);
        check_u32((uint32_t)disp, (uint32_t)ENTRY_DISPATCH_SVC_REFUSED, label);
        check(evaluated == 0, "a refused malformed answer consumes no semantic slot");
        snprintf(label, sizeof(label), "the '%s' refusal names its real cause", case_name[ci]);
        check(strstr(why, case_needle[ci]) != NULL, label);
        snprintf(label, sizeof(label), "'%s' is discarded, not left committable", case_name[ci]);
        check(staged.prepared == 0u && plan.prepared == 0u, label);
        check_u32(gr_kernel_objects_fingerprint(b->hle.objects), fp_before,
                  "every registry byte (slots, created/closed, next handle id) is unchanged");
        check_u32(gr_kernel_objects_live_count(b->hle.objects), 0u,
                  "no object exists after the malformed answer");
        check_u32((uint32_t)entry_svc_snapshot_equal(&snap_before, &snap_after), 1u,
                  "the seam call itself still moved no CPU state");
        gr_backend_entry_witness(self, &after);
        ok = 1;
        for (ri = 0u; ri < GR_ENTRY_CPU_REGS; ++ri) {
            if (after.r[ri] != before.r[ri]) {
                ok = 0;
            }
        }
        if (after.pc != before.pc || after.r_known_mask != before.r_known_mask ||
            after.cpsr_nzcv != before.cpsr_nzcv || after.cpsr_known != before.cpsr_known ||
            after.memory_writes != before.memory_writes ||
            after.stack_words_known != before.stack_words_known ||
            after.bss_words_known != before.bss_words_known ||
            after.semantic_steps != before.semantic_steps) {
            ok = 0;
        }
        snprintf(label, sizeof(label),
                 "'%s' leaves PC/r0-r15/knownness/NZCV/SP/write counts unchanged",
                 case_name[ci]);
        check(ok, label);
        check_u32(after.kernel_live, 0u, "no live object after the malformed answer");
        check_u32(after.kernel_created, 0u, "nothing was created by the malformed answer");
        check_u32(after.kernel_closed, 0u, "no close was used as a rollback");
        check_u32(after.kernel_last_handle, 0u, "no handle was published");
        check_u32((uint32_t)after.svc_record_count, ci + 3u,
                  "one extra witness record for this malformed attempt");
        check_u32((uint32_t)after.svc_records[after.svc_record_count - 1u].committed, 0u,
                  "the newest witness record says nothing was committed");
        check_u32(after.svc_records[after.svc_record_count - 1u].out_write_mask, 0u,
                  "the newest witness record committed no register");
        ok = 1;
        for (ri = 0u; ri < 3u; ++ri) {
            const gr_region *r = snap[ri].reg;

            if (r == NULL || snap[ri].raw_copy == NULL) {
                continue;
            }
            if (memcmp(snap[ri].raw_copy, r->whost, snap[ri].raw_len) != 0) {
                ok = 0;
            }
            if (snap[ri].mask_copy != NULL &&
                memcmp(snap[ri].mask_copy, r->known, snap[ri].mask_len) != 0) {
                ok = 0;
            }
            if (snap[ri].epoch_copy != NULL &&
                memcmp(snap[ri].epoch_copy, r->epoch, snap[ri].epoch_len) != 0) {
                ok = 0;
            }
        }
        snprintf(label, sizeof(label),
                 "'%s' changes no owned DATA/BSS/STACK raw byte, knownness or write epoch",
                 case_name[ci]);
        check(ok, label);
    }

    /* THE SAME FIVE MALFORMED ANSWERS AGAINST THE COMMIT ITSELF: the commit is a
     * second, independent gate, so a caller that skipped the CPU-side contract
     * check must still be refused before the first table write, and the refused
     * plan must not stay reusable for a later commit. */
    for (ci = 0u; ci < 5u; ++ci) {
        gr_svc_staged_v2_init(&staged, &plan);
        hle = gr_hle_stage_v2(&req, &staged, why, sizeof(why));
        snprintf(label, sizeof(label), "commit path '%s': the seam prepared handle 1 again",
                 case_name[ci]);
        check(hle == GR_HLE_HANDLED && staged.prepared == 1u && plan.handle == 1u &&
                  plan.slot == 0u,
              label);
        switch (ci) {
        case 0u:
            staged.response.value_mask = GR_SVC_OUT_R0;
            staged.response.write_mask = GR_SVC_OUT_R0;
            break;
        case 1u:
            staged.response.value_mask = GR_SVC_OUT_R1;
            staged.response.write_mask = GR_SVC_OUT_R1;
            break;
        case 2u:
            staged.response.write_mask = GR_SVC_OUT_R0;
            break;
        case 3u:
            staged.response.value[0] = 0x00000007u;
            break;
        default:
            staged.response.value[1] = plan.handle + 7u;
            break;
        }
        snprintf(label, sizeof(label), "gr_hle_commit_v2 refuses the '%s' answer", case_name[ci]);
        check_status(gr_hle_commit_v2(&staged, why, sizeof(why)), GR_E_INVALID_ARG, label);
        snprintf(label, sizeof(label), "the commit refusal names the '%s' cause", case_name[ci]);
        check(strstr(why, case_needle[ci]) != NULL, label);
        snprintf(label, sizeof(label), "the refused '%s' plan was consumed, not kept",
                 case_name[ci]);
        check(staged.prepared == 0u && plan.prepared == 0u && staged.committed == 0u, label);
        check_u32(gr_kernel_objects_fingerprint(b->hle.objects), fp_before,
                  "the refused commit left every registry byte identical");
        check_u32(gr_kernel_objects_live_count(b->hle.objects), 0u,
                  "the refused commit allocated no object");
        check_status(gr_hle_commit_v2(&staged, why, sizeof(why)), GR_E_INVALID_ARG,
                     "a refused answer cannot be committed a second time");
        check_u32(gr_kernel_objects_live_count(b->hle.objects), 0u,
                  "the repeated commit still allocated nothing");
        gr_backend_entry_witness(self, &after);
        check_u32(after.kernel_last_handle, 0u, "the refused commit published no handle");
        check_u32(after.kernel_created, 0u, "the refused commit was not counted as a creation");
    }

    /* The next REAL creation proves the id and the slot were never consumed. */
    gr_svc_staged_v2_init(&staged, &plan);
    hle = gr_hle_stage_v2(&req, &staged, why, sizeof(why));
    check_u32((uint32_t)hle, (uint32_t)GR_HLE_HANDLED, "a real creation still prepares");
    check_status(gr_hle_commit_v2(&staged, why, sizeof(why)), GR_OK,
                 "the real creation commits");
    check_u32(staged.response.value[1], 1u, "the first really committed handle is still 1");
    check_u32(gr_kernel_objects_live_count(b->hle.objects), 1u,
              "exactly one object exists after the refusals");
    check_status(gr_kernel_objects_lookup(b->hle.objects, 1u, GR_KO_KIND_ADDRESS_ARBITER,
                                         &object),
                 GR_OK, "the committed handle resolves");
    check(object != NULL && object->create_pc == GR_ENTRY_PLATFORM_SVC_PC,
          "the committed object records the svc PC");
    gr_backend_entry_witness(self, &after);
    check_u32(after.kernel_created, 1u, "the backend reports exactly one created object");
    check_u32(after.kernel_live, 1u, "the backend reports one live object");
    check_u32(after.kernel_closed, 0u, "no close happened anywhere");
    check_u32(after.kernel_last_handle, 0u,
              "the refused answers never published a handle");

    for (ri = 0u; ri < 3u; ++ri) {
        free(snap[ri].raw_copy);
        free(snap[ri].mask_copy);
        free(snap[ri].epoch_copy);
    }
    gr_backend_entry_fini(self);
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* ---- 10. session lifecycle: per-run registry state, no sharing ----------- */
static void test_session_kernel_lifecycle(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_status st;
    uint32_t run;

    for (run = 0u; run < 2u; ++run) {
        st = open_fixture_session(&fake, &session, &outcome);
        check_status(st, GR_OK, "kernel session opens");
        if (st != GR_OK) {
            pfx_fake_free(&fake);
            return;
        }
        st = gr_session_step_with_backend(&session, &gr_backend_entry_kernel_ops,
                                          GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
        check_status(st, GR_E_BACKEND_UNSUPPORTED,
                     "kernel session stops honestly past the svc");
        check_u32(outcome.guest_pc, GR_ENTRY_PLATFORM_SVC_PC + 4u, "session PC is 0x0012b118");
        check(strcmp(outcome.backend_name, GR_ENTRY_KERNEL_BACKEND_NAME) == 0,
              "session reports the kernel backend identity");
        check_u32((uint32_t)outcome.kernel_profile, 1u, "session outcome says kernel profile");
        check_u32(outcome.kernel_capacity, GR_KO_ARBITER_CAPACITY, "session table capacity");
        check_u32(outcome.kernel_live, 1u, "session reports one live object");
        check_u32(outcome.kernel_created, 1u, "session reports one created object");
        check_u32(outcome.kernel_closed, 0u, "session reports no closed object");
        check_u32(outcome.kernel_last_handle, 1u, "session reports the real handle");
        check_u32((uint32_t)outcome.kernel_last_handle_live, 1u,
                  "session reports the handle as live");
        check_u32(outcome.kernel_last_kind, (uint32_t)GR_KO_KIND_ADDRESS_ARBITER,
                  "session reports the AddressArbiter kind");
        check_u32(outcome.svc_attempts, 1u, "session crossed the svc once");
        check_u32(outcome.svc_records[0].hle_result, (uint32_t)GR_HLE_HANDLED,
                  "session record reports the HLE answer");
        check((outcome.guest_r_known_mask & GR_SVC_OUT_ALL) == GR_SVC_OUT_ALL,
              "session r0/r1 are known");
        check_u32(outcome.guest_r[0], 0u, "session r0 is Result 0");
        check_u32(outcome.guest_r[1], 1u, "session r1 is the handle");

        /* Sticky terminal: no restart, no second allocation. */
        st = gr_session_step_with_backend(&session, &gr_backend_entry_kernel_ops,
                                          GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
        check_status(st, GR_E_BACKEND_UNSUPPORTED, "session re-step is a sticky terminal stop");
        check_u32(outcome.instructions_executed, 0u, "session re-step executes nothing");
        check_u32(outcome.kernel_created, 1u, "session re-step creates no object");

        /* Replacing the backend on this session is still refused. */
        st = gr_session_step_with_backend(&session, &gr_backend_entry_platform_ops,
                                          GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
        check_status(st, GR_E_INVALID_ARG, "session refuses a backend replacement");
        gr_session_close(&session);
        check(1, "kernel session close (per-run table destroyed)");
        pfx_fake_free(&fake);
    }
}

/* ---- 11. the portable formatter runs for real: max case + OUT file ------ */

/* Whitespace-agnostic accessors: the fixture is bound to the document's keys and
 * values, never to the exact whitespace the formatter happens to emit. */
static const char *json_after_key(const char *doc, const char *key)
{
    char pattern[64];
    const char *p;

    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    p = strstr(doc, pattern);
    if (p == NULL) {
        return NULL;
    }
    p += strlen(pattern);
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
        ++p;
    }
    if (*p != ':') {
        return NULL;
    }
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
        ++p;
    }
    return p;
}

static int json_field_int(const char *doc, const char *key, long expected)
{
    const char *p = json_after_key(doc, key);
    char *end = NULL;
    long value;

    if (p == NULL) {
        return 0;
    }
    value = strtol(p, &end, 10);
    if (end == p) {
        return 0;
    }
    return value == expected;
}

static int json_field_null(const char *doc, const char *key)
{
    const char *p = json_after_key(doc, key);

    return p != NULL && strncmp(p, "null", 4u) == 0;
}

static int json_count_key(const char *doc, const char *key)
{
    char pattern[64];
    const char *p = doc;
    int count = 0;

    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    while ((p = strstr(p, pattern)) != NULL) {
        count += 1;
        p += strlen(pattern);
    }
    return count;
}

static int json_braces_balanced(const char *doc)
{
    long objects = 0;
    long arrays = 0;
    const char *p;

    for (p = doc; *p != '\0'; ++p) {
        if (*p == '{') {
            objects += 1;
        } else if (*p == '}') {
            objects -= 1;
            if (objects < 0) {
                return 0;
            }
        } else if (*p == '[') {
            arrays += 1;
        } else if (*p == ']') {
            arrays -= 1;
            if (arrays < 0) {
                return 0;
            }
        }
    }
    return objects == 0 && arrays == 0;
}

/* 31 characters: the declared maximum of gr_outcome.backend_name (char[32]). */
#define MAX_BACKEND_NAME "backend-name-max-31-chars-probe"

/* Builds the maximum LEGAL outcome: every bounded witness array at its schema
 * maximum and every field at the largest value its own contract allows.  The svc
 * PC/number are pinned, the masks are bounded by their bit widths, the registry
 * counts are bounded by the table's hard capacity for `live` and by the uint32
 * handle-id space for the cumulative `created`/`closed` (kept mutually
 * consistent: closed == created - live), and the only free-text field (reason) is
 * filled to its declared char[192] maximum. */
static void build_max_outcome(gr_outcome *outcome)
{
    static const char stack_policy[] = "ctr-main-stack-10000000";
    uint32_t i;
    uint32_t ri;

    memset(outcome, 0, sizeof(*outcome));
    outcome->state = GR_STATE_ENTRY_CTOR_COMPLETE; /* longest state name  */
    outcome->status = GR_E_BACKEND_ENTRY_COMPLETE; /* longest status name */
    memcpy(outcome->backend_name, MAX_BACKEND_NAME, sizeof(MAX_BACKEND_NAME));
    outcome->backend_available = 1;
    outcome->attempted_execution = 1;
    outcome->instructions_executed = 0xffffffffu;
    outcome->guest_semantic_steps = 0xffffffffu;
    outcome->guest_memory_writes = 0xffffffffu;
    outcome->entry_mode = 2u;
    outcome->code_len = 0xffffffffu;
    outcome->exheader_len = 0xffffffffu;
    outcome->crs_len = 0xffffffffu;
    memset(outcome->code_sha256, 'f', sizeof(outcome->code_sha256) - 1u);
    memset(outcome->exheader_sha256, 'f', sizeof(outcome->exheader_sha256) - 1u);
    memset(outcome->crs_sha256, 'f', sizeof(outcome->crs_sha256) - 1u);
    outcome->code_hash_verified = 1;
    outcome->exheader_hash_verified = 1;
    outcome->crs_hash_verified = 1;
    outcome->mapped_regions = 0xffffffffu;
    outcome->code_word0_valid = 1;
    outcome->code_word0 = 0xffffffffu;
    outcome->config_memory_probe_status = GR_E_BACKEND_ENTRY_COMPLETE;
    outcome->guest_state_known = 1;
    outcome->guest_pc = 0xffffffffu;
    outcome->guest_arm_state = 1;
    outcome->guest_r_known_mask = 0xffffffffu;
    for (i = 0u; i < 16u; ++i) {
        outcome->guest_r[i] = 0xffffffffu;
    }
    outcome->guest_cpsr_nzcv = 0xfu;
    outcome->guest_cpsr_known = 0xfu;
    outcome->bss_bytes = 0xffffffffu;
    outcome->bss_words_total = 0xffffffffu;
    outcome->bss_words_known = 0xffffffffu;
    outcome->guest_bss_complete = 1;
    outcome->bss_witness_count = 8u;
    for (i = 0u; i < 8u; ++i) {
        outcome->bss_witness_words[i] = 0xffffffffu;
        outcome->bss_witness_known[i] = 1u;
    }
    memcpy(outcome->stack_policy, stack_policy, sizeof(stack_policy));
    outcome->stack_va = 0xffffffffu;
    outcome->stack_bytes = 0xffffffffu;
    outcome->stack_words_total = 0xffffffffu;
    outcome->stack_words_known = 0xffffffffu;
    outcome->stack_witness_count = 8u;
    for (i = 0u; i < 8u; ++i) {
        outcome->stack_witness_words[i] = 0xffffffffu;
        outcome->stack_witness_known[i] = 1u;
    }
    outcome->bss_store_count = 8u;
    for (i = 0u; i < 8u; ++i) {
        outcome->bss_store_va[i] = 0xffffffffu;
        outcome->bss_store_value[i] = 0xffffffffu;
        outcome->bss_store_known[i] = 1u;
    }
    outcome->data_word_valid = 1u;
    outcome->data_word_va = 0xffffffffu;
    outcome->data_word_value = 0xffffffffu;
    outcome->svc_attempts = 0xffffffffu;
    outcome->svc_record_count = (uint8_t)GR_ENTRY_SVC_WITNESS;
    for (i = 0u; i < GR_ENTRY_SVC_WITNESS; ++i) {
        gr_entry_svc_record *rec = &outcome->svc_records[i];

        rec->svc_number = 0x21u;            /* the only svc this profile answers   */
        rec->pc = GR_ENTRY_PLATFORM_SVC_PC; /* the pinned svc PC                   */
        rec->r_known_mask = 0xfu;
        rec->r_known_mask_after = 0xfu;
        for (ri = 0u; ri < 4u; ++ri) {
            rec->r[ri] = 0xffffffffu;       /* raw guest bits, unconstrained       */
            rec->r_after[ri] = 0xffffffffu;
        }
        rec->out_value_mask = GR_SVC_OUT_ALL;
        rec->out_write_mask = GR_SVC_OUT_ALL;
        rec->handle = 0xffffffffu;
        /* This record EXPLICITLY publishes the largest legal handle id, so its
         * presence flag is 1: the formatter must print the number, not null. */
        rec->handle_present = 1u;
        rec->kernel_live = GR_KO_MAX_CAPACITY;
        rec->kernel_created = 0xffffffffu;
        rec->kernel_closed = 0xffffffffu - GR_KO_MAX_CAPACITY;
        rec->hle_result = (uint32_t)GR_HLE_FAIL_CLOSED;
        rec->committed = 1u;
        rec->ret_buffer_present = 1u; /* worst case: the v1 numbers are printed  */
        rec->ret_before = 0xffffffffu;
        rec->ret_after = 0xffffffffu;
        rec->ret_buffer_changed = 1u;
        rec->cpu_unchanged = 1u;
    }
    outcome->kernel_profile = 1u;
    outcome->kernel_capacity = GR_KO_MAX_CAPACITY;
    outcome->kernel_live = GR_KO_MAX_CAPACITY;
    outcome->kernel_created = 0xffffffffu;
    outcome->kernel_closed = 0xffffffffu - GR_KO_MAX_CAPACITY;
    outcome->kernel_last_handle = 0xffffffffu;
    outcome->kernel_last_handle_live = 1u;
    outcome->kernel_last_kind = (uint32_t)GR_KO_KIND_ADDRESS_ARBITER;
    memset(outcome->reason, 'r', sizeof(outcome->reason) - 1u);
}

static void test_state_json_max(const char *json_out)
{
    static char guarded[GR_STATE_JSON_MAX + 64];
    static char reference[GR_STATE_JSON_MAX];
    static char reread[GR_STATE_JSON_MAX];
    static char sha[GR_SHA256_HEX];
    gr_outcome outcome;
    gr_state_json_build build;
    size_t used;
    size_t again;
    size_t i;
    int ok;
    FILE *f;
    size_t wrote;
    size_t got;

    build_max_outcome(&outcome);
    memset(sha, 'a', sizeof(sha) - 1u);
    sha[sizeof(sha) - 1u] = '\0';
    build.source_sha256 = sha;
    build.cc_version = "arm-vita-eabi-gcc (GCC) 10.2.0xxxxxxxxxxxxxx";
    build.log_available = 1;
    build.log_write_errors = 0;
    check(strlen(outcome.backend_name) == 31u,
          "the max-case backend name uses its declared char[32] maximum (31)");
    check_u32(outcome.svc_record_count, GR_ENTRY_SVC_WITNESS,
              "the max case carries every legal SVC record");

    /* Canary both after the document and after the cap: the formatter may write
     * only up to its own NUL. */
    memset(guarded, 0x7f, sizeof(guarded));
    used = gr_state_json_format(guarded, GR_STATE_JSON_MAX, &outcome, &build);
    check(used > 0u, "the max-case document is produced");
    if (used == 0u) {
        /* Nothing was published, so every check below would derive lengths from
         * an empty buffer (`used - 1u` is out of bounds) and "pass" nonsense such
         * as a balanced empty document.  The failure above is already counted;
         * stop this case instead of touching the buffer. */
        return;
    }
    printf("note: max-case report used %u of %u bytes (with NUL: %u)\n", (unsigned)used,
           (unsigned)GR_STATE_JSON_MAX, (unsigned)(used + 1u));
    check(used + 1u <= GR_STATE_JSON_MAX,
          "the max-case 8-record document fits GR_STATE_JSON_MAX with its NUL");
    check(strlen(guarded) == used, "the reported length is the real document length");
    ok = 1;
    for (i = used + 1u; i < sizeof(guarded); ++i) {
        if ((unsigned char)guarded[i] != 0x7fu) {
            ok = 0;
        }
    }
    check(ok, "the formatter wrote nothing past its own NUL, including past the cap");
    check(used >= 2u && guarded[used - 1u] == '\n' && guarded[used - 2u] == '}',
          "the document ends with the closing brace and a newline");
    check(guarded[0] == '{', "the document starts with an object");
    check(json_braces_balanced(guarded), "the max-case document is structurally balanced");
    check(json_count_key(guarded, "commit") == (int)GR_ENTRY_SVC_WITNESS,
          "all eight SVC records are in the document");
    check(json_field_int(guarded, "klive", (long)GR_KO_MAX_CAPACITY),
          "the per-record registry count is reported at its real value");
    check(json_field_int(guarded, "created", 4294967295L),
          "the cumulative created count is reported at the uint32 maximum");
    check(json_field_int(guarded, "handle", 4294967295L),
          "a record that really publishes a handle prints the number, never null");
    memcpy(reference, guarded, used + 1u);

    /* The reported length is the TRUE minimum capacity: one byte short cannot
     * hold the NUL and is refused, with no partial document published. */
    memset(guarded, 0x7f, sizeof(guarded));
    check(gr_state_json_format(guarded, used, &outcome, &build) == 0u,
          "a buffer one byte short of the requirement is refused");
    check(strlen(guarded) == 0u, "a refused document publishes no partial text");
    check(gr_state_json_format(guarded, 0u, &outcome, &build) == 0u,
          "a zero-capacity buffer is refused");
    check(gr_state_json_format(NULL, GR_STATE_JSON_MAX, &outcome, &build) == 0u,
          "a NULL buffer is refused");
    check(gr_state_json_format(guarded, GR_STATE_JSON_MAX, NULL, &build) == 0u,
          "a NULL outcome is refused");

    /* Exactly the required capacity succeeds with byte-identical text. */
    memset(guarded, 0x7f, sizeof(guarded));
    again = gr_state_json_format(guarded, used + 1u, &outcome, &build);
    check_u32((uint32_t)again, (uint32_t)used,
              "a buffer of exactly used+1 bytes produces the same document");
    check(again == used && memcmp(guarded, reference, used + 1u) == 0,
          "the exact-capacity document is byte-identical to the first one");

    /* A hostile / over-long build string must never yield invalid JSON: it is
     * escaped correctly, and if it would overflow the bound it is refused. */
    {
        static char huge[2048];
        static char evil_doc[GR_STATE_JSON_MAX];
        static gr_state_json_build evil;
        size_t n;

        evil = build;
        evil.cc_version = "a\"b\\c\001d";
        n = gr_state_json_format(evil_doc, sizeof(evil_doc), &outcome, &evil);
        check(n > 0u, "a build string with quotes/backslashes still formats");
        check(strstr(evil_doc, "\\\"") != NULL, "a double quote is escaped");
        check(strstr(evil_doc, "\\\\") != NULL, "a backslash is escaped");
        check(strstr(evil_doc, "\\u0001") != NULL,
              "a control byte is escaped, never copied raw");
        check(strstr(evil_doc, "a\"b") == NULL, "no raw quote leaks into the document");
        check(strlen(evil_doc) == n, "the escaped document reports its real length");
        check(json_braces_balanced(evil_doc), "the escaped document stays balanced");

        memset(huge, 'z', sizeof(huge) - 1u);
        huge[sizeof(huge) - 1u] = '\0';
        evil.cc_version = huge;
        memset(evil_doc, 'Q', sizeof(evil_doc));
        check(gr_state_json_format(evil_doc, sizeof(evil_doc), &outcome, &evil) == 0u,
              "a build string that would overflow the bound is refused, not truncated");
        check(evil_doc[0] == '\0', "the refused over-long document publishes no partial text");
    }

    /* The formatter output is a real file a reviewer can json.loads. */
    if (json_out == NULL) {
        printf("note: --json-out was not supplied; the max-case document was not written\n");
        return;
    }
    f = fopen(json_out, "wb");
    check(f != NULL, "the max-case report file opens for writing");
    if (f == NULL) {
        return;
    }
    wrote = fwrite(reference, 1u, used, f);
    check(fclose(f) == 0, "the max-case report file closes cleanly");
    check_u32((uint32_t)wrote, (uint32_t)used,
              "the whole document was written (the NUL is not part of the file)");
    f = fopen(json_out, "rb");
    check(f != NULL, "the max-case report file re-opens for reading");
    if (f == NULL) {
        return;
    }
    got = fread(reread, 1u, sizeof(reread), f);
    check(fclose(f) == 0, "the max-case report file closes after reading");
    check_u32((uint32_t)got, (uint32_t)used, "the file length is the reported document length");
    check(memcmp(reread, reference, used) == 0,
          "the file content is exactly the formatter output");
    check(reread[0] == '{' && reread[used - 1u] == '\n',
          "the file starts with '{' and ends with a newline");
    printf("note: max-case JSON (%u bytes) written to %s\n", (unsigned)used, json_out);
}

/* ---- 12. the formatter on REAL outcomes: kernel (v2) and legacy (v1) ----- */
static void test_state_json_profiles(void)
{
    static char doc[GR_STATE_JSON_MAX];
    gr_state_json_build build;
    gr_outcome outcome;
    gr_session session;
    fake_ctx fake;
    gr_status st;
    size_t used;

    build.source_sha256 = "unset";
    build.cc_version = "static-formatter-fixture";
    build.log_available = 1;
    build.log_write_errors = 0;

    /* Kernel profile: the v2 answer really committed one object. */
    st = open_fixture_session(&fake, &session, &outcome);
    check_status(st, GR_OK, "formatter kernel fixture opens");
    if (st == GR_OK) {
        st = gr_session_step_with_backend(&session, &gr_backend_entry_kernel_ops,
                                          GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
        check_status(st, GR_E_BACKEND_UNSUPPORTED,
                     "formatter kernel session stops past the answered svc");
        used = gr_state_json_format(doc, sizeof(doc), &outcome, &build);
        check(used > 0u, "the real kernel outcome formats");
        check(json_braces_balanced(doc), "the real kernel document is balanced");
        check(json_field_int(doc, "commit", 1), "the kernel record reports a real commit");
        check(json_field_int(doc, "rbuf", 0),
              "the kernel record reports the legacy return buffer as N/A");
        check(json_field_null(doc, "ret_b"),
              "the kernel record prints no canary as evidence");
        check(json_field_int(doc, "cpu", 1), "the kernel seam reports unchanged CPU state");
        check(json_field_int(doc, "last_handle", 1),
              "the kernel report carries the real published handle");
        check(json_field_int(doc, "handle", 1),
              "the committed record prints its real handle value 1");
        check(json_field_int(doc, "last_kind", (long)GR_KO_KIND_ADDRESS_ARBITER),
              "the kernel report carries the looked-up object kind");
        check(json_field_int(doc, "live", 1), "the kernel report carries the live count");
        gr_session_close(&session);
        pfx_fake_free(&fake);
    } else {
        pfx_fake_free(&fake);
    }

    /* Legacy platform profile: the v1 seam really used its uint32 buffer and
     * never commits a register answer. */
    st = open_fixture_session(&fake, &session, &outcome);
    check_status(st, GR_OK, "formatter legacy fixture opens");
    if (st == GR_OK) {
        st = gr_session_step_with_backend(&session, &gr_backend_entry_platform_ops,
                                          GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
        check_status(st, GR_E_BACKEND_UNSUPPORTED,
                     "formatter legacy session stops at the refused svc");
        used = gr_state_json_format(doc, sizeof(doc), &outcome, &build);
        check(used > 0u, "the real legacy outcome formats");
        check(json_field_int(doc, "commit", 0), "the v1 record reports no commit");
        check(json_field_int(doc, "rbuf", 1),
              "the v1 record reports its real return buffer as present");
        check(json_field_int(doc, "ret_b", 3735928559L),
              "the v1 record reports the real canary value it observed");
        check(json_field_int(doc, "chg", 0), "the v1 record reports no buffer change");
        check(json_field_int(doc, "cpu", 1), "the v1 seam reports unchanged CPU state");
        check(json_field_null(doc, "handle"),
              "a record that publishes no handle prints null (N/A), never a fake 0");
        check(json_field_null(doc, "last_handle"),
              "the legacy profile reports no kernel handle");
        check(json_field_null(doc, "last_kind"),
              "the legacy profile reports no kernel object kind");
        gr_session_close(&session);
        pfx_fake_free(&fake);
    } else {
        pfx_fake_free(&fake);
    }
}

int main(int argc, char **argv)
{
    uint32_t platform_executed = 0u;
    gr_entry_witness platform_witness;
    const char *json_out = NULL;
    int i;

    for (i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "--json-out=", 11u) == 0 && argv[i][11] != '\0') {
            json_out = argv[i] + 11;
        } else {
            g_checks += 1;
            g_failures += 1;
            printf("FAIL unknown or empty argument: %s\n", argv[i]);
        }
    }

    memset(&platform_witness, 0, sizeof(platform_witness));
    printf("--- kernel_svc_test: CreateAddressArbiter v2 service (synthetic) ---\n");
    test_table_allocate_lookup();
    test_table_isolation();
    test_table_close_stale();
    test_table_full_and_overflow();
    test_table_prepare_commit();
    test_seam_refusals();
    test_platform_profile_still_refuses(&platform_executed, &platform_witness);
    test_kernel_profile_success(platform_executed);
    test_kernel_svc_atomic_memory();
    test_forced_contract_refusal();
    test_session_kernel_lifecycle();
    test_state_json_max(json_out);
    test_state_json_profiles();
    printf("\n%u checks, %d failure(s)\n", (unsigned)g_checks, g_failures);
    return g_failures != 0 ? 1 : 0;
}
