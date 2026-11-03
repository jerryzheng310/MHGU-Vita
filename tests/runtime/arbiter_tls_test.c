/* Host fixture for the explicit opt-in "entry-a32-arbiter-tls" profile.
 *
 * WHAT THIS FILE DRIVES
 *   The SAME production code the Vita build runs: gr_session_open_with_specs_profiles()
 *   (explicit main-stack + per-session main-thread TLS profiles), the real
 *   gr_session_step_with_backend()/gr_session_close() lifecycle, the real guest map,
 *   the real dispatcher and the real gr_backend_entry_arbiter_tls_ops backend.  Only
 *   the three input assets are synthetic (the pinned lengths/digests of the user's
 *   own image are not in this repository), so nothing here runs the original image,
 *   a device, Unicorn or another project's interpreter.
 *
 * WHAT IT PROVES
 *   - the TLS profile replaces the SAME declared slot (0x1ff82000/0x200) with a
 *     session-owned 512-byte buffer: poison 0xC7, every word guest-UNKNOWN, real
 *     read+write backing, no second TLS region, 5 -> 6 backed while the declared
 *     count stays 7, and two sessions share the guest VA but never the host buffer;
 *   - the five pinned helper words (0x0012aae4 bl / 0x0012ab7c mrc TPIDRUR0 /
 *     0x0012ab80 ldr / 0x0012ab84 str / 0x0012ab88 bx lr) each retire exactly one
 *     slot, the MRC answers with the MAPPED region's own base VA, the store really
 *     commits through the guest map into DATA 0x00d3f578, and the run then stops
 *     honestly at the PC the real LR restored (0x0012aae8) without fetching it;
 *   - every refusal is atomic (registers, NZCV, memory, knownness, epochs, write
 *     counter, PUSH ledger and TLS/BSS/STACK contents unchanged, 0 slots);
 *   - the older profiles keep their exact previous stops and gain no TLS backing;
 *   - the three reporting fixes really hold: the witness re-reads the live DATA
 *     word (so the caller's store shows as 1, not the cached 0, and an unreadable
 *     word reports valid 0 / JSON null), guest_bss_complete is derived from real
 *     knownness (1 under an UNSUPPORTED stop, 0 while partial) with the state
 *     unchanged, and the step log lines are short enough that the BSS total is
 *     never truncated.
 */
#include "backend_entry_internal.h"
#include "runtime_run.h"
#include "state_json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* --- synthetic asset source (identical contract to the sibling fixtures) --- */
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

/* The read_full contract: addressed by path (no cursor), never invented bytes,
 * len 0 refused before dst is touched, a one-byte trailer is OVERLARGE and a short
 * file is TRUNCATED -- exactly what the production length gate expects. */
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
    if (index < 0) {
        return GR_E_ASSET_IO;
    }
    if (fake->data[index] == NULL) {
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

/* --- fixture layout (identical to the sibling fixtures) --- */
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

/* Prefix/wrapper/caller addresses the run really passes through. */
#define WRAPPER_LDR_PC 0x0012b118u
#define WRAPPER_STR_PC 0x0012B11Cu
#define WRAPPER_ADD_PC 0x0012b120u
#define WRAPPER_BX_PC 0x0012b124u
#define WRAPPER_NEXT_FN_PC 0x0012b128u
#define WRAPPER_PUSHED_SLOT 0x0FFFFFDCu
#define WRAPPER_OUT_SLOT 0x0FFFFFE0u
#define CALLER_AND_PC 0x0012aac4u
#define CALLER_CMP_PC 0x0012aac8u
#define CALLER_LDRGE_PC 0x0012aaccu
#define CALLER_STRGE_PC 0x0012aad0u
#define CALLER_POP_PC 0x0012aad4u
#define CALLER_LITERAL_PC 0x0012aad8u
#define CALLER_OTHER_ENTRY 0x0012aadcu
#define CALLER_SAVED_LR 0x0012aae4u
#define CALLER_SP_AFTER_POP 0x0FFFFFF0u
#define PUSHED_R4_SLOT 0x0FFFFFE4u
#define PUSHED_R5_SLOT 0x0FFFFFE8u
#define PUSHED_LR_SLOT 0x0FFFFFECu
#define GLOBAL_DATA_WORD 0x00D41058u

/* THE FIVE HELPER WORDS this profile adds (pinned originals). */
#define TLS_BL_PC 0x0012aae4u
#define TLS_MRC_PC 0x0012ab7cu
#define TLS_LDR_PC 0x0012ab80u
#define TLS_STR_PC 0x0012ab84u
#define TLS_BX_PC 0x0012ab88u
#define TLS_LITERAL_PC 0x0012ab8cu
#define TLS_LITERAL 0x00D3F574u
#define TLS_STORE_VA 0x00D3F578u /* literal + 4, the STR's own offset */
#define TLS_LR_AFTER_BL 0x0012aae8u
#define TLS_HELPER_END_PC 0x0012aae8u /* the BL link address: honest stop */

#define OLD_SUPPORTED_PC 0x00100000u /* a genuinely supported old dispatch point */
#define OLD_MRC_OTHER_CP15 0xee1d0f50u /* same MRC shape, opc2=2: NOT whitelisted */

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
    /* Prefix up to the real user-mode SVC */
    {0x00100008u, 0xeb0797b4u}, {0x002e5ee0u, 0xe92d4010u},
    {0x002e5ee4u, 0xebf912fcu}, {0x0012aadcu, 0xe92d4010u},
    {0x0012aae0u, 0xebffffeeu}, {0x0012aaa0u, 0xe92d4038u},
    {0x0012aaa4u, 0xe59f402cu}, {0x0012aaa8u, 0xe5940000u},
    {0x0012aaacu, 0xe3500000u}, {0x0012aab0u, 0x1a000007u},
    {0x0012aab4u, 0xe3a00000u}, {0x0012aab8u, 0xe58d0000u},
    {0x0012aabcu, 0xe1a0000du}, {0x0012aac0u, 0xeb000192u},
    {0x0012b110u, 0xe52d0004u}, {0x0012b114u, 0xef000021u},
    {CALLER_LITERAL_PC, 0x00d41058u},
    /* The four wrapper words */
    {WRAPPER_LDR_PC, 0xe59d2000u}, {WRAPPER_STR_PC, 0xe5821000u},
    {WRAPPER_ADD_PC, 0xe28dd004u}, {WRAPPER_BX_PC, 0xe12fff1eu},
    /* The next function's first word: present as data only, never executed. */
    {WRAPPER_NEXT_FN_PC, 0xe92d0073u},
    /* The five caller words */
    {CALLER_AND_PC, 0xe2000102u}, {CALLER_CMP_PC, 0xe3500000u},
    {CALLER_LDRGE_PC, 0xa59d0000u}, {CALLER_STRGE_PC, 0xa5840000u},
    {CALLER_POP_PC, 0xe8bd8038u},
    /* THE FIVE HELPER WORDS (this fixture's addition) */
    {TLS_BL_PC, 0xeb000024u}, {TLS_MRC_PC, 0xee1d0f70u},
    {TLS_LDR_PC, 0xe59f1004u}, {TLS_STR_PC, 0xe5810004u},
    {TLS_BX_PC, 0xe12fff1eu},
    {TLS_LITERAL_PC, TLS_LITERAL},
    /* 0x0012aae8 (the helper's restored PC) is deliberately left as zero: the stage
     * must stop there without fetching anything. */
};

static void pfx_fake_init(fake_ctx *fake, uint32_t patch_va, uint32_t patch_word)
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
    /* Data word 0x00D41058 stays 0 (calloc), the pinned initial value. */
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

/* Opens the synthetic image with the explicit profiles the caller selects. */
static gr_status open_fixture(fake_ctx *fake, uint8_t stack_profile, uint8_t tls_profile,
                              uint32_t patch_va, uint32_t patch_word, gr_session *session,
                              gr_outcome *outcome)
{
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];

    pfx_fake_init(fake, patch_va, patch_word);
    pfx_fill_specs(specs, fake, hex);
    fake_source(&source, fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(outcome);
    memset(session, 0, sizeof(*session));
    return gr_session_open_with_specs_profiles(session, &config, &source, specs, NULL, outcome,
                                               stack_profile, tls_profile);
}

