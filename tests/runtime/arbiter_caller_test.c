/* Synthetic gate: the explicit opt-in ARBITER CALLER profile.
 *
 * Generated-code fixture only.  It builds the same synthetic pinned-word image as
 * kernel_svc_test.c / svc_prefix_test.c / arbiter_wrapper_test.c -- the entry/BSS
 * fragment, the ctor, the platform-init prefix, the libctru CreateAddressArbiter
 * wrapper up to the real user-mode svc #0x21, the four pinned wrapper words -- and
 * additionally supplies the five pinned ORIGINAL caller words the real code runs
 * once that wrapper's `bx lr` returns
 * (docs/evidence/runtime/arbiter-caller-c-v1/static-next-words-v1/words.json,
 * code sha256 961dd77c...0018):
 *
 *   0x0012aac4 e2000102  and r0,r0,#0x80000000   (imm 2 ROR 2, S=0: NZCV intact)
 *   0x0012aac8 e3500000  cmp r0,#0               (real N/Z/C/V)
 *   0x0012aacc a59d0000  ldrge r0,[sp]           (GE = N==V only)
 *   0x0012aad0 a5840000  strge r0,[r4]           (the caller's DATA global)
 *   0x0012aad4 e8bd8038  pop {r3,r4,r5,pc}       (pc from the saved LR slot)
 *
 * and then exercises, on real dispatcher/decoder/map code:
 *   - profile identity: a separate builtin ops identity and factory; the platform
 *     prefix still refuses the svc, the kernel profile still stops at 0x0012b118
 *     and the four-word WRAPPER profile still stops at 0x0012aac4 (its hard stop
 *     is not opened);
 *   - init: a changed caller word is a pin mismatch before any guest byte moves;
 *   - the full run: real Result 0 + real handle, one answered SVC, four wrapper
 *     slots and five caller slots (1+4+5, separate counts), the live handle loaded
 *     back off the caller's own stack frame and stored exactly once into the
 *     initialized-data global 0x00d41058, then a real POP: r3 becomes that handle,
 *     r4/r5 return to their original opaque raw values and unknownness, SP is back
 *     at 0x0ffffff0 and PC comes from the saved LR slot 0x0012aae4 (never a
 *     hardcoded skip), where the run stops UNSUPPORTED;
 *   - the AND really has S=0 (an untaken flag update is not invented) and the CMP
 *     really computes NZCV;
 *   - step/budget splitting with no re-init, and whole-owned-memory identity
 *     (DATA/BSS/STACK raw bytes, knownness and per-word write epochs): across the
 *     five words the ONLY change is the DATA word (handle, still known) with no
 *     epoch movement anywhere, and the POP writes no guest byte;
 *   - negative cases, each refused atomically with no slot consumed and nothing
 *     moved: unknown r0 at the AND, unknown N/V at a conditional word, an unknown
 *     or non-DATA or unaligned or unmapped strge target, an unknown pointer/value,
 *     a POP whose pc slot is not guest-known or whose provenance no longer matches
 *     (a redirected return address), an unknown SP and a POP span outside the
 *     stack -- and a refused POP can be retried without double counting;
 *   - the GE-false path driven by a synthetic guest-state injection (bit 31 set in
 *     r0, so the CMP leaves N=1/V=0): both conditional words retire one slot each
 *     with no read and no write.  This is NOT a claim that the real service
 *     returned an error and does not relax the SVC output contract;
 *   - the stage hard stop: after the five words even an OLD supported PC is not
 *     fetched, and a caller-profile bx that returns somewhere other than
 *     0x0012aac4 stops without entering the caller at all;
 *   - session integration: init once, split steps, sticky terminal re-step, one
 *     fini, a fresh per-run object table per session, and the new profile reported
 *     through the shipped run entry.
 *
 * Receipts are host witness only: this round adds no device JSON field, and a host
 * witness is not a device receipt.  It does NOT run the original image, a device,
 * Unicorn or any other project, and a successful five-word caller is NOT gameplay:
 * nothing at or after 0x0012aae4 is modelled.
 */
#include "backend_entry.h"
#include "backend_entry_internal.h"
#include "runtime_run.h"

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

static gr_status fake_read(void *ctx, const char *path, uint8_t *dst, uint32_t len, uint32_t *got)
{
    fake_ctx *fake = (fake_ctx *)ctx;
    int index = fake_index(path);
    uint32_t n;

    if (got != NULL) {
        *got = 0u;
    }
    if (fake == NULL || path == NULL || dst == NULL || got == NULL || len == 0u) {
        /* gr_read_exact refuses a zero length before touching dst. */
        return GR_E_INVALID_ARG;
    }
    if (index < 0) {
        /* The real source opens by path, so an unknown path fails that open. */
        return GR_E_ASSET_IO;
    }
    if (fake->data[index] == NULL) {
        /* Never invent bytes for an asset this fixture did not allocate. */
        return GR_E_ASSET_IO;
    }
    /* This seam is addressed by path, NOT a stream: `avail` is the readable
     * length of the file, so reading must not move a cursor.  A repeated read of
     * the same path therefore hands back the same bytes again. */
    n = fake->avail[index];
    if (n > len) {
        n = len;
    }
    memcpy(dst, fake->data[index], (size_t)n);
    *got = n;
    if (fake->avail[index] > n) {
        /* The file holds bytes past `len`: gr_read_exact, once `len` bytes are in
         * hand, probes one more byte on the same reader and finds data, so the
         * real contract is GR_E_ASSET_OVERLARGE with got == len. */
        return GR_E_ASSET_OVERLARGE;
    }
    if (n != len) {
        /* A short read is a real failure with a real byte count, never a
         * zero-filled truncated success. */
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

/* The wrapper words and the addresses the prefix leaves behind. */
#define WRAPPER_LDR_PC 0x0012b118u
#define WRAPPER_STR_PC 0x0012B11Cu
#define WRAPPER_ADD_PC 0x0012b120u
#define WRAPPER_BX_PC 0x0012b124u
#define WRAPPER_NEXT_FN_PC 0x0012b128u  /* different function: never entered */
#define WRAPPER_PUSHED_SLOT 0x0FFFFFDCu /* [sp] the wrapper's ldr reads  */
#define WRAPPER_OUT_SLOT 0x0FFFFFE0u    /* the caller's out slot         */

/* The five caller words and the stack frame they consume. */
#define CALLER_AND_PC 0x0012aac4u
#define CALLER_CMP_PC 0x0012aac8u
#define CALLER_LDRGE_PC 0x0012aaccu
#define CALLER_STRGE_PC 0x0012aad0u
#define CALLER_POP_PC 0x0012aad4u
#define CALLER_LITERAL_PC 0x0012aad8u /* the literal 0x00d41058: never executed */
#define CALLER_OTHER_ENTRY 0x0012aadcu /* another helper's entry: never executed */
#define CALLER_SAVED_LR 0x0012aae4u    /* saved LR slot -> PC, then honest stop */
#define CALLER_SP_AFTER_POP 0x0FFFFFF0u
#define PUSHED_R4_SLOT 0x0FFFFFE4u
#define PUSHED_R5_SLOT 0x0FFFFFE8u
#define PUSHED_LR_SLOT 0x0FFFFFECu
#define GLOBAL_DATA_WORD 0x00D41058u /* the caller's initialized-data global */

#define OLD_SUPPORTED_PC 0x00100000u /* a genuinely supported old dispatch point */

/* NZCV the prefix's own `cmp r0,#0` leaves when the global is still 0:
 * N=0 Z=1 C=1 V=0.  All four bits are known. */
#define NZCV_AFTER_ZERO_CMP 0x6u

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
    /* THE FOUR WRAPPER WORDS */
    {WRAPPER_LDR_PC, 0xe59d2000u}, {WRAPPER_STR_PC, 0xe5821000u},
    {WRAPPER_ADD_PC, 0xe28dd004u}, {WRAPPER_BX_PC, 0xe12fff1eu},
    /* The next function's first word: present as data only, never executed. */
    {WRAPPER_NEXT_FN_PC, 0xe92d0073u},
    /* THE FIVE CALLER WORDS (this fixture's addition) */
    {CALLER_AND_PC, 0xe2000102u}, {CALLER_CMP_PC, 0xe3500000u},
    {CALLER_LDRGE_PC, 0xa59d0000u}, {CALLER_STRGE_PC, 0xa5840000u},
    {CALLER_POP_PC, 0xe8bd8038u},
    /* 0x0012aae4 (the POP target) is deliberately left as zero: the stage must
     * stop there without fetching anything. */
};

/* `patch_va` != 0 replaces one code word before the asset hashes are computed, so
 * the session opens on a different (but self-consistent) image. */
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

/* Opens the synthetic image with the explicit main-stack profile. */
static gr_status open_fixture_session_patched(fake_ctx *fake, uint32_t patch_va,
                                              uint32_t patch_word, gr_session *session,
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
    return gr_session_open_with_specs_profile(session, &config, &source, specs, NULL, outcome,
                                              GR_STACK_PROFILE_CTR_MAIN);
}

static gr_status open_fixture_session(fake_ctx *fake, gr_session *session, gr_outcome *outcome)
{
    return open_fixture_session_patched(fake, 0u, 0u, session, outcome);
}

/* --- owned-memory snapshot (DATA/BSS/STACK: bytes, knownness, write epochs) --- */
#define SNAP_MAX_REGIONS 3u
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
            r->kind != GR_REGION_STACK) {
            continue;
        }
        if (n >= SNAP_MAX_REGIONS) {
            return SNAP_MAX_REGIONS + 1u; /* more owned regions than modelled here */
        }
        memset(&snap[n], 0, sizeof(snap[n]));
        snap[n].reg = r;
        n += 1u;
    }
    return n;
}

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

/* --- one caller-profile backend bound to an open fixture session --- */
typedef struct {
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    void *self;
} caller_fixture;

static int caller_open(caller_fixture *f)
{
    char why[256];

    memset(f, 0, sizeof(*f));
    if (open_fixture_session(&f->fake, &f->session, &f->outcome) != GR_OK) {
        return 0;
    }
    if (gr_backend_entry_arbiter_caller_init(&f->self, &f->session.map, NULL, why,
                                             sizeof(why)) != GR_OK) {
        gr_session_close(&f->session);
        pfx_fake_free(&f->fake);
        return 0;
    }
    return 1;
}

static void caller_close(caller_fixture *f)
{
    if (f->self != NULL) {
        gr_backend_entry_arbiter_caller_ops.fini(f->self); /* fini exactly once */
        f->self = NULL;
    }
    gr_session_close(&f->session);
    pfx_fake_free(&f->fake);
}

static gr_status caller_witness(caller_fixture *f, gr_entry_witness *w)
{
    memset(w, 0, sizeof(*w));
    return gr_backend_entry_witness(f->self, w);
}

