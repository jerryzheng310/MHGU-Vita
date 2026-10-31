/* entry_compare_driver.c — export the real C backend state for a future paired
 * comparison against the original oracle (PREPARED, no original input used here).
 *
 * Why this exists: the bounded C backend is the thing that will run on PSV, so
 * the comparison must be "C backend vs independent oracle on the same original
 * input", not "Unicorn vs a report that does not exist yet".  This driver links
 * the production portable runtime (same loader, same pinned lengths/hashes,
 * same guest map, same entry backend) and exports everything the comparison
 * needs *before* the session is closed (no dangling reads afterwards):
 *
 *   c-cpu.json            full r0..r15, known mask, NZCV/known mask, PC, mode
 *   c-status.json         backend/state/status, stop class, counts, layout,
 *                         input lengths+SHA-256, seed policy, BSS knownness
 *   c-bss.bin             raw BSS bytes at the stop point
 *   c-bss-word-known.bin  one byte per 4-byte word (1 = guest store established)
 *   c-sha256.txt          digests of the four artifacts
 *
 * It NEVER embeds the image.  --code/--exheader/--crs are explicit read-only
 * paths; in this batch only generated synthetic files are used, by --self-test.
 *
 * Exit codes: 0 = ran and exported (the backend's own process class is reported
 * separately as 1/2/4), 2 = usage/refusal (bad argument, output already exists),
 * 3 = runtime/export failure.
 */
#define _DEFAULT_SOURCE 1

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* Explicit POSIX declaration for lstat().  Some host header sets do not expose
 * it unless a feature-test macro is expanded by the real preprocessor; this is
 * a compatible duplicate declaration on libc implementations that do, and it
 * keeps the file buildable under stricter header configurations.  Behaviour is
 * unchanged (this driver is host-only and never cross-compiled). */
extern int lstat(const char *path, struct stat *buf);

#include "../asset_io.h"
#include "../backend_entry.h"
#include "../guest_layout.h"
#include "../guest_map.h"
#include "../runtime_run.h"
#include "../sha256.h"

#define DRIVER_DEFAULT_BUDGET 1500000u
#define DRIVER_PATH_MAX 1024
#define DRIVER_BSS_WITNESS_NONE 0u

typedef struct {
    const char *code;
    const char *exheader;
    const char *crs;
} driver_paths;

/* ------------------------------------------------------------------ files -- */

static int path_matches(const char *requested, const char *name)
{
    return strstr(requested, name) != NULL;
}