/* --- owned-memory snapshot (DATA/BSS/STACK/TLS: bytes, knownness, epochs) --- */
#define SNAP_MAX_REGIONS 4u
#define SNAP_MAX_DIFF 8u

typedef struct {
    const gr_region *reg;
    uint8_t *raw;
    size_t raw_len;
    uint8_t *known;
    size_t known_len;
    uint32_t *epoch;
    size_t epoch_len;
} mem_snap;

static uint32_t snap_collect(mem_snap *snap, const gr_map *map)
{
    size_t i;
    uint32_t n = 0u;

    for (i = 0u; i < map->count; ++i) {
        const gr_region *r = &map->regions[i];

        if (r->kind != GR_REGION_DATA && r->kind != GR_REGION_BSS &&
            r->kind != GR_REGION_STACK && r->kind != GR_REGION_TLS) {
            continue;
        }
        if (n >= SNAP_MAX_REGIONS) {
            return SNAP_MAX_REGIONS + 1u;
        }
        memset(&snap[n], 0, sizeof(snap[n]));
        snap[n].reg = r;
        n += 1u;
    }
    return n;
}

/* The copies are real copies: later guest stores must not change a snapshot. */
static int snap_take(mem_snap *snap, const gr_map *map, uint32_t *out_count)
{
    uint32_t n = snap_collect(snap, map);
    uint32_t i;

    *out_count = 0u;
    if (n > SNAP_MAX_REGIONS) {
        return 0;
    }
    for (i = 0u; i < n; ++i) {
        const gr_region *r = snap[i].reg;

        if (r->whost == NULL || r->len == 0u) {
            return 0;
        }
        snap[i].raw_len = (size_t)r->len;
        snap[i].raw = (uint8_t *)malloc(snap[i].raw_len);
        if (snap[i].raw == NULL) {
            return 0;
        }
        memcpy(snap[i].raw, r->whost, snap[i].raw_len);
        if (r->known_mode != (uint8_t)GR_KNOWN_TRACKED) {
            continue;
        }
        if (r->known == NULL || r->granule == 0u || (r->len % r->granule) != 0u) {
            return 0;
        }
        snap[i].known_len = (size_t)(r->len / r->granule);
        snap[i].known = (uint8_t *)malloc(snap[i].known_len);
        if (snap[i].known == NULL) {
            return 0;
        }
        memcpy(snap[i].known, r->known, snap[i].known_len);
        if (r->epoch != NULL) {
            snap[i].epoch_len = snap[i].known_len * sizeof(uint32_t);
            snap[i].epoch = (uint32_t *)malloc(snap[i].epoch_len);
            if (snap[i].epoch == NULL) {
                return 0;
            }
            memcpy(snap[i].epoch, r->epoch, snap[i].epoch_len);
        }
    }
    *out_count = n;
    return 1;
}

static void snap_free(mem_snap *snap, uint32_t n)
{
    uint32_t i;

    for (i = 0u; i < n; ++i) {
        free(snap[i].raw);
        free(snap[i].known);
        free(snap[i].epoch);
        snap[i].raw = NULL;
        snap[i].known = NULL;
        snap[i].epoch = NULL;
    }
}

/* Differing word addresses per identity kind; returns the TRUE count (recording
 * bounded to `cap`). */
static uint32_t snap_diff_raw(const mem_snap *s, uint32_t *vas, uint32_t cap)
{
    const gr_region *r = s->reg;
    uint32_t words = r->len / 4u;
    uint32_t i;
    uint32_t count = 0u;

    for (i = 0u; i < words; ++i) {
        if (memcmp(s->raw + 4u * (size_t)i, r->whost + 4u * (size_t)i, 4u) != 0) {
            if (count < cap) {
                vas[count] = r->va + 4u * i;
            }
            count += 1u;
        }
    }
    return count;
}

static uint32_t snap_diff_known(const mem_snap *s, uint32_t *vas, uint32_t cap)
{
    const gr_region *r = s->reg;
    uint32_t i;
    uint32_t count = 0u;

    if (s->known == NULL || r->known == NULL || r->granule == 0u) {
        return 0u;
    }
    for (i = 0u; (size_t)i < s->known_len; ++i) {
        if (s->known[i] != r->known[i]) {
            if (count < cap) {
                vas[count] = r->va + i * r->granule;
            }
            count += 1u;
        }
    }
    return count;
}

static uint32_t snap_diff_epoch(const mem_snap *s, uint32_t *vas, uint32_t cap)
{
    const gr_region *r = s->reg;
    uint32_t i;
    uint32_t count = 0u;

    if (s->epoch == NULL || r->epoch == NULL || r->granule == 0u) {
        return 0u;
    }
    for (i = 0u; (size_t)i < s->known_len; ++i) {
        if (s->epoch[i] != r->epoch[i]) {
            if (count < cap) {
                vas[count] = r->va + i * r->granule;
            }
            count += 1u;
        }
    }
    return count;
}

/* --- one TLS-profile backend bound to an open fixture session --- */
typedef struct {
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    void *self; /* set only when the fixture initialises the backend itself */
} tls_fixture;

static int tls_open(tls_fixture *f, uint8_t tls_profile)
{
    char why[256];

    memset(f, 0, sizeof(*f));
    if (open_fixture(&f->fake, GR_STACK_PROFILE_CTR_MAIN, tls_profile, 0u, 0u, &f->session,
                     &f->outcome) != GR_OK) {
        return 0;
    }
    why[0] = '\0';
    if (gr_backend_entry_arbiter_tls_init(&f->self, &f->session.map, NULL, why,
                                          sizeof(why)) != GR_OK) {
        gr_session_close(&f->session);
        pfx_fake_free(&f->fake);
        return 0;
    }
    return 1;
}

static void tls_close(tls_fixture *f)
{
    if (f->self != NULL) {
        gr_backend_entry_arbiter_tls_ops.fini(f->self); /* fini exactly once */
        f->self = NULL;
    }
    gr_session_close(&f->session);
    pfx_fake_free(&f->fake);
}

static gr_status tls_witness(tls_fixture *f, gr_entry_witness *w)
{
    memset(w, 0, sizeof(*w));
    return gr_backend_entry_witness(f->self, w);
}

/* Steps once from the backend's own PC with the given budget. */
static gr_status tls_step(tls_fixture *f, uint32_t budget, uint32_t *executed)
{
    gr_entry_witness w;
    uint32_t pc = 0u;
    char why[256];

    *executed = 0u;
    if (tls_witness(f, &w) != GR_OK) {
        return GR_E_INVALID_ARG;
    }
    pc = w.pc;
    return gr_backend_entry_arbiter_tls_ops.step(f->self, budget, executed, &pc, why,
                                                 sizeof(why));
}

/* Runs the pinned budget that stops exactly at the svc. */
static int tls_to_svc(tls_fixture *f, uint32_t *executed)
{
    gr_entry_witness w;

    if (tls_step(f, PFX_STEPS_TO_SVC, executed) != GR_E_BACKEND_BUDGET) {
        return 0;
    }
    if (tls_witness(f, &w) != GR_OK) {
        return 0;
    }
    return w.pc == GR_ENTRY_PLATFORM_SVC_PC;
}

/* svc (1) + four wrapper words, then the five caller words: with the TLS profile
 * the fifth caller word is a normal commit, so this stops at the helper entry. */
static int tls_to_helper_entry(tls_fixture *f, uint32_t *executed)
{
    gr_entry_witness w;

    if (!tls_to_svc(f, executed)) {
        return 0;
    }
    if (tls_step(f, 1u, executed) != GR_E_BACKEND_BUDGET) {
        return 0;
    }
    if (tls_step(f, 4u, executed) != GR_E_BACKEND_BUDGET) {
        return 0;
    }
    if (tls_step(f, 5u, executed) != GR_E_BACKEND_BUDGET) {
        return 0;
    }
    if (tls_witness(f, &w) != GR_OK) {
        return 0;
    }
    return w.pc == TLS_BL_PC && w.caller_steps == 5u && w.tls_steps == 0u &&
           w.wrapper_steps == 4u;
}

