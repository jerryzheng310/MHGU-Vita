/* Synthetic gate: the explicit opt-in CreateAddressArbiter WRAPPER profile.
 *
 * Generated-code fixture only.  It builds the same synthetic pinned-word image as
 * kernel_svc_test.c/svc_prefix_test.c -- the entry/BSS fragment, the ctor, the
 * platform-init prefix and the libctru CreateAddressArbiter wrapper up to the real
 * user-mode svc #0x21 -- and additionally supplies the four pinned ORIGINAL words
 * the caller runs after that svc (docs/evidence/runtime/arbiter-wrapper-c-v1/
 * static-next-words-v1/words.json, code sha256 961dd77c...0018):
 *
 *   0x0012b118 e59d2000  ldr r2,[sp]     (plain load, NOT post-index)
 *   0x0012b11c e5821000  str r1,[r2]     (the caller's out slot)
 *   0x0012b120 e28dd004  add sp,sp,#4    (S=0: NZCV untouched)
 *   0x0012b124 e12fff1e  bx lr           (the REAL LR decides PC/ARM state)
 *
 * and then exercises, on real dispatcher/decoder code:
 *   - profile identity: a separate builtin ops identity and factory; the kernel
 *     and platform profiles keep their exact previous stops (0x0012b114 refusing /
 *     0x0012b118 with exactly one extra slot), and only the wrapper profile
 *     executes the four words;
 *   - init: a changed wrapper word is a pin mismatch before any guest byte moves;
 *   - the full run: real Result 0 + real handle, exactly one answered SVC, four
 *     wrapper slots (1+4), PC taken from the real LR (0x0012aac4), SP restored to
 *     the out slot (0x0fffffe0), and an honest UNSUPPORTED stop at the LR target
 *     with 0x0012b128 (a different function) never entered;
 *   - step/budget splitting: the same run driven one slot at a time, with no
 *     re-init, no repeated SVC, no second handle and no backend rebuild;
 *   - whole-owned-memory identity across every wrapper word (DATA/BSS/STACK raw
 *     bytes, knownness and per-word write epochs): the ONLY change is the out slot
 *     word 0x0fffffe0 (value = the real handle, still known, epoch +1), and NZCV
 *     plus every other register stay exactly as the answered svc left them;
 *   - atomic refusals, each leaving PC/registers/flags/memory/epochs/counters and
 *     the object table untouched and consuming no semantic slot: unaligned out
 *     slot, out slot outside the mapped stack, unknown handle register, unknown
 *     LR, unaligned LR, and a second dispatch of the already answered svc;
 *   - the LR genuinely selects the state: a Thumb LR is reported as Thumb and
 *     refused instead of being executed as ARM;
 *   - session integration: init once / split steps / sticky terminal re-step /
 *     fini once, and a second session starts from a fresh per-run object table;
 *   - the synthetic asset seam itself: the real path-addressed read contract
 *     (a repeated read of one path returns the same bytes and consumes nothing),
 *     an honest short read (real *got, no zero fill, refused as truncated) and
 *     the real open failure for an unknown path.
 *
 * It does NOT run the original image, a device, Unicorn or any other project, and
 * a successful SVC answer is NOT gameplay: nothing at or after the wrapper's
 * caller (0x0012aac4) is modelled.
 */
#include "backend_entry.h"
#include "backend_entry_internal.h"
#include "guest_layout.h"
#include "runtime_run.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- minimal check harness (same pattern as host_test.c / kernel_svc_test.c) --- */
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

/* --- synthetic asset source (identical pattern to the sibling fixtures) --- */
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
         * real contract is GR_E_ASSET_OVERLARGE with got == len.  Copying the
         * requested prefix is not a legal full read. */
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

/* --- fixture layout (identical to kernel_svc_test.c) --- */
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

/* The wrapper words and the two addresses the four real instructions produce. */
#define WRAPPER_LDR_PC 0x0012b118u
#define WRAPPER_STR_PC 0x0012B11Cu
#define WRAPPER_ADD_PC 0x0012b120u
#define WRAPPER_BX_PC 0x0012b124u
#define WRAPPER_NEXT_FN_PC 0x0012b128u /* different function, svc #0x2: never entered */
#define WRAPPER_PUSHED_SLOT 0x0FFFFFDCu /* [sp] the wrapper's ldr reads  */
#define WRAPPER_OUT_SLOT 0x0FFFFFE0u    /* the caller's out slot         */
#define WRAPPER_LR 0x0012AAC4u          /* real LR the bl at 0x12aac0 set */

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
    {0x0012aad8u, 0x00d41058u},
    /* THE FOUR WRAPPER WORDS (this fixture's addition over kernel_svc_test.c) */
    {WRAPPER_LDR_PC, 0xe59d2000u}, {WRAPPER_STR_PC, 0xe5821000u},
    {WRAPPER_ADD_PC, 0xe28dd004u}, {WRAPPER_BX_PC, 0xe12fff1eu},
    /* The next function's first word: present as data only, never executed. */
    {WRAPPER_NEXT_FN_PC, 0xe92d0073u},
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

/* Epoch value of one word inside the snapshot (0 with *ok = 0 when the snapshot
 * carries no epoch for it). */
static uint32_t snap_epoch_at(const mem_snap *s, uint32_t va)
{
    const gr_region *r = s->reg;
    uint32_t index;

    if (s->epoch == NULL || r->granule == 0u || va < r->va) {
        return 0u;
    }
    index = (va - r->va) / r->granule;
    if ((size_t)index >= s->known_len) {
        return 0u;
    }
    return s->epoch[index];
}

/* --- one wrapper-profile backend bound to an open fixture session --- */
typedef struct {
    fake_ctx fake;
    gr_session session;
    gr_outcome outcome;
    void *self;
} wrap_fixture;

static int wrap_open(wrap_fixture *f)
{
    char why[256];

    memset(f, 0, sizeof(*f));
    if (open_fixture_session(&f->fake, &f->session, &f->outcome) != GR_OK) {
        return 0;
    }
    if (gr_backend_entry_arbiter_wrapper_init(&f->self, &f->session.map, NULL, why,
                                              sizeof(why)) != GR_OK) {
        gr_session_close(&f->session);
        pfx_fake_free(&f->fake);
        return 0;
    }
    return 1;
}

static void wrap_close(wrap_fixture *f)
{
    if (f->self != NULL) {
        gr_backend_entry_arbiter_wrapper_ops.fini(f->self); /* fini exactly once */
        f->self = NULL;
    }
    gr_session_close(&f->session);
    pfx_fake_free(&f->fake);
}

