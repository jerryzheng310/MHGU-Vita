/* Portable unit tests for the runtime core.
 *
 * These run on the HOST with the isolated glibc headers, never against the
 * game assets and never against a guest CPU.  What they prove is the loader
 * contract: published SHA-256 vectors, the length/hash gates, the
 * guest-VA -> owned-buffer map with its fail-closed bounds checks, the
 * explicit "no backend" outcome, and the fail-closed SVC seam.
 *
 * Exit code 0 = all cases passed, 1 = at least one failure.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Headers live one directory up. Relative includes are used deliberately so
 * this file resolves them identically under the build recipe and in an editor,
 * with no -I (and therefore no chance of pulling the ARM target headers into a
 * host build). */
#include "asset_read.h"
#include "backend.h"
#include "backend_entry.h"
#include "guest_image.h"
#include "log_file.h"
#include "guest_map.h"
#include "log.h"
#include "runtime.h"
#include "runtime_run.h"
#include "sha256.h"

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
        printf("FAIL %s (got %s, want %s)\n", what, gr_status_name(actual),
               gr_status_name(expected));
    }
}

/* Lines are counted so the tests can assert that a failure explains itself. */
static int g_log_lines;

static void counting_sink(void *ctx, const char *line)
{
    (void)ctx;
    g_log_lines += 1;
    if (line == NULL) {
        return;
    }
    if (getenv("GR_TEST_VERBOSE") != NULL) {
        printf("  log: %s\n", line);
    }
}

static void test_sha256_vectors(void)
{
    struct {
        const char *input;
        const char *hex;
        const char *label;
    } vectors[] = {
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "empty"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "abc"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", "56-byte block"},
        {"The quick brown fox jumps over the lazy dog",
         "d7a8fbb307d7809469ca9abcb0082e4f8d5651e46d3cdb762d02d0bf37c9e592", "fox"},
        /* FIPS 180-2 B.2: 112 bytes spanning two 64-byte blocks, so a broken
         * multi-block update cannot pass. Digest cross-checked with Python
         * hashlib at authoring time (independent of this implementation). */
        {"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
         "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
         "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1",
         "FIPS 112-byte two-block"},
    };
    size_t i;

    for (i = 0; i < sizeof(vectors) / sizeof(vectors[0]); ++i) {
        char hex[GR_SHA256_HEX];
        char label[96];
        snprintf(label, sizeof(label), "sha256 %s", vectors[i].label);
        gr_sha256_hex_of(vectors[i].input, strlen(vectors[i].input), hex);
        check(strcmp(hex, vectors[i].hex) == 0, label);
    }

    check(gr_sha256_hex_equals(vectors[1].hex, vectors[1].hex) == 1, "sha256 hex equals same");
    check(gr_sha256_hex_equals(vectors[0].hex, vectors[1].hex) == 0, "sha256 hex equals differs");
    check(gr_sha256_hex_equals(NULL, vectors[0].hex) == 0, "sha256 hex equals null is 0");
}

static void test_guest_map(void)
{
    /* 16 bytes: 01 02 03 04 ... used to prove little-endian scalar reads. */
    static const uint8_t bytes[16] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                                      0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10};
    gr_map map;
    const uint8_t *span = NULL;
    uint8_t u8 = 0u;
    uint16_t u16 = 0u;
    uint32_t u32 = 0u;
    uint32_t aligned = 0u;
    int is_thumb = -1;

    gr_map_init(&map);
    check_status(gr_map_add(&map, "code", GR_REGION_CODE, GR_CODE_VA, sizeof(bytes), bytes), GR_OK,
                 "map add code region");
    check(gr_map_mapped_count(&map) == 1u, "map counts one backed region");

    /* Read the same word two ways: the map must return the file's bytes. */
    check_status(gr_map_read_u32(&map, GR_CODE_VA, &u32), GR_OK, "map read u32 at base");
    check(u32 == 0x04030201u, "map u32 is little-endian of file bytes");
    check_status(gr_map_read_u16(&map, GR_CODE_VA + 4u, &u16), GR_OK, "map read u16 offset 4");
    check(u16 == 0x0605u, "map u16 value");
    check_status(gr_map_read_u8(&map, GR_CODE_VA + 15u, &u8), GR_OK, "map read last u8");
    check(u8 == 0x10u, "map last u8 value");

    check_status(gr_map_span(&map, GR_CODE_VA + 8u, 8u, &span), GR_OK, "map span exact tail");
    check(span != NULL && span[0] == 0x09u, "map span points at right byte");

    /* Fail-closed cases. */
    check_status(gr_map_read_u8(&map, GR_CODE_VA + 16u, &u8), GR_E_MAP_UNMAPPED,
                 "map read one past end is unmapped");
    check_status(gr_map_read_u32(&map, GR_CODE_VA + 14u, &u32), GR_E_MAP_UNMAPPED,
                 "map read straddling end is unmapped");
    check_status(gr_map_read_u8(&map, GR_CODE_VA - 1u, &u8), GR_E_MAP_UNMAPPED,
                 "map read before base is unmapped");
    check_status(gr_map_read_u8(&map, 0x00000000u, &u8), GR_E_MAP_UNMAPPED,
                 "map read at null VA is unmapped");

    /* 32-bit wrap and zero length must be rejected, not silently accepted. */
    check_status(gr_map_span(&map, 0xFFFFFFF8u, 16u, &span), GR_E_MAP_WRAP,
                 "map span wrapping 32-bit address space is rejected");
    check_status(gr_map_span(&map, GR_CODE_VA, 0u, &span), GR_E_MAP_INVALID,
                 "map span zero length is invalid");
    check_status(gr_map_read_u32(&map, GR_CODE_VA, NULL), GR_E_INVALID_ARG,
                 "map read with null out is invalid");

    /* Overlap between regions would make resolution ambiguous. */
    check_status(gr_map_add(&map, "dup", GR_REGION_SYNTHETIC, GR_CODE_VA, 4u, bytes),
                 GR_E_MAP_OVERLAP, "map add overlapping region is rejected");

    /* Declared-only (host == NULL) ranges must not alias anything. */
    check_status(gr_map_add(&map, "cfg", GR_REGION_CONFIG_MEMORY, GR_CONFIG_MEMORY_VA,
                            GR_CONFIG_MEMORY_LEN, NULL),
                 GR_OK, "map add declared-only region");
    check(gr_map_mapped_count(&map) == 1u, "declared-only region is not counted as backed");
    check_status(gr_map_read_u8(&map, GR_CONFIG_MEMORY_VA + 0x14u, &u8), GR_E_MAP_UNMAPPED,
                 "declared-only region read is unmapped");

    check_status(gr_guest_thumb_split(GR_CODE_VA | 1u, &aligned, &is_thumb), GR_OK,
                 "thumb split returns ok");
    check(aligned == GR_CODE_VA && is_thumb == 1, "thumb split clears bit0 and reports Thumb");
    check_status(gr_guest_thumb_split(GR_CODE_VA, &aligned, &is_thumb), GR_OK,
                 "thumb split ARM address returns ok");
    check(aligned == GR_CODE_VA && is_thumb == 0, "thumb split reports ARM state");
    check_status(gr_guest_thumb_split(GR_CODE_VA, NULL, &is_thumb), GR_E_INVALID_ARG,
                 "thumb split null out is invalid");
}

/* --- synthetic asset source ------------------------------------------------ */

#define FAKE_MAX_ASSETS 3

typedef struct {
    uint32_t probe_size[FAKE_MAX_ASSETS];
    uint32_t avail[FAKE_MAX_ASSETS]; /* readable bytes (short read when < probe) */
    uint8_t *data[FAKE_MAX_ASSETS];
    int probe_fails[FAKE_MAX_ASSETS];
    int read_fails[FAKE_MAX_ASSETS];
} fake_ctx;

static int fake_index(const char *path)
{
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

    if (index < 0) {
        return GR_E_ASSET_MISSING;
    }
    if (fake->probe_fails[index]) {
        return GR_E_ASSET_MISSING;
    }
    *size = fake->probe_size[index];
    return GR_OK;
}

static gr_status fake_read(void *ctx, const char *path, uint8_t *dst, uint32_t len, uint32_t *got)
{
    fake_ctx *fake = (fake_ctx *)ctx;
    int index = fake_index(path);
    uint32_t n;

    *got = 0u;
    if (index < 0) {
        return GR_E_ASSET_IO;
    }
    if (fake->read_fails[index]) {
        return GR_E_ASSET_IO;
    }
    n = fake->avail[index];
    if (n > len) {
        n = len;
    }
    if (fake->data[index] != NULL) {
        memcpy(dst, fake->data[index], n);
    }
    *got = n;
    return GR_OK;
}

static void fake_init(fake_ctx *fake, uint32_t units)
{
    uint32_t i;

    memset(fake, 0, sizeof(*fake));
    for (i = 0; i < FAKE_MAX_ASSETS; ++i) {
        fake->data[i] = (uint8_t *)calloc(units + 32u, 1u);
        fake->probe_size[i] = units;
        fake->avail[i] = units;
    }
    /* Distinct first words so a mapped read can be told apart from a copy of
     * another asset's bytes. */
    fake->data[0][0] = 0xf0u;
    fake->data[0][1] = 0x9fu;
    fake->data[0][2] = 0x00u;
    fake->data[0][3] = 0xeau;
    fake->data[1][0] = 0x11u;
    fake->data[2][0] = 0x22u;
}

static void fake_free(fake_ctx *fake)
{
    uint32_t i;

    for (i = 0; i < FAKE_MAX_ASSETS; ++i) {
        free(fake->data[i]);
        fake->data[i] = NULL;
    }
}

static void fake_source(gr_asset_source *source, fake_ctx *fake)
{
    source->ctx = fake;
    source->probe = fake_probe;
    source->read_full = fake_read;
}

static void put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xffu);
    p[1] = (uint8_t)((value >> 8) & 0xffu);
    p[2] = (uint8_t)((value >> 16) & 0xffu);
    p[3] = (uint8_t)((value >> 24) & 0xffu);
}

/* Synthetic paged layout: text/ro/data each occupy one 0x1000 page starting at
 * GR_CODE_VA, the exact byte sizes are given, and the BSS begins at the end of
 * the exact data bytes.  units must be 0x3000 (data page end minus text base). */
static void fake_set_code_layout(fake_ctx *fake, uint32_t text_bytes, uint32_t ro_bytes,
                                 uint32_t data_bytes, uint32_t bss_bytes)
{
    uint8_t *exheader = fake->data[1];
    uint32_t text_va = GR_CODE_VA;
    uint32_t ro_va = text_va + 0x1000u;
    uint32_t data_va = ro_va + 0x1000u;

    put32(exheader + 0x10, text_va);
    put32(exheader + 0x14, 1u);
    put32(exheader + 0x18, text_bytes);
    put32(exheader + 0x20, ro_va);
    put32(exheader + 0x24, 1u);
    put32(exheader + 0x28, ro_bytes);
    put32(exheader + 0x30, data_va);
    put32(exheader + 0x34, 1u);
    put32(exheader + 0x38, data_bytes);
    put32(exheader + 0x3c, bss_bytes);
}

static void fill_specs(gr_asset_spec specs[3], uint32_t units, char *code_hex, char *exh_hex,
                       char *crs_hex, fake_ctx *fake)
{
    gr_sha256_hex_of(fake->data[0], units, code_hex);
    gr_sha256_hex_of(fake->data[1], units, exh_hex);
    gr_sha256_hex_of(fake->data[2], units, crs_hex);

    specs[0].label = "code";
    specs[0].path = "ux0:/data/mhxx/data/code.decompressed.bin";
    specs[0].expected_bytes = units;
    specs[0].pinned_sha256 = code_hex;

    specs[1].label = "exheader";
    specs[1].path = "ux0:/data/mhxx/data/exheader.bin";
    specs[1].expected_bytes = units;
    specs[1].pinned_sha256 = exh_hex;

    specs[2].label = "static.crs";
    specs[2].path = "ux0:/data/mhxx/data/static.crs";
    specs[2].expected_bytes = units;
    specs[2].pinned_sha256 = crs_hex;
}

/* Synthetic original entry fragment inside the paged layout above: the real
 * pinned instruction words and the two literals pointing at the synthetic BSS. */
#define ENTRY_FIXTURE_UNITS 0x3000u
#define ENTRY_FIXTURE_TEXT 0x300u
#define ENTRY_FIXTURE_RO 0x20u
#define ENTRY_FIXTURE_DATA 0x20u
#define ENTRY_FIXTURE_BSS_VA (GR_CODE_VA + 0x2000u + ENTRY_FIXTURE_DATA)

static void entry_fixture(fake_ctx *fake, uint32_t bss_bytes)
{
    uint8_t *code;

    fake_init(fake, ENTRY_FIXTURE_UNITS);
    fake_set_code_layout(fake, ENTRY_FIXTURE_TEXT, ENTRY_FIXTURE_RO, ENTRY_FIXTURE_DATA,
                         bss_bytes);
    code = fake->data[0];
    put32(code + 0x00, 0xeb000007u); /* bl 0x00100024 */
    put32(code + 0x24, 0xe59f0014u); /* ldr r0,[pc,#0x14] */
    put32(code + 0x28, 0xe59f1014u); /* ldr r1,[pc,#0x14] */
    put32(code + 0x2c, 0xe3a02000u); /* mov r2,#0 */
    put32(code + 0x30, 0xe1500001u); /* cmp r0,r1 */
    put32(code + 0x34, 0x34802004u); /* strlo r2,[r0],#4 */
    put32(code + 0x38, 0x3afffffcu); /* blo 0x00100030 */
    put32(code + 0x3c, 0xe12fff1eu); /* bx lr */
    put32(code + 0x40, ENTRY_FIXTURE_BSS_VA);
    put32(code + 0x44, ENTRY_FIXTURE_BSS_VA + bss_bytes);
}

static gr_status entry_open_raw(gr_session *session, gr_outcome *outcome, fake_ctx *fake,
                                gr_asset_source *source, const gr_log *log, uint32_t units)
{
    gr_asset_spec specs[3];
    gr_config config;
    char code_hex[GR_SHA256_HEX];
    char exh_hex[GR_SHA256_HEX];
    char crs_hex[GR_SHA256_HEX];

    uint32_t i;

    /* The fixture passed in `units` as the declared file length. */
    for (i = 0u; i < FAKE_MAX_ASSETS; ++i) {
        fake->probe_size[i] = units;
        fake->avail[i] = units;
    }
    fake_source(source, fake);
    fill_specs(specs, units, code_hex, exh_hex, crs_hex, fake);
    config.asset_dir = "ux0:/data/mhxx/data";
    return gr_session_open_with_specs(session, &config, source, specs, log, outcome);
}