/* --- fault-injection helpers (the fixture is allowed to lie; the model may not) --- */
static entry_backend *be(tls_fixture *f)
{
    return (entry_backend *)f->self;
}

static int set_reg(tls_fixture *f, uint32_t index, uint32_t value)
{
    entry_backend *b = be(f);

    if (b == NULL || index >= 15u) {
        return 0;
    }
    b->r[index] = value;
    b->r_known_mask |= (1u << index);
    return 1;
}

static int clear_reg_known(tls_fixture *f, uint32_t index)
{
    entry_backend *b = be(f);

    if (b == NULL || index >= 16u) {
        return 0;
    }
    b->r_known_mask &= ~(1u << index);
    return 1;
}

static int set_pc(tls_fixture *f, uint32_t pc)
{
    entry_backend *b = be(f);

    if (b == NULL) {
        return 0;
    }
    b->pc = pc;
    b->r[15] = pc;
    return 1;
}

/* Rewrites the MAPPED copy of one code word (fault injection on the guest image;
 * only the test may do this, and the model must then refuse). */
static int patch_mapped_word(tls_fixture *f, uint32_t va, uint32_t word)
{
    if (f->session.code.data == NULL || va < GR_CODE_VA ||
        va - GR_CODE_VA + 4u > f->session.code.len) {
        return 0;
    }
    put32(f->session.code.data + (va - GR_CODE_VA), word);
    return 1;
}

static uint32_t raw_word(tls_fixture *f, uint32_t va)
{
    uint8_t *span = NULL;

    if (gr_map_span_writable(&f->session.map, va, 4u, &span) != GR_OK || span == NULL) {
        return 0u;
    }
    return (uint32_t)span[0] | ((uint32_t)span[1] << 8) | ((uint32_t)span[2] << 16) |
           ((uint32_t)span[3] << 24);
}

/* The mapped TLS region of a session, or NULL. */
static const gr_region *session_tls_region(const gr_session *session)
{
    size_t i;

    for (i = 0u; i < session->map.count; ++i) {
        if (session->map.regions[i].kind == GR_REGION_TLS) {
            return &session->map.regions[i];
        }
    }
    return NULL;
}

/* --- log capture (the production gr_log seam) --- */
#define CAPTURE_MAX_LINES 128u

typedef struct {
    char lines[CAPTURE_MAX_LINES][GR_LOG_LINE_MAX];
    unsigned count;
    unsigned truncated;
} log_capture;

static log_capture g_capture;

static void capture_line(void *ctx, const char *line)
{
    log_capture *cap = (log_capture *)ctx;

    if (cap == NULL || line == NULL) {
        return;
    }
    if (cap->count >= CAPTURE_MAX_LINES) {
        cap->truncated += 1u;
        return;
    }
    (void)snprintf(cap->lines[cap->count], GR_LOG_LINE_MAX, "%s", line);
    cap->count += 1u;
}

static const gr_log *capture_log(void)
{
    static gr_log log;

    memset(&g_capture, 0, sizeof(g_capture));
    log.fn = capture_line;
    log.ctx = &g_capture;
    return &log;
}

/* Index of the first captured line containing `needle`, or -1. */
static int capture_find(const char *needle)
{
    unsigned i;

    for (i = 0u; i < g_capture.count; ++i) {
        if (strstr(g_capture.lines[i], needle) != NULL) {
            return (int)i;
        }
    }
    return -1;
}

/* =====================================================================
 * 1. Profile identity + the session-owned TLS backing
 * ===================================================================== */