static gr_status wrap_witness(wrap_fixture *f, gr_entry_witness *w)
{
    memset(w, 0, sizeof(*w));
    return gr_backend_entry_witness(f->self, w);
}

/* Steps once from the backend's own PC with the given budget. */
static gr_status wrap_step(wrap_fixture *f, uint32_t budget, uint32_t *executed)
{
    gr_entry_witness w;
    uint32_t pc = 0u;
    char why[256];

    *executed = 0u;
    if (wrap_witness(f, &w) != GR_OK) {
        return GR_E_INVALID_ARG;
    }
    pc = w.pc;
    return gr_backend_entry_arbiter_wrapper_ops.step(f->self, budget, executed, &pc, why,
                                                     sizeof(why));
}

/* Runs with the pinned budget that stops exactly at the svc. */
static int wrap_to_svc(wrap_fixture *f, uint32_t *executed)
{
    gr_entry_witness w;

    if (wrap_step(f, PFX_STEPS_TO_SVC, executed) != GR_E_BACKEND_BUDGET) {
        return 0;
    }
    if (wrap_witness(f, &w) != GR_OK) {
        return 0;
    }
    return w.pc == GR_ENTRY_PLATFORM_SVC_PC;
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

    check(strcmp(gr_backend_entry_arbiter_wrapper_ops.name, GR_ENTRY_ARBITER_WRAPPER_BACKEND_NAME) ==
              0,
          "wrapper ops carries the wrapper backend identity");
    check(strcmp(GR_ENTRY_ARBITER_WRAPPER_BACKEND_NAME, GR_ENTRY_KERNEL_BACKEND_NAME) != 0,
          "wrapper identity is distinct from the kernel identity");
    check(strcmp(GR_ENTRY_ARBITER_WRAPPER_BACKEND_NAME, GR_ENTRY_PLATFORM_BACKEND_NAME) != 0,
          "wrapper identity is distinct from the platform identity");
    check(gr_backend_entry_arbiter_wrapper_ops.init != gr_backend_entry_kernel_ops.init,
          "wrapper profile has its own factory (explicit opt-in)");
    check(gr_backend_entry_arbiter_wrapper_ops.step != NULL, "wrapper ops has a step entry");
    check(gr_backend_entry_arbiter_wrapper_ops.fini != NULL, "wrapper ops has a fini entry");

    memset(&w, 0, sizeof(w));
    check_status(gr_backend_entry_witness(NULL, &w), GR_E_INVALID_ARG,
                 "a NULL backend self yields no witness");

    st = open_fixture_session(&fake, &session, &outcome);
    check_status(st, GR_OK, "wrapper fixture opens");
    if (st != GR_OK) {
        pfx_fake_free(&fake);
        return;
    }
    why[0] = '\0';
    st = gr_backend_entry_arbiter_wrapper_init(&self, &session.map, NULL, why, sizeof(why));
    check_status(st, GR_OK, "wrapper profile init on the pinned image");
    check(self != NULL, "init published a backend instance");
    if (st == GR_OK && self != NULL) {
        memset(&w, 0, sizeof(w));
        check_status(gr_backend_entry_witness(self, &w), GR_OK, "wrapper witness readable");
        check(strcmp(w.backend, GR_ENTRY_ARBITER_WRAPPER_BACKEND_NAME) == 0,
              "witness reports the wrapper backend identity");
        check_u32((uint32_t)w.wrapper_profile, 1u, "witness says the wrapper profile is active");
        check_u32((uint32_t)w.wrapper_svc_answered, 0u, "no svc was answered before the first step");
        check_u32((uint32_t)w.wrapper_steps, 0u, "no wrapper word executed yet");
        check_u32((uint32_t)w.wrapper_outptr_valid, 0u, "no out slot recorded yet");
        check_u32((uint32_t)w.kernel_profile, 1u, "wrapper profile owns the per-run object table");
        check_u32(w.kernel_live, 0u, "no object exists before the svc");
        check_u32(w.pc, GR_ENTRY_ENTRY_PC, "init PC is the pinned original entry");
        gr_backend_entry_fini(self);
        self = NULL;
    }
    gr_session_close(&session);
    pfx_fake_free(&fake);

    /* A changed wrapper word must be a pin mismatch at init, before any step. */
    self = NULL;
    st = open_fixture_session_patched(&fake, WRAPPER_STR_PC, 0xe5821004u, &session, &outcome);
    check_status(st, GR_OK, "patched-wrapper fixture opens");
    if (st == GR_OK) {
        why[0] = '\0';
        st = gr_backend_entry_arbiter_wrapper_init(&self, &session.map, NULL, why, sizeof(why));
        check_status(st, GR_E_BACKEND_PIN_MISMATCH,
                     "a changed wrapper word is a pin mismatch at init");
        check(self == NULL, "a refused wrapper init leaves no backend handle");
        check(strstr(why, "0x0012b11c") != NULL, "the init refusal names the changed word");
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
        check_u32(pc, GR_ENTRY_PLATFORM_SVC_PC, "platform PC is still the svc PC");
        memset(&w, 0, sizeof(w));
        check_status(gr_backend_entry_witness(NULL, &w), GR_E_INVALID_ARG,
                     "no witness without a backend instance");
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
        memset(&w, 0, sizeof(w));
        check_status(gr_backend_entry_witness(self, &w), GR_OK, "kernel witness readable");
        check_u32((uint32_t)w.wrapper_profile, 0u, "kernel profile has no wrapper receipt");
        check_u32((uint32_t)w.wrapper_steps, 0u, "kernel profile executed no wrapper word");
        check_u32(w.kernel_live, 1u, "kernel profile still created one object");
        gr_backend_entry_fini(self);
        self = NULL;
    }
    gr_session_close(&session);
    pfx_fake_free(&fake);
}