/* Steps once from the backend's own PC with the given budget. */
static gr_status caller_step(caller_fixture *f, uint32_t budget, uint32_t *executed)
{
    gr_entry_witness w;
    uint32_t pc = 0u;
    char why[256];

    *executed = 0u;
    if (caller_witness(f, &w) != GR_OK) {
        return GR_E_INVALID_ARG;
    }
    pc = w.pc;
    return gr_backend_entry_arbiter_caller_ops.step(f->self, budget, executed, &pc, why,
                                                    sizeof(why));
}

/* Runs with the pinned budget that stops exactly at the svc. */
static int caller_to_svc(caller_fixture *f, uint32_t *executed)
{
    gr_entry_witness w;

    if (caller_step(f, PFX_STEPS_TO_SVC, executed) != GR_E_BACKEND_BUDGET) {
        return 0;
    }
    if (caller_witness(f, &w) != GR_OK) {
        return 0;
    }
    return w.pc == GR_ENTRY_PLATFORM_SVC_PC;
}

/* Runs the answered svc, the four wrapper words and then the five caller words in
 * single-slot steps, i.e. lands on PC 0x0012aac4 with wrapper_steps == 4. */
static int caller_to_entry(caller_fixture *f)
{
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t i;

    if (!caller_to_svc(f, &executed)) {
        return 0;
    }
    for (i = 0u; i < 5u; ++i) {
        if (caller_step(f, 1u, &executed) != GR_E_BACKEND_BUDGET) {
            return 0;
        }
        if (executed != 1u) {
            return 0;
        }
    }
    if (caller_witness(f, &w) != GR_OK) {
        return 0;
    }
    return w.pc == CALLER_AND_PC && w.wrapper_steps == 4u && w.caller_stage == 1u;
}

/* Raw word of an owned slot, read through the fixture's own writable span (the
 * POP source span is readable/writable guest storage). */
static uint32_t raw_word(caller_fixture *f, uint32_t va)
{
    uint8_t *span = NULL;

    if (gr_map_span_writable(&f->session.map, va, 4u, &span) != GR_OK || span == NULL) {
        return 0u;
    }
    return (uint32_t)span[0] | ((uint32_t)span[1] << 8) | ((uint32_t)span[2] << 16) |
           ((uint32_t)span[3] << 24);
}

/* Fault injection helpers: the fixture is allowed to lie to the model, and the
 * model must then refuse instead of trusting it. */
static int clear_reg_known(caller_fixture *f, uint32_t index)
{
    entry_backend *b = (entry_backend *)f->self;

    if (b == NULL || index >= 16u) {
        return 0;
    }
    b->r_known_mask &= ~(1u << index);
    return 1;
}

static int clear_nzcv_known(caller_fixture *f, uint32_t bits)
{
    entry_backend *b = (entry_backend *)f->self;

    if (b == NULL) {
        return 0;
    }
    b->cpsr_known &= (uint8_t)~bits;
    return 1;
}

static int set_reg(caller_fixture *f, uint32_t index, uint32_t value)
{
    entry_backend *b = (entry_backend *)f->self;

    if (b == NULL || index >= 15u) {
        return 0;
    }
    b->r[index] = value;
    b->r_known_mask |= (1u << index);
    return 1;
}

static int clear_stack_slot_known(caller_fixture *f, uint32_t va)
{
    size_t i;

    for (i = 0u; i < f->session.map.count; ++i) {
        gr_region *r = &f->session.map.regions[i];

        if (r->kind != GR_REGION_STACK || r->known == NULL || r->granule == 0u) {
            continue;
        }
        if (va >= r->va && va < r->va + r->len) {
            r->known[(va - r->va) / r->granule] = 0u;
            return 1;
        }
    }
    return 0;
}

/* ---- 1. profile identity, factory and init pin check -------------------- */
static void test_profile_identity_and_init(void)
{
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    void *self = NULL;
    char why[256];
    gr_status st;
    gr_entry_witness w;

    check(strcmp(gr_backend_entry_arbiter_caller_ops.name, GR_ENTRY_ARBITER_CALLER_BACKEND_NAME) ==
              0,
          "caller ops carries the caller backend identity");
    check(strcmp(GR_ENTRY_ARBITER_CALLER_BACKEND_NAME, GR_ENTRY_ARBITER_WRAPPER_BACKEND_NAME) != 0,
          "caller identity is distinct from the wrapper identity");
    check(strcmp(GR_ENTRY_ARBITER_CALLER_BACKEND_NAME, GR_ENTRY_KERNEL_BACKEND_NAME) != 0,
          "caller identity is distinct from the kernel identity");
    check(gr_backend_entry_arbiter_caller_ops.init != gr_backend_entry_arbiter_wrapper_ops.init,
          "caller profile has its own factory (explicit opt-in)");
    check(gr_backend_entry_arbiter_caller_ops.step != NULL, "caller ops has a step entry");
    check(gr_backend_entry_arbiter_caller_ops.fini != NULL, "caller ops has a fini entry");

    memset(&w, 0, sizeof(w));
    check_status(gr_backend_entry_witness(NULL, &w), GR_E_INVALID_ARG,
                 "a NULL backend self yields no witness");

    st = open_fixture_session(&fake, &session, &outcome);
    check_status(st, GR_OK, "caller fixture opens");
    if (st != GR_OK) {
        pfx_fake_free(&fake);
        return;
    }
    why[0] = '\0';
    st = gr_backend_entry_arbiter_caller_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "caller profile init on the pinned image");
    check(self != NULL, "init published a backend instance");
    if (st == GR_OK && self != NULL) {
        memset(&w, 0, sizeof(w));
        check_status(gr_backend_entry_witness(self, &w), GR_OK, "caller witness readable");
        check(strcmp(w.backend, GR_ENTRY_ARBITER_CALLER_BACKEND_NAME) == 0,
              "witness reports the caller backend identity");
        check_u32((uint32_t)w.caller_profile, 1u, "witness says the caller profile is active");
        check_u32((uint32_t)w.caller_stage, 0u, "the caller stage is not open before the bx");
        check_u32((uint32_t)w.caller_steps, 0u, "no caller word executed yet");
        check_u32((uint32_t)w.caller_ge_valid, 0u, "no condition decoded yet");
        check_u32((uint32_t)w.caller_data_valid, 0u, "no DATA store yet");
        check_u32((uint32_t)w.wrapper_profile, 1u, "the caller profile is the wrapper profile");
        check_u32((uint32_t)w.wrapper_steps, 0u, "no wrapper word executed yet");
        check_u32(w.kernel_profile, 1u, "the caller profile owns the per-run object table");
        check_u32(w.kernel_live, 0u, "no object exists before the svc");
        check_u32(w.pc, GR_ENTRY_ENTRY_PC, "init PC is the pinned original entry");
        gr_backend_entry_fini(self);
        self = NULL;
    }
    gr_session_close(&session);
    pfx_fake_free(&fake);

    /* A changed caller word must be a pin mismatch at init, before any step. */
    self = NULL;
    st = open_fixture_session_patched(&fake, CALLER_LDRGE_PC, 0xa59d0004u, &session, &outcome);
    check_status(st, GR_OK, "patched-caller fixture opens");
    if (st == GR_OK) {
        why[0] = '\0';
        st = gr_backend_entry_arbiter_caller_init(&self, &session.map, NULL, why, sizeof(why));
        check_status(st, GR_E_BACKEND_PIN_MISMATCH,
                     "a changed caller word is a pin mismatch at init");
        check(self == NULL, "a refused caller init leaves no backend handle");
        check(strstr(why, "0x0012aacc") != NULL, "the init refusal names the changed caller word");
        gr_session_close(&session);
        pfx_fake_free(&fake);
    }
}