static void test_profile_identity_and_tls_backing(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_entry_witness w;
    const gr_region *tls;
    uint32_t value = 0u;
    uint32_t known = 0u;
    uint32_t total = 0u;
    uint32_t i;
    int all_poison = 1;
    int all_unknown = 1;

    check(strcmp(gr_backend_entry_arbiter_tls_ops.name, GR_ENTRY_ARBITER_TLS_BACKEND_NAME) == 0,
          "tls ops carries the tls backend identity");
    check(strcmp(GR_ENTRY_ARBITER_TLS_BACKEND_NAME, GR_ENTRY_ARBITER_CALLER_BACKEND_NAME) != 0,
          "tls identity is distinct from the caller identity");
    check(strcmp(GR_ENTRY_ARBITER_TLS_BACKEND_NAME, GR_ENTRY_ARBITER_WRAPPER_BACKEND_NAME) != 0,
          "tls identity is distinct from the wrapper identity");
    check(gr_backend_entry_arbiter_tls_ops.init != gr_backend_entry_arbiter_caller_ops.init,
          "tls profile has its own factory (explicit opt-in)");
    check(gr_backend_entry_arbiter_tls_ops.step == gr_backend_entry_arbiter_caller_ops.step,
          "tls profile shares the bounded step loop");
    check(gr_backend_entry_arbiter_tls_ops.fini != NULL, "tls ops has a fini entry");

    memset(&w, 0, sizeof(w));
    check_status(gr_backend_entry_witness(NULL, &w), GR_E_INVALID_ARG,
                 "a NULL backend self yields no witness");

    check_status(open_fixture(&fake, GR_STACK_PROFILE_CTR_MAIN, GR_TLS_PROFILE_CTR_MAIN, 0u, 0u,
                              &session, &outcome),
                 GR_OK, "tls-profile session opens");
    /* The declared slot is REPLACED, not added: 6 backed of the same 7 declared. */
    check_u32((uint32_t)session.map.count, 7u, "the TLS profile keeps 7 declared regions");
    check_u32(outcome.mapped_regions, 6u, "the TLS profile has 6 backed regions");
    check(session.tls != NULL, "the session owns a TLS buffer");
    check_u32(session.tls_len, GR_TLS_SLOT_LEN, "the TLS buffer is the pinned 512 bytes");
    tls = session_tls_region(&session);
    check(tls != NULL, "exactly one TLS region is registered");
    if (tls != NULL) {
        check_u32(tls->va, GR_TLS_SLOT_VA, "the TLS region is the pinned TLS slot VA");
        check_u32(tls->len, GR_TLS_SLOT_LEN, "the TLS region is the pinned TLS slot length");
        check(tls->host == session.tls, "the TLS region is backed by the session's own buffer");
        check(tls->whost == session.tls, "the TLS region is writable through that buffer");
        check_u32((uint32_t)tls->known_mode, (uint32_t)GR_KNOWN_TRACKED,
                  "the TLS region has tracked knownness");
        for (i = 0u; i < GR_TLS_SLOT_LEN; ++i) {
            if (tls->host[i] != 0xC7u) {
                all_poison = 0;
            }
        }
        check(all_poison, "every TLS byte is the host poison 0xC7 (nothing pre-zeroed)");
        check_u32(tls->known[0], 0u, "the first TLS word is guest-UNKNOWN");
        for (i = 0u; (size_t)i < tls->len / tls->granule; ++i) {
            if (tls->known[i] != 0u) {
                all_unknown = 0;
            }
        }
        check(all_unknown, "no TLS word is claimed guest-known");
    }
    check_status(gr_map_known_span(&session.map, GR_TLS_SLOT_VA, GR_TLS_SLOT_LEN, &known, &total),
                 GR_OK, "TLS knownness is modelled");
    check_u32(known, 0u, "0 known TLS words");
    check_u32(total, 128u, "128 TLS words");
    /* A calloc-style zero must not read as a known zero: the content is unknown. */
    check_status(gr_map_read_u32(&session.map, GR_TLS_SLOT_VA, &value), GR_E_MAP_UNKNOWN,
                 "TLS content reads fail closed while the words are unknown");

    /* A NULL output slot is a real argument error: the initialiser must refuse it
     * before it allocates anything.  Passing the ADDRESS of a NULL pointer is NOT
     * that case -- it is a legitimate non-NULL slot, so the accepted call is kept
     * as its own positive case and released here instead of being mislabelled as
     * a refusal (which also left an un-owned backend behind). */
    check_status(gr_backend_entry_arbiter_tls_init(NULL, &session.map, NULL, NULL, 0u),
                 GR_E_INVALID_ARG, "a NULL self slot is refused");
    {
        void *live_self = NULL;
        char why[128];

        why[0] = '\0';
        check_status(gr_backend_entry_arbiter_tls_init(&live_self, &session.map, NULL, why,
                                                      sizeof(why)),
                     GR_OK, "a real self slot still publishes one backend");
        check(live_self != NULL, "the accepted init publishes the backend");
        if (live_self != NULL) {
            gr_backend_entry_arbiter_tls_ops.fini(live_self); /* fini exactly once */
        }
    }
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* =====================================================================
 * 2. Init refusals: missing backing / wrong profile / duplicate TLS / pin / owner
 * ===================================================================== */
static void test_tls_init_refusals(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    void *self = NULL;
    char why[256];
    gr_status st;

    /* (a) NONE profile: the slot is declared-only, so the profile cannot exist. */
    check_status(open_fixture(&fake, GR_STACK_PROFILE_CTR_MAIN, GR_TLS_PROFILE_NONE, 0u, 0u,
                              &session, &outcome),
                 GR_OK, "declared-only TLS session opens");
    check(session.tls == NULL, "the NONE profile allocates no TLS buffer");
    {
        const gr_region *tls = session_tls_region(&session);

        check(tls != NULL && tls->host == NULL && tls->whost == NULL,
              "the NONE profile keeps the TLS slot declared and unbacked");
    }
    why[0] = '\0';
    self = NULL;
    st = gr_backend_entry_arbiter_tls_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_E_BACKEND_PIN_MISMATCH,
                 "a declared-only TLS slot is refused (no fabricated TPIDRUR0)");
    check(self == NULL, "a refused init publishes no backend");
    check(why[0] != '\0', "the refusal carries a real reason");
    gr_session_close(&session);
    pfx_fake_free(&fake);

    /* (b) duplicate TLS regions are ambiguous, never "pick one". */
    check_status(open_fixture(&fake, GR_STACK_PROFILE_CTR_MAIN, GR_TLS_PROFILE_CTR_MAIN, 0u, 0u,
                              &session, &outcome),
                 GR_OK, "tls-profile session opens for the duplicate test");
    check_status(gr_map_add(&session.map, "tls-dup", GR_REGION_TLS, GR_TLS_SLOT_VA + 0x2000u,
                            GR_TLS_SLOT_LEN, NULL),
                 GR_OK, "a second (declared) TLS range is registered");
    why[0] = '\0';
    self = NULL;
    check_status(gr_backend_entry_arbiter_tls_init(&self, &session.map, NULL, why, sizeof(why)),
                 GR_E_BACKEND_PIN_MISMATCH, "two TLS regions are refused as ambiguous");
    check(self == NULL, "the duplicate-TLS refusal publishes no backend");
    gr_session_close(&session);
    pfx_fake_free(&fake);

    /* (c) a changed helper word is a pin mismatch at init, before any guest state
     * can move -- here the MRC's own CP15 field (opc2=2 is NOT whitelisted). */
    check_status(open_fixture(&fake, GR_STACK_PROFILE_CTR_MAIN, GR_TLS_PROFILE_CTR_MAIN, TLS_MRC_PC,
                              OLD_MRC_OTHER_CP15, &session, &outcome),
                 GR_OK, "a session over a patched helper word still opens");
    why[0] = '\0';
    self = NULL;
    check_status(gr_backend_entry_arbiter_tls_init(&self, &session.map, NULL, why, sizeof(why)),
                 GR_E_BACKEND_PIN_MISMATCH,
                 "another CP15 field than TPIDRUR0 is refused at init");
    check(self == NULL, "the pin-mismatch refusal publishes no backend");
    gr_session_close(&session);
    pfx_fake_free(&fake);

    /* (d) owner not alive: once the session is closed its map no longer carries a
     * TLS region, so the profile is refused instead of reusing freed storage. */
    check_status(open_fixture(&fake, GR_STACK_PROFILE_CTR_MAIN, GR_TLS_PROFILE_CTR_MAIN, 0u, 0u,
                              &session, &outcome),
                 GR_OK, "tls-profile session opens for the owner test");
    gr_session_close(&session);
    check(session.tls == NULL, "closing the session releases its TLS buffer");
    check_u32((uint32_t)session.map.count, 0u, "the closed session's map is empty");
    why[0] = '\0';
    self = NULL;
    check_status(gr_backend_entry_arbiter_tls_init(&self, &session.map, NULL, why, sizeof(why)),
                 GR_E_BACKEND_PIN_MISMATCH,
                 "the profile is refused once its owning session is gone");
    check(self == NULL, "the dead-owner refusal publishes no backend");
    pfx_fake_free(&fake);
}

/* =====================================================================
 * 3. Older profiles unchanged + the CALLER baseline is measured, not assumed
 * ===================================================================== */
static uint32_t g_caller_writes;
static uint32_t g_caller_steps = 1u;

static void test_existing_profiles_unchanged(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_entry_witness w;

    check_status(open_fixture(&fake, GR_STACK_PROFILE_CTR_MAIN, GR_TLS_PROFILE_NONE, 0u, 0u,
                              &session, &outcome),
                 GR_OK, "caller baseline session opens");
    check_u32(outcome.mapped_regions, 5u, "the none profile keeps 5 backed regions");
    check_u32((uint32_t)session.map.count, 7u, "the none profile keeps 7 declared regions");
    check_status(gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_caller_ops,
                                              PFX_STEPS_TO_SVC, &outcome, NULL),
                 GR_E_BACKEND_BUDGET, "caller baseline stops at the svc");
    check_status(gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_caller_ops,
                                              GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL),
                 GR_E_BACKEND_UNSUPPORTED, "the caller profile still stops honestly");
    /* 5 caller words, hard stop: the helper entry is NOT executed. */
    check_u32(outcome.guest_pc, TLS_BL_PC, "the caller profile still stops at 0x0012aae4");
    check_u32(outcome.instructions_executed, 10u, "caller: svc + four wrapper + five caller slots");
    check_u32(outcome.guest_semantic_steps, PFX_STEPS_TO_SVC + 10u, "caller cumulative steps");
    check(outcome.guest_bss_complete == 1,
          "report: a fully written BSS is complete even under an UNSUPPORTED stop");
    check(outcome.state == GR_STATE_BACKEND_UNSUPPORTED,
          "report: the state stays UNSUPPORTED (not game_complete)");
    memset(&w, 0, sizeof(w));
    check_status(gr_backend_entry_witness(session.backend_self, &w), GR_OK, "caller witness");
    check_u32((uint32_t)w.tls_profile, 0u, "the caller profile has no TLS stage");
    check_u32((uint32_t)w.tls_steps, 0u, "the caller profile executed no helper word");
    check_u32(w.tls_store_va, 0u, "the caller profile publishes no TLS store receipt");
    g_caller_writes = outcome.guest_memory_writes;
    g_caller_steps = outcome.guest_semantic_steps;
    check(g_caller_writes > 117000u, "the BSS fill really wrote its words");
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* =====================================================================
 * 4. Per-word execution: one slot each, receipts, and no re-entry afterwards
 * ===================================================================== */