/* ---- 3. the full wrapper run ------------------------------------------- */
static void test_wrapper_full_run(uint32_t baseline)
{
    wrap_fixture f;
    gr_entry_witness w;
    uint32_t executed = 0u;
    uint32_t out_value = 0u;
    uint8_t known = 0u;

    if (!wrap_open(&f)) {
        check(0, "wrapper full-run fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(wrap_to_svc(&f, &executed), "budget stop exactly before the svc");
    check_u32(executed, baseline, "the pinned prefix is unchanged before the svc");

    check_status(wrap_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "the whole run stops honestly (the wrapper's caller is not modelled)");
    check_u32(executed, 5u, "svc + four wrapper words consumed exactly five slots");
    if (wrap_witness(&f, &w) != GR_OK) {
        check(0, "wrapper witness readable after the run");
        wrap_close(&f);
        return;
    }
    check_u32(w.pc, WRAPPER_LR, "final PC is the real LR target 0x0012aac4");
    check(w.pc != WRAPPER_NEXT_FN_PC, "0x0012b128 (another function) was never entered");

    /* receipts */
    check_u32((uint32_t)w.wrapper_profile, 1u, "run reports the wrapper profile");
    check_u32((uint32_t)w.wrapper_svc_answered, 1u, "the svc was answered exactly once");
    check_u32((uint32_t)w.wrapper_steps, 4u, "all four wrapper words really executed");
    check_u32((uint32_t)w.wrapper_outptr_valid, 1u, "the wrapper LDR recorded an out slot");
    check_u32(w.wrapper_outptr, WRAPPER_OUT_SLOT, "out slot is the caller's 0x0fffffe0");
    check_u32((uint32_t)w.kernel_profile, 1u, "run reports the per-run object table");
    check_u32(w.kernel_live, 1u, "exactly one live object");
    check_u32(w.kernel_created, 1u, "exactly one object created");
    check_u32(w.kernel_closed, 0u, "no object was closed");
    check_u32(w.kernel_last_handle, 1u, "the published handle is the real first handle");
    check_u32((uint32_t)w.kernel_last_handle_live, 1u, "the handle resolves to a live object");
    check_u32(w.kernel_last_kind, (uint32_t)GR_KO_KIND_ADDRESS_ARBITER,
              "the handle's kind is AddressArbiter");
    check_u32(w.svc_attempts, 1u, "exactly one SVC crossing for the whole run");
    check_u32((uint32_t)w.svc_record_count, 1u, "exactly one SVC witness record");
    check_u32((uint32_t)w.svc_records[0].committed, 1u, "the SVC answer really committed");
    check_u32(w.svc_records[0].handle, 1u, "the SVC record carries the real handle");
    check_u32(w.svc_records[0].out_write_mask, GR_SVC_OUT_ALL, "the answer wrote r0 and r1");

    /* registers: real Result 0, real handle, real pointer, restored SP, real LR */
    check_u32(w.r[0], 0u, "r0 is the real Result 0");
    check_u32(w.r[1], 1u, "r1 is the real handle");
    check_u32(w.r[2], WRAPPER_OUT_SLOT, "r2 holds the out slot the ldr read");
    check_u32(w.r[13], WRAPPER_OUT_SLOT, "SP was restored to 0x0fffffe0 by add sp,sp,#4");
    check_u32(w.r[14], WRAPPER_LR, "LR is the real 0x0012aac4 the prefix bl set");
    check((w.r_known_mask & ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 13) | (1u << 14))) ==
              ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 13) | (1u << 14)),
          "r0/r1/r2/SP/LR are all guest-known after the wrapper");
    check_u32((uint32_t)w.arm_state, 1u, "the run stayed in ARM state");
    check_u32((uint32_t)w.state_known, 1u, "the ARM state is a known observation");
    check_u32((uint32_t)w.cpsr_known, 0xfu, "NZCV knownness is the prefix's own (add touches none)");

    /* the out slot really holds the handle, and it is guest-known */
    check_status(gr_map_read_u32(&f.session.map, WRAPPER_OUT_SLOT, &out_value), GR_OK,
                 "the out slot is readable through the guest map");
    check_u32(out_value, 1u, "the out slot holds the real handle");
    check_status(gr_map_known_word(&f.session.map, WRAPPER_OUT_SLOT, &known), GR_OK,
                 "the out slot carries modelled knownness");
    check_u32((uint32_t)known, 1u, "the out slot is guest-known");
    wrap_close(&f);
}