static gr_status entry_open(gr_session *session, gr_outcome *outcome, fake_ctx *fake,
                            gr_asset_source *source, const gr_log *log, uint32_t bss_bytes)
{
    entry_fixture(fake, bss_bytes);
    return entry_open_raw(session, outcome, fake, source, log, ENTRY_FIXTURE_UNITS);
}

static void test_asset_gates(void)
{
    const uint32_t units = 256u;
    fake_ctx fake;
    gr_asset_source source;
    gr_asset_spec spec;
    gr_asset asset;
    char code_hex[GR_SHA256_HEX];
    char exh_hex[GR_SHA256_HEX];
    char crs_hex[GR_SHA256_HEX];
    gr_asset_spec specs[3];

    fake_init(&fake, units);
    fake_source(&source, &fake);
    fill_specs(specs, units, code_hex, exh_hex, crs_hex, &fake);

    /* success */
    check_status(gr_asset_load(&source, &specs[0], &asset, NULL), GR_OK, "asset load ok");
    check(asset.length_verified == 1, "asset load marks length verified");
    check(asset.hash_verified == 1, "asset load marks hash verified");
    check(asset.len == units, "asset load reports exact length");
    check(strcmp(asset.sha256, code_hex) == 0, "asset load reports computed digest");
    gr_asset_release(&asset);
    check(asset.data == NULL, "asset release frees buffer");

    /* missing */
    fake.probe_fails[0] = 1;
    check_status(gr_asset_load(&source, &specs[0], &asset, NULL), GR_E_ASSET_MISSING,
                 "asset missing is rejected");
    fake.probe_fails[0] = 0;

    /* truncated: file shorter than pinned length */
    fake.probe_size[0] = units - 1u;
    fake.avail[0] = units - 1u;
    check_status(gr_asset_load(&source, &specs[0], &asset, NULL), GR_E_ASSET_TRUNCATED,
                 "asset truncated is rejected");
    check(asset.data == NULL, "rejected truncated asset leaves no buffer");

    /* overlarge */
    fake.probe_size[0] = units + 1u;
    fake.avail[0] = units + 1u;
    check_status(gr_asset_load(&source, &specs[0], &asset, NULL), GR_E_ASSET_OVERLARGE,
                 "asset overlarge is rejected");

    /* exact size at probe, short read afterwards (file shrank / partial read) */
    fake.probe_size[0] = units;
    fake.avail[0] = units - 8u;
    check_status(gr_asset_load(&source, &specs[0], &asset, NULL), GR_E_ASSET_TRUNCATED,
                 "asset short read is rejected as truncated");
    fake.avail[0] = units;

    /* I/O error mid-load */
    fake.read_fails[0] = 1;
    check_status(gr_asset_load(&source, &specs[0], &asset, NULL), GR_E_ASSET_IO,
                 "asset read error is reported");
    fake.read_fails[0] = 0;

    /* hash mismatch with a well-formed but different digest */
    spec = specs[0];
    spec.pinned_sha256 = "0000000000000000000000000000000000000000000000000000000000000000";
    check_status(gr_asset_load(&source, &spec, &asset, NULL), GR_E_HASH_MISMATCH,
                 "asset hash mismatch is rejected");
    check(asset.hash_verified == 0, "hash mismatch is recorded as not verified");

    /* no pinned digest: loaded but explicitly NOT hash verified */
    spec = specs[0];
    spec.pinned_sha256 = NULL;
    check_status(gr_asset_load(&source, &spec, &asset, NULL), GR_OK, "asset without pinned digest loads");
    check(asset.hash_verified == -1, "asset without pinned digest is not marked hash verified");
    gr_asset_release(&asset);

    fake_free(&fake);
}

static void test_session_paths(void)
{
    /* Paged synthetic image: text 0x300, ro 0x500, data 0x400, bss 0x40 inside
     * three 0x1000 pages; the file length is the data page end minus the base. */
    const uint32_t units = ENTRY_FIXTURE_UNITS;
    fake_ctx fake;
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    gr_log log;
    gr_outcome outcome;
    gr_session session;
    char code_hex[GR_SHA256_HEX];
    char exh_hex[GR_SHA256_HEX];
    char crs_hex[GR_SHA256_HEX];

    log.fn = counting_sink;
    log.ctx = NULL;
    config.asset_dir = "ux0:/data/mhxx/data";
    /* The compiled-in default root must be this same unified resource root; the
     * log files stay in ux0:data/mhxx and are not the asset root. */
    check(strcmp(GR_DEFAULT_ASSET_DIR, "ux0:/data/mhxx/data") == 0,
          "default asset dir is ux0:/data/mhxx/data");

    fake_init(&fake, units);
    fake_set_code_layout(&fake, 0x300u, 0x500u, 0x400u, 0x40u);
    fake_source(&source, &fake);
    fill_specs(specs, units, code_hex, exh_hex, crs_hex, &fake);

    /* Full happy path with a synthetic image: exercises map setup, the mapped
     * read-back of the first word, the CONFIG_MEMORY fail-closed probe and the
     * explicit no-backend step result. */
    g_log_lines = 0;
    check_status(gr_session_open_with_specs(&session, &config, &source, specs, &log, &outcome),
                 GR_OK, "session open ok");
    check(outcome.mapped_regions == 4u,
          "session maps the four backed segments (text/ro/data/bss)");
    check(outcome.code_word0_valid == 1, "session read first code word through map");
    check(outcome.code_word0 == 0xea009ff0u, "session first code word is the file's bytes");
    check_status(outcome.config_memory_probe_status, GR_E_MAP_UNMAPPED,
                 "session CONFIG_MEMORY unit_info probe fails closed");
    check(outcome.code_hash_verified == 1, "session code hash verified");
    check(g_log_lines > 0, "session emits log lines");

    check_status(gr_session_step(&session, 1000u, &outcome, &log), GR_E_BACKEND_NOT_IMPLEMENTED,
                 "session step reports backend not implemented");
    check(outcome.state == GR_STATE_IMAGE_READY_NO_BACKEND, "session state is image-ready-no-backend");
    check(outcome.instructions_executed == 0u, "session executed zero guest instructions");
    check(outcome.backend_available == 0, "session reports backend unavailable");
    check(outcome.reason[0] != '\0', "session reason explains the missing backend");
    gr_session_close(&session);

    /* Missing code asset. */
    fake.probe_fails[0] = 1;
    check_status(gr_session_open_with_specs(&session, &config, &source, specs, &log, &outcome),
                 GR_E_ASSET_MISSING, "session rejects missing code asset");
    check(outcome.state == GR_STATE_ASSETS_MISSING, "session state assets-missing");
    gr_session_close(&session);
    fake.probe_fails[0] = 0;

    /* Truncated code asset. */
    fake.probe_size[0] = units - 1u;
    fake.avail[0] = units - 1u;
    check_status(gr_session_open_with_specs(&session, &config, &source, specs, &log, &outcome),
                 GR_E_ASSET_TRUNCATED, "session rejects truncated code asset");
    check(outcome.state == GR_STATE_ASSET_LENGTH_REJECTED, "session state length-rejected");
    gr_session_close(&session);
    fake.probe_size[0] = units;
    fake.avail[0] = units;

    /* Overlarge code asset. */
    fake.probe_size[0] = units + 4096u;
    fake.avail[0] = units + 4096u;
    check_status(gr_session_open_with_specs(&session, &config, &source, specs, &log, &outcome),
                 GR_E_ASSET_OVERLARGE, "session rejects overlarge code asset");
    check(outcome.state == GR_STATE_ASSET_LENGTH_REJECTED, "session overlarge state length-rejected");
    gr_session_close(&session);
    fake.probe_size[0] = units;
    fake.avail[0] = units;

    /* Wrong content, right length: the pinned digest must catch it. */
    fake.data[0][0] ^= 0xffu;
    check_status(gr_session_open_with_specs(&session, &config, &source, specs, &log, &outcome),
                 GR_E_HASH_MISMATCH, "session rejects hash mismatch");
    check(outcome.state == GR_STATE_HASH_MISMATCH, "session state hash-mismatch");
    gr_session_close(&session);
    fake.data[0][0] ^= 0xffu;

    /* exheader and crs gates are wired too. */
    fake.probe_fails[1] = 1;
    check_status(gr_session_open_with_specs(&session, &config, &source, specs, &log, &outcome),
                 GR_E_ASSET_MISSING, "session rejects missing exheader");
    gr_session_close(&session);
    fake.probe_fails[1] = 0;

    fake.data[2][5] ^= 0x01u;
    check_status(gr_session_open_with_specs(&session, &config, &source, specs, &log, &outcome),
                 GR_E_HASH_MISMATCH, "session rejects static.crs hash mismatch");
    gr_session_close(&session);
    fake.data[2][5] ^= 0x01u;

    /* Stepping a closed session is an argument error, not a silent success. */
    check_status(gr_session_step(&session, 1u, &outcome, &log), GR_E_INVALID_ARG,
                 "session step on closed session is invalid");
    fake_free(&fake);
}

/* ---------- F: segmented guest memory, permissions and BSS knownness ------ */
static void test_segment_memory(void)
{
    fake_ctx fake;
    gr_asset_source source;
    gr_session session;
    gr_outcome outcome;
    uint8_t *writable_span = NULL;
    const uint8_t *span = NULL;
    uint32_t value = 0u;
    uint32_t known = 0u;
    uint32_t total = 0u;

    check_status(entry_open(&session, &outcome, &fake, &source, NULL, 0x10u), GR_OK,
                 "segmented fixture opens");
    check(session.layout.text_bytes == 0x300u, "text exact size comes from the exheader");
    check(session.layout.data_bytes == 0x20u, "data exact size comes from the exheader");
    check(session.layout.bss_va == ENTRY_FIXTURE_BSS_VA, "bss starts at the exact data end");
    check(session.layout.bss_words == 4u, "bss word count is byte count / 4");
    check(outcome.mapped_regions == 4u, "text/ro/data/bss are the four backed regions");
    check(outcome.code_word0 == 0xeb000007u, "text maps the real file bytes");

    check_status(gr_map_read_u32(&session.map, session.layout.bss_va, &value), GR_E_MAP_UNKNOWN,
                 "unwritten BSS read fails closed as unknown");
    check_status(gr_map_span(&session.map, session.layout.bss_va, 4u, &span), GR_OK,
                 "raw BSS span is available for diagnostics");
    check(span[0] == 0xA5u && span[3] == 0xA5u, "BSS backing is poison, never pre-zeroed");
    check_status(gr_map_known_span(&session.map, session.layout.bss_va, session.layout.bss_bytes,
                                  &known, &total),
                 GR_OK, "BSS knownness can be counted");
    check(known == 0u && total == 4u, "BSS starts with 0/4 known words");

    /* Read-only sections refuse stores and are not modified. */
    check_status(gr_map_span_writable(&session.map, GR_CODE_VA, 4u, &writable_span),
                 GR_E_MAP_READONLY, "text has no writable span");
    check_status(gr_map_write_u32(&session.map, GR_CODE_VA, 0u), GR_E_MAP_READONLY,
                 "store into text is refused as read-only");
    check_status(gr_map_write_u32(&session.map, session.layout.ro_va, 0u), GR_E_MAP_READONLY,
                 "store into ro is refused as read-only");
    check_status(gr_map_span(&session.map, GR_CODE_VA, 4u, &span), GR_OK, "text is still readable");
    check(span[0] == 0x07u && span[3] == 0xebu, "refused store left the text bytes intact");

    /* The data section is a writable owned copy; the file buffer is untouched. */
    check_status(gr_map_write_u32(&session.map, session.layout.data_va, 0x11223344u), GR_OK,
                 "data section accepts a guest store");
    check_status(gr_map_read_u32(&session.map, session.layout.data_va, &value), GR_OK,
                 "stored data word reads back");
    check(value == 0x11223344u, "data word value is little-endian");

    /* BSS: a successful word store is what establishes knownness. */
    check_status(gr_map_write_u32(&session.map, session.layout.bss_va, 0xdeadbeefu), GR_OK,
                 "first BSS word store succeeds");
    check_status(gr_map_read_u32(&session.map, session.layout.bss_va, &value), GR_OK,
                 "stored BSS word becomes readable");
    check(value == 0xdeadbeefu, "BSS word reads back the stored value");
    check_status(gr_map_known_span(&session.map, session.layout.bss_va, session.layout.bss_bytes,
                                  &known, &total),
                 GR_OK, "BSS knownness recounts");
    check(known == 1u && total == 4u, "knownness grows only by the successful store");

    /* Rejections have no partial effect. */
    check_status(gr_map_write_u32(&session.map, session.layout.bss_va + 1u, 0u), GR_E_MAP_INVALID,
                 "unaligned guest word store is invalid");
    check_status(gr_map_write_u32(&session.map, session.layout.bss_va + session.layout.bss_bytes, 0u),
                 GR_E_MAP_UNMAPPED, "store past the BSS end is unmapped");
    check_status(gr_map_write_u32(&session.map, GR_CONFIG_MEMORY_VA, 0u), GR_E_MAP_UNMAPPED,
                 "store into the declared CONFIG_MEMORY page is unbacked");

    /* Page padding is not guest data and must not be mapped as known bytes. */
    check_status(gr_map_span(&session.map, session.layout.text_va + session.layout.text_bytes, 1u,
                             &span),
                 GR_E_MAP_UNMAPPED, "text page padding is not mapped");
    check_status(gr_map_span(&session.map, session.layout.ro_va + session.layout.ro_bytes, 1u, &span),
                 GR_E_MAP_UNMAPPED, "ro page padding is not mapped");
    check_status(gr_map_span(&session.map,
                             session.layout.data_va + session.layout.data_bytes +
                                 session.layout.bss_bytes,
                             1u, &span),
                 GR_E_MAP_UNMAPPED, "data page padding after the BSS is not mapped");
    gr_session_close(&session);
    fake_free(&fake);

    /* Layout negatives: every one must fail before any segment is mapped. */
    entry_fixture(&fake, 0x10u);
    memset(fake.data[1], 0, 0x40u);
    check_status(entry_open_raw(&session, &outcome, &fake, &source, NULL, ENTRY_FIXTURE_UNITS),
                 GR_E_MAP_INVALID, "zeroed exheader descriptors are rejected");
    check(outcome.state == GR_STATE_MAP_FAILED, "bad exheader reports MAP_FAILED");
    gr_session_close(&session);
    fake_free(&fake);

    entry_fixture(&fake, 0x10u);
    put32(fake.data[1] + 0x20, GR_CODE_VA);
    check_status(entry_open_raw(&session, &outcome, &fake, &source, NULL, ENTRY_FIXTURE_UNITS),
                 GR_E_MAP_INVALID, "overlapping/non-consecutive section layout is rejected");
    gr_session_close(&session);
    fake_free(&fake);

    entry_fixture(&fake, 0x10u);
    put32(fake.data[1] + 0x18, 0x1100u);
    check_status(entry_open_raw(&session, &outcome, &fake, &source, NULL, ENTRY_FIXTURE_UNITS),
                 GR_E_MAP_INVALID, "section size beyond its page span is rejected");
    gr_session_close(&session);
    fake_free(&fake);

    entry_fixture(&fake, 0x10u);
    put32(fake.data[1] + 0x3c, 0x12u);
    check_status(entry_open_raw(&session, &outcome, &fake, &source, NULL, ENTRY_FIXTURE_UNITS),
                 GR_E_MAP_INVALID, "bss byte count that is not word aligned is rejected");
    gr_session_close(&session);
    fake_free(&fake);

    entry_fixture(&fake, 0x10u);
    put32(fake.data[1] + 0x3c, 0xFFFFFFF0u);
    check_status(entry_open_raw(&session, &outcome, &fake, &source, NULL, ENTRY_FIXTURE_UNITS),
                 GR_E_MAP_INVALID, "bss range that wraps 2^32 is rejected");
    gr_session_close(&session);
    fake_free(&fake);

    entry_fixture(&fake, 0x10u);
    check_status(entry_open_raw(&session, &outcome, &fake, &source, NULL, 0x2000u),
                 GR_E_MAP_INVALID, "code length that disagrees with the paged layout is rejected");
    gr_session_close(&session);
    fake_free(&fake);
}