static void test_tls_per_word(void)
{
    tls_fixture f;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t value = 0u;
    uint8_t known = 0u;
    uint32_t writes_before;

    check(g_caller_writes > 0u, "the caller baseline was measured before this test");
    if (!tls_open(&f, GR_TLS_PROFILE_CTR_MAIN)) {
        check(0, "tls fixture opens");
        return;
    }
    if (!tls_to_helper_entry(&f, &executed)) {
        check(0, "run reaches the helper entry with the earlier stages complete");
        tls_close(&f);
        return;
    }
    check_u32(executed, 5u, "the caller stage's fifth word retires as a normal slot");
    memset(&w, 0, sizeof(w));
    check_status(tls_witness(&f, &w), GR_OK, "witness readable at the helper entry");
    check_u32(w.pc, TLS_BL_PC, "the helper stage opens at 0x0012aae4");
    check_u32((uint32_t)w.tls_profile, 1u, "witness says the TLS profile is active");
    check_u32(w.bss_words_known, w.bss_words, "the BSS is fully known before the helper");
    writes_before = w.memory_writes;

    /* word 1: bl 0x0012ab7c */
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "helper word 1 (bl) retires");
    check_u32(executed, 1u, "word 1 is exactly one slot");
    check_status(tls_witness(&f, &w), GR_OK, "witness after word 1");
    check_u32(w.pc, TLS_MRC_PC, "bl enters the pinned MRC");
    check((w.r_known_mask & (1u << 14)) != 0u, "bl established the real LR");
    check_u32(w.r[14], TLS_LR_AFTER_BL, "the link address is pc+4 (0x0012aae8)");
    check_u32((uint32_t)w.tls_steps, 1u, "one helper word retired");
    check_u32((uint32_t)w.tls_mrc_valid, 0u, "no TPIDRUR0 read yet");

    /* word 2: mrc p15,0,r0,c13,c0,3 */
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "helper word 2 (mrc) retires");
    check_status(tls_witness(&f, &w), GR_OK, "witness after word 2");
    check_u32(w.pc, TLS_LDR_PC, "mrc falls through to the literal load");
    check((w.r_known_mask & (1u << 0)) != 0u, "r0 is guest-known after the TPIDRUR0 read");
    check_u32(w.r[0], GR_TLS_SLOT_VA, "r0 is the mapped TLS region's own base VA");
    check_u32((uint32_t)w.tls_mrc_valid, 1u, "the TPIDRUR0 read is receipted");
    check_u32(w.tls_va, GR_TLS_SLOT_VA, "the receipt carries the mapped TLS base");
    check_u32(w.tls_len, GR_TLS_SLOT_LEN, "the receipt carries the mapped TLS length");
    check_u32(w.memory_writes, writes_before, "the mrc performs no guest write");

    /* word 3: ldr r1,[pc,#4] */
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "helper word 3 (ldr) retires");
    check_status(tls_witness(&f, &w), GR_OK, "witness after word 3");
    check_u32(w.pc, TLS_STR_PC, "ldr falls through to the store");
    check((w.r_known_mask & (1u << 1)) != 0u, "r1 is guest-known");
    check_u32(w.r[1], TLS_LITERAL, "r1 is the literal the map really holds");
    check_u32((uint32_t)w.tls_ldr_valid, 1u, "the literal read is receipted");
    check_u32(w.tls_literal_va, TLS_LITERAL_PC, "the receipt names the literal slot");
    check_u32(w.tls_literal_value, TLS_LITERAL, "the receipt carries the literal value");
    check_u32(w.memory_writes, writes_before, "the ldr performs no guest write");

    /* word 4: str r0,[r1,#4] */
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "helper word 4 (str) retires");
    check_status(tls_witness(&f, &w), GR_OK, "witness after word 4");
    check_u32(w.pc, TLS_BX_PC, "str falls through to the bx");
    check_u32((uint32_t)w.tls_str_valid, 1u, "the DATA store is receipted");
    check_u32(w.tls_store_va, TLS_STORE_VA, "the store went to literal+4");
    check_u32(w.tls_store_value, GR_TLS_SLOT_VA, "the stored word is the mapped TLS base");
    check_u32((uint32_t)w.tls_store_epoch_valid, 0u,
              "the all-known DATA copy carries no epoch identity (0 is not a claim)");
    check_u32(w.memory_writes, writes_before + 1u, "exactly one real guest write happened");
    check_status(gr_map_read_u32(&f.session.map, TLS_STORE_VA, &value), GR_OK,
                 "the DATA word reads back");
    check_u32(value, GR_TLS_SLOT_VA, "the DATA word really holds the TLS base VA");
    check_status(gr_map_known_word(&f.session.map, TLS_STORE_VA, &known), GR_OK,
                 "the DATA word's knownness is modelled");
    check_u32(known, 1u, "the store left the DATA word guest-known");
    check_u32(raw_word(&f, TLS_STORE_VA), GR_TLS_SLOT_VA, "the raw DATA bytes agree");

    /* word 5: bx lr -> committed, then an honest stop at the real LR */
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "helper word 5 (bx) commits and the stage stops honestly");
    check_status(tls_witness(&f, &w), GR_OK, "witness after word 5");
    check_u32(w.pc, TLS_HELPER_END_PC, "PC is the real LR target 0x0012aae8");
    check_u32((uint32_t)w.tls_steps, 5u, "all five helper words retired");
    check_u32((uint32_t)w.tls_bx_valid, 1u, "the bx is receipted");
    check_u32(w.tls_bx_pc, TLS_HELPER_END_PC, "the bx receipt carries the real LR PC");
    check_u32(w.memory_writes, writes_before + 1u, "the bx performs no further write");
    check_u32(w.r[13], CALLER_SP_AFTER_POP, "the helper does not move SP");

    /* Re-step: 0 slots, nothing fetched, nothing written. */
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "a repeated step after the stage stops unsupported");
    check_u32(executed, 0u, "the repeated step consumes no slot");
    check_status(tls_witness(&f, &w), GR_OK, "witness after the repeated step");
    check_u32((uint32_t)w.tls_steps, 5u, "no sixth word executed");
    check_u32(w.memory_writes, writes_before + 1u, "no sixth write happened");

    tls_close(&f);
}

/* =====================================================================
 * 5. Whole-stage run: GPR/NZCV/memory protection and exact deltas
 * ===================================================================== */