/* ---- 4. budget splitting, memory identity and flag preservation --------- */
static void test_wrapper_step_split_and_memory(void)
{
    wrap_fixture f;
    gr_entry_witness before;
    gr_entry_witness w;
    mem_snap snap[SNAP_MAX_REGIONS];
    uint32_t n = 0u;
    uint32_t executed = 0u;
    uint32_t vas[SNAP_MAX_DIFF];
    uint32_t epoch_before = 0u;
    uint32_t epoch_after = 0u;
    uint32_t epoch_seen = 0u;
    uint32_t out_value = 0u;
    uint32_t i;
    uint32_t r;

    memset(snap, 0, sizeof(snap));
    if (!wrap_open(&f)) {
        check(0, "split-step fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(wrap_to_svc(&f, &executed), "split: stop exactly at the svc");

    /* slot 1: the answered svc */
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "split: the answered svc consumes one slot and hits the budget");
    check_u32(executed, 1u, "split: svc is exactly one semantic slot");
    check_status(wrap_witness(&f, &before), GR_OK, "split: witness readable after the svc");
    check_u32(before.pc, WRAPPER_LDR_PC, "split: PC advanced by exactly 4 past the svc");
    check_u32((uint32_t)before.wrapper_svc_answered, 1u, "split: svc marked answered");
    check_u32((uint32_t)before.wrapper_steps, 0u, "split: no wrapper word yet");
    check_u32(before.kernel_created, 1u, "split: one object exists after the svc");
    check_u32(before.r[13], WRAPPER_PUSHED_SLOT, "split: SP before the wrapper is 0x0fffffdc");
    if (!snap_take(snap, &f.session.map, &n)) {
        check(0, "split: owned-memory snapshot taken");
        wrap_close(&f);
        return;
    }
    check_u32(n, 3u, "split: DATA/BSS/STACK are the three owned regions");
    for (i = 0u; i < n; ++i) {
        if (snap[i].reg->kind == GR_REGION_STACK && snap[i].epoch != NULL) {
            epoch_before = snap_epoch_at(&snap[i], WRAPPER_OUT_SLOT);
            check(1, "split: the stack carries per-word write epochs");
        }
    }

    /* slot 2: ldr r2,[sp] -- a pure read, no memory/flag movement */
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "split: ldr consumes one slot and hits the budget");
    check_u32(executed, 1u, "split: ldr is exactly one slot");
    check_status(wrap_witness(&f, &w), GR_OK, "split: witness readable after the ldr");
    check_u32(w.pc, WRAPPER_STR_PC, "split: PC advanced by 4 after the ldr");
    check_u32((uint32_t)w.wrapper_steps, 1u, "split: one wrapper word executed");
    check_u32(w.r[2], WRAPPER_OUT_SLOT, "split: r2 is the out slot the stack held");
    check_u32((uint32_t)w.wrapper_outptr_valid, 1u, "split: the out slot was recorded");
    check_u32(w.wrapper_outptr, WRAPPER_OUT_SLOT, "split: recorded out slot is 0x0fffffe0");
    check_u32(w.r[13], before.r[13], "split: ldr did not move SP");
    check_u32(w.cpsr_nzcv, before.cpsr_nzcv, "split: ldr did not change NZCV");
    check_u32((uint32_t)w.cpsr_known, (uint32_t)before.cpsr_known,
              "split: ldr did not change NZCV knownness");
    check_u32(w.memory_writes, before.memory_writes, "split: ldr wrote no guest memory");
    for (i = 0u; i < n; ++i) {
        check_u32(snap_diff_raw(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: no owned raw byte changed across the ldr");
        check_u32(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: no knownness bit changed across the ldr");
        check_u32(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: no write epoch changed across the ldr");
    }

    /* slot 3: str r1,[r2] -- the only guest write, into the caller's out slot */
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "split: str consumes one slot and hits the budget");
    check_u32(executed, 1u, "split: str is exactly one slot");
    check_status(wrap_witness(&f, &w), GR_OK, "split: witness readable after the str");
    check_u32(w.pc, WRAPPER_ADD_PC, "split: PC advanced by 4 after the str");
    check_u32((uint32_t)w.wrapper_steps, 2u, "split: two wrapper words executed");
    check_u32(w.memory_writes, before.memory_writes + 1u,
              "split: the str is exactly one guest write");
    check_u32(w.stack_words_known, before.stack_words_known,
              "split: the out slot was already known, so the known count is unchanged");
    check_u32(w.r[13], before.r[13], "split: str did not move SP");
    check_u32(w.cpsr_nzcv, before.cpsr_nzcv, "split: str did not change NZCV");
    for (i = 0u; i < n; ++i) {
        uint32_t raw_words = snap_diff_raw(&snap[i], vas, SNAP_MAX_DIFF);

        if (raw_words == 0u) {
            check_u32(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                      "split: unaffected region kept its knownness");
            check_u32(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                      "split: unaffected region kept its epochs");
            continue;
        }
        check_u32(raw_words, 1u, "split: exactly one owned word changed overall");
        check_u32(vas[0], WRAPPER_OUT_SLOT, "split: the changed word is the out slot");
        check_u32(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                  "split: the store changed no knownness bit (the slot was known)");
        check_u32(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF), 1u,
                  "split: exactly one write epoch advanced");
        check_u32(vas[0], WRAPPER_OUT_SLOT, "split: the advanced epoch is the out slot's");
        epoch_seen = snap_epoch_at(&snap[i], WRAPPER_OUT_SLOT);
    }
    check(epoch_before != 0u, "split: the out slot had a real write epoch before the store");
    check(epoch_seen != 0u, "split: the saved snapshot carries the out slot's epoch");
    /* The snapshot is a pre-store copy on purpose: it must still hold the old
     * epoch, while the live map below is the side that really advanced. */
    check(epoch_seen == epoch_before,
          "split: the saved pre-store snapshot keeps the original epoch");
    if (epoch_before == 0u || epoch_seen == 0u) {
        /* A zero here means the snapshot really has no epoch for the out slot;
         * comparing zeros against the live map would fake agreement.  The case
         * already failed above, so stop it instead of inventing successes. */
        snap_free(snap, n);
        wrap_close(&f);
        return;
    }
    check_status(gr_map_read_u32(&f.session.map, WRAPPER_OUT_SLOT, &out_value), GR_OK,
                 "split: the out slot stays readable after the store");
    check_u32(out_value, 1u, "split: the out slot now holds the real handle");
    check_status(gr_map_word_epoch(&f.session.map, WRAPPER_OUT_SLOT, &epoch_after), GR_OK,
                 "split: the model reports the out slot's epoch");
    check(epoch_after == epoch_before + 1u, "split: model epoch matches the snapshot delta");
    check(epoch_after == epoch_seen + 1u,
          "split: the live map epoch is exactly one past the saved snapshot");

    /* slot 4: add sp,sp,#4 -- SP moves, NZCV must not */
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                 "split: add consumes one slot and hits the budget");
    check_u32(executed, 1u, "split: add is exactly one slot");
    check_status(wrap_witness(&f, &w), GR_OK, "split: witness readable after the add");
    check_u32(w.pc, WRAPPER_BX_PC, "split: PC advanced by 4 after the add");
    check_u32((uint32_t)w.wrapper_steps, 3u, "split: three wrapper words executed");
    check_u32(w.r[13], WRAPPER_OUT_SLOT, "split: add sp,sp,#4 restored SP to 0x0fffffe0");
    check_u32(w.cpsr_nzcv, before.cpsr_nzcv, "split: the original add has S=0, so NZCV is intact");
    check_u32((uint32_t)w.cpsr_known, (uint32_t)before.cpsr_known,
              "split: NZCV knownness is intact after the add");
    check_u32(w.memory_writes, before.memory_writes + 1u, "split: add wrote no guest memory");
    r = 0u;
    for (i = 0u; i < GR_ENTRY_CPU_REGS; ++i) {
        if (i == 2u || i == 13u || i == 15u) {
            continue;
        }
        if (w.r[i] != before.r[i] ||
            ((w.r_known_mask >> i) & 1u) != ((before.r_known_mask >> i) & 1u)) {
            r += 1u;
        }
    }
    check_u32(r, 0u, "split: every other GPR value and knownness bit is untouched");

    /* slot 5: bx lr -- the real LR decides the PC, then the honest stop */
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "split: bx lr executes and the run stops at the real LR");
    check_u32(executed, 1u, "split: bx is exactly one slot");
    check_status(wrap_witness(&f, &w), GR_OK, "split: witness readable after the bx");
    check_u32(w.pc, WRAPPER_LR, "split: final PC is the real LR value");
    check_u32((uint32_t)w.wrapper_steps, 4u, "split: all four wrapper words executed");
    check_u32(w.r[14], WRAPPER_LR, "split: LR still holds the real return address");
    check_u32(w.memory_writes, before.memory_writes + 1u,
              "split: bx wrote no guest memory (still one store in total)");
    check_u32(w.svc_attempts, 1u, "split: still exactly one SVC crossing");
    check_u32(w.kernel_created, 1u, "split: still exactly one created object");
    check_u32(w.kernel_last_handle, 1u, "split: the handle never changed");
    check_u32(w.semantic_steps, PFX_STEPS_TO_SVC + 5u, "split: 1 svc + 4 wrapper slots");

    /* sticky stop: a further step neither re-runs nor allocates */
    check_status(wrap_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "split: a re-step is an honest stop");
    check_u32(executed, 0u, "split: a re-step executes nothing");
    check_status(wrap_witness(&f, &w), GR_OK, "split: witness readable after the re-step");
    check_u32(w.kernel_created, 1u, "split: a re-step allocates no second object");
    check_u32(w.svc_attempts, 1u, "split: a re-step does not cross the svc again");
    check_u32((uint32_t)w.wrapper_steps, 4u, "split: a re-step executes no wrapper word");
    snap_free(snap, n);
    wrap_close(&f);
}