/* ---------- G: bounded entry backend runs the real fragment ----------------- */
static void test_entry_backend(void)
{
    fake_ctx fake;
    gr_asset_source source;
    gr_session session;
    gr_outcome outcome;
    const uint8_t *span = NULL;
    uint32_t value = 0u;
    uint32_t i;

    check_status(entry_open(&session, &outcome, &fake, &source, NULL, 0x100u), GR_OK,
                 "entry fixture with 64 BSS words opens");
    check_status(gr_session_step_with_backend(&session, &gr_backend_entry_ops,
                                              GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL),
                 GR_E_BACKEND_ENTRY_COMPLETE,
                 "entry backend stops as entry-complete at 0x00100004");
    check(outcome.state == GR_STATE_ENTRY_BSS_COMPLETE, "state is entry-BSS complete");
    check(outcome.backend_available == 1, "backend is reported available");
    check(outcome.attempted_execution == 1, "execution was genuinely attempted");
    check(strcmp(outcome.backend_name, GR_ENTRY_BACKEND_NAME) == 0, "backend name is reported");
    check(outcome.instructions_executed == 200u, "64-word loop is 200 honest semantic slots");
    check(outcome.guest_semantic_steps == 200u, "guest semantic step counter matches");
    check(outcome.guest_memory_writes == 64u, "exactly 64 guest word stores happened");
    check(outcome.guest_pc == GR_ENTRY_RETURN_PC, "PC is the BL link address 0x00100004");
    check(outcome.guest_arm_state == 1, "state is ARM");
    check(outcome.guest_state_known == 1, "PC/state are guest-known");
    check(outcome.guest_r[0] == ENTRY_FIXTURE_BSS_VA + 0x100u, "r0 ended at the BSS end");
    check(outcome.guest_r[1] == ENTRY_FIXTURE_BSS_VA + 0x100u, "r1 still holds the BSS end");
    check(outcome.guest_r[2] == 0u, "r2 still holds zero");
    check(outcome.guest_r[14] == GR_ENTRY_RETURN_PC, "LR holds the BL link address");
    check(outcome.guest_r_known_mask == (0x7u | (1u << 14)),
          "only r0/r1/r2/lr are guest-known");
    check((outcome.guest_r_known_mask & (1u << 3)) == 0u, "r3 stays unknown");
    check((outcome.guest_r_known_mask & (1u << 13)) == 0u, "SP stays unknown");
    check(outcome.guest_cpsr_known == 0x0Fu, "CMP established all four NZCV bits");
    check(outcome.guest_cpsr_nzcv == 0x06u, "NZCV is N0 Z1 C1 V0 after the loop");
    check(outcome.bss_bytes == 0x100u, "BSS byte count is reported");
    check(outcome.bss_words_total == 64u && outcome.bss_words_known == 64u,
          "all 64 BSS words are guest-known");
    check(outcome.guest_bss_complete == 1, "BSS fill is complete through guest stores");
    check(outcome.bss_witness_count == 8u, "witness is bounded to eight words");
    for (i = 0u; i < 8u; ++i) {
        check(outcome.bss_witness_known[i] == 1u && outcome.bss_witness_words[i] == 0u,
              "witness word is known and zero");
    }
    for (i = 0u; i < 64u; ++i) {
        check_status(gr_map_read_u32(&session.map, session.layout.bss_va + i * 4u, &value), GR_OK,
                     "every BSS word is readable once stored");
        check(value == 0u, "every BSS word is zero");
    }
    check_status(gr_map_span(&session.map, session.layout.bss_va, 4u, &span), GR_OK,
                 "raw BSS view is available");
    check(span[0] == 0x00u, "poison was really overwritten by guest stores");
    check(session.code.data[0] == 0x07u, "the read-only code buffer was not modified");
    gr_session_close(&session);
    fake_free(&fake);

    /* Budget stop: honest partial state, no fabricated return, no extra stores. */
    check_status(entry_open(&session, &outcome, &fake, &source, NULL, 0x10u), GR_OK,
                 "entry fixture for the budget stop opens");
    check_status(gr_session_step_with_backend(&session, &gr_backend_entry_ops, 10u, &outcome, NULL),
                 GR_E_BACKEND_BUDGET, "budget stop is reported as budget exhausted");
    check(outcome.state == GR_STATE_BACKEND_BUDGET_STOP, "state is backend-budget-stop");
    check(outcome.guest_semantic_steps == 10u, "ten semantic slots really ran");
    check(outcome.guest_memory_writes == 2u, "two stores had happened when the budget hit");
    check(outcome.guest_pc == 0x00100030u, "PC points at the next instruction, not a fake return");
    check(outcome.guest_r[0] == ENTRY_FIXTURE_BSS_VA + 8u, "r0 advanced only by completed stores");
    check(outcome.bss_words_known == 2u, "knownness covers exactly the two stored words");
    check_status(gr_map_read_u32(&session.map, session.layout.bss_va + 8u, &value),
                 GR_E_MAP_UNKNOWN, "the next BSS word is still unknown");
    check_status(gr_map_span(&session.map, session.layout.bss_va + 8u, 4u, &span), GR_OK,
                 "raw peek of the unstored word is allowed");
    check(span[0] == 0xA5u, "unstored BSS word still holds poison");
    gr_session_close(&session);
    fake_free(&fake);

    /* Zero budget executes nothing and writes nothing. */
    check_status(entry_open(&session, &outcome, &fake, &source, NULL, 0x10u), GR_OK,
                 "entry fixture for the zero-budget case opens");
    check_status(gr_session_step_with_backend(&session, &gr_backend_entry_ops, 0u, &outcome, NULL),
                 GR_E_BACKEND_BUDGET, "zero budget stops immediately");
    check(outcome.guest_semantic_steps == 0u && outcome.guest_memory_writes == 0u,
          "zero budget executed and stored nothing");
    check(outcome.guest_pc == GR_ENTRY_ENTRY_PC, "PC is still the entry point");
    gr_session_close(&session);
    fake_free(&fake);
}