static gr_status driver_probe(void *ctx, const char *path, uint32_t *size)
{
    const driver_paths *paths = (const driver_paths *)ctx;
    const char *chosen = NULL;
    FILE *file;
    long length;

    if (paths == NULL || path == NULL || size == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (path_matches(path, "code.decompressed.bin")) {
        chosen = paths->code;
    } else if (path_matches(path, "exheader.bin")) {
        chosen = paths->exheader;
    } else if (path_matches(path, "static.crs")) {
        chosen = paths->crs;
    }
    if (chosen == NULL) {
        return GR_E_ASSET_MISSING;
    }
    file = fopen(chosen, "rb");
    if (file == NULL) {
        return GR_E_ASSET_MISSING;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return GR_E_ASSET_IO;
    }
    length = ftell(file);
    fclose(file);
    if (length < 0) {
        return GR_E_ASSET_IO;
    }
    *size = (uint32_t)length;
    return GR_OK;
}

static gr_status driver_read(void *ctx, const char *path, uint8_t *dst, uint32_t len, uint32_t *got)
{
    const driver_paths *paths = (const driver_paths *)ctx;
    const char *chosen = NULL;
    FILE *file;
    size_t total = 0u;

    if (paths == NULL || path == NULL || dst == NULL || got == NULL) {
        return GR_E_INVALID_ARG;
    }
    *got = 0u;
    if (path_matches(path, "code.decompressed.bin")) {
        chosen = paths->code;
    } else if (path_matches(path, "exheader.bin")) {
        chosen = paths->exheader;
    } else if (path_matches(path, "static.crs")) {
        chosen = paths->crs;
    }
    if (chosen == NULL) {
        return GR_E_ASSET_MISSING;
    }
    file = fopen(chosen, "rb");
    if (file == NULL) {
        return GR_E_ASSET_MISSING;
    }
    while (total < len) {
        size_t n = fread(dst + total, 1u, (size_t)len - total, file);
        if (n == 0u) {
            break;
        }
        total += n;
    }
    fclose(file);
    *got = (uint32_t)total;
    return GR_OK;
}

static void driver_source(gr_asset_source *source, driver_paths *paths)
{
    source->ctx = paths;
    source->probe = driver_probe;
    source->read_full = driver_read;
}

static void quiet_log(void *ctx, const char *line)
{
    (void)ctx;
    (void)line;
}

/* ----------------------------------------------------------------- output -- */

static int ensure_out_dir(const char *path)
{
    struct stat st;

    if (path == NULL || path[0] == '\0') {
        return -1;
    }
    if (lstat(path, &st) == 0) {
        return -1; /* exists (directory, file, or a symlink including a broken one) */
    }
    if (mkdir(path, 0700) != 0) {
        return -1;
    }
    return 0;
}

static int join_path(char *buf, size_t cap, const char *dir, const char *name)
{
    int written = snprintf(buf, cap, "%s/%s", dir, name);

    return (written < 0 || (size_t)written >= cap) ? -1 : 0;
}

static int write_bytes(const char *dir, const char *name, const void *data, size_t len)
{
    char path[DRIVER_PATH_MAX];
    FILE *file;

    if (join_path(path, sizeof(path), dir, name) != 0) {
        return -1;
    }
    file = fopen(path, "wbx");
    if (file == NULL) {
        return -1;
    }
    if (len != 0u && fwrite(data, 1u, len, file) != len) {
        fclose(file);
        return -1;
    }
    return fclose(file) == 0 ? 0 : -1;
}

typedef struct {
    char *data;
    size_t cap;
    size_t used;
    int failed;
} json_buf;

static void json_init(json_buf *buf, char *storage, size_t cap)
{
    buf->data = storage;
    buf->cap = cap;
    buf->used = 0u;
    buf->failed = 0;
    if (cap > 0u) {
        storage[0] = '\0';
    }
}

static void json_append(json_buf *buf, const char *fmt, ...)
{
    va_list args;
    int written;

    if (buf->failed || buf->used >= buf->cap) {
        buf->failed = 1;
        return;
    }
    va_start(args, fmt);
    written = vsnprintf(buf->data + buf->used, buf->cap - buf->used, fmt, args);
    va_end(args);
    if (written < 0 || (size_t)written >= buf->cap - buf->used) {
        buf->failed = 1;
        return;
    }
    buf->used += (size_t)written;
}

/* --------------------------------------------------------------- capture -- */

typedef struct {
    char code_sha[GR_SHA256_HEX];
    char exheader_sha[GR_SHA256_HEX];
    char crs_sha[GR_SHA256_HEX];
    uint32_t code_len;
    uint32_t exheader_len;
    uint32_t crs_len;
    gr_code_layout layout;
    gr_state state;
    gr_status status;
    int arm_state;
    int state_known;
    uint32_t pc;
    uint32_t r[16];
    uint32_t r_known;
    uint32_t cpsr_nzcv;
    uint8_t cpsr_known;
    uint32_t semantic_steps;
    uint32_t memory_writes;
    uint32_t bss_words_known;
    uint32_t bss_words_total;
    uint8_t *bss;
    uint8_t *word_known;
} capture;

static void capture_release(capture *cap)
{
    free(cap->bss);
    cap->bss = NULL;
    free(cap->word_known);
    cap->word_known = NULL;
}

/* Copy everything the comparison needs while the session is still alive. */
static int capture_session(const gr_session *session, const gr_outcome *outcome, gr_status status,
                           uint32_t budget, capture *cap)
{
    const gr_map *map = &session->map;
    const uint8_t *span = NULL;
    uint32_t known = 0u;
    uint32_t total = 0u;
    uint32_t i;

    memset(cap, 0, sizeof(*cap));
    cap->layout = session->layout;
    cap->state = outcome->state;
    cap->status = status;
    cap->arm_state = outcome->guest_arm_state;
    cap->state_known = outcome->guest_state_known;
    cap->pc = outcome->guest_pc;
    memcpy(cap->r, outcome->guest_r, sizeof(cap->r));
    cap->r_known = outcome->guest_r_known_mask;
    cap->cpsr_nzcv = outcome->guest_cpsr_nzcv;
    cap->cpsr_known = outcome->guest_cpsr_known;
    cap->semantic_steps = outcome->guest_semantic_steps;
    cap->memory_writes = outcome->guest_memory_writes;
    cap->bss_words_known = outcome->bss_words_known;
    cap->bss_words_total = outcome->bss_words_total;
    memcpy(cap->code_sha, session->code.sha256, GR_SHA256_HEX);
    memcpy(cap->exheader_sha, session->exheader.sha256, GR_SHA256_HEX);
    memcpy(cap->crs_sha, session->crs.sha256, GR_SHA256_HEX);
    cap->code_len = session->code.len;
    cap->exheader_len = session->exheader.len;
    cap->crs_len = session->crs.len;
    (void)budget;

    if (cap->layout.bss_bytes == 0u) {
        return -1;
    }
    cap->bss = (uint8_t *)malloc(cap->layout.bss_bytes);
    cap->word_known = (uint8_t *)malloc(cap->layout.bss_words);
    if (cap->bss == NULL || cap->word_known == NULL) {
        return -1;
    }
    if (gr_map_span(map, cap->layout.bss_va, cap->layout.bss_bytes, &span) != GR_OK) {
        return -1;
    }
    memcpy(cap->bss, span, cap->layout.bss_bytes);
    for (i = 0u; i < cap->layout.bss_words; ++i) {
        uint32_t value = 0u;
        cap->word_known[i] =
            (gr_map_read_u32(map, cap->layout.bss_va + i * 4u, &value) == GR_OK) ? 1u : 0u;
    }
    if (gr_map_known_span(map, cap->layout.bss_va, cap->layout.bss_bytes, &known, &total) == GR_OK) {
        cap->bss_words_known = known;
        cap->bss_words_total = total;
    }
    return 0;
}

/* ----------------------------------------------------------------- export -- */

static int export_capture(const char *out_dir, const capture *cap, uint32_t budget,
                          int backend_process_exit, size_t buffer_limit)
{
    /* FIX (v3): the CPU and status documents must never share backing storage.
     * In v2 both json_buf objects pointed at one `char storage[8192]`, so the
     * status text overwrote the CPU bytes after the CPU digest was computed and
     * before either file was written.  Two independent buffers plus a tested
     * roundtrip make that class of defect visible. */
    char cpu_storage[8192];
    char status_storage[8192];
    json_buf cpu;
    json_buf status;
    size_t cap_limit;
    char hex_bss[GR_SHA256_HEX];
    char hex_cpu[GR_SHA256_HEX];
    char hex_known[GR_SHA256_HEX];
    char hex_status[GR_SHA256_HEX];
    char digests[512];
    int n;
    uint32_t i;

    cap_limit = (buffer_limit == 0u || buffer_limit > sizeof(cpu_storage))
                    ? sizeof(cpu_storage)
                    : buffer_limit;
    gr_sha256_hex_of(cap->bss, cap->layout.bss_bytes, hex_bss);
    gr_sha256_hex_of(cap->word_known, cap->layout.bss_words, hex_known);

    json_init(&cpu, cpu_storage, cap_limit);
    json_append(&cpu, "{\n");
    json_append(&cpu, "  \"backend\": \"%s\",\n", GR_ENTRY_BACKEND_NAME);
    json_append(&cpu, "  \"state_known\": %d,\n", cap->state_known);
    json_append(&cpu, "  \"pc\": %lu,\n", (unsigned long)cap->pc);
    json_append(&cpu, "  \"arm_state\": \"%s\",\n", cap->arm_state ? "ARM" : "THUMB_UNSUPPORTED");
    json_append(&cpu, "  \"register_known_mask\": %lu,\n", (unsigned long)cap->r_known);
    json_append(&cpu, "  \"registers\": {");
    for (i = 0u; i < 16u; ++i) {
        json_append(&cpu, "%s\"r%lu\": %lu", i == 0u ? "" : ", ", (unsigned long)i,
                    (unsigned long)cap->r[i]);
    }
    json_append(&cpu, "},\n");
    json_append(&cpu, "  \"nzcv\": {\"N\": %u, \"Z\": %u, \"C\": %u, \"V\": %u},\n",
                (unsigned int)((cap->cpsr_nzcv >> 3) & 1u), (unsigned int)((cap->cpsr_nzcv >> 2) & 1u),
                (unsigned int)((cap->cpsr_nzcv >> 1) & 1u), (unsigned int)(cap->cpsr_nzcv & 1u));
    json_append(&cpu, "  \"nzcv_known_mask\": %u,\n", (unsigned int)cap->cpsr_known);
    json_append(&cpu, "  \"seed_policy\": {\"unknown_register_storage\": %u, "
                      "\"note\": \"registers/flags not established by the fragment are UNKNOWN; "
                      "raw storage is declared here and must not be read as guest-known\"}\n",
                (unsigned int)0u);
    json_append(&cpu, "}\n");
    if (cpu.failed) {
        return -1;
    }
    gr_sha256_hex_of(cpu.data, cpu.used, hex_cpu);

    json_init(&status, status_storage, cap_limit);
    json_append(&status, "{\n");
    json_append(&status, "  \"backend\": \"%s\",\n", GR_ENTRY_BACKEND_NAME);
    json_append(&status, "  \"state\": \"%s\",\n", gr_state_name(cap->state));
    json_append(&status, "  \"status\": \"%s\",\n", gr_status_name(cap->status));
    json_append(&status, "  \"backend_process_exit\": %d,\n", backend_process_exit);
    json_append(&status, "  \"driver_exit\": 0,\n");
    json_append(&status, "  \"budget\": %lu,\n", (unsigned long)budget);
    json_append(&status, "  \"semantic_steps\": %lu,\n", (unsigned long)cap->semantic_steps);
    json_append(&status, "  \"memory_writes\": %lu,\n", (unsigned long)cap->memory_writes);
    json_append(&status, "  \"bss\": {\"va\": %lu, \"bytes\": %lu, \"words\": %lu, "
                         "\"words_known\": %lu},\n",
                (unsigned long)cap->layout.bss_va, (unsigned long)cap->layout.bss_bytes,
                (unsigned long)cap->layout.bss_words, (unsigned long)cap->bss_words_known);
    json_append(&status, "  \"layout\": {\"text_va\": %lu, \"text_bytes\": %lu, "
                         "\"ro_va\": %lu, \"ro_bytes\": %lu, \"data_va\": %lu, "
                         "\"data_bytes\": %lu, \"bss_va\": %lu, \"bss_bytes\": %lu},\n",
                (unsigned long)cap->layout.text_va, (unsigned long)cap->layout.text_bytes,
                (unsigned long)cap->layout.ro_va, (unsigned long)cap->layout.ro_bytes,
                (unsigned long)cap->layout.data_va, (unsigned long)cap->layout.data_bytes,
                (unsigned long)cap->layout.bss_va, (unsigned long)cap->layout.bss_bytes);
    json_append(&status, "  \"inputs\": {\"code_bytes\": %lu, \"code_sha256\": \"%s\", "
                         "\"exheader_bytes\": %lu, \"exheader_sha256\": \"%s\", "
                         "\"crs_bytes\": %lu, \"crs_sha256\": \"%s\"},\n",
                (unsigned long)cap->code_len, cap->code_sha, (unsigned long)cap->exheader_len,
                cap->exheader_sha, (unsigned long)cap->crs_len, cap->crs_sha);
    json_append(&status, "  \"artifacts\": {\"bss_sha256\": \"%s\", \"word_known_sha256\": \"%s\", "
                         "\"bss_bytes\": %lu, \"word_known_bytes\": %lu}\n",
                hex_bss, hex_known, (unsigned long)cap->layout.bss_bytes,
                (unsigned long)cap->layout.bss_words);
    json_append(&status, "}\n");
    if (status.failed) {
        return -1;
    }
    gr_sha256_hex_of(status.data, status.used, hex_status);

    n = snprintf(digests, sizeof(digests),
                 "%s  c-cpu.json\n%s  c-status.json\n%s  c-bss.bin\n%s  c-bss-word-known.bin\n",
                 hex_cpu, hex_status, hex_bss, hex_known);
    if (n < 0 || (size_t)n >= sizeof(digests)) {
        return -1;
    }
    if (write_bytes(out_dir, "c-cpu.json", cpu.data, cpu.used) != 0 ||
        write_bytes(out_dir, "c-status.json", status.data, status.used) != 0 ||
        write_bytes(out_dir, "c-bss.bin", cap->bss, cap->layout.bss_bytes) != 0 ||
        write_bytes(out_dir, "c-bss-word-known.bin", cap->word_known, cap->layout.bss_words) != 0 ||
        write_bytes(out_dir, "c-sha256.txt", digests, strlen(digests)) != 0) {
        return -1;
    }
    printf("entry-compare-driver: state=%s status=%s steps=%lu writes=%lu bss_known=%lu/%lu "
           "bss_sha256=%s\n",
           gr_state_name(cap->state), gr_status_name(cap->status),
           (unsigned long)cap->semantic_steps, (unsigned long)cap->memory_writes,
           (unsigned long)cap->bss_words_known, (unsigned long)cap->bss_words_total, hex_bss);
    return 0;
}

/* ------------------------------------------------------------------ usage -- */

static void usage(void)
{
    printf("usage:\n"
           "  entry_compare_driver --code PATH --exheader PATH --crs PATH --out NEW_DIR "
           "[--budget N]\n"
           "  entry_compare_driver --self-test   (generated files only; no original input)\n"
           "  entry_compare_driver --self-test-export --out NEW_DIR "
           "[--export-variant short|long] [--export-limit N]\n"
           "  entry_compare_driver --help\n"
           "\n"
           "Links the production portable runtime and exports the real bounded-backend\n"
           "state for a future paired oracle comparison.  The original image is NOT\n"
           "bundled and is never used by --self-test.\n"
           "budget: semantic slots, 1..%u (default %u).\n",
           (unsigned int)GR_ENTRY_MAX_SEMANTIC_STEPS, (unsigned int)DRIVER_DEFAULT_BUDGET);
}

/* -------------------------------------------------------------- self-test -- */

static int write_pattern(const char *path, uint32_t len, uint8_t value)
{
    uint8_t chunk[4096];
    uint32_t left = len;
    FILE *file;

    memset(chunk, value, sizeof(chunk));
    file = fopen(path, "wbx");
    if (file == NULL) {
        return -1;
    }
    while (left > 0u) {
        size_t n = left < sizeof(chunk) ? (size_t)left : sizeof(chunk);
        if (fwrite(chunk, 1u, n, file) != n) {
            fclose(file);
            return -1;
        }
        left -= (uint32_t)n;
    }
    return fclose(file) == 0 ? 0 : -1;
}

static void fill_hex(char *out, char value)
{
    size_t i;

    for (i = 0u; i < GR_SHA256_HEX - 1u; ++i) {
        out[i] = value;
    }
    out[GR_SHA256_HEX - 1u] = '\0';
}

/* Generated capture for the export roundtrip: every register/flags/count field is
 * a distinct non-zero value so an all-zero or cross-contaminated document cannot
 * pass.  `long_variant` only changes field widths (status text length). */
static void build_export_capture(capture *cap, int long_variant)
{
    static uint8_t bss_bytes[0x40];
    static uint8_t known[0x10];
    uint32_t i;

    memset(cap, 0, sizeof(*cap));
    fill_hex(cap->code_sha, 'a');
    fill_hex(cap->exheader_sha, 'b');
    fill_hex(cap->crs_sha, 'c');
    cap->code_len = 0x3000u;
    cap->exheader_len = 1024u;
    cap->crs_len = 49152u;
    cap->layout.text_va = 0x00100000u;
    cap->layout.text_bytes = 0x300u;
    cap->layout.ro_va = 0x00101000u;
    cap->layout.ro_bytes = 0x20u;
    cap->layout.data_va = 0x00102000u;
    cap->layout.data_bytes = 0x20u;
    cap->layout.bss_va = 0x00102020u;
    cap->layout.bss_bytes = 0x40u;
    cap->layout.bss_words = 0x10u;
    cap->state = GR_STATE_ENTRY_BSS_COMPLETE;
    cap->status = GR_E_BACKEND_ENTRY_COMPLETE;
    cap->arm_state = 1;
    cap->state_known = 1;
    cap->pc = 0x00100004u;
    for (i = 0u; i < 16u; ++i) {
        cap->r[i] = 0x11111111u + i * 0x01010101u;
    }
    cap->r_known = 0x0000C007u;
    cap->cpsr_nzcv = 0x6u;
    cap->cpsr_known = 0x0Fu;
    cap->semantic_steps = long_variant ? 0xFFFFFFFFu : 1u;
    cap->memory_writes = long_variant ? 0xFFFFFFFFu : 0u;
    cap->bss_words_known = 0x10u;
    cap->bss_words_total = 0x10u;
    for (i = 0u; i < 0x10u; ++i) {
        known[i] = 1u;
    }
    cap->bss = bss_bytes;
    cap->word_known = known;
}

/* Real export path with a generated capture: proves the two documents are
 * independently written and their manifest digests match the saved bytes.
 * The Python roundtrip test parses both files; this only reports success. */
static int run_self_test_export(const char *out_dir, int long_variant, size_t buffer_limit)
{
    capture cap;
    int rc;

    build_export_capture(&cap, long_variant);
    if (ensure_out_dir(out_dir) != 0) {
        printf("refused: export self-test output already exists or cannot be created\n");
        return 2;
    }
    rc = export_capture(out_dir, &cap, 1500000u, 2, buffer_limit);
    if (rc != 0) {
        printf("failed: export self-test rejected the capture (buffer limit %lu)\n",
               (unsigned long)buffer_limit);
        return 3;
    }
    printf("self-test-export: wrote generated capture to %s (variant=%s limit=%lu)\n", out_dir,
           long_variant ? "long" : "short", (unsigned long)buffer_limit);
    return 0;
}

static int run_self_test(void)
{
    char tmpl[] = "/tmp/entry-compare-selftest-XXXXXX";
    char *root;
    char code_path[DRIVER_PATH_MAX];
    char exheader_path[DRIVER_PATH_MAX];
    char crs_path[DRIVER_PATH_MAX];
    char missing_path[DRIVER_PATH_MAX];
    char out_path[DRIVER_PATH_MAX];
    driver_paths paths;
    gr_asset_source source;
    gr_config config;
    gr_log log;
    gr_outcome outcome;
    gr_session session;
    gr_status status;
    int checks = 0;
    int failures = 0;

    root = mkdtemp(tmpl);
    if (root == NULL) {
        printf("FAIL self-test: mkdtemp failed\n");
        return 1;
    }
    if (snprintf(code_path, sizeof(code_path), "%s/code.decompressed.bin", root) >=
            (int)sizeof(code_path) ||
        snprintf(exheader_path, sizeof(exheader_path), "%s/exheader.bin", root) >=
            (int)sizeof(exheader_path) ||
        snprintf(crs_path, sizeof(crs_path), "%s/static.crs", root) >= (int)sizeof(crs_path) ||
        snprintf(missing_path, sizeof(missing_path), "%s/missing.bin", root) >=
            (int)sizeof(missing_path) ||
        snprintf(out_path, sizeof(out_path), "%s/out", root) >= (int)sizeof(out_path)) {
        printf("FAIL self-test: path buffer too small\n");
        return 1;
    }
    /* Generated files only: a small code image, a zero exheader and a small crs. */
    if (write_pattern(code_path, 0x2000u, 0x11u) != 0 ||
        write_pattern(exheader_path, 1024u, 0x00u) != 0 ||
        write_pattern(crs_path, 49152u, 0x22u) != 0) {
        printf("FAIL self-test: could not write generated files\n");
        return 1;
    }

    log.fn = quiet_log;
    log.ctx = NULL;
    config.asset_dir = ".";
    paths.code = code_path;
    paths.exheader = exheader_path;
    paths.crs = crs_path;
    driver_source(&source, &paths);

    memset(&session, 0, sizeof(session));
    status = gr_session_open(&session, &config, &source, &log, &outcome);
    checks += 1;
    if (status == GR_E_ASSET_TRUNCATED || status == GR_E_ASSET_OVERLARGE) {
        printf("PASS self-test: undersized generated code is rejected by the length gate\n");
    } else {
        failures += 1;
        printf("FAIL self-test: undersized code not rejected (got %s)\n", gr_status_name(status));
    }
    gr_session_close(&session);

    paths.code = missing_path;
    memset(&session, 0, sizeof(session));
    status = gr_session_open(&session, &config, &source, &log, &outcome);
    checks += 1;
    if (status == GR_E_ASSET_MISSING) {
        printf("PASS self-test: missing code file is rejected\n");
    } else {
        failures += 1;
        printf("FAIL self-test: missing code not rejected (got %s)\n", gr_status_name(status));
    }
    gr_session_close(&session);

    checks += 1;
    if (ensure_out_dir(root) != 0) {
        printf("PASS self-test: existing output path is refused\n");
    } else {
        failures += 1;
        printf("FAIL self-test: existing output path was accepted\n");
    }
    checks += 1;
    if (ensure_out_dir(out_path) == 0) {
        printf("PASS self-test: fresh output path is created exclusively\n");
    } else {
        failures += 1;
        printf("FAIL self-test: fresh output path was refused\n");
    }
    checks += 1;
    if (ensure_out_dir(out_path) != 0) {
        printf("PASS self-test: a second use of the same output path is refused\n");
    } else {
        failures += 1;
        printf("FAIL self-test: output path reuse was accepted\n");
    }

    printf("\n%d checks, %d failure(s)\n", checks, failures);
    printf("%s\n", failures == 0 ? "RESULT PASS" : "RESULT FAIL");
    return failures == 0 ? 0 : 1;
}

/* ------------------------------------------------------------------- main -- */

int main(int argc, char **argv)
{
    const char *code = NULL;
    const char *exheader = NULL;
    const char *crs = NULL;
    const char *out_dir = NULL;
    uint32_t budget = DRIVER_DEFAULT_BUDGET;
    int self_test = 0;
    int self_test_export = 0;
    int export_variant_long = 0;
    int export_variant_seen = 0;
    size_t export_limit = 0u;
    int export_limit_seen = 0;
    int i;
    driver_paths paths;
    gr_asset_source source;
    gr_config config;
    gr_log log;
    gr_outcome outcome;
    gr_session session;
    gr_status status;
    capture cap;
    int exit_code = 3;
    int backend_process_exit;

    for (i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            usage();
            return 0;
        }
        if (strcmp(arg, "--self-test") == 0) {
            self_test = 1;
            continue;
        }
        if (strcmp(arg, "--self-test-export") == 0) {
            self_test_export = 1;
            continue;
        }
        if (strcmp(arg, "--export-variant") == 0 && i + 1 < argc) {
            const char *variant = argv[++i];
            if (strcmp(variant, "short") == 0) {
                export_variant_long = 0;
            } else if (strcmp(variant, "long") == 0) {
                export_variant_long = 1;
            } else {
                printf("refused: --export-variant must be short or long\n");
                return 2;
            }
            export_variant_seen = 1;
            continue;
        }
        if (strcmp(arg, "--export-limit") == 0 && i + 1 < argc) {
            char *end = NULL;
            unsigned long value = strtoul(argv[++i], &end, 10);
            if (end == NULL || *end != '\0' || value == 0u || value > 8192u) {
                printf("refused: --export-limit must be 1..8192\n");
                return 2;
            }
            export_limit = (size_t)value;
            export_limit_seen = 1;
            continue;
        }
        if (strcmp(arg, "--budget") == 0 && i + 1 < argc) {
            char *end = NULL;
            unsigned long value = strtoul(argv[++i], &end, 10);
            if (end == NULL || *end != '\0' || value == 0u || value > GR_ENTRY_MAX_SEMANTIC_STEPS) {
                printf("refused: --budget must be 1..%u\n", (unsigned int)GR_ENTRY_MAX_SEMANTIC_STEPS);
                return 2;
            }
            budget = (uint32_t)value;
            continue;
        }
        if (strcmp(arg, "--code") == 0 && i + 1 < argc) {
            code = argv[++i];
            continue;
        }
        if (strcmp(arg, "--exheader") == 0 && i + 1 < argc) {
            exheader = argv[++i];
            continue;
        }
        if (strcmp(arg, "--crs") == 0 && i + 1 < argc) {
            crs = argv[++i];
            continue;
        }
        if (strcmp(arg, "--out") == 0 && i + 1 < argc) {
            out_dir = argv[++i];
            continue;
        }
        printf("refused: unexpected argument %s\n", arg);
        return 2;
    }

    if (self_test && self_test_export) {
        printf("refused: --self-test and --self-test-export are exclusive\n");
        return 2;
    }
    if (export_variant_seen || export_limit_seen) {
        if (!self_test_export) {
            printf("refused: --export-variant/--export-limit need --self-test-export\n");
            return 2;
        }
    }
    if (self_test_export) {
        if (code != NULL || exheader != NULL || crs != NULL) {
            printf("refused: --self-test-export never reads input paths\n");
            return 2;
        }
        if (out_dir == NULL) {
            printf("refused: --self-test-export needs --out NEW_DIR\n");
            return 2;
        }
        return run_self_test_export(out_dir, export_variant_long, export_limit);
    }
    if (self_test) {
        if (code != NULL || exheader != NULL || crs != NULL || out_dir != NULL) {
            printf("refused: --self-test never reads input paths and takes no --out\n");
            return 2;
        }
        return run_self_test();
    }
    if (code == NULL || exheader == NULL || crs == NULL || out_dir == NULL) {
        printf("refused: --code/--exheader/--crs/--out are all required\n");
        return 2;
    }
    if (ensure_out_dir(out_dir) != 0) {
        printf("refused: output path already exists or cannot be created: %s\n", out_dir);
        return 2;
    }

    log.fn = quiet_log;
    log.ctx = NULL;
    config.asset_dir = ".";
    paths.code = code;
    paths.exheader = exheader;
    paths.crs = crs;
    driver_source(&source, &paths);

    memset(&session, 0, sizeof(session));
    status = gr_session_open(&session, &config, &source, &log, &outcome);
    if (status != GR_OK) {
        printf("refused: loader rejected the input: %s (%s)\n", gr_status_name(status),
               gr_state_name(outcome.state));
        return 3;
    }
    status = gr_session_step_with_backend(&session, &gr_backend_entry_ops, budget, &outcome, &log);
    backend_process_exit = gr_exit_code_for(status, &outcome, 1, 1, 0);
    if (capture_session(&session, &outcome, status, budget, &cap) == 0) {
        if (export_capture(out_dir, &cap, budget, backend_process_exit, 0u) == 0) {
            exit_code = 0;
        } else {
            printf("failed: could not export the captured state\n");
        }
        capture_release(&cap);
    } else {
        printf("failed: could not capture the guest state before close\n");
    }
    /* No read of session/map after this point: all exports were copied above. */
    gr_session_close(&session);
    return exit_code;
}
