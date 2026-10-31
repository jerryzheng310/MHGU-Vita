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
#include "../asset_read.h"
#include "../backend.h"
#include "../guest_image.h"
#include "../log_file.h"
#include "../guest_map.h"
#include "../log.h"
#include "../runtime.h"
#include "../runtime_run.h"
#include "../sha256.h"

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

static void fill_specs(gr_asset_spec specs[3], uint32_t units, char *code_hex, char *exh_hex,
                       char *crs_hex, fake_ctx *fake)
{
    gr_sha256_hex_of(fake->data[0], units, code_hex);
    gr_sha256_hex_of(fake->data[1], units, exh_hex);
    gr_sha256_hex_of(fake->data[2], units, crs_hex);

    specs[0].label = "code";
    specs[0].path = "ux0:data/mhxx/code.decompressed.bin";
    specs[0].expected_bytes = units;
    specs[0].pinned_sha256 = code_hex;

    specs[1].label = "exheader";
    specs[1].path = "ux0:data/mhxx/exheader.bin";
    specs[1].expected_bytes = units;
    specs[1].pinned_sha256 = exh_hex;

    specs[2].label = "static.crs";
    specs[2].path = "ux0:data/mhxx/static.crs";
    specs[2].expected_bytes = units;
    specs[2].pinned_sha256 = crs_hex;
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
    const uint32_t units = 4096u;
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
    config.asset_dir = "ux0:data/mhxx";

    fake_init(&fake, units);
    fake_source(&source, &fake);
    fill_specs(specs, units, code_hex, exh_hex, crs_hex, &fake);

    /* Full happy path with a synthetic image: exercises map setup, the mapped
     * read-back of the first word, the CONFIG_MEMORY fail-closed probe and the
     * explicit no-backend step result. */
    g_log_lines = 0;
    check_status(gr_session_open_with_specs(&session, &config, &source, specs, &log, &outcome),
                 GR_OK, "session open ok");
    check(outcome.mapped_regions == 1u, "session maps exactly one backed region");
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