/* ---------- H: fail-closed guest state, predicates and pin mismatches ------- */
static void test_entry_negative(void)
{
    fake_ctx fake;
    gr_asset_source source;
    gr_session session;
    gr_outcome outcome;
    gr_entry_launch launch;
    gr_entry_witness witness;
    void *self = NULL;
    char why[GR_REASON_MAX];
    uint32_t executed = 0u;
    uint32_t pc = 0u;
    const uint8_t *span = NULL;

    check_status(entry_open(&session, &outcome, &fake, &source, NULL, 0x10u), GR_OK,
                 "entry fixture for the fail-closed cases opens");

    /* Unknown registers: CMP at 0x00100030 over an all-unknown register file. */
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00100030u;
    why[0] = '\0';
    check_status(gr_backend_entry_init(&self, &session.map, NULL, &launch, why, sizeof(why)), GR_OK,
                 "mid-fragment launch is accepted");
    pc = launch.pc;
    executed = 99u;
    check_status(gr_backend_entry_ops.step(self, 10u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_FAULT, "CMP over unknown registers faults closed");
    check(executed == 0u, "a faulting instruction is not counted as executed");
    check(pc == 0x00100030u, "PC stays on the faulting instruction");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "witness is available after a fault");
    check(witness.r_known_mask == 0u, "no register became known");
    check(witness.r[0] == 0u && witness.r_known_mask == 0u,
          "a zeroed host slot is not a guest-known zero");
    gr_backend_entry_fini(self);
    self = NULL;

    /* Unknown flags: BLO needs C, which no CMP established. */
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00100038u;
    check_status(gr_backend_entry_init(&self, &session.map, NULL, &launch, why, sizeof(why)), GR_OK,
                 "BLO launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ops.step(self, 10u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_FAULT, "BLO over an unknown C flag faults closed");
    gr_backend_entry_fini(self);
    self = NULL;

    /* Unknown LR: BX cannot invent a return address. */
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x0010003cu;
    check_status(gr_backend_entry_init(&self, &session.map, NULL, &launch, why, sizeof(why)), GR_OK,
                 "BX launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ops.step(self, 10u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_FAULT, "BX over an unknown LR faults closed");
    gr_backend_entry_fini(self);
    self = NULL;

    /* BX with bit 0 set selects Thumb: reported unsupported, never claimed. */
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x0010003cu;
    launch.r[14] = 0x00100005u;
    launch.r_known_mask = 1u << 14;
    check_status(gr_backend_entry_init(&self, &session.map, NULL, &launch, why, sizeof(why)), GR_OK,
                 "BX-odd launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ops.step(self, 10u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_UNSUPPORTED, "BX to a Thumb target is unsupported");
    check(executed == 1u, "the BX slot itself was evaluated");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "witness after BX-odd");
    check(witness.arm_state == 0u, "Thumb state is reported, not hidden");
    check(witness.pc == 0x00100004u, "Thumb target PC is the aligned BX target");
    gr_backend_entry_fini(self);
    self = NULL;

    /* BX to an even address with no supported block: unsupported, not skipped. */
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x0010003cu;
    launch.r[14] = 0x00200000u;
    launch.r_known_mask = 1u << 14;
    check_status(gr_backend_entry_init(&self, &session.map, NULL, &launch, why, sizeof(why)), GR_OK,
                 "BX to another block launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ops.step(self, 10u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_UNSUPPORTED, "BX to an unsupported block is reported");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "witness after BX-unsupported");
    check(witness.arm_state == 1u && witness.pc == 0x00200000u, "ARM state and target are honest");
    gr_backend_entry_fini(self);
    self = NULL;

    /* STORE fault: LO is set but the target is read-only.  No partial write and
     * no post-increment may happen. */
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00100034u;
    launch.r[0] = GR_CODE_VA; /* text: read-only */
    launch.r[2] = 0u;
    launch.r_known_mask = (1u << 0) | (1u << 2);
    launch.cpsr_nzcv = 0u; /* C = 0 -> LO true */
    launch.cpsr_known = 0x2u;
    check_status(gr_backend_entry_init(&self, &session.map, NULL, &launch, why, sizeof(why)), GR_OK,
                 "store-fault launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ops.step(self, 10u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_FAULT, "store into read-only text faults closed");
    check(executed == 0u, "the faulting store is not counted");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "witness after store fault");
    check(witness.r[0] == GR_CODE_VA, "r0 was not post-incremented after the failed store");
    check(witness.memory_writes == 0u, "no guest store was counted");
    check(witness.bss_words_known == 0u, "no BSS word became known");
    check_status(gr_map_span(&session.map, GR_CODE_VA, 4u, &span), GR_OK, "text still readable");
    check(span[0] == 0x07u, "the refused store changed no text byte");
    gr_backend_entry_fini(self);
    self = NULL;

    /* STORE fault at the BSS end: whole-span validation before any byte. */
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00100034u;
    launch.r[0] = ENTRY_FIXTURE_BSS_VA + 0x10u;
    launch.r[2] = 0u;
    launch.r_known_mask = (1u << 0) | (1u << 2);
    launch.cpsr_nzcv = 0u;
    launch.cpsr_known = 0x2u;
    check_status(gr_backend_entry_init(&self, &session.map, NULL, &launch, why, sizeof(why)), GR_OK,
                 "end-of-BSS launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ops.step(self, 10u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_FAULT, "store past the BSS end faults closed");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "witness after end fault");
    check(witness.r[0] == ENTRY_FIXTURE_BSS_VA + 0x10u, "r0 unchanged at the BSS end");
    check(witness.memory_writes == 0u && witness.bss_words_known == 0u,
          "no partial store and no knownness change");
    gr_backend_entry_fini(self);
    self = NULL;

    /* Predicate false: even a read-only base must not be accessed or written. */
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00100034u;
    launch.r[0] = GR_CODE_VA;
    launch.r[2] = 0u;
    launch.r_known_mask = (1u << 0) | (1u << 2);
    launch.cpsr_nzcv = 0x2u; /* C = 1 -> LO false */
    launch.cpsr_known = 0x2u;
    check_status(gr_backend_entry_init(&self, &session.map, NULL, &launch, why, sizeof(why)), GR_OK,
                 "predicate-false launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ops.step(self, 1u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_BUDGET, "one-slot budget stops after the predicated store");
    check(executed == 1u && pc == 0x00100038u, "predicated-off store is still a semantic slot");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "witness after predicate false");
    check(witness.memory_writes == 0u, "predicate false performed zero stores");
    check(witness.r[0] == GR_CODE_VA, "predicate false did not advance r0");
    gr_backend_entry_fini(self);
    self = NULL;

    /* CMP flag edges: signed overflow and unsigned no-borrow. */
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00100030u;
    launch.r[0] = 0x80000000u;
    launch.r[1] = 0x00000001u;
    launch.r_known_mask = 0x3u;
    check_status(gr_backend_entry_init(&self, &session.map, NULL, &launch, why, sizeof(why)), GR_OK,
                 "CMP overflow launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ops.step(self, 1u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_BUDGET, "one CMP slot runs");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "witness after CMP overflow");
    check(witness.cpsr_known == 0x0Fu, "CMP makes all four flags known");
    check(witness.cpsr_nzcv == 0x03u, "0x80000000-1 sets C and V, not N or Z");
    gr_backend_entry_fini(self);
    self = NULL;

    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00100030u;
    launch.r[0] = 0x00000000u;
    launch.r[1] = 0x00000001u;
    launch.r_known_mask = 0x3u;
    check_status(gr_backend_entry_init(&self, &session.map, NULL, &launch, why, sizeof(why)), GR_OK,
                 "CMP borrow launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ops.step(self, 1u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_BUDGET, "one CMP slot runs (borrow)");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "witness after CMP borrow");
    check(witness.cpsr_nzcv == 0x08u, "0-1 sets N only: unsigned borrow clears C");
    gr_backend_entry_fini(self);
    self = NULL;

    /* Pin mismatches: a changed instruction byte or a changed literal. */
    session.code.data[0x38] ^= 0x01u;
    why[0] = '\0';
    check_status(gr_backend_entry_init(&self, &session.map, NULL, NULL, why, sizeof(why)),
                 GR_E_BACKEND_PIN_MISMATCH, "changed pinned instruction byte is rejected");
    check(self == NULL, "a pin mismatch instantiates nothing");
    session.code.data[0x38] ^= 0x01u;

    session.code.data[0x40] ^= 0x04u;
    check_status(gr_backend_entry_init(&self, &session.map, NULL, NULL, why, sizeof(why)),
                 GR_E_BACKEND_PIN_MISMATCH, "wrong BSS base literal is rejected");
    session.code.data[0x40] ^= 0x04u;

    /* Unsupported entry PC and step-PC disagreement. */
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00100008u;
    check_status(gr_backend_entry_init(&self, &session.map, NULL, &launch, why, sizeof(why)),
                 GR_E_BACKEND_UNSUPPORTED, "unsupported entry PC is refused");
    gr_session_close(&session);
    fake_free(&fake);
}

/* ---------- I: constructor + explicit main stack (batch 3) ----------------- */

/* The fixture below is generated from source constants, not from a game file.
 * Its exheader descriptors and every placed word are the pinned original facts:
 * the real paged layout (text 0xAE5700 @0x00100000, ro @0x00BE6000, data
 * @0x00D24000, bss 0x72564 @0x00D64BE0) and the real 24-word instruction path
 * plus five literal-pool words.  Zero fill is only "not part of the pinned
 * path"; no literal is substituted, so the ctor's two stores land at the real
 * 0x00DD6EA8/0x00DD6EB0 BSS words. */
#define CTOR_CODE_LEN 0xC65000u
#define CTOR_EXH_LEN 0x400u
#define CTOR_CRS_LEN 0x400u
#define CTOR_RO_VA 0x00BE6000u
#define CTOR_DATA_VA 0x00D24000u
#define CTOR_BSS_VA 0x00D64BE0u
#define CTOR_BSS_BYTES 0x00072564u
#define CTOR_STACK_TOP 0x10000000u
#define CTOR_STACK_BYTES 0x00010000u
#define CTOR_BSS_WORDS (CTOR_BSS_BYTES / 4u)
#define CTOR_TABLE_VA 0x00DD6EA4u

typedef struct {
    uint32_t va;
    uint32_t word;
} ctor_word;

static const ctor_word CTOR_WORDS[] = {
    {0x00100000u, 0xeb000007u}, {0x00100004u, 0xeb009eb5u},
    {0x00100024u, 0xe59f0014u}, {0x00100028u, 0xe59f1014u},
    {0x0010002cu, 0xe3a02000u}, {0x00100030u, 0xe1500001u},
    {0x00100034u, 0x34802004u}, {0x00100038u, 0x3afffffcu},
    {0x0010003cu, 0xe12fff1eu}, {0x00100040u, 0x00d64be0u},
    {0x00100044u, 0x00dd7144u}, {0x00127ae0u, 0xe59f1044u},
    {0x00127ae4u, 0xe3a00000u}, {0x00127ae8u, 0xe92d4010u},
    {0x00127aecu, 0xe1a00000u}, {0x00127af0u, 0xe59f1038u},
    {0x00127af4u, 0xe3a00000u}, {0x00127af8u, 0xe1a00000u},
    {0x00127afcu, 0xeb06f7d2u}, {0x00127b00u, 0xe1a04000u},
    {0x00127b04u, 0xe3a01000u}, {0x00127b08u, 0xe1a00001u},
    {0x00127b0cu, 0xeb0018e6u}, {0x00127b10u, 0xe2800001u},
    {0x00127b14u, 0xe3a01000u}, {0x00127b18u, 0xe5840004u},
    {0x00127b1cu, 0xe1a00001u}, {0x00127b20u, 0xeb001ab3u},
    {0x00127b24u, 0xe584000cu}, {0x00127b28u, 0xe8bd8010u},
    {0x00127b2cu, 0x04000000u}, {0x00127b30u, 0x04000027u},
    {0x002e5a4cu, 0xe59f0000u}, {0x002e5a50u, 0xe12fff1eu},
    {0x002e5a54u, 0x00dd6ea4u}, {0x0012deacu, 0xe92d4010u},
    {0x0012deb0u, 0xe3510000u}, {0x0012deb4u, 0x0a000009u},
    {0x0012dee0u, 0xe59f0008u}, {0x0012dee4u, 0xe08f0000u},
    {0x0012dee8u, 0xe8bd8010u}, {0x0012def0u, 0x00bf4194u},
    {0x0012e5f4u, 0xe92d4010u}, {0x0012e5f8u, 0xe3510000u},
    {0x0012e5fcu, 0x0a000009u}, {0x0012e628u, 0xe59f0008u},
    {0x0012e62cu, 0xe08f0000u}, {0x0012e630u, 0xe8bd8010u},
    {0x0012e638u, 0x00bf3b5cu}
};

static void ctor_fake_init(fake_ctx *fake)
{
    const uint32_t sizes[3] = {CTOR_CODE_LEN, CTOR_EXH_LEN, CTOR_CRS_LEN};
    uint8_t *exheader;
    uint32_t i;
    size_t j;

    memset(fake, 0, sizeof(*fake));
    for (i = 0u; i < 3u; ++i) {
        fake->data[i] = (uint8_t *)calloc(sizes[i] + 32u, 1u);
        fake->probe_size[i] = sizes[i];
        fake->avail[i] = sizes[i];
    }
    for (j = 0u; j < sizeof(CTOR_WORDS) / sizeof(CTOR_WORDS[0]); ++j) {
        put32(fake->data[0] + (CTOR_WORDS[j].va - GR_CODE_VA), CTOR_WORDS[j].word);
    }
    exheader = fake->data[1];
    put32(exheader + 0x10u, 0x00100000u);
    put32(exheader + 0x14u, 0x00000AE6u);
    put32(exheader + 0x18u, 0x00AE5700u);
    put32(exheader + 0x1cu, CTOR_STACK_BYTES);
    put32(exheader + 0x20u, CTOR_RO_VA);
    put32(exheader + 0x24u, 0x0000013Eu);
    put32(exheader + 0x28u, 0x0013DF1Cu);
    put32(exheader + 0x30u, CTOR_DATA_VA);
    put32(exheader + 0x34u, 0x00000041u);
    put32(exheader + 0x38u, 0x00040BE0u);
    put32(exheader + 0x3cu, CTOR_BSS_BYTES);
}

static void ctor_fill_specs(gr_asset_spec specs[3], fake_ctx *fake, char hex[3][GR_SHA256_HEX])
{
    const uint32_t sizes[3] = {CTOR_CODE_LEN, CTOR_EXH_LEN, CTOR_CRS_LEN};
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

static gr_status ctor_open(fake_ctx *fake, gr_session *session, gr_outcome *outcome,
                           gr_asset_source *source, uint8_t profile)
{
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];

    ctor_fake_init(fake);
    ctor_fill_specs(specs, fake, hex);
    config.asset_dir = "ux0:/data/mhxx/data";
    fake_source(source, fake);
    return gr_session_open_with_specs_profile(session, &config, source, specs, NULL, outcome,
                                              profile);
}

static gr_status ctor_open_prepared(fake_ctx *fake, gr_session *session, gr_outcome *outcome,
                                    gr_asset_source *source, uint8_t profile)
{
    gr_asset_spec specs[3];
    gr_config config;
    char hex[3][GR_SHA256_HEX];

    ctor_fill_specs(specs, fake, hex);
    config.asset_dir = "ux0:/data/mhxx/data";
    fake_source(source, fake);
    return gr_session_open_with_specs_profile(session, &config, source, specs, NULL, outcome,
                                              profile);
}

static const gr_region *test_find_region(const gr_map *map, const char *name)
{
    size_t i;

    for (i = 0; i < map->count; ++i) {
        if (strcmp(map->regions[i].name, name) == 0) {
            return &map->regions[i];
        }
    }
    return NULL;
}

static void test_ctor_stack_profile(void)
{
    fake_ctx fake;
    gr_asset_source source;
    gr_session session;
    gr_outcome outcome;
    const gr_region *stack;
    const uint8_t *span = NULL;
    uint32_t known = 0u;
    uint32_t total = 0u;
    uint8_t byte = 0u;
    uint8_t overlap_host[16];
    uint8_t overlap_write[16];
    uint8_t overlap_known[4] = {0u, 0u, 0u, 0u};
    gr_region_attrs attrs;
    gr_map map;

    check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "ctor fixture opens with the explicit stack profile");
    check(outcome.mapped_regions == 5u, "profile maps five backed regions (text/ro/data/bss/stack)");
    check(session.layout.stack_bytes == CTOR_STACK_BYTES,
          "declared stack size is read from exheader +0x1C");
    check(session.layout.bss_va == CTOR_BSS_VA, "fixture bss base is the real pinned literal");
    check(session.layout.bss_bytes == CTOR_BSS_BYTES, "fixture bss size is the real exheader value");
    check(session.stack_len == CTOR_STACK_BYTES, "session owns a stack buffer of the declared size");
    stack = test_find_region(&session.map, GR_ENTRY_CTOR_STACK_NAME);
    check(stack != NULL, "stack region carries the ctr-main-stack-10000000 name");
    check(stack != NULL && stack->kind == GR_REGION_STACK, "stack region has the STACK kind");
    check(stack != NULL && stack->va == CTOR_STACK_TOP - CTOR_STACK_BYTES,
          "stack base is top - declared size");
    check_status(gr_map_known_span(&session.map, CTOR_STACK_TOP - CTOR_STACK_BYTES,
                                  CTOR_STACK_BYTES, &known, &total),
                 GR_OK, "stack knownness is tracked per word");
    check(known == 0u && total == CTOR_STACK_BYTES / 4u,
          "stack starts with zero guest-known words (not a pre-zeroed guest stack)");
    check_status(gr_map_span(&session.map, CTOR_STACK_TOP - CTOR_STACK_BYTES, 1u, &span), GR_OK,
                 "raw stack view is available");
    check(span[0] == 0x5Au, "stack storage holds the host poison, not guest-known zero");
    check_status(gr_map_read_u8(&session.map, CTOR_STACK_TOP - 4u, &byte), GR_E_MAP_UNKNOWN,
                 "reading an unwritten stack word fails closed as unknown");
    check(session.layout.stack_bytes == 0u || session.layout.stack_bytes == 0x10000u,
          "the declared stack size is the actual 65536 (statically checked)");
    gr_session_close(&session);
    fake_free(&fake);

    ctor_fake_init(&fake);
    ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_NONE);
    check(outcome.mapped_regions == 4u, "profile NONE keeps the old four-region layout");
    check(session.stack == NULL && session.stack_len == 0u, "profile NONE allocates no stack");
    gr_session_close(&session);
    fake_free(&fake);

    ctor_fake_init(&fake);
    check_status(ctor_open(&fake, &session, &outcome, &source, 2u), GR_E_INVALID_ARG,
                 "unknown stack profile is refused");
    fake_free(&fake);

    /* Zero declared size: a profile needs a real exheader size. */
    ctor_fake_init(&fake);
    put32(fake.data[1] + 0x1c, 0u);
    check_status(ctor_open_prepared(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN),
                 GR_E_MAP_INVALID, "profile refuses an undeclared (zero) stack size");
    check(outcome.state == GR_STATE_MAP_FAILED, "zero stack size reports MAP_FAILED");
    gr_session_close(&session);
    fake_free(&fake);

    /* Not page aligned: rejected before mapping. */
    ctor_fake_init(&fake);
    put32(fake.data[1] + 0x1c, 0x10004u);
    check_status(ctor_open_prepared(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN),
                 GR_E_MAP_INVALID, "profile refuses a non-page-aligned stack size");
    gr_session_close(&session);
    fake_free(&fake);

    /* Underflow below the modelled heap base. */
    ctor_fake_init(&fake);
    put32(fake.data[1] + 0x1c, 0x08001000u);
    check_status(ctor_open_prepared(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN),
                 GR_E_MAP_INVALID, "profile refuses a stack that underflows the heap base");
    gr_session_close(&session);
    fake_free(&fake);

    /* Overlap is refused by the map itself, before any byte is exposed. */
    gr_map_init(&map);
    check_status(gr_map_add(&map, "held", GR_REGION_SYNTHETIC, CTOR_STACK_TOP - 0x2000u, 0x1000u,
                            overlap_host),
                 GR_OK, "overlap probe region registers");
    attrs.whost = overlap_write;
    attrs.known_all = 0;
    attrs.known = overlap_known;
    attrs.granule = 4u;
    check_status(gr_map_add_ex(&map, "stack", GR_REGION_STACK, CTOR_STACK_TOP - 0x2000u, 0x1000u,
                               overlap_host, &attrs),
                 GR_E_MAP_OVERLAP, "a stack overlapping another region is refused");
}

static void test_ctor_backend_path(void)
{
    fake_ctx fake;
    gr_asset_source source;
    gr_session session;
    gr_outcome outcome;
    gr_entry_launch launch;
    gr_entry_witness witness;
    void *self = NULL;
    char why[GR_REASON_MAX];
    uint32_t executed = 0u;
    uint32_t pc = 0u;
    const uint8_t *span = NULL;
    uint32_t value = 0u;
    uint8_t known = 0u;
    static const uint32_t canaries[3] = {0u, 0x5A5A5A5Au, 0xDEADBEEFu};
    size_t c;

    check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "ctor fixture opens for the full path");
    check_status(gr_session_step_with_backend(&session, &gr_backend_entry_ctor_ops,
                                              GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome, NULL),
                 GR_E_BACKEND_ENTRY_COMPLETE,
                 "ctor backend stops as complete at 0x00100008");
    check(outcome.state == GR_STATE_ENTRY_CTOR_COMPLETE, "state is ctor-complete-next-unsupported");
    check(strcmp(outcome.backend_name, GR_ENTRY_CTOR_BACKEND_NAME) == 0,
          "ctor backend name is reported");
    check(outcome.entry_mode == 1u, "report says ctor+stack mode");
    check(outcome.guest_state_known == 1, "PC/state are guest-known");
    check(outcome.guest_arm_state == 1, "state is ARM");
    check(outcome.guest_pc == GR_ENTRY_CTOR_RETURN_PC, "PC is the ctor link 0x00100008");
    check(outcome.instructions_executed == 351285u,
          "full path is 351251 BSS slots + 34 ctor slots (no fake return slot)");
    check(outcome.guest_memory_writes == 117089u,
          "writes = 117081 BSS zero stores + 6 stack words + 2 BSS rewrites");
    check(outcome.guest_r[0] == 0x00D22190u, "r0 is the second helper's computed table address");
    check(outcome.guest_r[1] == 0u, "r1 is zero from the pinned mov r1,#0");
    check(outcome.guest_r[2] == 0u, "r2 still holds the BSS-loop zero");
    check(outcome.guest_r[14] == 0x00127B24u,
          "LR is the last nested BL link, not the ctor return address");
    check(outcome.guest_r[13] == CTOR_STACK_TOP, "SP is restored to the launch-policy top");
    check(outcome.guest_r_known_mask == 0x6007u,
          "known mask is r0/r1/r2/SP/LR only (r4 stays unknown)");
    check((outcome.guest_r_known_mask & (1u << 4)) == 0u && outcome.guest_r[4] == 0u,
          "unknown r4 keeps its raw host value and is never known");
    check((outcome.guest_r_known_mask & 0x1FE0u) == 0u, "r5..r12 stay unknown");
    check(outcome.guest_cpsr_known == 0x0Fu, "the nested CMP established all four flags");
    check(outcome.guest_cpsr_nzcv == 0x06u, "nested CMP r1,#0 gives N0 Z1 C1 V0");
    check(outcome.bss_words_total == CTOR_BSS_WORDS && outcome.bss_words_known == CTOR_BSS_WORDS,
          "all 117081 BSS words stay uniquely known despite two rewrites");
    check(outcome.guest_bss_complete == 1, "BSS is complete through guest stores");
    check(outcome.bss_store_count == 2u, "two already-known BSS rewrites are witnessed");
    check(outcome.bss_store_known[0] == 1u && outcome.bss_store_known[1] == 1u,
          "both ctor BSS stores are observed back through the map");
    check(outcome.bss_store_va[0] == 0x00DD6EA8u && outcome.bss_store_value[0] == 0x00D22081u,
          "store 1 is 0x00DD6EA8 = 0x00D22081 (computed from the pinned helper)");
    check(outcome.bss_store_va[1] == 0x00DD6EB0u && outcome.bss_store_value[1] == 0x00D22190u,
          "store 2 is 0x00DD6EB0 = 0x00D22190 (computed from the pinned helper)");
    check(outcome.stack_bytes == CTOR_STACK_BYTES && outcome.stack_words_total == 16384u,
          "stack extent is the declared 64 KiB");
    check(outcome.stack_words_known == 3u,
          "exactly three stack words are known after the three push/pop pairs");
    check(outcome.stack_witness_count == 8u, "stack witness is bounded to eight words");
    check(outcome.stack_witness_known[6] == 0u && outcome.stack_witness_words[6] == 0u,
          "the outer unknown-r4 slot stays unknown");
    check(outcome.stack_witness_known[7] == 1u && outcome.stack_witness_words[7] == 0x00100008u,
          "the saved caller link is known and is not the final LR");
    check_status(gr_map_read_u32(&session.map, 0x00DD6EA8u, &value), GR_OK,
                 "map reads the first ctor BSS value as known");
    check(value == 0x00D22081u, "first ctor BSS value reads back");
    check_status(gr_map_read_u32(&session.map, 0x00DD6EB0u, &value), GR_OK,
                 "map reads the second ctor BSS value as known");
    check(value == 0x00D22190u, "second ctor BSS value reads back");
    check_status(gr_map_span(&session.map, CTOR_STACK_TOP - 16u, 4u, &span), GR_OK,
                 "raw stack view at the helper save slot");
    check(span[0] == 0xA4u && span[1] == 0x6Eu && span[2] == 0xDDu,
          "helper-saved r4 raw bits are the original table pointer");
    check_status(gr_map_span(&session.map, CTOR_STACK_TOP - 8u, 4u, &span), GR_OK,
                 "raw stack view at the outer r4 save slot");
    check(span[0] == 0x00u && span[3] == 0x00u, "outer saved r4 raw value was preserved");
    check_status(gr_map_known_word(&session.map, CTOR_STACK_TOP - 8u, &known), GR_OK,
                 "stack slot knownness is queryable");
    check(known == 0u, "outer r4 stack slot is not guest-known");
    check(session.code.data[0x27AE8u] == 0x10u, "read-only text was not modified");
    check(session.data_copy[0] == session.code.data[session.layout.data_file_off],
          "owned data copy was not modified by the ctor");
    gr_session_close(&session);
    fake_free(&fake);

    /* r4 raw canaries: 0, 0x5A5A5A5A, 0xDEADBEEF each survive PUSH/POP unknown. */
    for (c = 0u; c < 3u; ++c) {
        check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN),
                     GR_OK, "canary fixture opens");
        memset(&launch, 0, sizeof(launch));
        launch.pc = GR_ENTRY_ENTRY_PC;
        launch.r[4] = canaries[c];
        why[0] = '\0';
        check_status(gr_backend_entry_ctor_init_with_launch(&self, &session.map, NULL, &launch,
                                                            why, sizeof(why)),
                     GR_OK, "canary launch is accepted with unknown r4");
        pc = launch.pc;
        executed = 0u;
        check_status(gr_backend_entry_ctor_ops.step(self, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed,
                                                    &pc, why, sizeof(why)),
                     GR_E_BACKEND_ENTRY_COMPLETE, "canary run completes");
        check_status(gr_backend_entry_witness(self, &witness), GR_OK, "canary witness available");
        check(witness.r[4] == canaries[c], "unknown r4 raw canary is restored bit-exactly");
        check((witness.r_known_mask & (1u << 4)) == 0u, "restored r4 is still not guest-known");
        check_status(gr_map_span(&session.map, CTOR_STACK_TOP - 8u, 4u, &span), GR_OK,
                     "canary stack slot raw view");
        check(span[0] == (uint8_t)(canaries[c] & 0xFFu), "stack slot holds the saved raw canary");
        check_status(gr_map_known_word(&session.map, CTOR_STACK_TOP - 8u, &known), GR_OK,
                     "canary stack slot knownness query");
        check(known == 0u, "PUSH of unknown r4 did not mark the slot known");
        check(witness.bss_words_known == CTOR_BSS_WORDS && witness.memory_writes == 117089u,
              "canary run keeps unique-known and total-write accounting separate");
        gr_backend_entry_fini(self);
        self = NULL;
        gr_session_close(&session);
        fake_free(&fake);
    }
}

static void test_ctor_negative(void)
{
    fake_ctx fake;
    gr_asset_source source;
    gr_session session;
    gr_outcome outcome;
    gr_entry_launch launch;
    gr_entry_witness witness;
    void *self = NULL;
    char why[GR_REASON_MAX];
    uint32_t executed = 0u;
    uint32_t pc = 0u;
    const uint8_t *span = NULL;
    uint8_t word_known = 0u;

    /* The old 0x3000 synthetic fixture has no constructor words or stack. */
    check_status(entry_open(&session, &outcome, &fake, &source, NULL, 0x10u), GR_OK,
                 "old synthetic fixture opens");
    why[0] = '\0';
    check_status(gr_backend_entry_ctor_init(&self, &session.map, NULL, why, sizeof(why)),
                 GR_E_BACKEND_PIN_MISMATCH,
                 "ctor mode refuses an image without the new pinned words");
    check(self == NULL, "a ctor pin mismatch instantiates nothing");
    gr_session_close(&session);
    fake_free(&fake);

    /* Budget stops inside the ctor: honest partial state, no fake return. */
    check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "ctor fixture opens for the budget stop");
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00127AE8u; /* push {r4,lr} */
    why[0] = '\0';
    check_status(gr_backend_entry_ctor_init_with_launch(&self, &session.map, NULL, &launch, why,
                                                        sizeof(why)),
                 GR_OK, "PUSH launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ctor_ops.step(self, 1u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_BUDGET, "one-slot budget stops after PUSH");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "budget witness available");
    check(witness.pc == 0x00127AECu, "PC is the next ctor instruction, not a fake return");
    check(witness.r[13] == CTOR_STACK_TOP - 8u, "SP moved by exactly two words");
    check(witness.memory_writes == 2u, "PUSH wrote two stack words");
    check(witness.stack_words_known == 0u, "unknown r4/lr slots are not claimed known");
    check(witness.cpsr_nzcv == 0u && witness.cpsr_known == 0u,
          "PUSH did not invent or change flags");
    gr_backend_entry_fini(self);
    self = NULL;
    gr_session_close(&session);
    fake_free(&fake);

    /* POP without a preceding PUSH: unknown slots have no provenance. */
    check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "ctor fixture opens for the orphan POP");
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00127B28u; /* pop {r4,pc} */
    check_status(gr_backend_entry_ctor_init_with_launch(&self, &session.map, NULL, &launch, why,
                                                        sizeof(why)),
                 GR_OK, "orphan POP launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ctor_ops.step(self, 1u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_FAULT, "POP from unknown slots without provenance faults");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "orphan POP witness available");
    check(witness.pc == 0x00127B28u && witness.r[13] == CTOR_STACK_TOP,
          "failed POP changed neither PC nor SP");
    check(witness.memory_writes == 0u && witness.r[4] == 0u, "failed POP restored nothing");
    gr_backend_entry_fini(self);
    self = NULL;
    gr_session_close(&session);
    fake_free(&fake);

    /* POP span that leaves the mapped stack: validate before any change. */
    check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "ctor fixture opens for the straddling POP");
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00127B28u;
    launch.r[13] = CTOR_STACK_TOP - 4u;
    launch.r_known_mask = 1u << 13;
    check_status(gr_backend_entry_ctor_init_with_launch(&self, &session.map, NULL, &launch, why,
                                                        sizeof(why)),
                 GR_OK, "top-4 POP launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ctor_ops.step(self, 1u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_FAULT, "POP span crossing the stack top faults");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "straddle witness available");
    check(witness.r[13] == CTOR_STACK_TOP - 4u, "straddling POP left SP untouched");
    gr_backend_entry_fini(self);
    self = NULL;
    gr_session_close(&session);
    fake_free(&fake);

    /* PUSH underflow at the stack base: no half write and no SP change. */
    check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "ctor fixture opens for the underflow PUSH");
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00127AE8u;
    launch.r[13] = CTOR_STACK_TOP - CTOR_STACK_BYTES;
    launch.r_known_mask = 1u << 13;
    check_status(gr_backend_entry_ctor_init_with_launch(&self, &session.map, NULL, &launch, why,
                                                        sizeof(why)),
                 GR_OK, "bottom-SP PUSH launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ctor_ops.step(self, 1u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_FAULT, "PUSH below the stack base faults");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "underflow witness available");
    check(witness.r[13] == CTOR_STACK_TOP - CTOR_STACK_BYTES && witness.memory_writes == 0u,
          "underflowing PUSH changed neither SP nor memory");
    check_status(gr_map_span(&session.map, CTOR_STACK_TOP - CTOR_STACK_BYTES, 1u, &span), GR_OK,
                 "stack base raw view");
    check(span[0] == 0x5Au, "underflowing PUSH left the stack poison intact");
    gr_backend_entry_fini(self);
    self = NULL;
    gr_session_close(&session);
    fake_free(&fake);

    /* r1 != 0 helper path: not pinned, so it fails closed after the fallthrough. */
    check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "ctor fixture opens for the non-zero helper branch");
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x0012DEB4u; /* beq 0x12dee0 */
    launch.r[1] = 1u;
    launch.r_known_mask = 1u << 1;
    launch.cpsr_nzcv = 0u; /* Z = 0 */
    launch.cpsr_known = 0x0Fu;
    check_status(gr_backend_entry_ctor_init_with_launch(&self, &session.map, NULL, &launch, why,
                                                        sizeof(why)),
                 GR_OK, "non-zero helper launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ctor_ops.step(self, 10u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_UNSUPPORTED, "non-zero helper branch is unsupported, not stubbed");
    check(executed == 1u && pc == 0x0012DEB8u, "BEQ fell through to the unpinned word");
    gr_backend_entry_fini(self);
    self = NULL;
    gr_session_close(&session);
    fake_free(&fake);

    /* Corrupted pinned ctor opcode: rejected before any execution. */
    check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "ctor fixture opens for the pin-corruption case");
    session.code.data[0x27AE8u] ^= 0x01u;
    why[0] = '\0';
    check_status(gr_backend_entry_ctor_init(&self, &session.map, NULL, why, sizeof(why)),
                 GR_E_BACKEND_PIN_MISMATCH, "corrupted ctor word is a pin mismatch");
    check(self == NULL, "corrupted ctor word instantiates nothing");
    gr_session_close(&session);
    fake_free(&fake);

    /* STR faults: read-only target and unmapped target are not counted known. */
    check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "ctor fixture opens for the STR faults");
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00127B18u; /* str r0,[r4,#4] */
    launch.r[0] = 0x11223344u;
    launch.r[4] = CTOR_RO_VA - 4u;
    launch.r_known_mask = (1u << 0) | (1u << 4);
    check_status(gr_backend_entry_ctor_init_with_launch(&self, &session.map, NULL, &launch, why,
                                                        sizeof(why)),
                 GR_OK, "read-only STR launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ctor_ops.step(self, 1u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_FAULT, "STR into ro faults closed");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "read-only store witness");
    check(witness.memory_writes == 0u && witness.bss_words_known == 0u,
          "failed read-only store counted no write and no known word");
    gr_backend_entry_fini(self);
    self = NULL;

    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00127B18u;
    launch.r[0] = 0x11223344u;
    launch.r[4] = 0xFFFFFFF8u;
    launch.r_known_mask = (1u << 0) | (1u << 4);
    check_status(gr_backend_entry_ctor_init_with_launch(&self, &session.map, NULL, &launch, why,
                                                        sizeof(why)),
                 GR_OK, "unmapped STR launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ctor_ops.step(self, 1u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_FAULT, "STR into an unmapped address faults closed");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "unmapped store witness");
    check(witness.memory_writes == 0u && witness.bss_words_known == 0u,
          "failed unmapped store counted no write and no known word");
    gr_backend_entry_fini(self);
    gr_session_close(&session);
    fake_free(&fake);

    /* Typed register-save copy contract at the map level. */
    {
        static uint8_t tracked[16];
        static uint8_t tracked_write[16];
        static uint8_t tracked_known[4];
        static uint8_t all_known[4] = {1u, 2u, 3u, 4u};
        gr_map map;
        gr_region_attrs attrs;
        uint32_t word = 0u;

        memset(tracked, 0xA5, sizeof(tracked));
        memset(tracked_known, 0, sizeof(tracked_known));
        gr_map_init(&map);
        attrs.whost = tracked_write;
        attrs.known_all = 0;
        attrs.known = tracked_known;
        attrs.granule = 4u;
        check_status(gr_map_add_ex(&map, "tracked", GR_REGION_STACK, 0x00200000u, 16u, tracked_write,
                                   &attrs),
                     GR_OK, "tracked map for typed-copy tests");
        attrs.whost = all_known;
        attrs.known_all = 1;
        attrs.known = NULL;
        attrs.granule = 0u;
        check_status(gr_map_add_ex(&map, "all-known", GR_REGION_DATA, 0x00300000u, 4u, all_known,
                                   &attrs),
                     GR_OK, "all-known map for typed-copy tests");
        check_status(gr_map_known_word(&map, 0x00200000u, &word_known), GR_OK,
                     "tracked knownness is queryable");
        check(word_known == 0u, "tracked word starts unknown");
        check_status(gr_map_write_u32_typed(&map, 0x00200000u, 0xCAFEBABEu, 0), GR_OK,
                     "typed store of an unknown value is accepted on tracked storage");
        check_status(gr_map_known_word(&map, 0x00200000u, &word_known), GR_OK, "typed knownness query");
        check(word_known == 0u, "typed unknown store keeps the word unknown");
        check_status(gr_map_read_u32(&map, 0x00200000u, &word), GR_E_MAP_UNKNOWN,
                     "ordinary numeric read still refuses the unknown word");
        check_status(gr_map_span(&map, 0x00200000u, 4u, &span), GR_OK, "raw opaque view");
        check(span[0] == 0xBEu && span[1] == 0xBAu && span[2] == 0xFEu && span[3] == 0xCAu,
              "raw bits of the unknown value are preserved");
        check_status(gr_map_write_u32_typed(&map, 0x00200000u, 0xCAFEBABEu, 1), GR_OK,
                     "typed known store is accepted");
        check_status(gr_map_read_u32(&map, 0x00200000u, &word), GR_OK,
                     "a known typed store becomes numerically readable");
        check(word == 0xCAFEBABEu, "known typed value reads back");
        check_status(gr_map_write_u32_typed(&map, 0x00200000u, 0xDEADBEEFu, 0), GR_OK,
                     "a later unknown typed store clears knownness again");
        check_status(gr_map_read_u32(&map, 0x00200000u, &word), GR_E_MAP_UNKNOWN,
                     "cleared knownness is refused by the numeric read");
        check_status(gr_map_known_word(&map, 0x00300000u, &word_known), GR_OK,
                     "all-known region knownness query");
        check(word_known == 1u, "all-known region reports known");
        check_status(gr_map_write_u32_typed(&map, 0x00300000u, 0u, 0), GR_E_MAP_INVALID,
                     "unknown typed store on all-known storage is refused");
        check(all_known[0] == 1u, "refused typed store changed no all-known byte");
        check_status(gr_map_known_word(&map, 0x00100000u, &word_known), GR_E_MAP_UNMAPPED,
                     "knownness query outside any region is unmapped");
        check_status(gr_map_write_u32_typed(&map, 0x00200001u, 0u, 1), GR_E_MAP_INVALID,
                     "unaligned typed store is invalid");
    }
}

/* ---------- J: batch-4 hardening (provenance, atomic POP, epochs, session) - */

typedef struct {
    int init;
    int fini;
    int step;
    int complete_on_first;
    uint32_t pc_in[8];
} counting_ops_state;

static counting_ops_state g_cb;

static gr_status cb_init(void **self, const gr_map *map, const gr_log *log, char *why,
                         size_t why_len)
{
    (void)map;
    (void)log;
    (void)why;
    (void)why_len;
    g_cb.init += 1;
    *self = &g_cb;
    return GR_OK;
}

static gr_status cb_step(void *self, uint32_t budget, uint32_t *executed, uint32_t *pc, char *why,
                         size_t why_len)
{
    (void)self;
    (void)why;
    (void)why_len;
    g_cb.step += 1;
    if (g_cb.step <= 8) {
        g_cb.pc_in[g_cb.step - 1] = *pc;
    }
    *executed = budget;
    *pc = 0x00200000u;
    return g_cb.complete_on_first ? GR_E_BACKEND_ENTRY_COMPLETE : GR_E_BACKEND_BUDGET;
}

static void cb_fini(void *self)
{
    (void)self;
    g_cb.fini += 1;
}

static const gr_backend_ops g_cb_ops = {"counting-test-backend", cb_init, cb_step, cb_fini};

static int g_fail_init_self_allocated;
static int g_fail_fini_calls;

static gr_status fail_init(void **self, const gr_map *map, const gr_log *log, char *why,
                           size_t why_len)
{
    (void)map;
    (void)log;
    (void)why;
    (void)why_len;
    *self = &g_fail_init_self_allocated; /* non-NULL on a failed init */
    return GR_E_BACKEND_FAULT;
}

static gr_status fail_step(void *self, uint32_t budget, uint32_t *executed, uint32_t *pc, char *why,
                           size_t why_len)
{
    (void)self;
    (void)budget;
    (void)pc;
    (void)why;
    (void)why_len;
    *executed = 0u;
    return GR_E_BACKEND_FAULT;
}

static void fail_fini(void *self)
{
    (void)self;
    g_fail_fini_calls += 1;
}

static const gr_backend_ops g_fail_ops = {"failing-init-backend", fail_init, fail_step, fail_fini};

static void test_hardening_provenance(void)
{
    fake_ctx fake;
    gr_asset_source source;
    gr_session session;
    gr_outcome outcome;
    gr_entry_launch launch;
    gr_entry_witness witness;
    void *self = NULL;
    char why[GR_REASON_MAX];
    uint32_t executed = 0u;
    uint32_t pc = 0u;
    const uint8_t *span = NULL;
    uint8_t slot_known = 0u;

    /* A: a complete balanced ctor path must leave zero live provenance records. */
    check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "hardening: ctor fixture opens for live-record check");
    why[0] = '\0';
    check_status(gr_backend_entry_ctor_init(&self, &session.map, NULL, why, sizeof(why)), GR_OK,
                 "hardening: default ctor backend initialises");
    pc = GR_ENTRY_ENTRY_PC;
    executed = 0u;
    check_status(gr_backend_entry_ctor_ops.step(self, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed, &pc,
                                                why, sizeof(why)),
                 GR_E_BACKEND_ENTRY_COMPLETE, "hardening: full ctor path completes");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "hardening: witness available");
    check(witness.live_record_count == 0u,
          "A: balanced push/pop frame leaves zero live provenance records");
    check(witness.r[14] == 0x00127B24u && witness.pc == GR_ENTRY_CTOR_RETURN_PC,
          "A: final LR is the last nested BL, PC is the ctor link");
    gr_backend_entry_fini(self);
    self = NULL;
    gr_session_close(&session);
    fake_free(&fake);

    /* B: an odd POP-PC must refuse the whole POP, leaving T/PC/r4/SP/records. */
    check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "hardening: ctor fixture opens for the odd-PC POP");
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00127AE8u; /* push {r4,lr}; the saved LR fills the final pc slot */
    launch.r[0] = 0u;        /* mid-path entry needs the already-established r0 */
    launch.r[4] = 0xDEADBEEFu;
    launch.r[14] = 0x00100009u; /* odd target */
    launch.r_known_mask = (1u << 0) | (1u << 14);
    why[0] = '\0';
    check_status(gr_backend_entry_ctor_init_with_launch(&self, &session.map, NULL, &launch, why,
                                                        sizeof(why)),
                 GR_OK, "hardening: odd-LR launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ctor_ops.step(self, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed, &pc,
                                                why, sizeof(why)),
                 GR_E_BACKEND_FAULT, "B: odd POP-PC refuses the whole POP (FAULT)");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "B: witness after odd POP");
    check(witness.arm_state == 1u && witness.state_known == 1u,
          "B: ARM state was not changed by the refused POP");
    check(witness.pc == 0x00127B28u, "B: PC still points at the POP instruction");
    check(witness.r[13] == CTOR_STACK_TOP - 8u, "B: SP was not committed");
    check(witness.r[4] == 0x00DD6EA4u && (witness.r_known_mask & (1u << 4)) != 0u,
          "B: r4 keeps its pre-POP value (the POP did not commit a restore)");
    check_status(gr_map_span(&session.map, CTOR_STACK_TOP - 8u, 4u, &span), GR_OK,
                 "B: saved outer r4 slot is readable raw");
    check(span[0] == 0xEFu && span[1] == 0xBEu && span[2] == 0xADu && span[3] == 0xDEu,
          "B: saved outer r4 canary is intact in the stack slot");
    check_status(gr_map_known_word(&session.map, CTOR_STACK_TOP - 8u, &slot_known), GR_OK,
                 "B: saved outer r4 slot knownness query");
    check(slot_known == 0u, "B: saved outer r4 slot is still unknown");
    check(witness.live_record_count == 2u, "B: provenance records were not half-consumed");
    gr_backend_entry_fini(self);
    self = NULL;
    gr_session_close(&session);
    fake_free(&fake);

    /* C: same-value typed overwrite of the saved slot invalidates the record. */
    check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "hardening: ctor fixture opens for the epoch overwrite");
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00127AE8u;
    launch.r[0] = 0u;
    launch.r[4] = 0xDEADBEEFu;
    launch.r[14] = 0x00100008u;
    launch.r_known_mask = (1u << 0) | (1u << 14);
    why[0] = '\0';
    check_status(gr_backend_entry_ctor_init_with_launch(&self, &session.map, NULL, &launch, why,
                                                        sizeof(why)),
                 GR_OK, "hardening: overwrite launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ctor_ops.step(self, 1u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_BUDGET, "hardening: one-slot budget stops after PUSH");
    check_status(gr_map_write_u32_typed(&session.map, CTOR_STACK_TOP - 8u, 0xDEADBEEFu, 0), GR_OK,
                 "hardening: public typed write rewrites the saved slot with identical bits");
    executed = 0u;
    check_status(gr_backend_entry_ctor_ops.step(self, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed, &pc,
                                                why, sizeof(why)),
                 GR_E_BACKEND_FAULT, "C: same-value overwrite is rejected by write identity");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "C: witness after overwrite");
    check(witness.pc == 0x00127B28u && witness.r[13] == CTOR_STACK_TOP - 8u,
          "C: rejected POP changed neither PC nor SP");
    check(witness.r[4] == 0x00DD6EA4u && (witness.r_known_mask & (1u << 4)) != 0u,
          "C: the rejected POP did not restore or promote r4");
    check_status(gr_map_span(&session.map, CTOR_STACK_TOP - 8u, 4u, &span), GR_OK,
                 "C: overwritten saved slot is readable raw");
    check(span[0] == 0xEFu && span[1] == 0xBEu && span[2] == 0xADu && span[3] == 0xDEu,
          "C: the same raw bits really were rewritten");
    check_status(gr_map_known_word(&session.map, CTOR_STACK_TOP - 8u, &slot_known), GR_OK,
                 "C: overwritten slot knownness query");
    check(slot_known == 0u, "C: overwritten slot stays unknown (no known-zero shortcut)");
    check(witness.live_record_count == 2u, "C: rejected POP consumed no record");
    gr_backend_entry_fini(self);
    self = NULL;
    gr_session_close(&session);
    fake_free(&fake);

    /* C (per-granule): writing a DIFFERENT stack slot must not invalidate the
     * outer record; the same path must still complete. */
    check_status(ctor_open(&fake, &session, &outcome, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "hardening: ctor fixture opens for the other-slot write");
    memset(&launch, 0, sizeof(launch));
    launch.pc = 0x00127AE8u;
    launch.r[0] = 0u;
    launch.r[4] = 0xDEADBEEFu;
    launch.r[14] = 0x00100008u;
    launch.r_known_mask = (1u << 0) | (1u << 14);
    why[0] = '\0';
    check_status(gr_backend_entry_ctor_init_with_launch(&self, &session.map, NULL, &launch, why,
                                                        sizeof(why)),
                 GR_OK, "hardening: other-slot launch is accepted");
    pc = launch.pc;
    executed = 0u;
    check_status(gr_backend_entry_ctor_ops.step(self, 1u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_BUDGET, "hardening: PUSH committed before the other-slot write");
    check_status(gr_map_write_u32_typed(&session.map, CTOR_STACK_TOP - 32u, 0x11223344u, 1), GR_OK,
                 "hardening: a different stack slot is rewritten");
    executed = 0u;
    check_status(gr_backend_entry_ctor_ops.step(self, GR_ENTRY_MAX_SEMANTIC_STEPS, &executed, &pc,
                                                why, sizeof(why)),
                 GR_E_BACKEND_ENTRY_COMPLETE,
                 "C: a write to another slot does not invalidate the outer record");
    check_status(gr_backend_entry_witness(self, &witness), GR_OK, "C: other-slot witness");
    check(witness.live_record_count == 0u, "C: other-slot run still consumes all records");
    check(witness.r[4] == 0xDEADBEEFu && (witness.r_known_mask & (1u << 4)) == 0u,
          "C: outer unknown r4 restored from the intact record");
    gr_backend_entry_fini(self);
    self = NULL;
    gr_session_close(&session);
    fake_free(&fake);
}

static void test_hardening_session(void)
{
    fake_ctx fake;
    gr_asset_source source;
    gr_session one;
    gr_session many;
    gr_outcome one_out;
    gr_outcome many_out;
    gr_session lifecycle;
    gr_outcome life_out;
    uint32_t i;
    uint32_t value_one = 0u;
    uint32_t value_many = 0u;

    /* D (BSS): two resumable budgets must equal one total budget. */
    check_status(entry_open(&one, &one_out, &fake, &source, NULL, 0x100u), GR_OK,
                 "D: BSS fixture opens for the one-shot run");
    check_status(gr_session_step_with_backend(&one, &gr_backend_entry_ops, 300u, &one_out, NULL),
                 GR_E_BACKEND_ENTRY_COMPLETE, "D: BSS one-shot run completes");
    gr_session_close(&one);
    fake_free(&fake);

    check_status(entry_open(&many, &many_out, &fake, &source, NULL, 0x100u), GR_OK,
                 "D: BSS fixture opens for the resumed run");
    check_status(gr_session_step_with_backend(&many, &gr_backend_entry_ops, 50u, &many_out, NULL),
                 GR_E_BACKEND_BUDGET, "D: BSS first segment stops at budget");
    check_status(gr_session_step_with_backend(&many, &gr_backend_entry_ops, 150u, &many_out, NULL),
                 GR_E_BACKEND_ENTRY_COMPLETE, "D: BSS second segment completes");
    check(many_out.guest_semantic_steps == one_out.guest_semantic_steps &&
              many_out.guest_memory_writes == one_out.guest_memory_writes &&
              many_out.guest_pc == one_out.guest_pc &&
              many_out.guest_r_known_mask == one_out.guest_r_known_mask &&
              many_out.guest_r[0] == one_out.guest_r[0] &&
              many_out.guest_r[1] == one_out.guest_r[1] &&
              many_out.guest_cpsr_nzcv == one_out.guest_cpsr_nzcv,
          "D: resumed BSS budget reaches the identical final state");
    check(many_out.instructions_executed == 150u && many_out.guest_semantic_steps == 200u,
          "D: per-call steps and cumulative session steps are reported separately");
    check_status(gr_map_read_u32(&many.map, many.layout.bss_va + 63u * 4u, &value_many), GR_OK,
                 "D: resumed run reads the last BSS word");
    check(value_many == 0u, "D: resumed run zeroed the BSS through guest stores");
    check(many_out.bss_words_known == 64u && many_out.guest_bss_complete == 1,
          "D: resumed run completes the 64-word BSS knownness");
    gr_session_close(&many);
    fake_free(&fake);
    (void)value_one;
    (void)i;

    /* D (ctor): segmented budgets equal one total budget. */
    check_status(ctor_open(&fake, &one, &one_out, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "D: ctor fixture opens for the one-shot run");
    check_status(gr_session_step_with_backend(&one, &gr_backend_entry_ctor_ops,
                                              GR_ENTRY_MAX_SEMANTIC_STEPS, &one_out, NULL),
                 GR_E_BACKEND_ENTRY_COMPLETE, "D: ctor one-shot run completes");
    gr_session_close(&one);
    fake_free(&fake);

    check_status(ctor_open(&fake, &many, &many_out, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "D: ctor fixture opens for the resumed run");
    check_status(gr_session_step_with_backend(&many, &gr_backend_entry_ctor_ops, 100000u,
                                              &many_out, NULL),
                 GR_E_BACKEND_BUDGET, "D: ctor first segment stops at budget");
    check_status(gr_session_step_with_backend(&many, &gr_backend_entry_ctor_ops, 300000u,
                                              &many_out, NULL),
                 GR_E_BACKEND_ENTRY_COMPLETE, "D: ctor second segment completes");
    check(many_out.guest_semantic_steps == one_out.guest_semantic_steps &&
              many_out.guest_memory_writes == one_out.guest_memory_writes &&
              many_out.guest_pc == one_out.guest_pc &&
              many_out.guest_r_known_mask == one_out.guest_r_known_mask &&
              many_out.guest_r[0] == one_out.guest_r[0] &&
              many_out.guest_r[13] == one_out.guest_r[13] &&
              many_out.guest_r[14] == one_out.guest_r[14] &&
              many_out.guest_cpsr_nzcv == one_out.guest_cpsr_nzcv &&
              many_out.bss_words_known == one_out.bss_words_known &&
              many_out.stack_words_known == one_out.stack_words_known,
          "D: resumed ctor budget reaches the identical final state");
    check(many_out.guest_semantic_steps == 351285u,
          "D: ctor cumulative semantics equal the single-budget run");
    gr_session_close(&many);
    fake_free(&fake);

    /* Completed-session re-step: sticky, no extra writes/progress. */
    check_status(ctor_open(&fake, &one, &one_out, &source, GR_STACK_PROFILE_CTR_MAIN), GR_OK,
                 "D: ctor fixture opens for the terminal re-step");
    check_status(gr_session_step_with_backend(&one, &gr_backend_entry_ctor_ops,
                                              GR_ENTRY_MAX_SEMANTIC_STEPS, &one_out, NULL),
                 GR_E_BACKEND_ENTRY_COMPLETE, "D: ctor completes once");
    {
        uint32_t writes = one_out.guest_memory_writes;
        uint32_t known = one_out.bss_words_known;

        check_status(gr_session_step_with_backend(&one, &gr_backend_entry_ctor_ops, 1000u,
                                                  &one_out, NULL),
                     GR_E_BACKEND_ENTRY_COMPLETE,
                     "D: completed session re-step returns the same terminal status");
        check(one_out.instructions_executed == 0u, "D: completed re-step executed nothing");
        check(one_out.guest_memory_writes == writes && one_out.bss_words_known == known,
              "D: completed re-step performed no writes and no extra knownness");
        check(one_out.state == GR_STATE_ENTRY_CTOR_COMPLETE,
              "D: completed re-step keeps the ctor-complete state");
    }
    gr_session_close(&one);
    fake_free(&fake);

    /* Lifecycle: init once, resume, fini once, ops replacement refused. */
    memset(&g_cb, 0, sizeof(g_cb));
    g_cb.complete_on_first = 1;
    memset(&lifecycle, 0, sizeof(lifecycle));
    gr_map_init(&lifecycle.map);
    lifecycle.opened = 1;
    gr_outcome_init(&life_out);
    check_status(gr_session_step_with_backend(&lifecycle, &g_cb_ops, 5u, &life_out, NULL),
                 GR_E_BACKEND_ENTRY_COMPLETE, "D: counting backend completes once");
    check(g_cb.init == 1 && g_cb.step == 1 && g_cb.fini == 0,
          "D: one init/one step/no fini while the session is alive");
    check_status(gr_session_step_with_backend(&lifecycle, &g_cb_ops, 5u, &life_out, NULL),
                 GR_E_BACKEND_ENTRY_COMPLETE, "D: repeated completed step is sticky");
    check(g_cb.step == 1, "D: repeated completed step did not execute again");
    check_status(gr_session_step_with_backend(&lifecycle, &g_fail_ops, 5u, &life_out, NULL),
                 GR_E_INVALID_ARG, "D: replacing the live backend is refused");
    check(g_cb.init == 1 && g_cb.fini == 0 && g_fail_fini_calls == 0,
          "D: refused replacement mutated no backend lifecycle");
    gr_session_close(&lifecycle);
    check(g_cb.fini == 1, "D: close finalises the live backend exactly once");
    gr_session_close(&lifecycle);
    check(g_cb.fini == 1, "D: repeated close does not double-finalise");
    check(g_cb.init == 1 && g_cb.step == 1, "D: close never re-initialised the backend");

    /* Zero remaining budget: no step call, no progress. */
    memset(&g_cb, 0, sizeof(g_cb));
    g_cb.complete_on_first = 0;
    memset(&lifecycle, 0, sizeof(lifecycle));
    gr_map_init(&lifecycle.map);
    lifecycle.opened = 1;
    gr_outcome_init(&life_out);
    check_status(gr_session_step_with_backend(&lifecycle, &g_cb_ops, 5u, &life_out, NULL),
                 GR_E_BACKEND_BUDGET, "D: first budget segment stops");
    check(g_cb.step == 1 && life_out.guest_semantic_steps == 5u,
          "D: first segment counted five cumulative steps");
    check_status(gr_session_step_with_backend(&lifecycle, &g_cb_ops, 0u, &life_out, NULL),
                 GR_E_BACKEND_BUDGET, "D: zero remaining budget still reports budget stop");
    check(g_cb.step == 1 && life_out.instructions_executed == 0u &&
              life_out.guest_semantic_steps == 5u,
          "D: zero-budget call made no step call and no progress");
    gr_session_close(&lifecycle);
    check(g_cb.fini == 1, "D: zero-budget session finalises once");

    /* Failed init: partial object is finalised once, session stays safe. */
    memset(&g_fail_fini_calls, 0, sizeof(g_fail_fini_calls));
    memset(&lifecycle, 0, sizeof(lifecycle));
    gr_map_init(&lifecycle.map);
    lifecycle.opened = 1;
    gr_outcome_init(&life_out);
    check_status(gr_session_step_with_backend(&lifecycle, &g_fail_ops, 5u, &life_out, NULL),
                 GR_E_BACKEND_FAULT, "D: failed init reports the backend fault");
    check(g_fail_fini_calls == 1, "D: failed init partial object cleaned up once");
    gr_session_close(&lifecycle);
    check(g_fail_fini_calls == 1, "D: close after failed init does not double-finalise");
}
/* ---------- K: opaque non-dereference backend handle (interface guard) ----- */

static int g_opaque_init_calls;
static int g_opaque_step_calls;
static int g_opaque_fini_calls;
static int g_opaque_fail_init_calls;
static int g_opaque_fail_fini_calls;

static gr_status opaque_init(void **self, const gr_map *map, const gr_log *log, char *why,
                             size_t why_len)
{
    (void)map;
    (void)log;
    (void)why;
    (void)why_len;
    g_opaque_init_calls += 1;
    /* Deliberately non-dereferenceable sentinel: the framework must never read
     * this handle as entry_backend. */
    *self = (void *)(uintptr_t)1;
    return GR_OK;
}

static gr_status opaque_step(void *self, uint32_t budget, uint32_t *executed, uint32_t *pc,
                             char *why, size_t why_len)
{
    (void)self;
    (void)why;
    (void)why_len;
    g_opaque_step_calls += 1;
    *executed = 0u;
    *pc = 0x00200000u;
    (void)budget;
    return GR_E_BACKEND_ENTRY_COMPLETE;
}

static void opaque_fini(void *self)
{
    (void)self;
    g_opaque_fini_calls += 1;
}

static const gr_backend_ops g_opaque_ops = {"opaque-test-backend", opaque_init, opaque_step,
                                            opaque_fini};

static gr_status opaque_fail_init(void **self, const gr_map *map, const gr_log *log, char *why,
                                  size_t why_len)
{
    (void)map;
    (void)log;
    (void)why;
    (void)why_len;
    g_opaque_fail_init_calls += 1;
    *self = (void *)(uintptr_t)1;
    return GR_E_BACKEND_FAULT;
}

static void opaque_fail_fini(void *self)
{
    (void)self;
    g_opaque_fail_fini_calls += 1;
}

static const gr_backend_ops g_opaque_fail_ops = {"opaque-fail-backend", opaque_fail_init,
                                                 opaque_step, opaque_fail_fini};

static void test_interface_opaque_backend(void)
{
    gr_session session;
    gr_outcome outcome;

    g_opaque_init_calls = 0;
    g_opaque_step_calls = 0;
    g_opaque_fini_calls = 0;
    memset(&session, 0, sizeof(session));
    gr_map_init(&session.map);
    session.opened = 1;
    gr_outcome_init(&outcome);
    check_status(gr_session_step_with_backend(&session, &g_opaque_ops, 5u, &outcome, NULL),
                 GR_E_BACKEND_ENTRY_COMPLETE, "opaque backend completes without dereference");
    check(g_opaque_init_calls == 1 && g_opaque_step_calls == 1 && g_opaque_fini_calls == 0,
          "opaque backend lifecycle is init1/step1/no-fini while alive");
    check(outcome.guest_state_known == 0 && outcome.guest_r_known_mask == 0u &&
          outcome.guest_cpsr_known == 0u && outcome.guest_pc == 0u &&
          outcome.guest_memory_writes == 0u,
          "opaque backend CPU stays unknown, not fabricated known zero");
    check(outcome.instructions_executed == 0u, "opaque backend executed counter is honest");
    check_status(gr_session_step_with_backend(&session, &g_opaque_ops, 5u, &outcome, NULL),
                 GR_E_BACKEND_ENTRY_COMPLETE, "opaque terminal re-step is sticky");
    check(g_opaque_step_calls == 1 && g_opaque_fini_calls == 0,
          "opaque terminal re-step did not call the backend again");
    check(outcome.guest_state_known == 0 && outcome.guest_r_known_mask == 0u,
          "opaque terminal re-step keeps CPU unknown");
    check_status(gr_session_step_with_backend(&session, &g_opaque_fail_ops, 5u, &outcome, NULL),
                 GR_E_INVALID_ARG, "opaque live session refuses backend replacement");
    check(g_opaque_init_calls == 1 && g_opaque_fini_calls == 0 &&
          g_opaque_fail_init_calls == 0 && g_opaque_fail_fini_calls == 0,
          "refused replacement did not initialise/finalise the other opaque backend");
    gr_session_close(&session);
    check(g_opaque_fini_calls == 1, "opaque close finalises the handle once");
    gr_session_close(&session);
    check(g_opaque_fini_calls == 1, "opaque repeated close does not double-finalise");

    memset(&session, 0, sizeof(session));
    gr_map_init(&session.map);
    session.opened = 1;
    gr_outcome_init(&outcome);
    check_status(gr_session_step_with_backend(&session, &g_opaque_fail_ops, 5u, &outcome, NULL),
                 GR_E_BACKEND_FAULT, "opaque failed init reports its fault");
    check(g_opaque_fail_init_calls == 1 && g_opaque_fail_fini_calls == 1,
          "opaque failed init cleans the non-dereferenceable handle once");
    check(outcome.guest_state_known == 0 && outcome.guest_r_known_mask == 0u,
          "opaque failed init leaves CPU unknown");
    gr_session_close(&session);
    check(g_opaque_fail_fini_calls == 1, "opaque close after failed init is safe");
}

static void test_backend_and_hle(void)
{
    gr_map map;
    void *self = NULL;
    char why[GR_REASON_MAX];
    uint32_t executed = 12345u;
    uint32_t pc = GR_CODE_VA;
    gr_svc_request request;
    uint32_t ret = 0xdeadbeefu;

    gr_map_init(&map);
    why[0] = '\0';

    check_status(gr_backend_null_ops.init(&self, &map, NULL, why, sizeof(why)),
                 GR_E_BACKEND_NOT_IMPLEMENTED, "null backend refuses at init");
    check(self == NULL, "null backend instantiates nothing");
    check(why[0] != '\0', "null backend explains itself");
    check_status(gr_backend_null_ops.step(self, 10u, &executed, &pc, why, sizeof(why)),
                 GR_E_BACKEND_NOT_IMPLEMENTED, "null backend step is unsupported");
    check(executed == 0u, "null backend reports zero executed instructions");

    memset(&request, 0, sizeof(request));
    request.svc_number = 0x08u;
    ret = 0xdeadbeefu;
    check(gr_hle_invoke(&request, &ret, why, sizeof(why)) == GR_HLE_UNIMPLEMENTED,
          "hle reports unimplemented for an unknown svc");
    /* A 3DS Result of 0 is ResultSuccess, so writing 0 here would hand the
     * guest a fabricated success. The register must be left exactly as it was. */
    check(ret == 0xdeadbeefu, "hle leaves the caller's Result register untouched");
    check(ret != 0u, "hle never yields the 3DS success value 0");
    check(gr_hle_invoke(NULL, &ret, why, sizeof(why)) == GR_HLE_FAIL_CLOSED,
          "hle fails closed on a null request");
}


/* ---------- A: CONFIG_MEMORY is one 0x1000 page, shared page separate ------ */
static void test_config_page_layout(void)
{
    gr_map map;
    uint8_t byte = 0u;

    check(GR_CONFIG_MEMORY_LEN == 0x00001000u,
          "config page length is the sourced CONFIG_MEMORY_SIZE 0x1000");
    check(GR_CONFIG_MEMORY_VA == 0x1FF80000u, "config page base is 0x1FF80000");
    check(GR_SHARED_PAGE_VA == GR_CONFIG_MEMORY_VA + GR_CONFIG_MEMORY_LEN,
          "shared page starts immediately after the config page");

    gr_map_init(&map);
    check_status(gr_map_add(&map, "config", GR_REGION_CONFIG_MEMORY, GR_CONFIG_MEMORY_VA,
                            GR_CONFIG_MEMORY_LEN, NULL),
                 GR_OK, "config page registers alone");
    /* The neighbouring shared-time page must still be registrable: if the config
     * length were 0x2000 it would swallow this page and this would be OVERLAP. */
    check_status(gr_map_add(&map, "shared", GR_REGION_SYNTHETIC, GR_SHARED_PAGE_VA,
                            GR_SHARED_PAGE_LEN, NULL),
                 GR_OK, "shared page registers separately (not merged into config)");
    check_status(gr_map_add(&map, "tls", GR_REGION_TLS, GR_TLS_SLOT_VA, GR_TLS_SLOT_LEN, NULL),
                 GR_OK, "TLS page registers without overlap");

    check(gr_map_mapped_count(&map) == 0u,
          "config/shared/TLS pages are declared but never backed (no known bytes)");
    check_status(gr_map_read_u8(&map, GR_CONFIG_MEMORY_VA, &byte), GR_E_MAP_UNMAPPED,
                 "config page base is unbacked");
    check_status(gr_map_read_u8(&map, GR_CONFIG_MEMORY_VA + GR_CONFIG_MEMORY_LEN - 1u, &byte),
                 GR_E_MAP_UNMAPPED, "config page last byte is unbacked");
    check_status(gr_map_read_u8(&map, GR_CONFIG_MEMORY_VA + 0x14u, &byte), GR_E_MAP_UNMAPPED,
                 "unit_info at +0x14 is unbacked");
    check_status(gr_map_read_u8(&map, GR_SHARED_PAGE_VA, &byte), GR_E_MAP_UNMAPPED,
                 "shared page is never known/backed");
    check_status(gr_map_read_u8(&map, GR_SHARED_PAGE_VA + GR_SHARED_PAGE_LEN - 1u, &byte),
                 GR_E_MAP_UNMAPPED, "shared page last byte is unbacked");
}

/* ---------- C: no 32-bit wrap at the top of the address space -------------- */
static void test_top_of_address_space(void)
{
    static const uint8_t one[1] = {0xaa};
    static const uint8_t two[2] = {0xaa, 0xbb};
    gr_map map;
    const uint8_t *span = NULL;
    uint8_t value = 0u;

    gr_map_init(&map);
    check_status(gr_map_add(&map, "top", GR_REGION_SYNTHETIC, 0xFFFFFFFFu, 1u, one), GR_OK,
                 "top last byte registers");
    check_status(gr_map_add(&map, "top-dup", GR_REGION_SYNTHETIC, 0xFFFFFFFFu, 1u, one),
                 GR_E_MAP_OVERLAP, "duplicate top last byte is rejected");

    gr_map_init(&map);
    check_status(gr_map_add(&map, "hi2", GR_REGION_SYNTHETIC, 0xFFFFFFFEu, 2u, two), GR_OK,
                 "high range [FFFFFFFE,2) registers");
    check_status(gr_map_add(&map, "hi1", GR_REGION_SYNTHETIC, 0xFFFFFFFFu, 1u, one),
                 GR_E_MAP_OVERLAP, "overlapping high range is rejected (wide first)");

    gr_map_init(&map);
    check_status(gr_map_add(&map, "hi1", GR_REGION_SYNTHETIC, 0xFFFFFFFFu, 1u, one), GR_OK,
                 "high range [FFFFFFFF,1) registers first");
    check_status(gr_map_add(&map, "hi2", GR_REGION_SYNTHETIC, 0xFFFFFFFEu, 2u, two),
                 GR_E_MAP_OVERLAP, "overlapping high range is rejected (narrow first)");

    gr_map_init(&map);
    check_status(gr_map_add(&map, "adj-lo", GR_REGION_SYNTHETIC, 0xFFFFFFFEu, 1u, one), GR_OK,
                 "adjacent low half registers");
    check_status(gr_map_add(&map, "adj-hi", GR_REGION_SYNTHETIC, 0xFFFFFFFFu, 1u, one), GR_OK,
                 "exactly adjacent at the 2^32 boundary is allowed");

    gr_map_init(&map);
    if (gr_map_add(&map, "top", GR_REGION_SYNTHETIC, 0xFFFFFFFFu, 1u, one) == GR_OK) {
        check_status(gr_map_read_u8(&map, 0xFFFFFFFFu, &value), GR_OK,
                     "top last byte is readable when backed");
        check(value == 0xaau, "top last byte returns the backed value");
        check_status(gr_map_span(&map, 0xFFFFFFFFu, 2u, &span), GR_E_MAP_WRAP,
                     "span past 2^32 from the top byte is rejected as wrapping");
    } else {
        check(0, "top last byte is readable when backed");
        check(0, "top last byte returns the backed value");
        check(0, "span past 2^32 from the top byte is rejected as wrapping");
    }
}

/* ---------- D: exact-length gate proves EOF on the same reader ------------- */
static void test_read_exact(void)
{
    gr_scripted_reader script;
    gr_byte_reader reader;
    uint8_t buf[16];

    /* exact, delivered in chunks (partial reads must be looped over) */
    script.chunk = 4u; script.remaining = 8u; script.error_at = -1; script.calls = 0;
    gr_byte_reader_scripted(&reader, &script);
    {
        uint32_t got = 0u;
        check_status(gr_read_exact(&reader, buf, 8u, &got), GR_OK,
                     "exact length with immediate EOF passes");
        check(got == 8u, "exact read reports all 8 bytes");
    }

    /* exact, odd chunk size */
    script.chunk = 3u; script.remaining = 8u; script.error_at = -1; script.calls = 0;
    {
        uint32_t got = 0u;
        check_status(gr_read_exact(&reader, buf, 8u, &got), GR_OK,
                     "exact length survives partial reads of 3 bytes");
        check(got == 8u, "partial-read loop reports all 8 bytes");
    }

    /* one trailing byte -> the file is longer than the pinned length */
    script.chunk = 4u; script.remaining = 9u; script.error_at = -1; script.calls = 0;
    {
        uint32_t got = 0u;
        check_status(gr_read_exact(&reader, buf, 8u, &got), GR_E_ASSET_OVERLARGE,
                     "one trailing byte is rejected as over-large");
        check(got == 8u, "over-large read still reports the expected byte count");
    }

    /* short input */
    script.chunk = 4u; script.remaining = 7u; script.error_at = -1; script.calls = 0;
    {
        uint32_t got = 0u;
        check_status(gr_read_exact(&reader, buf, 8u, &got), GR_E_ASSET_TRUNCATED,
                     "short input is rejected as truncated");
        check(got == 7u, "truncated read reports the bytes it did get");
    }

    /* negative return during the body of the read */
    script.chunk = 4u; script.remaining = 8u; script.error_at = 1; script.calls = 0;
    {
        uint32_t got = 0u;
        check_status(gr_read_exact(&reader, buf, 8u, &got), GR_E_ASSET_IO,
                     "negative read during the body is an IO error");
        check(got == 4u, "IO error after partial progress reports partial count");
    }

    /* negative return on the EOF probe itself */
    script.chunk = 8u; script.remaining = 8u; script.error_at = 1; script.calls = 0;
    {
        uint32_t got = 0u;
        check_status(gr_read_exact(&reader, buf, 8u, &got), GR_E_ASSET_IO,
                     "negative read on the EOF probe is an IO error");
    }

    /* argument guards */
    check_status(gr_read_exact(&reader, buf, 0u, NULL), GR_E_INVALID_ARG,
                 "zero-length read is invalid");
    check_status(gr_read_exact(&reader, NULL, 4u, NULL), GR_E_INVALID_ARG,
                 "null destination is invalid");
}

/* ---------- E: log/report failures are reported, not hidden --------------- */
#define FIO_OK 0
#define FIO_OPEN_FAIL 1
#define FIO_SHORT_WRITE 2
#define FIO_CLOSE_FAIL 3

static int fio_open(void *ctx, const char *path)
{
    int mode = *(int *)ctx;
    if (path == NULL || mode == FIO_OPEN_FAIL) {
        return -1;
    }
    return 7; /* fake descriptor */
}

static int fio_write(void *ctx, int fd, const char *buf, unsigned len)
{
    int mode = *(int *)ctx;
    (void)fd;
    (void)buf;
    if (mode == FIO_SHORT_WRITE) {
        return (int)(len > 0u ? len - 1u : 0u); /* short write */
    }
    return (int)len;
}

static int fio_close(void *ctx, int fd)
{
    int mode = *(int *)ctx;
    (void)fd;
    return (mode == FIO_CLOSE_FAIL) ? -1 : 0;
}

static void test_log_and_exit(void)
{
    gr_log_io io;
    gr_log_file logf;
    int mode;
    gr_outcome outcome;

    io.ctx = &mode;
    io.open = fio_open;
    io.write = fio_write;
    io.close = fio_close;
    gr_outcome_init(&outcome);

    /* open failure: unavailable, never a fake "0 errors" */
    mode = FIO_OPEN_FAIL;
    check_status(gr_log_file_open(&logf, io, "ux0:data/mhxx/runtime.log"),
                 GR_E_LOG_UNAVAILABLE, "failed log open is reported");
    check(logf.fd < 0, "failed log open leaves no descriptor");
    check(logf.write_errors == -1, "failed log open marks the log unavailable (-1)");
    gr_log_file_line(&logf, "dropped line");
    check(logf.write_errors == -1, "writes to an unavailable log keep it unavailable");

    /* healthy path */
    mode = FIO_OK;
    check_status(gr_log_file_open(&logf, io, "ux0:data/mhxx/runtime.log"), GR_OK,
                 "healthy log open succeeds");
    check(logf.write_errors == 0, "healthy log starts at zero errors");
    gr_log_file_line(&logf, "a line");
    check(logf.write_errors == 0, "successful writes keep zero errors");
    check_status(gr_log_file_close(&logf), GR_OK, "healthy close succeeds");
    check_status(gr_log_file_close(&logf), GR_E_LOG_UNAVAILABLE,
                 "closing an already closed log is reported");

    /* short write is counted */
    mode = FIO_SHORT_WRITE;
    check_status(gr_log_file_open(&logf, io, "ux0:data/mhxx/runtime.log"), GR_OK,
                 "open for short-write test succeeds");
    gr_log_file_line(&logf, "a line");
    check(logf.write_errors > 0, "short write is counted as a log error");

    /* close failure is surfaced */
    mode = FIO_CLOSE_FAIL;
    check_status(gr_log_file_open(&logf, io, "ux0:data/mhxx/runtime.log"), GR_OK,
                 "open for close-failure test succeeds");
    check_status(gr_log_file_close(&logf), GR_E_LOG_UNAVAILABLE, "close failure is surfaced");
    check(logf.write_errors > 0, "close failure is counted as a log error");

    /* exit-code mapping: reporting failure outranks the run outcome */
    check(gr_exit_code_for(GR_OK, &outcome, 1, 1, 0) == GR_EXIT_NO_BACKEND,
          "healthy reporting of a null-backend run yields exit 2");
    check(GR_EXIT_NO_BACKEND == 2, "null-backend exit code is 2");
    check(gr_exit_code_for(GR_OK, &outcome, 0, 1, 0) == GR_EXIT_REPORT_FAILED,
          "unavailable log yields exit 3, not 2");
    check(gr_exit_code_for(GR_OK, &outcome, 1, 0, 0) == GR_EXIT_REPORT_FAILED,
          "state-write failure yields exit 3");
    check(gr_exit_code_for(GR_OK, &outcome, 1, 1, 3) == GR_EXIT_REPORT_FAILED,
          "log write errors yield exit 3");
    check(gr_exit_code_for(GR_E_ASSET_MISSING, &outcome, 1, 1, 0) == GR_EXIT_LOAD_FAILED,
          "load failure yields exit 1");
    check(gr_exit_code_for(GR_OK, &outcome, 1, 1, 0) != 0,
          "exit code is never 0 while nothing executed");
    check(gr_exit_code_for(GR_E_HASH_MISMATCH, &outcome, 1, 1, 0) != 0,
          "hash mismatch never yields exit 0");
}

int main(void)
{
    test_sha256_vectors();
    test_guest_map();
    test_config_page_layout();
    test_top_of_address_space();
    test_read_exact();
    test_asset_gates();
    test_session_paths();
    test_segment_memory();
    test_entry_backend();
    test_entry_negative();
    test_ctor_stack_profile();
    test_ctor_backend_path();
    test_ctor_negative();
    test_hardening_provenance();
    test_hardening_session();
    test_interface_opaque_backend();
    test_backend_and_hle();
    test_log_and_exit();

    printf("\n%d checks, %d failure(s)\n", g_checks, g_failures);
    if (g_failures == 0) {
        printf("RESULT PASS\n");
        return 0;
    }
    printf("RESULT FAIL\n");
    return 1;
}
