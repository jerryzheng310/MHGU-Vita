/* review-repro: expected-red reproduction of the reviewer's B1/B2, the
 * parent-confirmed C blocker, and the D/E gaps.
 *
 * Each check asserts the CORRECT behaviour.  Run against the pre-fix tree it is
 * expected to FAIL; that red is the evidence that the defects are real.  The
 * assertions are then re-run unchanged after the fix (same file, same checks).
 *
 * D and E are reported here as "capability absent" because the pre-fix tree
 * genuinely has no portable EOF-probe read helper and no portable log sink /
 * exit-code mapping to call at all; their behavioural regression tests live in
 * host_test.c once those modules exist.
 *
 * Exit 0 = every assertion holds, 1 = at least one defect reproduced.
 */
#include <stdio.h>
#include <string.h>

#include "../asset_read.h"
#include "../backend.h"
#include "../guest_map.h"
#include "../log_file.h"
#include "../runtime.h"
#include "../runtime_run.h"

static int failures;
static int checks;

static void check(int condition, const char *what)
{
    checks += 1;
    if (condition) {
        printf("PASS %s\n", what);
    } else {
        failures += 1;
        printf("FAIL %s\n", what);
    }
}

static void check_status(gr_status actual, gr_status expected, const char *what)
{
    checks += 1;
    if (actual == expected) {
        printf("PASS %s\n", what);
    } else {
        failures += 1;
        printf("FAIL %s (got %s, want %s)\n", what, gr_status_name(actual),
               gr_status_name(expected));
    }
}

/* Page facts taken from the repository's own source of truth:
 * tools/mhxx/system_3ds.py (CONFIG_MEMORY_VADDR=0x1FF80000,
 * CONFIG_MEMORY_SIZE=0x1000, TLS_AREA_VADDR=0x1FF82000) and
 * docs/formats/code-boot.md ("never the neighbouring 0x1FF81000 shared-time
 * page"). */
#define SRC_CONFIG_VA 0x1FF80000u
#define SRC_CONFIG_LEN 0x00001000u
#define SRC_SHARED_VA 0x1FF81000u
#define SRC_SHARED_LEN 0x00001000u
#define SRC_TLS_VA 0x1FF82000u
#define SRC_TLS_LEN 0x00000200u
#define UNIT_INFO_OFFSET 0x14u

/* ---------- A: CONFIG_MEMORY page length ---------- */
static void repro_a(void)
{
    gr_map map;
    uint8_t byte = 0u;

    check(GR_CONFIG_MEMORY_LEN == SRC_CONFIG_LEN,
          "A1 GR_CONFIG_MEMORY_LEN equals source-of-truth 0x1000");

    gr_map_init(&map);
    check_status(gr_map_add(&map, "config", GR_REGION_CONFIG_MEMORY, GR_CONFIG_MEMORY_VA,
                            GR_CONFIG_MEMORY_LEN, NULL),
                 GR_OK, "A2a config page registers");
    /* The neighbouring shared-time page must be registerable on its own, i.e.
     * the config page must not have swallowed it. */
    check_status(gr_map_add(&map, "shared", GR_REGION_SYNTHETIC, SRC_SHARED_VA, SRC_SHARED_LEN,
                            NULL),
                 GR_OK, "A2b shared-time page 0x1FF81000 registers separately (no overlap)");
    check_status(gr_map_add(&map, "tls", GR_REGION_TLS, SRC_TLS_VA, SRC_TLS_LEN, NULL), GR_OK,
                 "A2c TLS page registers without overlap");

    check_status(gr_map_read_u8(&map, GR_CONFIG_MEMORY_VA + GR_CONFIG_MEMORY_LEN - 1u, &byte),
                 GR_E_MAP_UNMAPPED, "A3 last byte of config page is unbacked");
    check_status(gr_map_read_u8(&map, GR_CONFIG_MEMORY_VA + UNIT_INFO_OFFSET, &byte),
                 GR_E_MAP_UNMAPPED, "A4 unit_info +0x14 is unbacked");
    check_status(gr_map_read_u8(&map, SRC_SHARED_VA, &byte), GR_E_MAP_UNMAPPED,
                 "A5 shared-time page is never known/backed");
}