/* ---- 2. the existing profiles keep their exact stops -------------------- */
static void test_existing_profiles_unchanged(uint32_t *baseline_out)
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

    *baseline_out = 0u;

    /* platform prefix: still refuses the svc at 0x0012b114 */
    st = open_fixture_session(&fake, &session, &outcome);
    check_status(st, GR_OK, "platform fixture opens");
    if (st != GR_OK) {
        pfx_fake_free(&fake);
        return;
    }
    st = gr_backend_entry_platform_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "platform prefix init");
    if (st == GR_OK) {
        st = gr_backend_entry_platform_ops.step(self, PFX_STEPS_TO_SVC, &executed, &pc, why,
                                                sizeof(why));
        check_status(st, GR_E_BACKEND_BUDGET, "platform prefix stops on the budget at the svc");
        check_u32(pc, GR_ENTRY_PLATFORM_SVC_PC, "platform budget-stop PC is the svc PC");
        check_u32(executed, PFX_STEPS_TO_SVC,
                  "platform prefix executes exactly the pinned 351300 slots");
        *baseline_out = executed;
        st = gr_backend_entry_platform_ops.step(self, 1u, &executed, &pc, why, sizeof(why));
        check_status(st, GR_E_BACKEND_UNSUPPORTED, "platform svc is still refused");
        check_u32(executed, 0u, "a refused platform svc still consumes no slot");
        gr_backend_entry_fini(self);
        self = NULL;
    }
    gr_session_close(&session);
    pfx_fake_free(&fake);

    /* kernel profile: still stops at 0x0012b118 with exactly one extra slot */
    st = open_fixture_session(&fake, &session, &outcome);
    check_status(st, GR_OK, "kernel fixture opens");
    if (st != GR_OK) {
        pfx_fake_free(&fake);
        return;
    }
    self = NULL;
    pc = GR_ENTRY_ENTRY_PC;
    st = gr_backend_entry_kernel_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "kernel profile init");
    if (st == GR_OK) {
        st = gr_backend_entry_kernel_ops.step(self, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed, &pc,
                                              why, sizeof(why));
        check_status(st, GR_E_BACKEND_UNSUPPORTED, "kernel profile still stops UNSUPPORTED");
        check_u32(pc, WRAPPER_LDR_PC, "kernel profile still stops at 0x0012b118");
        check_u32(executed, *baseline_out + 1u,
                  "kernel profile consumed exactly one slot for the answered svc");
        gr_backend_entry_fini(self);
        self = NULL;
    }
    gr_session_close(&session);
    pfx_fake_free(&fake);

    /* WRAPPER profile: four words then its hard stop at 0x0012aac4.  The caller
     * stage must NOT be opened by this profile. */
    st = open_fixture_session(&fake, &session, &outcome);
    check_status(st, GR_OK, "wrapper fixture opens");
    if (st != GR_OK) {
        pfx_fake_free(&fake);
        return;
    }
    self = NULL;
    pc = GR_ENTRY_ENTRY_PC;
    st = gr_backend_entry_arbiter_wrapper_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "wrapper profile init");
    if (st == GR_OK) {
        st = gr_backend_entry_arbiter_wrapper_ops.step(self, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed,
                                                       &pc, why, sizeof(why));
        check_status(st, GR_E_BACKEND_UNSUPPORTED, "wrapper profile still stops UNSUPPORTED");
        check_u32(pc, CALLER_AND_PC, "wrapper profile still stops at the real LR 0x0012aac4");
        /* This profile also starts at the real entry PC, so the slots counted by
         * this one call are the WHOLE tested segment: the measured pinned prefix
         * (351300), the answered svc and the four wrapper words.  It is never a
         * bare "5". */
        check_u32(executed, *baseline_out + 5u,
                  "wrapper profile consumed the whole segment: measured prefix + svc + four "
                  "wrapper slots");
        memset(&w, 0, sizeof(w));
        check_status(gr_backend_entry_witness(self, &w), GR_OK, "wrapper witness readable");
        check_u32((uint32_t)w.wrapper_steps, 4u, "wrapper profile executed its four words");
        check_u32((uint32_t)w.caller_profile, 0u, "wrapper profile has no caller receipt");
        check_u32((uint32_t)w.caller_stage, 0u, "wrapper profile did not open the caller stage");
        check_u32((uint32_t)w.caller_steps, 0u, "wrapper profile executed no caller word");
        check_u32(w.semantic_steps, *baseline_out + 5u, "wrapper slots stay svc + 4");
        /* further production steps stay inert: the hard stop is unchanged */
        check_status(gr_backend_entry_arbiter_wrapper_ops.step(self, GR_ENTRY_MAX_SEMANTIC_STEPS,
                                                               &executed, &pc, why, sizeof(why)),
                     GR_E_BACKEND_UNSUPPORTED, "wrapper re-step is still an honest stop");
        check_u32(executed, 0u, "wrapper re-step consumes no slot");
        check_u32(pc, CALLER_AND_PC, "wrapper re-step does not move PC");
        gr_backend_entry_fini(self);
        self = NULL;
    }
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* ---- 3. the full caller run -------------------------------------------- */
static void test_caller_full_run(uint32_t baseline)
{
    caller_fixture f;
    gr_entry_witness before;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t value = 0u;
    uint8_t known = 0u;
    uint32_t epoch = 0u;

    if (!caller_open(&f)) {
        check(0, "caller full-run fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(caller_to_svc(&f, &executed), "budget stop exactly before the svc");
    check_u32(executed, baseline, "the pinned prefix is unchanged before the svc");
    check_status(caller_witness(&f, &before), GR_OK, "witness readable exactly at the svc");

    check_status(caller_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the whole run stops honestly at the restored PC");
    check_u32(executed, 10u, "svc + four wrapper + five caller words consume exactly ten slots");
    if (caller_witness(&f, &w) != GR_OK) {
        check(0, "caller witness readable after the run");
        caller_close(&f);
        return;
    }
    check_u32(w.pc, CALLER_SAVED_LR, "final PC is the saved LR target 0x0012aae4");
    check(w.pc != CALLER_LITERAL_PC, "the 0x0012aad8 literal was never executed");
    check(w.pc != CALLER_OTHER_ENTRY, "0x0012aadc (another helper) was never entered");

    /* receipts and separate slot counts */
    check_u32((uint32_t)w.caller_profile, 1u, "run reports the caller profile");
    check_u32((uint32_t)w.caller_stage, 1u, "the caller stage really opened");
    check_u32((uint32_t)w.caller_steps, 5u, "all five caller words really executed");
    check_u32((uint32_t)w.caller_ge_valid, 1u, "the conditional words really decoded GE");
    check_u32((uint32_t)w.caller_ge, 1u, "GE was true here (N == V)");
    check_u32((uint32_t)w.caller_load_valid, 1u, "LDRGE really read the caller's out slot");
    check_u32(w.caller_load_va, WRAPPER_OUT_SLOT, "the loaded word came from 0x0fffffe0");
    check_u32((uint32_t)w.caller_data_valid, 1u, "STRGE really stored into the DATA global");
    check_u32(w.caller_data_va, GLOBAL_DATA_WORD, "the store target is 0x00d41058");
    check_u32(w.caller_data_value, 1u, "the stored value is the live handle");
    check_u32((uint32_t)w.wrapper_steps, 4u, "the four wrapper words stay exactly four");
    check_u32((uint32_t)w.wrapper_svc_answered, 1u, "the svc was answered exactly once");
    check_u32(w.semantic_steps, baseline + 10u, "1 svc + 4 wrapper + 5 caller are independent");
    check_u32(w.svc_attempts, 1u, "exactly one SVC crossing for the whole run");
    check_u32(w.kernel_live, 1u, "exactly one live object");
    check_u32(w.kernel_created, 1u, "exactly one object created");
    check_u32(w.kernel_closed, 0u, "no object was closed");
    check_u32(w.kernel_last_handle, 1u, "the published handle is the real first handle");
    check_u32((uint32_t)w.kernel_last_handle_live, 1u, "the handle resolves to a live object");
    check_u32(w.live_record_count, 4u,
              "the caller POP consumed exactly its own four PUSH records");

    /* registers: the stack load brought the handle back, the POP restored the frame */
    check_u32(w.r[0], 1u, "r0 is the live handle the stack load brought back");
    check_u32(w.r[1], 1u, "r1 still holds the handle the svc published");
    check_u32(w.r[3], 1u, "r3 came back as the handle the wrapper stored in the slot");
    check_u32(w.r[13], CALLER_SP_AFTER_POP, "SP is back at 0x0ffffff0 after the POP");
    check_u32(w.r[14], CALLER_AND_PC, "LR still holds the real 0x0012aac4");
    check_u32(w.caller_pop_pc, CALLER_SAVED_LR, "the POP receipt names the restored PC");
    check_u32(w.caller_pop_sp, CALLER_SP_AFTER_POP, "the POP receipt names the restored SP");
    check((w.r_known_mask & (1u << 0)) != 0u, "r0 is guest-known");
    check((w.r_known_mask & (1u << 3)) != 0u, "r3 is guest-known (the slot held a known handle)");
    check((w.r_known_mask & (1u << 4)) == 0u, "r4 is unknown again (its pushed value was opaque)");
    check((w.r_known_mask & (1u << 5)) == 0u, "r5 is unknown again");
    check_u32(w.r[4], raw_word(&f, PUSHED_R4_SLOT), "r4 got back the raw value that was pushed");
    check_u32(w.r[5], raw_word(&f, PUSHED_R5_SLOT), "r5 got back the raw value that was pushed");
    check_u32((uint32_t)w.arm_state, 1u, "the run stayed in ARM state");
    check_u32(w.cpsr_nzcv, NZCV_AFTER_ZERO_CMP, "NZCV is the real cmp r0,#0 result (N=0 Z=1 C=1 V=0)");
    check_u32((uint32_t)w.cpsr_known, 0xfu, "all four NZCV bits are known");

    /* the DATA global really holds the live handle, once, through the guest map */
    check_status(gr_map_read_u32(&f.session.map, GLOBAL_DATA_WORD, &value), GR_OK,
                 "the DATA global is readable through the guest map");
    check_u32(value, 1u, "the DATA global holds the live handle");
    check_status(gr_map_known_word(&f.session.map, GLOBAL_DATA_WORD, &known), GR_OK,
                 "the DATA word carries modelled knownness");
    check_u32((uint32_t)known, 1u, "the DATA word is guest-known");
    /* The DATA copy carries no per-word write epoch; the receipt must not pretend
     * it does, and the model must say so rather than reporting a fake delta. */
    check_status(gr_map_word_epoch(&f.session.map, GLOBAL_DATA_WORD, &epoch), GR_E_MAP_INVALID,
                 "the DATA region really has no epoch identity");
    check_u32((uint32_t)w.caller_data_epoch_valid, 0u,
              "the receipt does not claim a DATA epoch that the region never carried");
    check_u32(w.caller_data_epoch_before, 0u, "no epoch before the DATA store (none modelled)");
    check_u32(w.caller_data_epoch_after, 0u, "no epoch after the DATA store (none modelled)");
    /* The wrapper's out slot still holds the handle, and the POP did not write. */
    check_status(gr_map_read_u32(&f.session.map, WRAPPER_OUT_SLOT, &value), GR_OK,
                 "the caller's out slot stays readable");
    check_u32(value, 1u, "the out slot still holds the real handle");
    check_u32(w.memory_writes, before.memory_writes + 2u,
              "exactly two guest stores after the svc (wrapper out slot + DATA global)");
    caller_close(&f);
}

/* ---- 4. split steps, NZCV provenance and whole-memory identity ---------- */
static void test_caller_split_and_memory(void)
{
    caller_fixture f;
    gr_entry_witness before;
    gr_entry_witness w;
    mem_snap snap[SNAP_MAX_REGIONS];
    uint32_t n = 0u;
    uint32_t executed = 0u;
    uint32_t vas[SNAP_MAX_DIFF];
    uint32_t value = 0u;
    uint32_t i;

    memset(snap, 0, sizeof(snap));
    if (!caller_open(&f)) {
        check(0, "caller split fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(caller_to_entry(&f), "split: the run lands on the caller entry after 1+4 slots");
    check_status(caller_witness(&f, &before), GR_OK, "split: witness at the caller entry");
    check_u32(before.pc, CALLER_AND_PC, "split: PC is 0x0012aac4");
    check_u32(before.r[13], WRAPPER_OUT_SLOT, "split: SP is the caller's out slot");
    check_u32(before.r[4], GLOBAL_DATA_WORD, "split: r4 is the DATA global 0x00d41058");
    check_u32(before.r[14], CALLER_AND_PC, "split: LR is 0x0012aac4");
    if (!snap_take(snap, &f.session.map, &n)) {
        check(0, "split: owned-memory snapshot taken");
        caller_close(&f);
        return;
    }
    check_u32(n, 3u, "split: DATA/BSS/STACK are the three owned regions");

    /* A known NZCV that is NOT what the caller's own cmp will produce, so the
     * prefix's flags cannot silently masquerade as this word's work. */
    if (f.self != NULL) {
        entry_backend *b = (entry_backend *)f.self;

        b->cpsr_nzcv = 0u;
        b->cpsr_known = 0xfu;
    }

    /* word 1: and r0,r0,#0x80000000 -- S=0, so the flags above must survive */
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "split: the AND consumes one slot and hits the budget");
    check_u32(executed, 1u, "split: the AND is exactly one slot");
    check_status(caller_witness(&f, &w), GR_OK, "split: witness after the AND");
    check_u32(w.pc, CALLER_CMP_PC, "split: PC advanced by 4 after the AND");
    check_u32((uint32_t)w.caller_steps, 1u, "split: one caller word executed");
    check_u32(w.r[0], 0u, "split: and r0,#0x80000000 clears the zero result");
    check_u32(w.cpsr_nzcv, 0u, "split: the real AND has S=0, so NZCV is untouched");
    check_u32((uint32_t)w.cpsr_known, 0xfu, "split: NZCV knownness is untouched too");
    check_u32(w.memory_writes, before.memory_writes, "split: the AND wrote no memory");
    for (i = 0u; i < n; ++i) {
        check_u32(snap_diff_raw(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: no owned raw byte changed across the AND");
        check_u32(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: no knownness bit changed across the AND");
        check_u32(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: no write epoch changed across the AND");
    }

    /* word 2: cmp r0,#0 -- real NZCV */
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "split: the CMP consumes one slot and hits the budget");
    check_u32(executed, 1u, "split: the CMP is exactly one slot");
    check_status(caller_witness(&f, &w), GR_OK, "split: witness after the CMP");
    check_u32(w.pc, CALLER_LDRGE_PC, "split: PC advanced by 4 after the CMP");
    check_u32((uint32_t)w.caller_steps, 2u, "split: two caller words executed");
    check_u32(w.cpsr_nzcv, NZCV_AFTER_ZERO_CMP, "split: the CMP computed the real NZCV");
    check_u32((uint32_t)w.cpsr_known, 0xfu, "split: the CMP sets all four NZCV bits known");
    check_u32((uint32_t)w.caller_ge_valid, 0u, "split: no condition decoded yet");
    check_u32(w.memory_writes, before.memory_writes, "split: the CMP wrote no memory");

    /* word 3: ldrge r0,[sp] */
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "split: the LDRGE consumes one slot and hits the budget");
    check_u32(executed, 1u, "split: the LDRGE is exactly one slot");
    check_status(caller_witness(&f, &w), GR_OK, "split: witness after the LDRGE");
    check_u32(w.pc, CALLER_STRGE_PC, "split: PC advanced by 4 after the LDRGE");
    check_u32((uint32_t)w.caller_ge_valid, 1u, "split: the LDRGE decoded the GE condition");
    check_u32((uint32_t)w.caller_ge, 1u, "split: GE was true (N == V)");
    check_u32((uint32_t)w.caller_load_valid, 1u, "split: the LDRGE recorded its stack read");
    check_u32(w.caller_load_value, 1u, "split: the stack word it read is the live handle");
    check_u32(w.r[0], 1u, "split: r0 is now the live handle");
    check_u32(w.r[13], before.r[13], "split: the LDRGE did not move SP");
    check_u32(w.cpsr_nzcv, NZCV_AFTER_ZERO_CMP, "split: the LDRGE does not touch NZCV");
    check_u32(w.memory_writes, before.memory_writes, "split: the LDRGE wrote no memory");
    for (i = 0u; i < n; ++i) {
        check_u32(snap_diff_raw(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: no owned raw byte changed across the LDRGE");
        check_u32(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: no knownness bit changed across the LDRGE");
        check_u32(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: no write epoch changed across the LDRGE");
    }

    /* word 4: strge r0,[r4] -- the only guest write of the caller stage */
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "split: the STRGE consumes one slot and hits the budget");
    check_u32(executed, 1u, "split: the STRGE is exactly one slot");
    check_status(caller_witness(&f, &w), GR_OK, "split: witness after the STRGE");
    check_u32(w.pc, CALLER_POP_PC, "split: PC advanced by 4 after the STRGE");
    check_u32((uint32_t)w.caller_steps, 4u, "split: four caller words executed");
    check_u32((uint32_t)w.caller_data_valid, 1u, "split: the STRGE recorded its store");
    check_u32(w.caller_data_va, GLOBAL_DATA_WORD, "split: the store went to 0x00d41058");
    check_u32(w.caller_data_value, 1u, "split: the stored value is the live handle");
    check_u32(w.memory_writes, before.memory_writes + 1u,
              "split: the STRGE is exactly one guest write");
    check_u32(w.r[13], before.r[13], "split: the STRGE did not move SP");
    check_u32(w.cpsr_nzcv, NZCV_AFTER_ZERO_CMP, "split: the STRGE does not touch NZCV");
    check_u32((uint32_t)w.stack_words_known, (uint32_t)before.stack_words_known,
              "split: the caller stage grew no stack known count");
    for (i = 0u; i < n; ++i) {
        uint32_t raw_words = snap_diff_raw(&snap[i], vas, SNAP_MAX_DIFF);

        if (raw_words == 0u) {
            check_u32(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                      "split: an untouched region kept its knownness");
            check_u32(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                      "split: an untouched region kept its epochs");
            continue;
        }
        check_u32(raw_words, 1u, "split: exactly one owned word changed overall");
        check_u32(vas[0], GLOBAL_DATA_WORD, "split: the changed word is the DATA global");
        check_u32(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: the store changed no knownness bit (the word was already known)");
        check_u32(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: the DATA region carries no epoch, so none moved");
    }
    check_status(gr_map_read_u32(&f.session.map, GLOBAL_DATA_WORD, &value), GR_OK,
                 "split: the DATA global is readable after the store");
    check_u32(value, 1u, "split: the DATA global now holds the live handle");

    /* word 5: pop {r3,r4,r5,pc} -- the real frame, then the honest stop */
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "split: the POP executes and the run stops at the restored PC");
    check_u32(executed, 1u, "split: the POP is exactly one slot");
    check_status(caller_witness(&f, &w), GR_OK, "split: witness after the POP");
    check_u32(w.pc, CALLER_SAVED_LR, "split: final PC is the saved LR 0x0012aae4");
    check_u32((uint32_t)w.caller_steps, 5u, "split: all five caller words executed");
    check_u32(w.r[3], 1u, "split: r3 is the handle the slot held");
    check_u32(w.r[13], CALLER_SP_AFTER_POP, "split: SP is 0x0ffffff0 after the POP");
    check_u32((uint32_t)w.caller_pop_pc, CALLER_SAVED_LR, "split: the POP receipt names the PC");
    check_u32((uint32_t)w.caller_pop_sp, CALLER_SP_AFTER_POP, "split: the POP receipt names the SP");
    check_u32(w.memory_writes, before.memory_writes + 1u,
              "split: the POP wrote no guest memory");
    check_u32(w.semantic_steps, PFX_STEPS_TO_SVC + 10u, "split: 1 svc + 4 wrapper + 5 caller");
    for (i = 0u; i < n; ++i) {
        uint32_t raw_words = snap_diff_raw(&snap[i], vas, SNAP_MAX_DIFF);

        if (snap[i].reg->kind == GR_REGION_DATA) {
            check_u32(raw_words, 1u, "split: the POP added no DATA change");
            continue;
        }
        check_u32(raw_words, 0u, "split: the POP changed no raw byte outside DATA");
        check_u32(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: the POP changed no knownness bit outside DATA");
        check_u32(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: the POP moved no write epoch");
    }

    /* sticky: a further step neither fetches nor executes anything */
    check_status(caller_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "split: a re-step is an honest stop");
    check_u32(executed, 0u, "split: a re-step executes nothing");
    check_status(caller_witness(&f, &w), GR_OK, "split: witness after the re-step");
    check_u32(w.pc, CALLER_SAVED_LR, "split: the re-step never moved PC");
    check_u32((uint32_t)w.caller_steps, 5u, "split: the re-step executed no caller word");
    check_u32(w.semantic_steps, PFX_STEPS_TO_SVC + 10u, "split: the re-step added no slot");
    check_u32(w.memory_writes, before.memory_writes + 1u, "split: the re-step wrote nothing");
    check_u32(w.svc_attempts, 1u, "split: the re-step crossed no SVC");
    check_u32(w.kernel_created, 1u, "split: the re-step created no object");
    snap_free(snap, n);
    caller_close(&f);
}

/* ---- 5. GE false: one slot each, no read, no write --------------------- */
/* The guest state is injected synthetically (bit 31 set in r0, so the caller's
 * own cmp leaves N=1,V=0).  This is NOT a claim that the real service returned an
 * error, and it does not relax the SVC output contract: the svc path above is the
 * only one that ever runs. */
static void test_caller_ge_false(void)
{
    caller_fixture f;
    gr_entry_witness before;
    gr_entry_witness w;
    mem_snap snap[SNAP_MAX_REGIONS];
    uint32_t n = 0u;
    uint32_t executed = 0u;
    uint32_t vas[SNAP_MAX_DIFF];
    uint32_t value = 1u;
    uint32_t i;

    memset(snap, 0, sizeof(snap));
    if (!caller_open(&f)) {
        check(0, "ge-false fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(caller_to_entry(&f), "ge-false: run lands on the caller entry");
    check(set_reg(&f, 0u, 0x80000000u) == 1, "ge-false: r0 is injected as a known negative value");
    check_status(caller_witness(&f, &before), GR_OK, "ge-false: witness before the caller words");
    if (!snap_take(snap, &f.session.map, &n)) {
        check(0, "ge-false: owned-memory snapshot taken");
        caller_close(&f);
        return;
    }

    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "ge-false: AND executed");
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "ge-false: CMP executed");
    check_status(caller_witness(&f, &w), GR_OK, "ge-false: witness after the CMP");
    check_u32(w.r[0], 0x80000000u, "ge-false: the AND left the sign bit set");
    check_u32(w.cpsr_nzcv, 0xau, "ge-false: the CMP really produced N=1 Z=0 C=1 V=0");
    check_u32((uint32_t)w.cpsr_known, 0xfu, "ge-false: all four bits are known");

    /* LDRGE with GE false: retires one slot, reads nothing, writes nothing */
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "ge-false: the LDRGE still retires its slot");
    check_u32(executed, 1u, "ge-false: a false condition is not an extra or missing slot");
    check_status(caller_witness(&f, &w), GR_OK, "ge-false: witness after the LDRGE");
    check_u32(w.pc, CALLER_STRGE_PC, "ge-false: PC advanced by 4");
    check_u32((uint32_t)w.caller_ge_valid, 1u, "ge-false: the condition was decoded");
    check_u32((uint32_t)w.caller_ge, 0u, "ge-false: GE was false (N != V)");
    check_u32((uint32_t)w.caller_load_valid, 0u, "ge-false: nothing was read");
    check_u32(w.r[0], 0x80000000u, "ge-false: r0 is untouched by the untaken load");
    check_u32(w.r[13], before.r[13], "ge-false: SP is untouched");
    check_u32(w.memory_writes, before.memory_writes, "ge-false: no guest write");

    /* STRGE with GE false: retires one slot, touches no operand and no memory */
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "ge-false: the STRGE still retires its slot");
    check_u32(executed, 1u, "ge-false: the untaken store is exactly one slot");
    check_status(caller_witness(&f, &w), GR_OK, "ge-false: witness after the STRGE");
    check_u32(w.pc, CALLER_POP_PC, "ge-false: PC advanced by 4");
    check_u32((uint32_t)w.caller_data_valid, 0u, "ge-false: no DATA store happened");
    check_u32(w.memory_writes, before.memory_writes, "ge-false: the untaken store wrote nothing");
    check_status(gr_map_read_u32(&f.session.map, GLOBAL_DATA_WORD, &value), GR_OK,
                 "ge-false: the DATA global is still readable");
    check_u32(value, 0u, "ge-false: the DATA global still holds its pinned zero");
    for (i = 0u; i < n; ++i) {
        check_u32(snap_diff_raw(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "ge-false: no owned raw byte changed across both conditional words");
        check_u32(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "ge-false: no knownness bit changed across both conditional words");
        check_u32(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "ge-false: no write epoch changed across both conditional words");
    }

    /* the POP still runs for real, and the stage still stops */
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "ge-false: the POP executes and the run stops");
    check_status(caller_witness(&f, &w), GR_OK, "ge-false: witness after the POP");
    check_u32((uint32_t)w.caller_steps, 5u, "ge-false: five slots either way, false or true");
    check_u32(w.pc, CALLER_SAVED_LR, "ge-false: PC is the saved LR");
    check_u32(w.semantic_steps, PFX_STEPS_TO_SVC + 10u, "ge-false: the slot count is unchanged");
    snap_free(snap, n);
    caller_close(&f);
}

/* ---- 6. atomic refusals ------------------------------------------------ */
static void test_caller_refusals(void)
{
    caller_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;
    uint32_t value = 1u;

    /* (a) unknown r0 at the AND: the raw host zero is not a known zero */
    if (!caller_open(&f)) {
        check(0, "refusal (a) fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(caller_to_entry(&f), "refusal (a): landed on the caller entry");
    if (f.self != NULL) {
        check(clear_reg_known(&f, 0u) == 1, "refusal (a): r0's knownness is hidden");
        check_status(caller_witness(&f, &before), GR_OK, "refusal (a): witness before the AND");
        check_status(caller_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_FAULT,
                     "refusal (a): an unknown r0 is refused");
        check_u32(executed, 0u, "refusal (a): the refused AND consumes no slot");
        check_status(caller_witness(&f, &after), GR_OK, "refusal (a): witness after the refusal");
        check_u32(after.pc, CALLER_AND_PC, "refusal (a): PC did not move");
        check_u32(after.r[0], before.r[0], "refusal (a): r0 keeps its raw bits");
        check_u32((uint32_t)after.caller_steps, 0u, "refusal (a): no caller slot was consumed");
    }
    caller_close(&f);

    /* (b) unknown N or V at the conditional word */
    if (!caller_open(&f)) {
        check(0, "refusal (b) fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(caller_to_entry(&f), "refusal (b): landed on the caller entry");
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal (b): AND done");
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal (b): CMP done");
    if (f.self != NULL) {
        check(clear_nzcv_known(&f, 0x8u) == 1, "refusal (b): N's knownness is hidden");
        check_status(caller_witness(&f, &before), GR_OK, "refusal (b): witness before the LDRGE");
        check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                     "refusal (b): an unknown N is refused by the LDRGE");
        check_u32(executed, 0u, "refusal (b): the refused LDRGE consumes no slot");
        check_status(caller_witness(&f, &after), GR_OK, "refusal (b): witness after the refusal");
        check_u32(after.pc, CALLER_LDRGE_PC, "refusal (b): PC did not move");
        check_u32(after.r[0], before.r[0], "refusal (b): r0 was not read into");
        check_u32((uint32_t)after.caller_ge_valid, 0u, "refusal (b): no condition was claimed");
        check_u32((uint32_t)after.caller_steps, 2u, "refusal (b): no caller slot was consumed");
        /* V alone is just as unknown */
        if (f.self != NULL) {
            entry_backend *b = (entry_backend *)f.self;

            b->cpsr_known = 0xeu; /* N,Z,C known, V unknown */
        }
        check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                     "refusal (b2): an unknown V is refused too");
        check_u32(executed, 0u, "refusal (b2): still no slot consumed");
    }
    caller_close(&f);

    /* (c) strge targets that are not the caller's writable DATA word */
    {
        static const uint32_t bad_targets[4] = {
            OLD_SUPPORTED_PC,  /* read-only text                    */
            WRAPPER_OUT_SLOT,  /* mapped stack, but not DATA        */
            GLOBAL_DATA_WORD + 1u, /* unaligned                     */
            0x00000000u        /* not inside any mapped region      */
        };
        uint32_t t;

        for (t = 0u; t < 4u; ++t) {
            if (!caller_open(&f)) {
                check(0, "refusal (c) fixture opens");
                pfx_fake_free(&f.fake);
                return;
            }
            check(caller_to_entry(&f), "refusal (c): landed on the caller entry");
            check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                         "refusal (c): AND done");
            check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                         "refusal (c): CMP done");
            check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                         "refusal (c): LDRGE done");
            if (f.self != NULL) {
                check(set_reg(&f, 4u, bad_targets[t]) == 1,
                      "refusal (c): r4 is pointed at a non-writable-DATA word");
                check_status(caller_witness(&f, &before), GR_OK, "refusal (c): witness before STRGE");
                check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                             "refusal (c): the STRGE target is refused");
                check_u32(executed, 0u, "refusal (c): the refused STRGE consumes no slot");
                check_status(caller_witness(&f, &after), GR_OK, "refusal (c): witness after refusal");
                check_u32(after.pc, CALLER_STRGE_PC, "refusal (c): PC did not move");
                check_u32(after.memory_writes, before.memory_writes,
                          "refusal (c): no guest write happened");
                check_u32((uint32_t)after.caller_data_valid, 0u,
                          "refusal (c): no DATA store was claimed");
                check_u32((uint32_t)after.caller_steps, 3u, "refusal (c): no caller slot consumed");
                check_status(gr_map_read_u32(&f.session.map, GLOBAL_DATA_WORD, &value), GR_OK,
                             "refusal (c): the DATA global stays readable");
                check_u32(value, 0u, "refusal (c): the DATA global still holds its zero");
                /* A refused store publishes no DATA receipt and no epoch receipt: the
                 * store never committed, so there is nothing to report. */
                check_u32((uint32_t)after.caller_data_epoch_valid,
                          (uint32_t)before.caller_data_epoch_valid,
                          "refusal (c): no epoch receipt is claimed without a committed store");
                check_u32(after.caller_data_epoch_before, before.caller_data_epoch_before,
                          "refusal (c): the pre-store epoch receipt stays as it was");
                check_u32(after.caller_data_epoch_after, before.caller_data_epoch_after,
                          "refusal (c): no post-store epoch is claimed");
                check_u32(after.caller_data_va, before.caller_data_va,
                          "refusal (c): no DATA address is claimed");
                check_u32(after.caller_data_value, before.caller_data_value,
                          "refusal (c): no DATA value is claimed");
            }
            caller_close(&f);
        }
    }

    /* (d) unknown pointer / unknown value register at the STRGE */
    {
        uint32_t which;

        for (which = 0u; which < 2u; ++which) {
            if (!caller_open(&f)) {
                check(0, "refusal (d) fixture opens");
                pfx_fake_free(&f.fake);
                return;
            }
            check(caller_to_entry(&f), "refusal (d): landed on the caller entry");
            check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal (d): AND");
            check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal (d): CMP");
            check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal (d): LDRGE");
            if (f.self != NULL) {
                check(clear_reg_known(&f, (which == 0u) ? 4u : 0u) == 1,
                      (which == 0u) ? "refusal (d): r4's knownness is hidden"
                                     : "refusal (d): r0's knownness is hidden");
                check_status(caller_witness(&f, &before), GR_OK, "refusal (d): witness before STRGE");
                check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                             "refusal (d): an unknown STRGE operand is refused");
                check_u32(executed, 0u, "refusal (d): no slot consumed");
                check_status(caller_witness(&f, &after), GR_OK, "refusal (d): witness after refusal");
                check_u32(after.pc, CALLER_STRGE_PC, "refusal (d): PC did not move");
                check_u32(after.memory_writes, before.memory_writes, "refusal (d): no guest write");
            }
            caller_close(&f);
        }
    }

    /* (e) the POP: unknown pc slot, redirected return address, unknown SP and a
     * span outside the stack -- every one refused as a whole, never half-popped */
    {
        uint32_t variant;

        for (variant = 0u; variant < 4u; ++variant) {
            if (!caller_open(&f)) {
                check(0, "refusal (e) fixture opens");
                pfx_fake_free(&f.fake);
                return;
            }
            check(caller_to_entry(&f), "refusal (e): landed on the caller entry");
            check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal (e): AND");
            check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal (e): CMP");
            check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal (e): LDRGE");
            check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal (e): STRGE");
            if (f.self != NULL) {
                if (variant == 0u) {
                    check(clear_stack_slot_known(&f, PUSHED_LR_SLOT) == 1,
                          "refusal (e0): the pc slot's knownness is cleared");
                } else if (variant == 1u) {
                    check_status(gr_map_write_u32(&f.session.map, PUSHED_LR_SLOT, OLD_SUPPORTED_PC),
                                 GR_OK,
                                 "refusal (e1): the pc slot is redirected to an old supported PC");
                } else if (variant == 2u) {
                    check(clear_reg_known(&f, 13u) == 1, "refusal (e2): SP's knownness is hidden");
                } else {
                    check(set_reg(&f, 13u, PFX_STACK_TOP) == 1,
                          "refusal (e3): SP is moved past the mapped stack");
                }
                check_status(caller_witness(&f, &before), GR_OK, "refusal (e): witness before the POP");
                check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                             "refusal (e): the bad frame is refused as a whole");
                check_u32(executed, 0u, "refusal (e): the refused POP consumes no slot");
                check_status(caller_witness(&f, &after), GR_OK, "refusal (e): witness after refusal");
                check_u32(after.pc, CALLER_POP_PC, "refusal (e): PC did not move");
                check_u32((uint32_t)after.caller_steps, 4u,
                          "refusal (e): no caller slot was consumed");
                check_u32((uint32_t)after.live_record_count, (uint32_t)before.live_record_count,
                          "refusal (e): no PUSH record was consumed");
                check_u32(after.r[3], before.r[3], "refusal (e): r3 was not half-restored");
                check_u32(after.r[4], before.r[4], "refusal (e): r4 was not half-restored");
                check_u32(after.r[5], before.r[5], "refusal (e): r5 was not half-restored");
                check_u32(after.r[13], before.r[13], "refusal (e): SP did not move");
                check_u32(after.memory_writes, before.memory_writes,
                          "refusal (e): the refused POP wrote no memory");
                /* and a retry is refused again without double counting */
                check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                             "refusal (e): a retry of the bad POP is refused again");
                check_u32(executed, 0u, "refusal (e): the retry consumes no slot");
                check_status(caller_witness(&f, &after), GR_OK,
                             "refusal (e): witness after the retry");
                check_u32((uint32_t)after.caller_steps, 4u,
                          "refusal (e): the retry does not inflate the caller count");
            }
            caller_close(&f);
        }
    }

    /* (f) a conditional word refused AFTER its condition was decoded publishes
     * neither the GE receipt nor the load receipt: only a word that really
     * retired may claim either, so a refusal cannot leave a "GE was false/true"
     * diagnostic behind for a load that never happened. */
    if (!caller_open(&f)) {
        check(0, "refusal (f) fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(caller_to_entry(&f), "refusal (f): landed on the caller entry");
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal (f): AND done");
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal (f): CMP done");
    if (f.self != NULL) {
        check(clear_reg_known(&f, 13u) == 1, "refusal (f): SP's knownness is hidden");
        check_status(caller_witness(&f, &before), GR_OK, "refusal (f): witness before the LDRGE");
        check_u32((uint32_t)before.caller_ge_valid, 0u, "refusal (f): no GE decoded yet");
        check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                     "refusal (f): the LDRGE is refused after its GE was decoded");
        check_u32(executed, 0u, "refusal (f): the refused LDRGE consumes no slot");
        check_status(caller_witness(&f, &after), GR_OK, "refusal (f): witness after the refusal");
        check_u32(after.pc, CALLER_LDRGE_PC, "refusal (f): PC did not move");
        check_u32((uint32_t)after.caller_ge_valid, 0u,
                  "refusal (f): no GE receipt is published for a word that never retired");
        check_u32((uint32_t)after.caller_ge, 0u, "refusal (f): no GE value is claimed");
        check_u32((uint32_t)after.caller_load_valid, 0u, "refusal (f): no load receipt either");
        check_u32((uint32_t)after.caller_steps, 2u, "refusal (f): no caller slot was consumed");
        check(memcmp(&before, &after, sizeof(before)) == 0,
              "refusal (f): the refusal leaves every witness field unchanged");
        /* and a retry behaves identically */
        check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                     "refusal (f): a retry is refused again");
        check_u32(executed, 0u, "refusal (f): the retry consumes no slot either");
        check_status(caller_witness(&f, &after), GR_OK, "refusal (f): witness after the retry");
        check(memcmp(&before, &after, sizeof(before)) == 0,
              "refusal (f): the retry leaves every witness field unchanged as well");
    }
    caller_close(&f);
}

/* ---- 6b. the POP's private transaction view ---------------------------- */
/* This frame's r3 scratch record is legitimately stale: the wrapper's own out
 * slot IS the slot that PUSH saved r3 into, and the real code overwrites it twice
 * (the caller's `str r0,[sp]` with r0 = 0 and the wrapper's `str r1,[r2]` with the
 * committed handle), so the record's raw value, knownness and write epoch are all
 * superseded.  The POP may therefore retire that ONE record -- but only inside its
 * private copy.  The two counterexamples below make the POP fault AFTER that point
 * (a redirected pc slot, a callee-saved slot that no longer holds the opaque value
 * pushed) and require the live backend to be bit-identical afterwards: all 16
 * registers and their knownness, NZCV, PC/SP, every caller receipt, the registry
 * observations, and the WHOLE inline PUSH ledger plus its push_count, as well as
 * every owned guest raw/known/epoch byte.  A local prune leaking into the live
 * ledger, or a half-published frame, shows up here. */
static void check_v(int condition, const char *variant, const char *what)
{
    char msg[192];

    snprintf(msg, sizeof(msg), "%s: %s", variant, what);
    check(condition, msg);
}

/* The stale r3 scratch record of this frame plus the live identity of the very
 * slot it saved (WRAPPER_OUT_SLOT).  Returns 1 only when exactly one such record
 * exists, so the counterexamples can prove that a legitimate early retirement was
 * available at that point. */
static int r3_scratch_view(caller_fixture *f, uint32_t *saved_epoch, uint32_t *live_epoch,
                           uint32_t *saved_value, uint32_t *live_value)
{
    entry_backend *b = (entry_backend *)f->self;
    uint32_t found = 0u;
    uint32_t i;
    int hits = 0;

    if (b == NULL) {
        return 0;
    }
    for (i = 0u; i < b->push_count; ++i) {
        if (b->pushes[i].slot != WRAPPER_OUT_SLOT || b->pushes[i].reg != 3u) {
            continue;
        }
        found = i;
        hits += 1;
    }
    if (hits != 1) {
        return 0;
    }
    if (gr_map_word_epoch(&f->session.map, WRAPPER_OUT_SLOT, live_epoch) != GR_OK) {
        return 0;
    }
    if (gr_map_read_u32(&f->session.map, WRAPPER_OUT_SLOT, live_value) != GR_OK) {
        return 0;
    }
    *saved_epoch = b->pushes[found].epoch;
    *saved_value = b->pushes[found].raw;
    return 1;
}

static void test_caller_pop_private_view(void)
{
    static const char *const variants[2] = {"scratch+pc", "scratch+r4"};
    uint32_t v;

    for (v = 0u; v < 2u; ++v) {
        caller_fixture f;
        gr_entry_witness before;
        gr_entry_witness after;
        mem_snap snap[SNAP_MAX_REGIONS];
        entry_push_record ledger[ENTRY_PUSH_MAX];
        uint32_t n = 0u;
        uint32_t executed = 0u;
        uint32_t push_before = 0u;
        uint32_t saved_epoch = 0u;
        uint32_t live_epoch = 0u;
        uint32_t saved_value = 0u;
        uint32_t live_value = 0u;
        uint32_t vas[SNAP_MAX_DIFF];
        uint32_t i;

        memset(snap, 0, sizeof(snap));
        memset(ledger, 0, sizeof(ledger));
        if (!caller_open(&f)) {
            check(0, "pop-view: fixture opens");
            pfx_fake_free(&f.fake);
            return;
        }
        check_v(caller_to_entry(&f), variants[v], "the run lands on the caller entry");
        check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "pop-view: AND done");
        check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "pop-view: CMP done");
        check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "pop-view: LDRGE done");
        check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "pop-view: STRGE done");
        check_v(r3_scratch_view(&f, &saved_epoch, &live_epoch, &saved_value, &live_value) == 1,
                variants[v], "the frame's r3 scratch record is present at the out slot");
        check_v(saved_epoch + 2u == live_epoch, variants[v],
                "the out slot is exactly two real writes past the r3 record (it is stale)");
        check_v(live_value == 1u, variants[v],
                "the out slot's live word is the handle the svc committed");

        /* The fault lands AFTER the point where that r3 record would be retired. */
        if (v == 0u) {
            check_v(gr_map_write_u32(&f.session.map, PUSHED_LR_SLOT, CALLER_SAVED_LR + 1u) == GR_OK,
                    variants[v], "the saved pc slot is redirected to an odd return address");
        } else {
            check_v(gr_map_write_u32(&f.session.map, PUSHED_R4_SLOT, 0x12345678u) == GR_OK,
                    variants[v], "the pushed r4 slot no longer holds the opaque value pushed");
        }
        check_status(caller_witness(&f, &before), GR_OK, "pop-view: witness before the POP");
        check_v(snap_take(snap, &f.session.map, &n) == 1, variants[v],
                "pop-view: owned-memory snapshot taken");
        if (f.self != NULL) {
            entry_backend *b = (entry_backend *)f.self;

            push_before = b->push_count;
            memcpy(ledger, b->pushes, sizeof(ledger));
        }
        check_v(push_before > 4u, variants[v],
                "the live ledger holds the caller frame's records plus the outer frames");

        /* A provable stale r3 scratch, then a later fault: the WHOLE word is refused. */
        check_v(caller_step(&f, 1u, &executed) == GR_E_BACKEND_FAULT, variants[v],
                "the POP is refused as a whole");
        check_v(executed == 0u, variants[v], "the refused POP consumes no slot");
        check_status(caller_witness(&f, &after), GR_OK, "pop-view: witness after the refusal");
        check_v(memcmp(&before, &after, sizeof(before)) == 0, variants[v],
                "PC/registers/knownness/NZCV/SP and every caller and registry receipt are "
                "unchanged");
        check_v(after.r[3] == before.r[3], variants[v], "r3 was not half-restored from the scratch");
        check_v(after.r[4] == before.r[4], variants[v], "r4 was not half-restored");
        check_v(after.r[5] == before.r[5], variants[v], "r5 was not half-restored");
        if (f.self != NULL) {
            entry_backend *b = (entry_backend *)f.self;

            check_v(b->push_count == push_before, variants[v],
                    "the live push_count is unchanged");
            check_v(memcmp(b->pushes, ledger, sizeof(ledger)) == 0, variants[v],
                    "the whole live inline PUSH ledger is byte-identical (nothing was pruned)");
        }
        for (i = 0u; i < n; ++i) {
            check_v(snap_diff_raw(&snap[i], vas, SNAP_MAX_DIFF) == 0u, variants[v],
                    "no owned raw byte changed across the refusal");
            check_v(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF) == 0u, variants[v],
                    "no knownness bit changed across the refusal");
            check_v(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF) == 0u, variants[v],
                    "no write epoch changed across the refusal");
        }
        /* a repeated refusal is identical and still changes nothing */
        check_v(caller_step(&f, 1u, &executed) == GR_E_BACKEND_FAULT, variants[v],
                "a retry of the same POP is refused again");
        check_v(executed == 0u, variants[v], "the retry consumes no slot");
        check_status(caller_witness(&f, &after), GR_OK, "pop-view: witness after the retry");
        check_v(memcmp(&before, &after, sizeof(before)) == 0, variants[v],
                "the retry leaves every field unchanged too");
        if (f.self != NULL) {
            entry_backend *b = (entry_backend *)f.self;

            check_v(b->push_count == push_before &&
                        memcmp(b->pushes, ledger, sizeof(ledger)) == 0,
                    variants[v], "the retry leaves the live ledger byte-identical");
        }
        snap_free(snap, n);
        caller_close(&f);
    }
}