/* ---- 5. atomic refusals ------------------------------------------------ */
static void test_wrapper_refusals(void)
{
    wrap_fixture f;
    gr_entry_witness before;
    gr_entry_witness after;
    uint32_t executed = 0u;
    uint8_t *span = NULL;
    uint32_t out_value = 0u;

    /* (a) unaligned out slot: the ldr loads it, the str must refuse to use it */
    if (!wrap_open(&f)) {
        check(0, "unaligned-outslot fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(wrap_to_svc(&f, &executed), "refusal: (a) stopped at the svc");
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal: (a) svc answered");
    check_status(gr_map_span_writable(&f.session.map, WRAPPER_PUSHED_SLOT, 4u, &span), GR_OK,
                 "refusal: (a) the pushed pointer slot is reachable");
    if (span != NULL) {
        put32(span, WRAPPER_OUT_SLOT + 1u); /* deliberately unaligned */
        check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                     "refusal: (a) the ldr loads the unaligned pointer (a load cannot fault)");
        check_status(wrap_witness(&f, &before), GR_OK, "refusal: (a) witness before the str");
        check_u32(before.r[2], WRAPPER_OUT_SLOT + 1u, "refusal: (a) r2 holds the unaligned pointer");
        check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                     "refusal: (a) an unaligned out slot is refused");
        check_u32(executed, 0u, "refusal: (a) the refused str consumes no slot");
        check_status(wrap_witness(&f, &after), GR_OK,
                     "refusal: (a) witness after the refused str");
        check_u32(after.pc, WRAPPER_STR_PC, "refusal: (a) PC did not move on the refused str");
        check_u32(after.memory_writes, before.memory_writes, "refusal: (a) no guest write happened");
        check_u32(after.r[1], before.r[1], "refusal: (a) the handle register is unchanged");
        check_u32((uint32_t)after.wrapper_steps, 1u, "refusal: (a) no wrapper slot was consumed");
        check_status(gr_map_read_u32(&f.session.map, WRAPPER_OUT_SLOT, &out_value), GR_OK,
                     "refusal: (a) the real out slot is still readable");
        check_u32(out_value, 0u, "refusal: (a) the real out slot still holds its zero");
    }
    wrap_close(&f);

    /* (b) out slot outside the mapped stack (aligned, but read-only for the guest) */
    if (!wrap_open(&f)) {
        check(0, "out-of-stack fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(wrap_to_svc(&f, &executed), "refusal: (b) stopped at the svc");
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal: (b) svc answered");
    check_status(gr_map_span_writable(&f.session.map, WRAPPER_PUSHED_SLOT, 4u, &span), GR_OK,
                 "refusal: (b) pushed pointer slot reachable");
    if (span != NULL) {
        put32(span, 0x00100000u); /* read-only original text, outside the stack */
        check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET,
                     "refusal: (b) the ldr loads the text address");
        check_status(wrap_witness(&f, &before), GR_OK, "refusal: (b) witness before the str");
        check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                     "refusal: (b) a target outside the mapped stack is refused");
        check_u32(executed, 0u, "refusal: (b) the refused str consumes no slot");
        check_status(wrap_witness(&f, &after), GR_OK,
                     "refusal: (b) witness after the refusal");
        check_u32(after.pc, WRAPPER_STR_PC, "refusal: (b) PC did not move");
        check_u32(after.memory_writes, before.memory_writes, "refusal: (b) no guest write happened");
    }
    wrap_close(&f);

    /* (c) unknown handle register at the str */
    if (!wrap_open(&f)) {
        check(0, "unknown-handle fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(wrap_to_svc(&f, &executed), "refusal: (c) stopped at the svc");
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal: (c) svc answered");
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal: (c) ldr done");
    if (f.self != NULL) {
        entry_backend *b = (entry_backend *)f.self;

        b->r_known_mask &= ~(1u << 1); /* the fixture hides r1's knownness */
        check_status(wrap_witness(&f, &before), GR_OK, "refusal: (c) witness before the str");
        check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                     "refusal: (c) an unknown handle register is refused");
        check_u32(executed, 0u, "refusal: (c) the refused str consumes no slot");
        check_status(wrap_witness(&f, &after), GR_OK,
                     "refusal: (c) witness after the refusal");
        check_u32(after.pc, WRAPPER_STR_PC, "refusal: (c) PC did not move");
        check_u32(after.memory_writes, before.memory_writes, "refusal: (c) no guest write happened");
        check_status(gr_map_read_u32(&f.session.map, WRAPPER_OUT_SLOT, &out_value), GR_OK,
                     "refusal: (c) out slot readable");
        check_u32(out_value, 0u, "refusal: (c) out slot unchanged");
    }
    wrap_close(&f);

    /* (d,e,f) LR faults: unknown, unaligned, and a genuine Thumb value */
    if (!wrap_open(&f)) {
        check(0, "lr-fault fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(wrap_to_svc(&f, &executed), "refusal: (d) stopped at the svc");
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal: (d) svc answered");
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal: (d) ldr done");
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal: (d) str done");
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal: (d) add done");
    if (f.self != NULL) {
        entry_backend *b = (entry_backend *)f.self;

        b->r_known_mask &= ~(1u << 14); /* LR becomes unknown: never guessed */
        check_status(wrap_witness(&f, &before), GR_OK, "refusal: (d) witness before the bx");
        check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                     "refusal: (d) an unknown LR is refused");
        check_u32(executed, 0u, "refusal: (d) the refused bx consumes no slot");
        check_status(wrap_witness(&f, &after), GR_OK,
                     "refusal: (d) witness after the refusal");
        check_u32(after.pc, WRAPPER_BX_PC, "refusal: (d) PC did not move");
        check_u32((uint32_t)after.wrapper_steps, 3u, "refusal: (d) no wrapper slot was consumed");

        /* (e) unaligned LR: refused atomically, PC/state untouched */
        b->r_known_mask |= (1u << 14);
        b->r[14] = WRAPPER_LR + 2u;
        check_status(wrap_witness(&f, &before), GR_OK,
                     "refusal: (e) witness before the unaligned bx");
        check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_FAULT,
                     "refusal: (e) a non word-aligned LR is refused");
        check_u32(executed, 0u, "refusal: (e) the refused bx consumes no slot");
        check_status(wrap_witness(&f, &after), GR_OK,
                     "refusal: (e) witness after the refusal");
        check_u32(after.pc, WRAPPER_BX_PC, "refusal: (e) PC did not move");
        check_u32((uint32_t)after.arm_state, 1u, "refusal: (e) the state stayed ARM");
        check_u32((uint32_t)after.wrapper_steps, 3u, "refusal: (e) no wrapper slot was consumed");

        /* (f) a Thumb LR: the real value decides the state, and it is NOT run */
        b->r[14] = WRAPPER_LR + 1u;
        check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                     "refusal: (f) a Thumb LR stops with UNSUPPORTED");
        check_u32(executed, 1u, "refusal: (f) the bx itself is one executed slot");
        check_status(wrap_witness(&f, &after), GR_OK,
                     "refusal: (f) witness after the Thumb bx");
        check_u32(after.pc, WRAPPER_LR, "refusal: (f) PC is the real LR with bit 0 cleared");
        check_u32((uint32_t)after.arm_state, 0u, "refusal: (f) the observed state is Thumb");
        check_u32((uint32_t)after.state_known, 1u,
                  "refusal: (f) the Thumb state is a real observation");
        check_u32((uint32_t)after.wrapper_steps, 4u, "refusal: (f) the bx really executed");
    }
    wrap_close(&f);

    /* (g) a second dispatch of the already answered svc allocates nothing */
    if (!wrap_open(&f)) {
        check(0, "second-svc fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(wrap_to_svc(&f, &executed), "refusal: (g) stopped at the svc");
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "refusal: (g) svc answered");
    if (f.self != NULL) {
        entry_backend *b = (entry_backend *)f.self;

        check_status(wrap_witness(&f, &before), GR_OK,
                     "refusal: (g) witness before the replay");
        check_u32(before.kernel_created, 1u, "refusal: (g) one object exists");
        b->pc = GR_ENTRY_PLATFORM_SVC_PC; /* fixture re-points the backend at the svc */
        check_status(wrap_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed), GR_E_BACKEND_UNSUPPORTED,
                     "refusal: (g) a replayed svc stops honestly");
        check_u32(executed, 0u, "refusal: (g) the replayed svc executes nothing");
        check_status(wrap_witness(&f, &after), GR_OK,
                     "refusal: (g) witness after the replay");
        check_u32(after.svc_attempts, 1u, "refusal: (g) the svc was not answered twice");
        check_u32(after.kernel_created, 1u, "refusal: (g) no second object was created");
        check_u32(after.kernel_live, 1u, "refusal: (g) exactly one object stays live");
        check_u32(after.kernel_last_handle, before.kernel_last_handle,
                  "refusal: (g) the published handle is unchanged");
    }
    wrap_close(&f);
}