/* ---------- B: HLE must not write a fabricated Result ---------- */
static void repro_b(void)
{
    gr_svc_request request;
    uint32_t ret = 0xdeadbeefu;
    char why[GR_REASON_MAX];
    gr_hle_result result;

    memset(&request, 0, sizeof(request));
    request.svc_number = 0x862u; /* fs:USER SetPriority from the host model */
    why[0] = '\0';

    result = gr_hle_invoke(&request, &ret, why, sizeof(why));
    check(result == GR_HLE_UNIMPLEMENTED, "B1 unimplemented svc reports GR_HLE_UNIMPLEMENTED");
    check(ret == 0xdeadbeefu, "B2 unimplemented svc leaves *ret untouched (canary intact)");
    check(ret != 0u, "B3 guest-visible Result is not the success value 0");
}

/* ---------- C: overlap arithmetic must not wrap at 2^32 ---------- */
static void repro_c(void)
{
    gr_map map;
    static const uint8_t one[1] = {0xaa};
    uint8_t value = 0u;

    gr_map_init(&map);
    check_status(gr_map_add(&map, "top", GR_REGION_SYNTHETIC, 0xFFFFFFFFu, 1u, one), GR_OK,
                 "C1a top last byte registers");
    check_status(gr_map_add(&map, "top-dup", GR_REGION_SYNTHETIC, 0xFFFFFFFFu, 1u, one),
                 GR_E_MAP_OVERLAP, "C1b duplicate top last byte is rejected");

    gr_map_init(&map);
    check_status(gr_map_add(&map, "hi2", GR_REGION_SYNTHETIC, 0xFFFFFFFEu, 2u, one), GR_OK,
                 "C2a [FFFFFFFE,2) registers");
    check_status(gr_map_add(&map, "hi1", GR_REGION_SYNTHETIC, 0xFFFFFFFFu, 1u, one),
                 GR_E_MAP_OVERLAP, "C2b [FFFFFFFF,1) overlaps [FFFFFFFE,2) and is rejected");

    gr_map_init(&map);
    check_status(gr_map_add(&map, "hi1", GR_REGION_SYNTHETIC, 0xFFFFFFFFu, 1u, one), GR_OK,
                 "C2c [FFFFFFFF,1) registers first");
    check_status(gr_map_add(&map, "hi2", GR_REGION_SYNTHETIC, 0xFFFFFFFEu, 2u, one),
                 GR_E_MAP_OVERLAP, "C2d [FFFFFFFE,2) overlaps in the other order and is rejected");

    gr_map_init(&map);
    check_status(gr_map_add(&map, "adj-lo", GR_REGION_SYNTHETIC, 0xFFFFFFFEu, 1u, one), GR_OK,
                 "C3a adjacent low registers");
    check_status(gr_map_add(&map, "adj-hi", GR_REGION_SYNTHETIC, 0xFFFFFFFFu, 1u, one), GR_OK,
                 "C3b exactly adjacent at the 2^32 boundary is allowed");

    gr_map_init(&map);
    if (gr_map_add(&map, "top", GR_REGION_SYNTHETIC, 0xFFFFFFFFu, 1u, one) == GR_OK &&
        gr_map_read_u8(&map, 0xFFFFFFFFu, &value) == GR_OK) {
        check(value == 0xaau, "C4 top last byte is mappable and readable");
    } else {
        check(0, "C4 top last byte is mappable and readable");
    }
}

/* ---------- D: exact-length gate must verify EOF after the expected bytes ---- */
static void repro_d(void)
{
    gr_scripted_reader script;
    gr_byte_reader reader;
    uint8_t buf[8];
    uint32_t got = 0u;

    /* Post-fix: the EOF probe exists and is driven here through the real
     * gr_read_exact, not a look-alike. */
    script.chunk = 4u; script.remaining = 8u; script.error_at = -1; script.calls = 0;
    gr_byte_reader_scripted(&reader, &script);
    check(gr_read_exact(&reader, buf, 8u, &got) == GR_OK && got == 8u,
          "D1 exact length with immediate EOF passes");

    script.remaining = 9u; script.calls = 0;
    check(gr_read_exact(&reader, buf, 8u, &got) == GR_E_ASSET_OVERLARGE,
          "D2 one trailing byte is rejected as over-large (no prefix-only accept)");

    script.remaining = 7u; script.calls = 0;
    check(gr_read_exact(&reader, buf, 8u, &got) == GR_E_ASSET_TRUNCATED,
          "D3 short input is rejected as truncated");

    script.remaining = 8u; script.error_at = 1; script.calls = 0;
    check(gr_read_exact(&reader, buf, 8u, &got) == GR_E_ASSET_IO,
          "D4 negative read is an IO error");
}