static void test_tls_full_run(void)
{
    tls_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    mem_snap snap_before[SNAP_MAX_REGIONS];
    mem_snap snap_after[SNAP_MAX_REGIONS];
    uint32_t n_before = 0u;
    uint32_t n_after = 0u;
    uint32_t vas[SNAP_MAX_DIFF] = {0u};
    uint32_t executed = 0u;
    uint32_t i;

    if (!tls_open(&f, GR_TLS_PROFILE_CTR_MAIN)) {
        check(0, "tls fixture opens");
        return;
    }
    if (!tls_to_helper_entry(&f, &executed)) {
        check(0, "run reaches the helper entry");
        tls_close(&f);
        return;
    }
    check_status(tls_witness(&f, &before), GR_OK, "witness before the helper stage");
    if (!snap_take(snap_before, &f.session.map, &n_before)) {
        check(0, "snapshot before the helper stage");
        tls_close(&f);
        return;
    }

    /* Five words, one step call. */
    check_status(tls_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the five helper words run in one step call and stop honestly");
    check_u32(executed, 5u, "exactly five slots for the five helper words");
    check_status(tls_witness(&f, &after), GR_OK, "witness after the helper stage");
    check_u32((uint32_t)after.tls_steps, 5u, "all five helper words retired");
    check_u32(after.pc, TLS_HELPER_END_PC, "the run stopped at the real LR PC");
    check_u32(after.memory_writes, before.memory_writes + 1u, "exactly one new guest write");
    check_u32(after.semantic_steps, before.semantic_steps + 5u, "exactly five new slots");

    /* GPR protection: only r0 (mrc), r1 (ldr) and lr (bl) may change. */
    for (i = 0u; i < 16u; ++i) {
        if (i == 0u || i == 1u || i == 14u) {
            continue;
        }
        if (after.r[i] != before.r[i]) {
            check(0, "a register the helper must not touch changed");
            break;
        }
    }
    check(i == 16u, "every other register is bit-identical");
    check_u32(after.r[0], GR_TLS_SLOT_VA, "r0 holds the mapped TLS base VA");
    check_u32(after.r[1], TLS_LITERAL, "r1 holds the literal");
    check_u32(after.r[14], TLS_HELPER_END_PC, "lr holds the helper's link address");
    check_u32(after.r_known_mask, before.r_known_mask,
              "the helper changes no register's knownness (r0/r1/lr were already known)");
    check_u32(after.cpsr_nzcv, before.cpsr_nzcv, "NZCV is untouched by the helper words");
    check_u32((uint32_t)after.cpsr_known, (uint32_t)before.cpsr_known,
              "NZCV knownness is untouched");

    /* Memory protection, per owned region (raw bytes, knownness, epochs). */
    if (!snap_take(snap_after, &f.session.map, &n_after) || n_after != n_before) {
        check(0, "snapshot after the helper stage");
        snap_free(snap_before, n_before);
        tls_close(&f);
        return;
    }
    /* The snap_*_diff() helpers compare their SAVED copy against the LIVE region,
     * so the reference must be the BEFORE snapshot: passing the copy that was just
     * taken (snap_after) compares live bytes with live bytes and would report an
     * empty delta for every region no matter what the stage wrote. */
    for (i = 0u; i < n_after; ++i) {
        uint32_t raw_diff = snap_diff_raw(&snap_before[i], vas, SNAP_MAX_DIFF);

        if (snap_before[i].reg->kind == GR_REGION_DATA) {
            check_u32(raw_diff, 1u, "DATA: exactly one word changed");
            check_u32(vas[0], TLS_STORE_VA, "DATA: the changed word is 0x00d3f578");
        } else {
            check_u32(raw_diff, 0u, "BSS/STACK/TLS: no byte changed");
        }
        check_u32(snap_diff_known(&snap_before[i], vas, SNAP_MAX_DIFF), 0u,
                  "no knownness bit changed");
        check_u32(snap_diff_epoch(&snap_before[i], vas, SNAP_MAX_DIFF), 0u,
                  "no write epoch changed");
    }
    /* The TLS content is still the poison, still unknown: this stage reads none. */
    {
        const gr_region *tls = session_tls_region(&f.session);
        uint32_t not_poison = 0u;

        check(tls != NULL, "the TLS region is still registered");
        if (tls != NULL) {
            for (i = 0u; i < tls->len; ++i) {
                if (tls->host[i] != 0xC7u) {
                    not_poison += 1u;
                }
            }
            check_u32(not_poison, 0u, "the TLS content is untouched poison");
        }
    }
    snap_free(snap_before, n_before);
    snap_free(snap_after, n_after);
    tls_close(&f);
}

/* =====================================================================
 * 6. Refusals are atomic (store pointer, pin, LR legality, Thumb)
 * ===================================================================== */
static void test_tls_refusals_atomic(void)
{
    tls_fixture f;
    gr_entry_witness w;
    gr_entry_witness prev;
    uint32_t executed = 0u;

    if (!tls_open(&f, GR_TLS_PROFILE_CTR_MAIN)) {
        check(0, "tls fixture opens");
        return;
    }
    if (!tls_to_helper_entry(&f, &executed)) {
        check(0, "run reaches the helper entry");
        tls_close(&f);
        return;
    }
    /* Execute bl, mrc, ldr so the store is next. */
    check_status(tls_step(&f, 3u, &executed), GR_E_BACKEND_BUDGET, "bl+mrc+ldr retire");
    check_status(tls_witness(&f, &prev), GR_OK, "witness before the store refusals");

    /* (a) pointer into the TLS region: backed and writable, but NOT owned DATA. */
    check(set_reg(&f, 1u, GR_TLS_SLOT_VA - 4u) == 1, "fault injection: r1 -> TLS region");
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a store into the TLS region is refused (not owned DATA)");
    check_u32(executed, 0u, "the refused store consumes no slot");
    check_status(tls_witness(&f, &w), GR_OK, "witness after the refused store");
    check_u32(w.pc, prev.pc, "the refused store does not move PC");
    check_u32(w.memory_writes, prev.memory_writes, "the refused store writes nothing");
    check_u32((uint32_t)w.tls_str_valid, 0u, "the refused store publishes no receipt");
    check_u32(w.tls_store_va, 0u, "the refused store publishes no address");
    check_u32((uint32_t)w.live_record_count, (uint32_t)prev.live_record_count,
              "the PUSH ledger is untouched");

    /* (b) unmapped pointer. */
    check(set_reg(&f, 1u, 0x20000000u) == 1, "fault injection: r1 -> unmapped");
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a store to an unmapped pointer is refused");
    check_status(tls_witness(&f, &w), GR_OK, "witness after the unmapped refusal");
    check_u32(w.memory_writes, prev.memory_writes, "the unmapped refusal writes nothing");

    /* (c) unknown pointer: a raw host slot is not a guest-known address. */
    check(set_reg(&f, 1u, TLS_LITERAL) == 1, "restore r1 to the real pointer");
    check(clear_reg_known(&f, 1u) == 1, "fault injection: r1 knownness cleared");
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a store through an unknown pointer is refused");
    check_status(tls_witness(&f, &w), GR_OK, "witness after the unknown-pointer refusal");
    check_u32(w.memory_writes, prev.memory_writes, "the unknown-pointer refusal writes nothing");
    check_u32(w.tls_store_va, prev.tls_store_va, "no store receipt was published");

    /* (d) unaligned target. */
    check(set_reg(&f, 1u, TLS_LITERAL - 3u) == 1, "fault injection: r1 misaligned by -3");
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_FAULT, "an unaligned target is refused");

    /* (e) 32-bit wrap: pointer + 4 must not fold back into user space. */
    check(set_reg(&f, 1u, 0xFFFFFFFCu) == 1, "fault injection: r1 = 0xfffffffc");
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a store whose target wraps the 32-bit space is refused");

    /* (f) the pinned word itself is re-checked before every execution: a changed
     * helper word is a pin failure, not a different instruction. */
    check(set_reg(&f, 1u, TLS_LITERAL) == 1, "restore r1 for the pin test");
    check(patch_mapped_word(&f, TLS_STR_PC, 0xe5810008u) == 1, "fault injection: STR offset 8");
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a changed helper word is refused before it is decoded");
    check_u32(executed, 0u, "the pin failure consumes no slot");
    check(patch_mapped_word(&f, TLS_STR_PC, 0xe5810004u) == 1, "restore the pinned STR word");
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "the restored word really commits");
    check_status(tls_witness(&f, &w), GR_OK, "witness after the committed store");
    check_u32(w.memory_writes, prev.memory_writes + 1u, "the restored store writes once");

    /* ---- the bx's own checks ------------------------------------------- */
    check_status(tls_witness(&f, &prev), GR_OK, "witness before the bx refusals");

    /* (g) unknown LR: no slot, no state change. */
    check(clear_reg_known(&f, 14u) == 1, "fault injection: LR knownness cleared");
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "a bx through an unknown LR is refused");
    check_u32(executed, 0u, "the unknown-LR refusal consumes no slot");
    check_status(tls_witness(&f, &w), GR_OK, "witness after the unknown-LR refusal");
    check_u32(w.pc, TLS_BX_PC, "the unknown-LR refusal does not move PC");
    check_u32((uint32_t)w.tls_bx_valid, 0u, "the unknown-LR refusal publishes no bx receipt");
    check_u32((uint32_t)w.arm_state, 1u, "the state stays ARM");

    /* (h) unaligned ARM target (bit 1) is a fault with no slot. */
    check(set_reg(&f, 14u, TLS_HELPER_END_PC + 2u) == 1, "fault injection: LR +2 (unaligned)");
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "an unaligned ARM bx target is refused");
    check_u32(executed, 0u, "the unaligned-target refusal consumes no slot");

    /* (i) Thumb target: the runtime's existing explicit unsupported policy, never a
     * guessed value.  The bx slot itself retires and the run stops. */
    check(set_reg(&f, 14u, TLS_HELPER_END_PC + 1u) == 1, "fault injection: LR +1 (Thumb)");
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "a Thumb bx target stops unsupported");
    check_u32(executed, 1u, "the Thumb bx slot retires");
    check_status(tls_witness(&f, &w), GR_OK, "witness after the Thumb bx");
    check_u32((uint32_t)w.arm_state, 0u, "the witness reports the observed Thumb state");
    check_u32(w.pc, TLS_HELPER_END_PC, "PC is the aligned Thumb target");
    check_u32((uint32_t)w.tls_steps, 5u, "the stage is over");

    tls_close(&f);
}