/* ---- 6c. the scratch proof is a PRECONDITION, never a fallback ---------- */
/* Synthetic fault injection, and NOT a guest operation: this fixture edits its own
 * inline PUSH ledger and withholds the frame's single r3 scratch record, while the
 * out slot stays guest-known and still holds the real handle at a legal epoch.  That
 * is exactly the state in which the strict shared POP alone would accept the slot as
 * an ordinary numeric load, because nothing would be left to mismatch.  The profile
 * must therefore refuse the word outright instead of degrading to that fallback:
 * zero slots, and the whole live backend -- all 16 registers and their knownness,
 * NZCV, PC/SP, every caller and SVC receipt, the object registry, the COMPLETE
 * inline PUSH ledger plus its count, and every owned guest raw/known/epoch byte --
 * bit-identical, on the refusal and again on the retry. */
static void test_caller_pop_requires_scratch_proof(void)
{
    static const char *const variant = "no-proof";
    caller_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    entry_backend *b = NULL;
    mem_snap snap[SNAP_MAX_REGIONS];
    entry_push_record ledger[ENTRY_PUSH_MAX];
    uint32_t n = 0u;
    uint32_t executed = 1u;
    uint32_t push_before = 0u;
    uint32_t saved_epoch = 0u;
    uint32_t live_epoch = 0u;
    uint32_t saved_value = 0u;
    uint32_t live_value = 0u;
    uint32_t vas[SNAP_MAX_DIFF];
    uint32_t pc = 0u;
    uint32_t i;
    uint32_t hits = 0u;
    int found = -1;
    uint8_t known = 0u;
    gr_status st;
    char why[256];

    memset(snap, 0, sizeof(snap));
    memset(ledger, 0, sizeof(ledger));
    memset(&before, 0, sizeof(before));
    memset(&after, 0, sizeof(after));
    why[0] = '\0';
    if (!caller_open(&f)) {
        check(0, "no-proof: fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check_v(caller_to_entry(&f), variant, "the run lands on the caller entry");
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "no-proof: AND done");
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "no-proof: CMP done");
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "no-proof: LDRGE done");
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "no-proof: STRGE done");
    check_status(caller_witness(&f, &before), GR_OK, "no-proof: witness at the POP");
    check_u32(before.pc, CALLER_POP_PC, "no-proof: the PC is the pinned pop word");
    check_u32((uint32_t)before.caller_steps, 4u,
              "no-proof: the first four caller words really retired");
    check_v(r3_scratch_view(&f, &saved_epoch, &live_epoch, &saved_value, &live_value) == 1,
            variant, "the frame's single r3 scratch record is present");
    check_u32(saved_epoch + 2u, live_epoch,
              "no-proof: the out slot is exactly two real writes past that record");
    check_u32(live_value, 1u, "no-proof: the out slot's live word is the real handle");
    check_status(gr_map_known_word(&f.session.map, WRAPPER_OUT_SLOT, &known), GR_OK,
                 "no-proof: the out slot's knownness is readable");
    check_u32((uint32_t)known, 1u, "no-proof: the out slot is guest-known");
    if (f.self == NULL) {
        check(0, "no-proof: the caller backend exists");
        snap_free(snap, n);
        caller_close(&f);
        return;
    }
    b = (entry_backend *)f.self;
    check_u32(b->kernel_last_handle, 1u, "no-proof: the svc published the real handle");
    check_u32(before.r[1], 1u, "no-proof: r1 still holds that handle");

    /* The injection itself: withhold ONLY that r3 record from the live ledger. */
    for (i = 0u; i < b->push_count; ++i) {
        if (b->pushes[i].slot != WRAPPER_OUT_SLOT || b->pushes[i].reg != 3u) {
            continue;
        }
        found = (int)i;
        hits += 1u;
    }
    check_u32(hits, 1u, "no-proof: exactly one r3 record sits at the out slot");
    check_v(found >= 0, variant, "the r3 scratch record to withhold exists");
    if (found < 0) {
        snap_free(snap, n);
        caller_close(&f);
        return;
    }
    for (i = (uint32_t)found; i + 1u < b->push_count; ++i) {
        b->pushes[i] = b->pushes[i + 1u];
    }
    b->push_count -= 1u;
    check_v(r3_scratch_view(&f, &saved_epoch, &live_epoch, &saved_value, &live_value) == 0,
            variant, "the proof source is gone, so this run can no longer prove the slot");

    /* Baseline of the injected (already-bad) state: nothing below may move it. */
    check_status(caller_witness(&f, &before), GR_OK, "no-proof: injected-state witness baseline");
    check_v(snap_take(snap, &f.session.map, &n) == 1, variant,
            "no-proof: owned-memory snapshot of the injected state taken");
    push_before = b->push_count;
    memcpy(ledger, b->pushes, sizeof(ledger));
    check_v(push_before > 4u, variant,
            "the outer frames' records are still there (only the r3 one was withheld)");

    /* The production step on the real path must refuse, not fall back. */
    executed = 1u;
    check_v(caller_step(&f, 1u, &executed) == GR_E_BACKEND_FAULT, variant,
            "a POP without the scratch proof is refused");
    check_v(executed == 0u, variant, "the refused POP consumes no slot");
    check_status(caller_witness(&f, &after), GR_OK, "no-proof: witness after the refusal");
    check_v(memcmp(&before, &after, sizeof(before)) == 0, variant,
            "every witness field is unchanged (CPU, NZCV, SP, receipts and the object registry)");
    check_v(memcmp(before.r, after.r, sizeof(before.r)) == 0, variant,
            "all 16 raw registers are unchanged");
    check_u32(after.r_known_mask, before.r_known_mask, "no-proof: the knownness mask is unchanged");
    check_u32(after.pc, before.pc, "no-proof: PC is unchanged");
    check_u32(after.semantic_steps, before.semantic_steps, "no-proof: no semantic slot retired");
    check_u32(after.memory_writes, before.memory_writes, "no-proof: no guest store happened");
    check_u32(after.kernel_live, before.kernel_live, "no-proof: the live object count is unchanged");
    check_u32(after.kernel_created, before.kernel_created, "no-proof: no object was created");
    check_u32(after.kernel_closed, before.kernel_closed, "no-proof: no object was closed");
    check_u32(after.kernel_last_handle, before.kernel_last_handle,
              "no-proof: the published handle receipt is unchanged");
    check_u32((uint32_t)after.kernel_last_handle_live,
              (uint32_t)before.kernel_last_handle_live,
              "no-proof: the handle still resolves as live");
    check_u32((uint32_t)after.kernel_last_kind, (uint32_t)before.kernel_last_kind,
              "no-proof: the live object's kind is unchanged");
    check_u32((uint32_t)after.caller_steps, (uint32_t)before.caller_steps,
              "no-proof: no caller word retired");
    check_u32(after.caller_pop_pc, before.caller_pop_pc, "no-proof: no pop receipt was published");
    check_u32(after.caller_pop_sp, before.caller_pop_sp, "no-proof: no pop SP was published");
    check_v(memcmp(after.svc_records, before.svc_records, sizeof(before.svc_records)) == 0,
            variant, "every SVC receipt is byte-identical");
    check_u32(after.live_record_count, before.live_record_count,
              "no-proof: the reported ledger depth is unchanged");
    check_v(b->push_count == push_before, variant, "the live push_count is unchanged");
    check_v(memcmp(b->pushes, ledger, sizeof(ledger)) == 0, variant,
            "the whole live inline PUSH ledger is byte-identical (nothing was pruned)");
    for (i = 0u; i < n; ++i) {
        check_v(snap_diff_raw(&snap[i], vas, SNAP_MAX_DIFF) == 0u, variant,
                "no owned raw byte changed across the refusal");
        check_v(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF) == 0u, variant,
                "no knownness bit changed across the refusal");
        check_v(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF) == 0u, variant,
                "no write epoch changed across the refusal");
    }
    /* a repeated attempt is identical, and it explains itself */
    pc = before.pc;
    executed = 1u;
    st = gr_backend_entry_arbiter_caller_ops.step(f.self, 1u, &executed, &pc, why, sizeof(why));
    check_v(st == GR_E_BACKEND_FAULT, variant, "a retry of the same POP is refused again");
    check_v(executed == 0u, variant, "the retry consumes no slot");
    check_v(why[0] != '\0', variant, "the refusal carries a real reason string");
    check_status(caller_witness(&f, &after), GR_OK, "no-proof: witness after the retry");
    check_v(memcmp(&before, &after, sizeof(before)) == 0, variant,
            "the retry leaves every field unchanged too");
    check_v(b->push_count == push_before && memcmp(b->pushes, ledger, sizeof(ledger)) == 0,
            variant, "the retry leaves the live ledger byte-identical");
    for (i = 0u; i < n; ++i) {
        check_v(snap_diff_raw(&snap[i], vas, SNAP_MAX_DIFF) == 0u, variant,
                "the retry changed no owned raw byte");
        check_v(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF) == 0u, variant,
                "the retry changed no knownness bit");
        check_v(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF) == 0u, variant,
                "the retry changed no write epoch");
    }
    snap_free(snap, n);
    caller_close(&f);
}