/* ---------- E: log/report failures must be reported honestly ---------- */
static int rio_open(void *ctx, const char *path)
{
    int mode = *(int *)ctx;
    if (path == NULL || mode == 1) {
        return -1;
    }
    return 5;
}

static int rio_write(void *ctx, int fd, const char *buf, unsigned len)
{
    int mode = *(int *)ctx;
    (void)fd;
    (void)buf;
    if (mode == 2) {
        return (int)(len > 0u ? len - 1u : 0u);
    }
    return (int)len;
}

static int rio_close(void *ctx, int fd)
{
    int mode = *(int *)ctx;
    (void)fd;
    return (mode == 3) ? -1 : 0;
}

static void repro_e(void)
{
    gr_log_io io;
    gr_log_file logf;
    gr_outcome outcome;
    int mode;

    io.ctx = &mode;
    io.open = rio_open;
    io.write = rio_write;
    io.close = rio_close;
    gr_outcome_init(&outcome);

    mode = 1; /* open fails */
    check(gr_log_file_open(&logf, io, "ux0:data/mhxx/runtime.log") != GR_OK,
          "E1 failed log open is reported as an error");
    check(logf.write_errors == -1, "E2 failed log open marks the log unavailable (-1), not 0 errors");

    mode = 0; /* healthy */
    check(gr_log_file_open(&logf, io, "ux0:data/mhxx/runtime.log") == GR_OK,
          "E3 healthy log open succeeds");
    gr_log_file_line(&logf, "line");
    check(logf.write_errors == 0, "E4 healthy log keeps zero errors");
    check(gr_log_file_close(&logf) == GR_OK, "E5 healthy close succeeds");

    mode = 2; /* short write */
    check(gr_log_file_open(&logf, io, "ux0:data/mhxx/runtime.log") == GR_OK,
          "E6 open for short-write test succeeds");
    gr_log_file_line(&logf, "line");
    check(logf.write_errors > 0, "E7 short write is counted");

    mode = 3; /* close fails */
    check(gr_log_file_open(&logf, io, "ux0:data/mhxx/runtime.log") == GR_OK,
          "E8 open for close-failure test succeeds");
    check(gr_log_file_close(&logf) != GR_OK, "E9 close failure is surfaced");

    check(gr_exit_code_for(GR_OK, &outcome, 1, 1, 0) == 2,
          "E10 healthy null-backend run yields exit 2");
    check(gr_exit_code_for(GR_OK, &outcome, 0, 1, 0) == 3,
          "E11 unavailable log yields exit 3 (not 2)");
    check(gr_exit_code_for(GR_OK, &outcome, 1, 0, 0) == 3, "E12 state-write failure yields exit 3");
    check(gr_exit_code_for(GR_OK, &outcome, 1, 1, 1) == 3, "E13 log write errors yield exit 3");
    check(gr_exit_code_for(GR_E_ASSET_MISSING, &outcome, 1, 1, 0) == 1,
          "E14 load failure yields exit 1");
    check(gr_exit_code_for(GR_OK, &outcome, 1, 1, 0) != 0,
          "E15 exit code never 0 without execution");
}

int main(void)
{
    printf("== review-repro: defect reproduction (expected red before fixes) ==\n");
    repro_a();
    repro_b();
    repro_c();
    repro_d();
    repro_e();

    printf("\n%d checks, %d failure(s)\n", checks, failures);
    if (failures == 0) {
        printf("RESULT PASS\n");
        return 0;
    }
    printf("RESULT FAIL\n");
    return 1;
}