/* =====================================================================
 * 7. Stage gating: the helper never runs early, late, or at a stale PC
 * ===================================================================== */
static void test_tls_stage_guard(void)
{
    tls_fixture f;
    gr_entry_witness w;
    gr_entry_witness prev;
    uint32_t executed = 0u;

    if (!tls_open(&f, GR_TLS_PROFILE_CTR_MAIN)) {
        check(0, "tls fixture opens");
        return;
    }
    /* (a) the helper entry is not executed before the caller stage completed. */
    check(set_pc(&f, TLS_BL_PC) == 1, "fault injection: jump straight to the helper entry");
    check_status(tls_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                 "the helper refuses to run before the caller stage completed");
    check_u32(executed, 0u, "the premature helper consumes no slot");
    check_status(tls_witness(&f, &w), GR_OK, "witness after the premature attempt");
    check_u32((uint32_t)w.tls_steps, 0u, "no helper word executed");
    check((w.r_known_mask & (1u << 14)) == 0u,
          "the premature helper did not establish a return address");
    check_u32(w.memory_writes, 0u, "the premature helper wrote nothing");
    tls_close(&f);

    /* (b) after a full run, a stale PC that IS an old supported dispatch point is
     * still not fetched: the stage is closed, so 0 slots and no guest work. */
    if (!tls_open(&f, GR_TLS_PROFILE_CTR_MAIN)) {
        check(0, "tls fixture reopens");
        return;
    }
    if (!tls_to_helper_entry(&f, &executed)) {
        check(0, "run reaches the helper entry (second pass)");
        tls_close(&f);
        return;
    }
    check_status(tls_step(&f, 5u, &executed), GR_E_BACKEND_UNSUPPORTED, "the helper stage completes");
    check_status(tls_witness(&f, &prev), GR_OK, "witness after the completed stage");
    check_u32(prev.pc, TLS_HELPER_END_PC, "PC is the honest helper stop");
    check(set_pc(&f, OLD_SUPPORTED_PC) == 1,
          "fault injection: PC forced to an old supported dispatch point");
    check_status(tls_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the finished stage refuses even an old supported PC");
    check_u32(executed, 0u, "no slot is consumed at the old supported PC");
    check_status(tls_witness(&f, &w), GR_OK, "witness after the stale-PC attempt");
    check_u32(w.pc, OLD_SUPPORTED_PC, "PC is left exactly where it was");
    check_u32(w.memory_writes, prev.memory_writes, "the old entry point executed no store");
    check_u32(w.semantic_steps, prev.semantic_steps, "no semantic step was claimed");
    tls_close(&f);
}

/* =====================================================================
 * 8. Production session/step reporting: BSS, data word, log lines, JSON
 * ===================================================================== */
static void test_tls_session_report(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    gr_entry_witness w;
    const entry_backend *b;
    char json[GR_STATE_JSON_MAX];
    gr_state_json_build build;
    size_t used;
    int index;

    /* (a) full run through the real session lifecycle, with the real log seam. */
    check_status(open_fixture(&fake, GR_STACK_PROFILE_CTR_MAIN, GR_TLS_PROFILE_CTR_MAIN, 0u, 0u,
                              &session, &outcome),
                 GR_OK, "session-report fixture opens");
    check_status(gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_tls_ops,
                                              PFX_STEPS_TO_SVC, &outcome, capture_log()),
                 GR_E_BACKEND_BUDGET, "session: budget stop exactly at the svc");
    check_status(gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_tls_ops,
                                              GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, capture_log()),
                 GR_E_BACKEND_UNSUPPORTED, "session: the tls run stops honestly");
    check_u32(outcome.guest_pc, TLS_HELPER_END_PC, "session: final PC is the helper's real LR");
    check_u32(outcome.instructions_executed, 15u, "session: svc + four + five + five slots");
    check_u32(outcome.guest_semantic_steps, PFX_STEPS_TO_SVC + 15u, "session: cumulative steps");
    check_u32(outcome.guest_semantic_steps, g_caller_steps + 5u,
              "session: exactly five slots more than the caller baseline");
    check_u32(outcome.guest_memory_writes, g_caller_writes + 1u,
              "session: exactly one write more than the caller baseline");
    check_u32((uint32_t)outcome.kernel_last_handle_live, 1u, "session: the handle is still live");
    check(strcmp(outcome.backend_name, GR_ENTRY_ARBITER_TLS_BACKEND_NAME) == 0,
          "session reports the tls backend identity");

    /* report fix 1: the data word is the LIVE mapped word, not the cached one. */
    b = (const entry_backend *)session.backend_self;
    check(b != NULL, "the session owns a live backend");
    if (b != NULL) {
        check_u32(b->data_word_va, GLOBAL_DATA_WORD, "the prefix probed the DATA global");
        check_u32(b->data_word_value, 0u,
                  "the backend's own cached observation is still what the LDR read (0)");
    }
    check_u32(outcome.data_word_va, GLOBAL_DATA_WORD, "the report names the probed DATA word");
    check_u32((uint32_t)outcome.data_word_valid, 1u, "the report's data word is valid");
    check_u32(outcome.data_word_value, 1u,
              "the report shows the LIVE word the caller really stored (1), not the cache");
    memset(&w, 0, sizeof(w));
    check_status(gr_backend_entry_witness(session.backend_self, &w), GR_OK, "session witness");
    check_u32(w.data_word_value, 1u, "the witness agrees with the live read");

    /* report fix 2: BSS complete is derived from knownness, state stays UNSUPPORTED. */
    check(outcome.guest_bss_complete == 1,
          "report: complete == 1 because every BSS word really was written");
    check(outcome.state == GR_STATE_BACKEND_UNSUPPORTED,
          "report: the state stays UNSUPPORTED (not game_complete)");
    check_u32(outcome.bss_words_known, outcome.bss_words_total, "report: every BSS word is known");

    /* report fix 3: no step log line is truncated and the BSS total survives. */
    index = capture_find("bss_known=");
    check(index >= 0, "the step log carries a bss_known line");
    if (index >= 0) {
        char expect[64];

        check(strlen(g_capture.lines[index]) < GR_LOG_LINE_MAX,
              "the bss_known log line fits the bounded line buffer");
        (void)snprintf(expect, sizeof(expect), "bss_known=%lu/%lu",
                       (unsigned long)outcome.bss_words_known,
                       (unsigned long)outcome.bss_words_total);
        check(strstr(g_capture.lines[index], expect) != NULL,
              "the log line states the full known/total pair, not a truncated one");
    }
    {
        unsigned i;
        int within = 1;

        for (i = 0u; i < g_capture.count; ++i) {
            if (strlen(g_capture.lines[i]) >= GR_LOG_LINE_MAX) {
                within = 0;
            }
        }
        check(within, "every captured log line fits the bounded line buffer");
    }

    /* The sticky terminal stop is honest: no restart, no new slot. */
    check_status(gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_tls_ops,
                                              GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL),
                 GR_E_BACKEND_UNSUPPORTED, "session: the re-step is a sticky stop");
    check_u32(outcome.instructions_executed, 0u, "session: the re-step executes nothing");
    check(outcome.guest_bss_complete == 1, "report: the sticky stop keeps the BSS fact");
    gr_session_close(&session);
    pfx_fake_free(&fake);

    /* (b) an unknown/unreadable data word reports valid 0 and JSON null. */
    {
        tls_fixture f2;
        uint32_t executed = 0u;

        if (tls_open(&f2, GR_TLS_PROFILE_CTR_MAIN)) {
            if (tls_to_svc(&f2, &executed)) {
                memset(&w, 0, sizeof(w));
                check_status(tls_witness(&f2, &w), GR_OK, "witness at the svc stop");
                check_u32((uint32_t)w.data_word_valid, 1u,
                          "the prefix really observed the DATA word");
                check_u32(w.data_word_value, 0u, "the observed word is the pinned initial 0");
                /* Releasing the owning session makes the probe address unreadable. */
                gr_session_close(&f2.session);
                memset(&w, 0, sizeof(w));
                check_status(gr_backend_entry_witness(f2.self, &w), GR_OK,
                             "the backend witness is readable after its session closed");
                check_u32((uint32_t)w.data_word_valid, 0u,
                          "an unreadable data word is invalid, never a remembered value");
                check_u32(w.data_word_value, 0u, "no stale value is published");
            }
            gr_backend_entry_arbiter_tls_ops.fini(f2.self);
            f2.self = NULL;
            gr_session_close(&f2.session);
            pfx_fake_free(&f2.fake);
        }
    }
    memset(&outcome, 0, sizeof(outcome));
    gr_outcome_init(&outcome);
    memset(&build, 0, sizeof(build));
    build.log_available = 1;
    used = gr_state_json_format(json, sizeof(json), &outcome, &build);
    check(used > 0u, "the state document formats");
    check(strstr(json, "\"data_word\":{\"valid\":0,\"va\":null,\"value\":null}") != NULL,
          "JSON prints an unknown data word as valid 0 with null va/value");

    /* (c) a partial BSS reports complete 0 and a budget state. */
    check_status(open_fixture(&fake, GR_STACK_PROFILE_CTR_MAIN, GR_TLS_PROFILE_CTR_MAIN, 0u, 0u,
                              &session, &outcome),
                 GR_OK, "partial-BSS fixture opens");
    check_status(gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_tls_ops, 100u,
                                              &outcome, NULL),
                 GR_E_BACKEND_BUDGET, "session: a 100-slot budget stops mid-path");
    check(outcome.bss_words_known < outcome.bss_words_total, "report: part of the BSS is unwritten");
    check(outcome.guest_bss_complete == 0, "report: a partial BSS is NOT complete");
    check(outcome.state == GR_STATE_BACKEND_BUDGET_STOP, "report: the budget state is reported");
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* =====================================================================
 * 9. Ownership: same guest VA, different host backing, no dangling after close
 * ===================================================================== */