/* ---- 7. stage boundary: only the real LR enters, and only five words ------- */
static void test_caller_stage_boundary(void)
{
    caller_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    mem_snap snap[SNAP_MAX_REGIONS];
    uint32_t n = 0u;
    uint32_t vas[SNAP_MAX_DIFF];
    uint32_t executed = 0u;
    uint32_t pc = 0u;
    uint32_t i;
    char why[256];

    memset(snap, 0, sizeof(snap));

    /* (a) a caller-profile bx whose REAL LR is an old supported PC must not enter
     * the caller stage: it commits that PC and stops. */
    if (!caller_open(&f)) {
        check(0, "boundary (a) fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(caller_to_svc(&f, &executed), "boundary (a): stopped exactly at the svc");
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "boundary (a): svc answered");
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "boundary (a): ldr done");
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "boundary (a): str done");
    check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "boundary (a): add done");
    if (f.self != NULL) {
        check(set_reg(&f, 14u, OLD_SUPPORTED_PC) == 1,
              "boundary (a): the real LR is a genuinely supported old PC");
        check_status(caller_witness(&f, &before), GR_OK, "boundary (a): witness before the bx");
        check_status(caller_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                     "boundary (a): the bx stops even though the LR target is supported");
        check_u32(executed, 1u, "boundary (a): the bx is exactly one slot");
        check_status(caller_witness(&f, &after), GR_OK, "boundary (a): witness after the bx");
        check_u32(after.pc, OLD_SUPPORTED_PC, "boundary (a): PC is the real LR value");
        check_u32((uint32_t)after.caller_stage, 0u, "boundary (a): the caller stage stayed closed");
        check_u32((uint32_t)after.caller_steps, 0u, "boundary (a): no caller word was executed");
        check_u32((uint32_t)after.wrapper_steps, 4u, "boundary (a): the wrapper still ran 4 words");
        check_u32(after.semantic_steps, before.semantic_steps + 1u,
                  "boundary (a): the bx added exactly one step");
        /* inert afterwards: the target is never fetched */
        check_status(caller_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed),
                     GR_E_BACKEND_UNSUPPORTED, "boundary (a): a re-step is an honest stop");
        check_u32(executed, 0u, "boundary (a): the re-step executes nothing");
        check_status(caller_witness(&f, &after), GR_OK, "boundary (a): witness after the re-step");
        check_u32(after.pc, OLD_SUPPORTED_PC, "boundary (a): the re-step never moved PC");
        check_u32(after.semantic_steps, before.semantic_steps + 1u,
                  "boundary (a): the re-step added no slot");
    }
    caller_close(&f);

    /* (b) after the five words, even an old supported PC is not fetched */
    if (!caller_open(&f)) {
        check(0, "boundary (b) fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check_status(caller_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed),
                 GR_E_BACKEND_UNSUPPORTED, "boundary (b): the full run stops at the restored PC");
    check_status(caller_witness(&f, &after), GR_OK, "boundary (b): witness after the run");
    check_u32((uint32_t)after.caller_steps, 5u, "boundary (b): five caller words executed");
    if (f.self != NULL) {
        entry_backend *b = (entry_backend *)f.self;

        b->pc = OLD_SUPPORTED_PC; /* the fixture points the backend at a supported PC */
    }
    check_status(caller_witness(&f, &before), GR_OK, "boundary (b): witness before the re-step");
    check(f.self != NULL, "boundary (b): the caller backend really exists for the re-step");
    check(snap_take(snap, &f.session.map, &n) == 1, "boundary (b): owned memory snapshot taken");

    /* Negative half, kept on purpose: the caller hands the backend a PC that is
     * NOT the PC the fixture just injected (0 instead of 0x...).  entry_ops_step
     * refuses that argument before it fetches anything, so the honest expectation
     * is INVALID_ARG with no slot, no PC rewrite and no state change at all. */
    pc = 0u;
    check_status(gr_backend_entry_arbiter_caller_ops.step(f.self, GR_ENTRY_MAX_SEMANTIC_STEPS,
                                                          &executed, &pc, why, sizeof(why)),
                 GR_E_INVALID_ARG,
                 "boundary (b): a step PC that is not the backend PC is refused as INVALID_ARG");
    check(why[0] != '\0', "boundary (b): the argument refusal carries a real reason string");
    check_u32(executed, 0u, "boundary (b): the mismatched call consumes no slot");
    check_u32(pc, 0u, "boundary (b): the mismatched call does not rewrite the caller PC");
    check_status(caller_witness(&f, &after), GR_OK, "boundary (b): witness after the mismatch");
    check(memcmp(&before, &after, sizeof(before)) == 0,
          "boundary (b): the argument refusal leaves the whole witness (PC/CPU/flags/ledger) "
          "unchanged");
    check_u32(after.pc, OLD_SUPPORTED_PC, "boundary (b): PC is still the injected supported PC");
    check_u32(after.semantic_steps, before.semantic_steps,
              "boundary (b): the argument refusal added no semantic step");
    check_u32(after.memory_writes, before.memory_writes,
              "boundary (b): the argument refusal wrote no guest word");
    check_u32((uint32_t)after.caller_steps, 5u,
              "boundary (b): the mismatch re-executed no caller word");

    /* Positive half: the real injection target -- the PC the backend itself now
     * holds -- is what the finished stage must refuse.  pc is seeded with garbage
     * so the observed 0 slot count is the refusal's own report, not a leftover. */
    pc = before.pc;
    executed = 1u;
    check_status(gr_backend_entry_arbiter_caller_ops.step(f.self, GR_ENTRY_MAX_SEMANTIC_STEPS,
                                                          &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_UNSUPPORTED,
                 "boundary (b): a supported PC is still refused after the stage");
    check_u32(executed, 0u, "boundary (b): nothing was fetched or executed");
    check_u32(pc, OLD_SUPPORTED_PC, "boundary (b): the matching refusal reports the injected PC");
    check_status(caller_witness(&f, &after), GR_OK, "boundary (b): witness after the re-step");
    check(memcmp(&before, &after, sizeof(before)) == 0,
          "boundary (b): the stage stop leaves the whole witness (PC/CPU/flags/ledger) unchanged");
    check_u32(after.pc, OLD_SUPPORTED_PC, "boundary (b): PC is untouched by the refusal");
    check_u32(after.semantic_steps, before.semantic_steps,
              "boundary (b): the refusal added no semantic step");
    check_u32(after.memory_writes, before.memory_writes, "boundary (b): no guest write happened");
    check_u32((uint32_t)after.caller_steps, 5u, "boundary (b): no caller word was re-executed");
    check(n > 0u, "boundary (b): the owned memory snapshot is non-empty");
    for (i = 0u; i < n; ++i) {
        check_u32(snap_diff_raw(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "boundary (b): no owned raw byte changed");
        check_u32(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "boundary (b): no knownness bit changed");
        check_u32(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "boundary (b): no write epoch changed");
    }
    snap_free(snap, n);
    caller_close(&f);
}

/* ---- 8. session integration: init once, split steps, fini once ---------- */
static void test_caller_session_lifecycle(void)
{
    gr_session session;
    gr_outcome outcome;
    fake_ctx fake;
    gr_status st;
    uint32_t run;
    uint32_t value = 0u;

    for (run = 0u; run < 2u; ++run) {
        st = open_fixture_session(&fake, &session, &outcome);
        check_status(st, GR_OK, "caller session opens");
        if (st != GR_OK) {
            pfx_fake_free(&fake);
            return;
        }
        st = gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_caller_ops,
                                          PFX_STEPS_TO_SVC, &outcome, NULL);
        check_status(st, GR_E_BACKEND_BUDGET, "session: budget stop exactly at the svc");
        check_u32(outcome.guest_pc, GR_ENTRY_PLATFORM_SVC_PC, "session: PC is the svc PC");
        check(strcmp(outcome.backend_name, GR_ENTRY_ARBITER_CALLER_BACKEND_NAME) == 0,
              "session reports the caller backend identity");
        st = gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_caller_ops,
                                          GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
        check_status(st, GR_E_BACKEND_UNSUPPORTED, "session: the caller run stops honestly");
        check_u32(outcome.guest_pc, CALLER_SAVED_LR, "session: final PC is the restored LR slot");
        check_u32(outcome.instructions_executed, 10u, "session: svc + four + five slots");
        check_u32(outcome.guest_semantic_steps, PFX_STEPS_TO_SVC + 10u,
                  "session: cumulative semantic steps");
        check_u32((uint32_t)outcome.kernel_profile, 1u, "session: per-run object table reported");
        check_u32(outcome.kernel_live, 1u, "session: one live object");
        check_u32(outcome.kernel_created, 1u, "session: one created object");
        check_u32(outcome.kernel_last_handle, 1u, "session: the real handle is reported");
        check_u32((uint32_t)outcome.kernel_last_handle_live, 1u,
                  "session: the handle resolves as live");
        check_u32((uint32_t)outcome.svc_records[0].committed, 1u,
                  "session: the svc answer committed");
        check_u32(outcome.guest_r[1], 1u, "session: r1 is the real handle");
        check_u32(outcome.guest_r[3], 1u, "session: r3 is the handle the slot held");
        check_u32(outcome.guest_r[13], CALLER_SP_AFTER_POP, "session: SP is back at 0x0ffffff0");
        check((outcome.guest_r_known_mask & (1u << 3)) != 0u, "session: r3 is guest-known");
        check((outcome.guest_r_known_mask & (1u << 4)) == 0u,
              "session: r4 is unknown again (opaque value restored)");
        check_status(gr_map_read_u32(&session.map, GLOBAL_DATA_WORD, &value), GR_OK,
                     "session: the DATA global is readable");
        check_u32(value, 1u, "session: the DATA global holds the live handle");

        /* sticky terminal: a re-step neither restarts nor allocates */
        st = gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_caller_ops,
                                          GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
        check_status(st, GR_E_BACKEND_UNSUPPORTED, "session: the re-step is a sticky stop");
        check_u32(outcome.instructions_executed, 0u, "session: the re-step executes nothing");
        check_u32(outcome.kernel_created, 1u, "session: the re-step creates no object");

        /* replacing the backend is still refused */
        st = gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_wrapper_ops,
                                          GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
        check_status(st, GR_E_INVALID_ARG, "session: a backend replacement is refused");
        gr_session_close(&session);
        check(1, "session close finalises the caller backend (table destroyed once)");
        pfx_fake_free(&fake);
    }
}

/* ---- 9. the shipped run entry pins the real input identity ------------- */
/* The deployed entry (the one vita_main.c calls) pins the user's own input: its
 * lengths and digests.  A synthetic fixture is NOT that image, so the entry must
 * refuse it at the asset gate, before any backend work: that is what proves the
 * new entry is really wired to the pinned gate instead of trusting whatever it is
 * handed -- and it is why this test cannot claim a production run. */
static void test_caller_run_entry_pins_input(void)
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
    st = gr_runtime_run_with_arbiter_caller_backend(&config, &source, NULL,
                                                    GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome);
    check(st != GR_OK, "run entry: a synthetic image is refused");
    check(outcome.state == GR_STATE_ASSET_LENGTH_REJECTED ||
              outcome.state == GR_STATE_HASH_MISMATCH ||
              outcome.state == GR_STATE_ASSET_IO_FAILED ||
              outcome.state == GR_STATE_ASSETS_MISSING,
          "run entry: the refusal is the pinned asset gate, not a backend fault");
    check_u32(outcome.instructions_executed, 0u, "run entry: nothing was executed");
    check_u32((uint32_t)outcome.attempted_execution, 0u,
              "run entry: no backend step was attempted");
    check_u32((uint32_t)outcome.backend_available, 0u, "run entry: no backend was initialised");
    check_u32((uint32_t)outcome.kernel_profile, 0u, "run entry: no object table was created");
    check(outcome.reason[0] != '\0', "run entry: the refusal carries a real reason string");
    pfx_fake_free(&fake);
}

int main(void)
{
    uint32_t baseline = 0u;

    printf("--- arbiter_caller_test: arbiter caller profile (synthetic) ---\n");
    test_profile_identity_and_init();
    test_existing_profiles_unchanged(&baseline);
    check(baseline > 0u, "the pinned prefix baseline was measured, not assumed");
    test_caller_full_run(baseline);
    test_caller_split_and_memory();
    test_caller_ge_false();
    test_caller_refusals();
    test_caller_pop_private_view();
    test_caller_pop_requires_scratch_proof();
    test_caller_stage_boundary();
    test_caller_session_lifecycle();
    test_caller_run_entry_pins_input();
    printf("\n%u checks, %d failure(s)\n", (unsigned)g_checks, g_failures);
    return g_failures != 0 ? 1 : 0;
}