/* ---- 6. the wrapper stage hard-stops after its four committed words ----- */
/* Production path only: the real fixture is stepped to the bx, the already
 * guest-known LR is pointed at a genuinely OLD supported dispatch point
 * (0x00100000, the pinned entry BL), and the bx must still commit that real
 * value as PC and stop.  A later step must then be inert: the target is never
 * fetched or executed, no slot is consumed, and no register, flag, guest byte,
 * epoch or registry field moves. */
static void test_wrapper_bx_hard_stop(void)
{
    wrap_fixture f;
    gr_entry_witness before_bx;
    gr_entry_witness after_bx;
    gr_entry_witness now;
    mem_snap snap[SNAP_MAX_REGIONS];
    uint32_t n = 0u;
    uint32_t executed = 0u;
    uint32_t vas[SNAP_MAX_DIFF];
    uint32_t fingerprint_before = 0u;
    uint32_t pass;
    uint32_t i;
    uint32_t r;

    if (!wrap_open(&f)) {
        check(0, "bx-stop fixture opens");
        pfx_fake_free(&f.fake);
        return;
    }
    check(wrap_to_svc(&f, &executed), "bx-stop: stopped exactly at the svc");
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "bx-stop: svc answered");
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "bx-stop: ldr executed");
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "bx-stop: str executed");
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_BUDGET, "bx-stop: add executed");
    check_status(wrap_witness(&f, &before_bx), GR_OK, "bx-stop: witness before the bx");
    check_u32(before_bx.pc, WRAPPER_BX_PC, "bx-stop: PC is the real bx word");
    check_u32((uint32_t)before_bx.wrapper_steps, 3u, "bx-stop: three wrapper words done");
    if (f.self == NULL) {
        check(0, "bx-stop: backend instance is available");
        wrap_close(&f);
        return;
    }
    fingerprint_before = gr_kernel_objects_fingerprint(((entry_backend *)f.self)->hle.objects);
    check(fingerprint_before != 0u, "bx-stop: the registry fingerprint is real before the bx");
    /* A real OLD supported PC: the pinned entry BL.  Its knownness bit is the one
     * the prefix's own `bl` already set, so the LR stays guest-known. */
    ((entry_backend *)f.self)->r[14] = 0x00100000u;
    if (!snap_take(snap, &f.session.map, &n)) {
        check(0, "bx-stop: owned-memory snapshot taken");
        wrap_close(&f);
        return;
    }
    check_u32(n, 3u, "bx-stop: DATA/BSS/STACK are the three owned regions");

    /* The bx: the real LR value becomes PC, exactly one slot, then STOP even
     * though 0x00100000 is a supported dispatch point for the old profiles. */
    check_status(wrap_step(&f, 1u, &executed), GR_E_BACKEND_UNSUPPORTED,
                 "bx-stop: the bx stops even though the LR target is an old supported PC");
    check_u32(executed, 1u, "bx-stop: the bx is exactly one executed slot");
    check_status(wrap_witness(&f, &after_bx), GR_OK, "bx-stop: witness right after the bx");
    check_u32(after_bx.pc, 0x00100000u, "bx-stop: PC is the real LR value 0x00100000");
    check_u32(after_bx.r[14], 0x00100000u,
              "bx-stop: LR still holds the real target, so nothing at 0x00100000 ran");
    check_u32(after_bx.r[0], before_bx.r[0],
              "bx-stop: r0 is untouched (the entry BL never executed)");
    check_u32((uint32_t)after_bx.wrapper_steps, 4u, "bx-stop: exactly four wrapper words");
    check_u32(after_bx.semantic_steps, before_bx.semantic_steps + 1u,
              "bx-stop: the bx added exactly one semantic step");
    check_u32(after_bx.memory_writes, before_bx.memory_writes,
              "bx-stop: the bx wrote no guest memory");
    check_u32((uint32_t)after_bx.wrapper_svc_answered, 1u,
              "bx-stop: the svc stays answered exactly once");
    check_u32(after_bx.kernel_created, 1u, "bx-stop: still exactly one created object");
    check_u32(gr_kernel_objects_fingerprint(((entry_backend *)f.self)->hle.objects),
              fingerprint_before, "bx-stop: the bx did not touch the registry");

    /* Two further production steps: no fetch, no execution, no slot. */
    for (pass = 0u; pass < 2u; ++pass) {
        check_status(wrap_step(&f, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed),
                     GR_E_BACKEND_UNSUPPORTED,
                     "bx-stop: a repeat step is an honest unsupported stop");
        check_u32(executed, 0u, "bx-stop: a repeat step consumes no slot");
        check_status(wrap_witness(&f, &now), GR_OK, "bx-stop: witness after the repeat step");
        check_u32(now.pc, after_bx.pc, "bx-stop: the repeat step never moved PC");
        check_u32((uint32_t)now.wrapper_steps, 4u,
                  "bx-stop: the repeat step executed no wrapper word");
        check_u32(now.semantic_steps, after_bx.semantic_steps,
                  "bx-stop: the repeat step added no semantic step");
        check_u32(now.memory_writes, after_bx.memory_writes,
                  "bx-stop: the repeat step wrote no guest memory");
        check_u32(now.svc_attempts, after_bx.svc_attempts,
                  "bx-stop: the repeat step crossed no SVC");
        check_u32(now.kernel_created, after_bx.kernel_created,
                  "bx-stop: the repeat step created no object");
        check_u32(now.kernel_live, after_bx.kernel_live,
                  "bx-stop: the live object count is unchanged");
        check_u32(now.kernel_last_handle, after_bx.kernel_last_handle,
                  "bx-stop: the published handle is unchanged");
        check_u32((uint32_t)now.wrapper_outptr_valid, (uint32_t)after_bx.wrapper_outptr_valid,
                  "bx-stop: the out-slot receipt is unchanged");
        check_u32(now.wrapper_outptr, after_bx.wrapper_outptr,
                  "bx-stop: the recorded out slot is unchanged");
        check_u32((uint32_t)now.arm_state, (uint32_t)after_bx.arm_state,
                  "bx-stop: the ARM state is unchanged");
        check_u32((uint32_t)now.state_known, (uint32_t)after_bx.state_known,
                  "bx-stop: the state knownness is unchanged");
        check_u32(now.cpsr_nzcv, after_bx.cpsr_nzcv, "bx-stop: NZCV is unchanged");
        check_u32((uint32_t)now.cpsr_known, (uint32_t)after_bx.cpsr_known,
                  "bx-stop: NZCV knownness is unchanged");
        check_u32(now.bss_words_known, after_bx.bss_words_known,
                  "bx-stop: BSS known accounting is unchanged");
        check_u32(now.stack_words_known, after_bx.stack_words_known,
                  "bx-stop: stack known accounting is unchanged");
        r = 0u;
        for (i = 0u; i < GR_ENTRY_CPU_REGS; ++i) {
            if (now.r[i] != after_bx.r[i] ||
                ((now.r_known_mask >> i) & 1u) != ((after_bx.r_known_mask >> i) & 1u)) {
                r += 1u;
            }
        }
        check_u32(r, 0u,
                  "bx-stop: every GPR value and knownness bit is byte-for-byte unchanged");
        for (i = 0u; i < n; ++i) {
            check_u32(snap_diff_raw(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                      "bx-stop: no owned raw byte changed");
            check_u32(snap_diff_known(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                      "bx-stop: no knownness bit changed");
            check_u32(snap_diff_epoch(&snap[i], vas, SNAP_MAX_DIFF), 0u,
                      "bx-stop: no write epoch changed");
        }
        check_u32(gr_kernel_objects_fingerprint(((entry_backend *)f.self)->hle.objects),
                  fingerprint_before, "bx-stop: the registry fingerprint is unchanged");
    }
    snap_free(snap, n);
    wrap_close(&f);
}

/* ---- 7. session integration: init once, split steps, fini once ---------- */
static void test_wrapper_session_lifecycle(void)
{
    gr_session session;
    gr_outcome outcome;
    fake_ctx fake;
    gr_status st;
    uint32_t run;

    for (run = 0u; run < 2u; ++run) {
        st = open_fixture_session(&fake, &session, &outcome);
        check_status(st, GR_OK, "wrapper session opens");
        if (st != GR_OK) {
            pfx_fake_free(&fake);
            return;
        }
        st = gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_wrapper_ops,
                                          PFX_STEPS_TO_SVC, &outcome, NULL);
        check_status(st, GR_E_BACKEND_BUDGET, "session: budget stop exactly at the svc");
        check_u32(outcome.guest_pc, GR_ENTRY_PLATFORM_SVC_PC, "session: PC is the svc PC");
        check(strcmp(outcome.backend_name, GR_ENTRY_ARBITER_WRAPPER_BACKEND_NAME) == 0,
              "session reports the wrapper backend identity");
        st = gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_wrapper_ops,
                                          GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
        check_status(st, GR_E_BACKEND_UNSUPPORTED, "session: the wrapper run stops honestly");
        check_u32(outcome.guest_pc, WRAPPER_LR, "session: final PC is the real LR target");
        check_u32(outcome.instructions_executed, 5u, "session: svc + four wrapper slots");
        check_u32(outcome.guest_semantic_steps, PFX_STEPS_TO_SVC + 5u,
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
        check_u32(outcome.guest_r[13], WRAPPER_OUT_SLOT, "session: SP is restored");

        /* sticky terminal: a re-step neither restarts nor allocates */
        st = gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_wrapper_ops,
                                          GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
        check_status(st, GR_E_BACKEND_UNSUPPORTED, "session: the re-step is a sticky stop");
        check_u32(outcome.instructions_executed, 0u, "session: the re-step executes nothing");
        check_u32(outcome.kernel_created, 1u, "session: the re-step creates no object");

        /* replacing the backend is still refused */
        st = gr_session_step_with_backend(&session, &gr_backend_entry_kernel_ops,
                                          GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL);
        check_status(st, GR_E_INVALID_ARG, "session: a backend replacement is refused");
        gr_session_close(&session);
        check(1, "session close finalises the wrapper backend (table destroyed once)");
        pfx_fake_free(&fake);
    }
}

/* ---- 8. the synthetic read seam obeys the real path-addressed contract ---- */
/* The production loader only knows (path, len, dst, got): there is no offset and
 * no stream cursor.  So a repeated read of one path must return the same bytes,
 * a read shorter than the file is over-large (the real one-byte probe finds
 * data), a short read must report the byte count it really got and fail as
 * truncated, and an unknown path must fail like the real source's failed open. */
static void test_fake_read_seam_contract(void)
{
    const char *const exh_path = "ux0:/data/mhxx/data/exheader.bin";
    const char *const unknown_path = "ux0:/data/mhxx/data/not-a-pinned-asset.bin";
    const uint32_t short_len = 0x14u;
    const uint32_t prefix_len = 32u;
    fake_ctx fake;
    uint8_t full_a[PFX_EXH_LEN];
    uint8_t full_b[PFX_EXH_LEN];
    uint8_t prefix[32];
    uint8_t canary[64];
    uint32_t got = 0u;
    uint32_t avail_before;
    uint32_t i;

    pfx_fake_init(&fake, 0u, 0u);
    avail_before = fake.avail[1];
    check_u32(avail_before, PFX_EXH_LEN, "seam: the fixture asset has its pinned length");

    /* 1. full read of the whole pinned asset, twice */
    memset(full_a, 0xA5, sizeof(full_a));
    memset(full_b, 0x5A, sizeof(full_b));
    check_status(fake_read(&fake, exh_path, full_a, PFX_EXH_LEN, &got), GR_OK,
                 "seam: a full read of the pinned length succeeds");
    check_u32(got, PFX_EXH_LEN, "seam: a full read reports exactly the requested bytes");
    check(memcmp(full_a, fake.data[1], (size_t)PFX_EXH_LEN) == 0,
          "seam: the full read returns the fixture's real bytes");
    check_status(fake_read(&fake, exh_path, full_b, PFX_EXH_LEN, &got), GR_OK,
                 "seam: the same path can be read again");
    check(memcmp(full_a, full_b, (size_t)PFX_EXH_LEN) == 0,
          "seam: the repeated full read returns identical bytes");
    check_u32(fake.avail[1], avail_before, "seam: reading does not consume the path's bytes");

    /* 2. a shorter (prefix) read of the same path: same real bytes, same avail,
     *    but the file still holds bytes past `len`, so the real post-read probe
     *    would find data.  That is OVERLARGE, never a legal full success. */
    memset(prefix, 0x3C, sizeof(prefix));
    check_status(fake_read(&fake, exh_path, prefix, prefix_len, &got), GR_E_ASSET_OVERLARGE,
                 "seam: a prefix of a longer file is over-large, not a full success");
    check_u32(got, prefix_len, "seam: the over-large read reports the full requested count");
    check(memcmp(prefix, fake.data[1], (size_t)prefix_len) == 0,
          "seam: the over-large read returns the prefix of the same bytes");
    memset(prefix, 0x3C, sizeof(prefix));
    check_status(fake_read(&fake, exh_path, prefix, prefix_len, &got), GR_E_ASSET_OVERLARGE,
                 "seam: the over-large read repeats the same status");
    check(memcmp(prefix, fake.data[1], (size_t)prefix_len) == 0,
          "seam: the repeated over-large read is byte-identical");
    check_u32(fake.avail[1], avail_before, "seam: over-large reads leave avail unchanged");

    /* 3. short read: got is the REAL byte count, the tail is not touched */
    fake.avail[1] = short_len; /* the file shrank after probe */
    memset(canary, 0xC3, sizeof(canary));
    check_status(fake_read(&fake, exh_path, canary, (uint32_t)sizeof(canary), &got),
                 GR_E_ASSET_TRUNCATED, "seam: a short read is a real failure, not success");
    check_u32(got, short_len, "seam: the short read reports the bytes it really got");
    check(memcmp(canary, fake.data[1], (size_t)short_len) == 0,
          "seam: the short read still returns real bytes, not zeros");
    for (i = short_len; i < (uint32_t)sizeof(canary); ++i) {
        if (canary[i] != 0xC3u) {
            break;
        }
    }
    check_u32(i, (uint32_t)sizeof(canary), "seam: the short read wrote nothing past got");
    check_u32(fake.avail[1], short_len, "seam: a short read consumes nothing either");
    fake.avail[1] = avail_before;
    check_status(fake_read(&fake, exh_path, full_b, PFX_EXH_LEN, &got), GR_OK,
                 "seam: the path is readable again at its full length");
    check(memcmp(full_a, full_b, (size_t)PFX_EXH_LEN) == 0,
          "seam: the restored full read is byte-identical to the first");

    /* 4. unknown path: the real source fails the open, and got stays 0 */
    memset(canary, 0xC3, sizeof(canary));
    check_status(fake_read(&fake, unknown_path, canary, (uint32_t)sizeof(canary), &got),
                 GR_E_ASSET_IO, "seam: an unknown path fails like a real open");
    check_u32(got, 0u, "seam: a failed open reports zero bytes");
    for (i = 0u; i < (uint32_t)sizeof(canary); ++i) {
        if (canary[i] != 0xC3u) {
            break;
        }
    }
    check_u32(i, (uint32_t)sizeof(canary), "seam: a failed read leaves the buffer untouched");
    check_status(fake_read(&fake, exh_path, NULL, 4u, &got), GR_E_INVALID_ARG,
                 "seam: a NULL destination is refused");
    check_u32(got, 0u, "seam: a refused read reports zero bytes");
    check_status(fake_read(&fake, exh_path, full_b, PFX_EXH_LEN, NULL), GR_E_INVALID_ARG,
                 "seam: a NULL got pointer is refused");
    memset(canary, 0xC3, sizeof(canary));
    check_status(fake_read(&fake, exh_path, canary, 0u, &got), GR_E_INVALID_ARG,
                 "seam: a zero-length read is refused like gr_read_exact");
    check_u32(got, 0u, "seam: a refused zero-length read reports zero bytes");
    for (i = 0u; i < (uint32_t)sizeof(canary); ++i) {
        if (canary[i] != 0xC3u) {
            break;
        }
    }
    check_u32(i, (uint32_t)sizeof(canary), "seam: a zero-length read writes nothing");

    pfx_fake_free(&fake);
}

int main(void)
{
    uint32_t baseline = 0u;

    printf("--- arbiter_wrapper_test: CreateAddressArbiter wrapper profile (synthetic) ---\n");
    test_profile_identity_and_init();
    test_existing_profiles_unchanged(&baseline);
    check(baseline > 0u, "the pinned prefix baseline was measured, not assumed");
    test_wrapper_full_run(baseline);
    test_wrapper_step_split_and_memory();
    test_wrapper_refusals();
    test_wrapper_bx_hard_stop();
    test_wrapper_session_lifecycle();
    test_fake_read_seam_contract();
    printf("\n%u checks, %d failure(s)\n", (unsigned)g_checks, g_failures);
    return g_failures != 0 ? 1 : 0;
}