static void test_tls_ownership_isolation(void)
{
    tls_fixture fa;
    tls_fixture fb;
    const gr_region *tls_a;
    const gr_region *tls_b;
    const uint8_t *host_a;
    uint32_t executed = 0u;

    if (!tls_open(&fa, GR_TLS_PROFILE_CTR_MAIN)) {
        check(0, "session A opens");
        return;
    }
    if (!tls_open(&fb, GR_TLS_PROFILE_CTR_MAIN)) {
        check(0, "session B opens");
        tls_close(&fa);
        return;
    }
    check_status(gr_backend_entry_arbiter_tls_init(NULL, &fa.session.map, NULL, NULL, 0u),
                 GR_E_INVALID_ARG, "a NULL self slot is refused (no partial init)");
    tls_a = session_tls_region(&fa.session);
    tls_b = session_tls_region(&fb.session);
    check(tls_a != NULL && tls_b != NULL, "both sessions map a TLS region");
    if (tls_a == NULL || tls_b == NULL) {
        tls_close(&fa);
        tls_close(&fb);
        return;
    }
    check_u32(tls_a->va, tls_b->va, "both sessions use the same guest TLS VA");
    check(tls_a->host != tls_b->host, "each session owns a DIFFERENT host buffer");
    check(tls_a->host != NULL && tls_b->host != NULL, "both buffers are real");
    check(fa.session.tls == tls_a->host, "session A's region is its own field");
    check(fb.session.tls == tls_b->host, "session B's region is its own field");
    host_a = tls_a->host;

    /* Releasing B completely (backend, then session, then assets) must leave A's
     * guest mapping and host buffer exactly as they were. */
    tls_close(&fb);
    check(fa.session.tls == host_a, "closing B leaves A's TLS buffer in place");
    check(session_tls_region(&fa.session) != NULL, "A's TLS region is still mapped");
    if (session_tls_region(&fa.session) != NULL) {
        check_u32(session_tls_region(&fa.session)->va, GR_TLS_SLOT_VA,
                  "A's TLS region is still at the pinned VA");
        check(session_tls_region(&fa.session)->host == host_a,
              "A's TLS region still points at A's own buffer");
    }
    check(tls_to_svc(&fa, &executed) == 1, "session A's backend still runs after B was released");

    /* One owner, one lifetime: closing A releases only A's buffer, once. */
    tls_close(&fa);
    check(fa.session.tls == NULL, "closing A releases its own TLS buffer exactly once");
    check_u32((uint32_t)fa.session.map.count, 0u, "closing A empties its map");
    gr_session_close(&fa.session);
    check(1, "a repeated close is a safe no-op");
}

/* =====================================================================
 * 10. The synthetic read_full seam itself (EOF/OVERLARGE/short/len0)
 * ===================================================================== */
static void test_asset_seam(void)
{
    fake_ctx fake;
    gr_asset_source source;
    uint8_t buf[64];
    uint8_t whole[PFX_EXH_LEN];
    uint32_t got = 0u;

    pfx_fake_init(&fake, 0u, 0u);
    fake_source(&source, &fake);

    check_status(source.read_full(source.ctx, "code.decompressed.bin", buf, 0u, &got),
                 GR_E_INVALID_ARG, "a zero-length read is refused");
    check_u32(got, 0u, "the zero-length refusal reports no bytes");
    /* read_full is the loader's WHOLE-FILE contract (path-addressed, no cursor,
     * exact len plus an EOF probe), so the exact case must ask for the file's own
     * size: a 16-byte slice of a 1024-byte file is OVERLARGE by that contract, not
     * a successful in-range read. */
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
    check_u32(got, 16u, "the overlarge read stops at the expected length");
    fake.avail[1] = PFX_EXH_LEN;
    check_status(source.read_full(source.ctx, "unknown.bin", buf, 16u, &got), GR_E_ASSET_IO,
                 "an unknown path is an I/O failure, never invented bytes");
    pfx_fake_free(&fake);
}

/* =====================================================================
 * 11. The shipped run entry pins the real input identity
 * ===================================================================== */
static void test_tls_run_entry_pins_input(void)
{
    fake_ctx fake;
    gr_asset_source source;
    gr_config config;
    gr_outcome outcome;
    gr_status st;

    pfx_fake_init(&fake, 0u, 0u);
    fake_source(&source, &fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    gr_outcome_init(&outcome);
    st = gr_runtime_run_with_arbiter_tls_backend(&config, &source, NULL,
                                                 GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome);
    check(st != GR_OK, "run entry: a synthetic image is refused");
    check(outcome.state == GR_STATE_ASSET_LENGTH_REJECTED ||
              outcome.state == GR_STATE_HASH_MISMATCH ||
              outcome.state == GR_STATE_ASSET_IO_FAILED ||
              outcome.state == GR_STATE_ASSETS_MISSING,
          "run entry: the refusal is the pinned asset gate, not a backend fault");
    check_u32(outcome.instructions_executed, 0u, "run entry: nothing was executed");
    check_u32((uint32_t)outcome.attempted_execution, 0u, "run entry: no step was attempted");
    check_u32((uint32_t)outcome.backend_available, 0u, "run entry: no backend was initialised");
    check_u32((uint32_t)outcome.kernel_profile, 0u, "run entry: no object table was created");
    pfx_fake_free(&fake);
}

int main(void)
{
    printf("--- arbiter_tls_test: arbiter TLS helper profile (synthetic) ---\n");
    test_asset_seam();
    test_profile_identity_and_tls_backing();
    test_tls_init_refusals();
    test_existing_profiles_unchanged();
    test_tls_per_word();
    test_tls_full_run();
    test_tls_refusals_atomic();
    test_tls_stage_guard();
    test_tls_session_report();
    test_tls_ownership_isolation();
    test_tls_run_entry_pins_input();
    printf("\n%u checks, %d failure(s)\n", (unsigned)g_checks, g_failures);
    return g_failures != 0 ? 1 : 0;
}
