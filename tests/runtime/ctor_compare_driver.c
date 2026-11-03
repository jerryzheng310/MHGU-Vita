/* ctor_compare_driver.c — export the production ctor+stack backend state for a
 * future paired comparison.  HOST-ONLY, generated fixtures only in this batch.
 *
 * This is a NEW driver.  The old entry_compare_driver.c is untouched and keeps
 * its public behaviour.  Production runtime sources are not modified.
 *
 * What it does:
 *   --self-test --out ROOT
 *       Generates a real-layout synthetic image from pinned source constants
 *       (the 49 original ctor/helper/literal words + real exheader descriptors),
 *       opens the PRODUCTION session with GR_STACK_PROFILE_CTR_MAIN, initialises
 *       the ctor backend with a budget-0 step (pre-capture), then runs the real
 *       budget on the SAME live backend, and exports everything before close.
 *   --code/--exheader/--crs --out ROOT --i-understand-original-image
 *       PREPARED real-input path.  It is not run in this batch and refuses
 *       without the explicit flag.  No implicit original start exists.
 *
 * Output root contract: --out names a NEW root; it is created exclusively and
 * the driver writes into ROOT/data (outer root / child data separation).  An
 * existing root (file, dir or broken symlink) is refused before creation.
 *
 * It does NOT fabricate a C store stream.  The production API exposes a write
 * counter (witness.memory_writes) but no per-store trace; the status reports
 * that counter as producer attestation and states that full write events belong
 * to the independent UC oracle.  Pre-capture of unknown BSS/stack bytes uses
 * the owned session buffers (not a numeric guest load).
 *
 * Exit codes: 0 = capture exported (even for an honest backend fault/stop;
 * the status carries the class), 2 = usage/refusal, 3 = runtime/export failure.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* Explicit POSIX declarations for hosts whose headers do not expose them under
 * strict ISO C; compatible duplicates on libc implementations that do. */
extern int lstat(const char *path, struct stat *buf);
extern int mkdir(const char *path, mode_t mode);

#include "asset_io.h"
#include "backend_entry.h"
#include "guest_map.h"
#include "log.h"
#include "runtime.h"
#include "runtime_run.h"
#include "sha256.h"

#define DRIVER_VERSION "ctor-compare-v3"
#define CODE_LEN 0xC65000u
#define EXH_LEN 0x400u
#define CRS_LEN 0x400u
#define MAX_JSON 65536u
#define MAX_ARTIFACTS 24u
#define DEFAULT_BUDGET 1500000u

#define CTOR_STACK_TOP 0x10000000u
#define CTOR_STACK_BYTES 0x00010000u
#define CTOR_BSS_VA 0x00D64BE0u
#define CTOR_BSS_BYTES 0x00072564u

typedef struct {
    uint32_t va;
    uint32_t word;
} ctor_word;

/* Real pinned instruction/literal words of the 0x00100000 -> 0x00100008 path. */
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

typedef struct {
    char *buf;
    size_t cap;
    size_t used;
    int ok;
} jbuf;

static void jb_init(jbuf *j, size_t cap)
{
    j->buf = (char *)calloc(cap, 1u);
    j->cap = cap;
    j->used = 0u;
    j->ok = (j->buf != NULL);
}

static void jb_add(jbuf *j, const char *fmt, ...)
{
    va_list args;
    int written;

    if (!j->ok || j->used >= j->cap) {
        j->ok = 0;
        return;
    }
    va_start(args, fmt);
    written = vsnprintf(j->buf + j->used, j->cap - j->used, fmt, args);
    va_end(args);
    if (written < 0 || (size_t)written >= j->cap - j->used) {
        j->ok = 0;
        return;
    }
    j->used += (size_t)written;
}

static void jb_free(jbuf *j)
{
    free(j->buf);
    j->buf = NULL;
    j->cap = 0u;
    j->used = 0u;
    j->ok = 0;
}

static void put32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value & 0xffu);
    p[1] = (uint8_t)((value >> 8) & 0xffu);
    p[2] = (uint8_t)((value >> 16) & 0xffu);
    p[3] = (uint8_t)((value >> 24) & 0xffu);
}

static void set_error(char *err, size_t err_len, const char *fmt, ...)
{
    va_list args;

    if (err == NULL || err_len == 0u) {
        return;
    }
    va_start(args, fmt);
    (void)vsnprintf(err, err_len, fmt, args);
    va_end(args);
}

static int ensure_data_dir(const char *root, char *data, size_t data_len, char *err, size_t err_len)
{
    struct stat st;

    if (root == NULL || root[0] == '\0') {
        set_error(err, err_len, "--out must not be empty");
        return -1;
    }
    if (lstat(root, &st) == 0 || errno != ENOENT) {
        set_error(err, err_len, "refused: --out already exists or is not stat-able: %s", root);
        return -1;
    }
    if (mkdir(root, S_IRWXU) != 0) {
        set_error(err, err_len, "cannot create --out root %s: %s", root, strerror(errno));
        return -1;
    }
    if (snprintf(data, data_len, "%s/data", root) >= (int)data_len) {
        set_error(err, err_len, "data path too long");
        return -1;
    }
    if (mkdir(data, S_IRWXU) != 0) {
        set_error(err, err_len, "cannot create child data dir %s: %s", data, strerror(errno));
        return -1;
    }
    return 0;
}

static int write_file(const char *dir, const char *name, const void *data, size_t len,
                      char *err, size_t err_len)
{
    char path[512];
    FILE *handle;

    if (snprintf(path, sizeof(path), "%s/%s", dir, name) >= (int)sizeof(path)) {
        set_error(err, err_len, "artifact path too long: %s", name);
        return -1;
    }
    handle = fopen(path, "wbx");
    if (handle == NULL) {
        set_error(err, err_len, "cannot create %s: %s", path, strerror(errno));
        return -1;
    }
    if (len != 0u && fwrite(data, 1u, len, handle) != len) {
        (void)fclose(handle);
        set_error(err, err_len, "short write to %s", path);
        return -1;
    }
    if (fclose(handle) != 0) {
        set_error(err, err_len, "close failed for %s", path);
        return -1;
    }
    return 0;
}

static int write_json(const char *dir, const char *name, jbuf *j, char *err, size_t err_len)
{
    if (!j->ok) {
        set_error(err, err_len, "JSON buffer overflow while building %s", name);
        return -1;
    }
    return write_file(dir, name, j->buf, j->used, err, err_len);
}

static int read_file(const char *path, uint8_t **out, uint32_t *len, char *err, size_t err_len)
{
    FILE *handle;
    long size;
    uint8_t *data;

    handle = fopen(path, "rb");
    if (handle == NULL) {
        set_error(err, err_len, "cannot open %s: %s", path, strerror(errno));
        return -1;
    }
    if (fseek(handle, 0L, SEEK_END) != 0 || (size = ftell(handle)) < 0 ||
        fseek(handle, 0L, SEEK_SET) != 0) {
        (void)fclose(handle);
        set_error(err, err_len, "cannot size %s", path);
        return -1;
    }
    data = (uint8_t *)malloc((size_t)size + 1u);
    if (data == NULL) {
        (void)fclose(handle);
        set_error(err, err_len, "out of memory reading %s", path);
        return -1;
    }
    if (size > 0 && fread(data, 1u, (size_t)size, handle) != (size_t)size) {
        free(data);
        (void)fclose(handle);
        set_error(err, err_len, "short read from %s", path);
        return -1;
    }
    (void)fclose(handle);
    data[size] = 0u;
    *out = data;
    *len = (uint32_t)size;
    return 0;
}

/* ---------------- self-test fixture (generated, no original bytes) -------- */

static void build_self_test(uint8_t **code, uint8_t **exheader, uint8_t **crs)
{
    size_t i;

    *code = (uint8_t *)calloc(CODE_LEN, 1u);
    *exheader = (uint8_t *)calloc(EXH_LEN, 1u);
    *crs = (uint8_t *)calloc(CRS_LEN, 1u);
    if (*code == NULL || *exheader == NULL || *crs == NULL) {
        fprintf(stderr, "out of memory building self-test fixture\n");
        exit(3);
    }
    for (i = 0u; i < sizeof(CTOR_WORDS) / sizeof(CTOR_WORDS[0]); ++i) {
        put32(*code + (CTOR_WORDS[i].va - GR_CODE_VA), CTOR_WORDS[i].word);
    }
    put32(*exheader + 0x10u, 0x00100000u);
    put32(*exheader + 0x14u, 0x00000AE6u);
    put32(*exheader + 0x18u, 0x00AE5700u);
    put32(*exheader + 0x1cu, CTOR_STACK_BYTES);
    put32(*exheader + 0x20u, 0x00BE6000u);
    put32(*exheader + 0x24u, 0x0000013Eu);
    put32(*exheader + 0x28u, 0x0013DF1Cu);
    put32(*exheader + 0x30u, 0x00D24000u);
    put32(*exheader + 0x34u, 0x00000041u);
    put32(*exheader + 0x38u, 0x00040BE0u);
    put32(*exheader + 0x3cu, CTOR_BSS_BYTES);
}

typedef struct {
    uint8_t *code;
    uint8_t *exheader;
    uint8_t *crs;
    uint32_t code_len;
    uint32_t exh_len;
    uint32_t crs_len;
} mem_assets;

static gr_status mem_probe(void *ctx, const char *path, uint32_t *size)
{
    const mem_assets *assets = (const mem_assets *)ctx;

    if (assets == NULL || size == NULL || path == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (strstr(path, "code.decompressed.bin") != NULL) {
        *size = assets->code_len;
    } else if (strstr(path, "exheader.bin") != NULL) {
        *size = assets->exh_len;
    } else if (strstr(path, "static.crs") != NULL) {
        *size = assets->crs_len;
    } else {
        return GR_E_ASSET_MISSING;
    }
    return GR_OK;
}

static gr_status mem_read(void *ctx, const char *path, uint8_t *dst, uint32_t len, uint32_t *got)
{
    mem_assets *assets = (mem_assets *)ctx;
    const uint8_t *src;
    uint32_t size;

    if (got == NULL) {
        return GR_E_INVALID_ARG; /* never dereference a NULL out pointer */
    }
    *got = 0u;
    if (assets == NULL || dst == NULL || path == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (strstr(path, "code.decompressed.bin") != NULL) {
        src = assets->code;
        size = assets->code_len;
    } else if (strstr(path, "exheader.bin") != NULL) {
        src = assets->exheader;
        size = assets->exh_len;
    } else if (strstr(path, "static.crs") != NULL) {
        src = assets->crs;
        size = assets->crs_len;
    } else {
        return GR_E_ASSET_IO;
    }
    if (src == NULL || len < size) {
        /* Refuse before touching dst; *got stays 0 so a short/undersized
         * destination cannot be mistaken for a partial successful read. */
        return GR_E_ASSET_IO;
    }
    memcpy(dst, src, size);
    *got = size;
    return GR_OK;
}

static void fill_specs(gr_asset_spec specs[3], const mem_assets *assets, char hex[3][GR_SHA256_HEX])
{
    gr_sha256_hex_of(assets->code, assets->code_len, hex[0]);
    gr_sha256_hex_of(assets->exheader, assets->exh_len, hex[1]);
    gr_sha256_hex_of(assets->crs, assets->crs_len, hex[2]);
    specs[0].label = "code";
    specs[0].path = "ux0:/data/mhxx/data/code.decompressed.bin";
    specs[0].expected_bytes = assets->code_len;
    specs[0].pinned_sha256 = hex[0];
    specs[1].label = "exheader";
    specs[1].path = "ux0:/data/mhxx/data/exheader.bin";
    specs[1].expected_bytes = assets->exh_len;
    specs[1].pinned_sha256 = hex[1];
    specs[2].label = "static.crs";
    specs[2].path = "ux0:/data/mhxx/data/static.crs";
    specs[2].expected_bytes = assets->crs_len;
    specs[2].pinned_sha256 = hex[2];
}

/* ---------------- artifact hashing (real saved bytes) --------------------- */

typedef struct {
    char name[64];
    char sha[GR_SHA256_HEX];
} artifact_digest;

static int hash_artifacts(const char *data_dir, const char *const *names, uint32_t count,
                          artifact_digest *out, char *err, size_t err_len)
{
    uint32_t i;

    for (i = 0u; i < count; ++i) {
        char path[512];
        uint8_t *bytes = NULL;
        uint32_t len = 0u;

        if (snprintf(path, sizeof(path), "%s/%s", data_dir, names[i]) >= (int)sizeof(path) ||
            read_file(path, &bytes, &len, err, err_len) != 0) {
            return -1;
        }
        gr_sha256_hex_of(bytes, (size_t)len, out[i].sha);
        free(bytes);
        (void)snprintf(out[i].name, sizeof(out[i].name), "%s", names[i]);
    }
    return 0;
}

/* ---------------- CPU snapshot helpers ----------------------------------- */

static void cpu_json(jbuf *j, const gr_entry_witness *w, const char *phase)
{
    uint32_t i;

    jb_add(j, "{\n  \"phase\": \"%s\",\n", phase);
    jb_add(j, "  \"backend\": \"%s\",\n", w->backend != NULL ? w->backend : "");
    jb_add(j, "  \"mode\": %u,\n", (unsigned int)w->entry_mode);
    jb_add(j, "  \"pc\": %lu,\n", (unsigned long)w->pc);
    jb_add(j, "  \"arm_state\": %u,\n", (unsigned int)w->arm_state);
    jb_add(j, "  \"state_known\": %u,\n", (unsigned int)w->state_known);
    jb_add(j, "  \"r_known_mask\": %lu,\n", (unsigned long)w->r_known_mask);
    jb_add(j, "  \"cpsr_nzcv\": %u,\n", (unsigned int)w->cpsr_nzcv);
    jb_add(j, "  \"cpsr_known\": %u,\n", (unsigned int)w->cpsr_known);
    jb_add(j, "  \"registers\": {");
    for (i = 0u; i < GR_ENTRY_CPU_REGS; ++i) {
        /* Raw register storage as the backend holds it.  r15 storage is NOT
         * replaced by the architectural PC and its known bit is the real mask
         * bit (the backend keeps PC in a separate field). */
        jb_add(j, "%s\"r%lu\": {\"raw\": %lu, \"known\": %u}", i == 0u ? "" : ", ",
               (unsigned long)i, (unsigned long)w->r[i],
               (unsigned int)((w->r_known_mask >> i) & 1u));
    }
    jb_add(j, "},\n  \"semantic_steps\": %lu,\n  \"memory_writes\": %lu,\n",
           (unsigned long)w->semantic_steps, (unsigned long)w->memory_writes);
    jb_add(j, "  \"bss_words_known\": %lu,\n  \"stack_words_known\": %lu,\n",
           (unsigned long)w->bss_words_known, (unsigned long)w->stack_words_known);
    jb_add(j, "  \"live_record_count\": %lu,\n", (unsigned long)w->live_record_count);
    jb_add(j, "  \"architectural_pc\": %lu,\n", (unsigned long)w->pc);
    jb_add(j, "  \"architectural_pc_known\": %u,\n", (unsigned int)w->state_known);
    jb_add(j, "  \"raw_storage_note\": \"registers.rN.raw is backend storage; r15 storage "
               "is not the architectural PC\",\n");
    {
        unsigned int known_count = 0u;
        uint32_t k;

        for (k = 0u; k < GR_ENTRY_CPU_REGS; ++k) {
            known_count += (unsigned int)((w->r_known_mask >> k) & 1u);
        }
        jb_add(j, "  \"register_known_flag_count\": %u\n}\n", known_count);
    }
}

/* ---------------- adapter length/refusal self-test ------------------------ */

typedef struct {
    uint32_t probe_size;
    uint32_t read_got;
    uint8_t data[49152];
} fake_asset_ctx;

static gr_status fake_probe(void *ctx, const char *path, uint32_t *size)
{
    fake_asset_ctx *fake = (fake_asset_ctx *)ctx;

    (void)path;
    if (fake == NULL || size == NULL) {
        return GR_E_INVALID_ARG;
    }
    *size = fake->probe_size;
    return GR_OK;
}

static gr_status fake_read(void *ctx, const char *path, uint8_t *dst, uint32_t len,
                           uint32_t *got)
{
    fake_asset_ctx *fake = (fake_asset_ctx *)ctx;
    uint32_t n;

    (void)path;
    if (fake == NULL || dst == NULL || got == NULL) {
        return GR_E_INVALID_ARG;
    }
    n = fake->read_got < len ? fake->read_got : len;
    memcpy(dst, fake->data, n);
    *got = n;
    return GR_OK;
}

static int adapter_self_test(void)
{
    mem_assets assets;
    gr_asset_source source;
    gr_asset_spec spec;
    gr_asset asset;
    fake_asset_ctx fake;
    uint8_t *code = (uint8_t *)calloc(CODE_LEN, 1u);
    uint8_t *exheader = (uint8_t *)calloc(EXH_LEN, 1u);
    uint8_t *crs = (uint8_t *)calloc(49152u, 1u);
    uint8_t dst[16];
    uint8_t big[49152];
    char hex[3][GR_SHA256_HEX];
    int failures = 0;

    if (code == NULL || exheader == NULL || crs == NULL) {
        free(code);
        free(exheader);
        free(crs);
        printf("FAIL adapter: allocation\n");
        return 1;
    }
    memset(code, 0x11, CODE_LEN);
    memset(exheader, 0x22, EXH_LEN);
    memset(crs, 0x33, 49152u);
    memset(&assets, 0, sizeof(assets));
    assets.code = code;
    assets.exheader = exheader;
    assets.crs = crs;
    assets.code_len = CODE_LEN;
    assets.exh_len = EXH_LEN;
    assets.crs_len = 49152u;
    source.ctx = &assets;
    source.probe = mem_probe;
    source.read_full = mem_read;
    spec.label = "static.crs";
    spec.path = "ux0:/data/mhxx/data/static.crs";
    spec.expected_bytes = 49152u;
    spec.pinned_sha256 = NULL;

    {
        uint32_t size = 0u;
        uint32_t got = 99u;

        if (mem_probe(&assets, spec.path, &size) == GR_OK && size == 49152u) {
            printf("PASS adapter: probe returns the explicit CRS length 49152\n");
        } else {
            printf("FAIL adapter: probe CRS length\n");
            failures += 1;
        }
        memset(dst, 0xA5, sizeof(dst));
        if (mem_read(&assets, spec.path, dst, sizeof(dst), &got) == GR_E_ASSET_IO && got == 0u &&
            dst[0] == 0xA5u && dst[15] == 0xA5u) {
            printf("PASS adapter: undersized destination is refused before copy, got=0, canary intact\n");
        } else {
            printf("FAIL adapter: undersized destination/canary\n");
            failures += 1;
        }
        if (mem_read(&assets, spec.path, big, sizeof(big), &got) == GR_OK && got == 49152u &&
            big[0] == 0x33u && big[49151] == 0x33u) {
            printf("PASS adapter: complete CRS read reports got=49152\n");
        } else {
            printf("FAIL adapter: complete CRS read\n");
            failures += 1;
        }
    }
    {
        uint32_t size = 0u;
        uint32_t got_null = 77u;
        uint8_t d4[4] = {0xAAu, 0xBBu, 0xCCu, 0xDDu};
        int ok = 1;

        ok = ok && mem_probe(NULL, spec.path, &size) == GR_E_INVALID_ARG;
        ok = ok && mem_probe(&assets, NULL, &size) == GR_E_INVALID_ARG;
        ok = ok && mem_probe(&assets, spec.path, NULL) == GR_E_INVALID_ARG;
        got_null = 77u;
        ok = ok && mem_read(NULL, spec.path, d4, sizeof(d4), &got_null) == GR_E_INVALID_ARG &&
            got_null == 0u;
        got_null = 77u;
        ok = ok && mem_read(&assets, NULL, d4, sizeof(d4), &got_null) == GR_E_INVALID_ARG &&
            got_null == 0u;
        got_null = 77u;
        ok = ok && mem_read(&assets, spec.path, NULL, sizeof(d4), &got_null) ==
            GR_E_INVALID_ARG && got_null == 0u;
        got_null = 77u;
        ok = ok && mem_read(&assets, spec.path, d4, sizeof(d4), NULL) == GR_E_INVALID_ARG &&
            got_null == 77u && d4[0] == 0xAAu;
        if (ok) {
            printf("PASS adapter: NULL got/ctx/dst/path/size-out are invalid args without writes\n");
        } else {
            printf("FAIL adapter: NULL got/ctx/dst/path/size-out contracts\n");
            failures += 1;
        }
    }
    {
        gr_asset_spec specs[3];
        gr_sha256_hex_of(code, CODE_LEN, hex[0]);
        gr_sha256_hex_of(exheader, EXH_LEN, hex[1]);
        gr_sha256_hex_of(crs, 49152u, hex[2]);
        fill_specs(specs, &assets, hex);
        if (specs[0].expected_bytes == CODE_LEN && specs[1].expected_bytes == EXH_LEN &&
            specs[2].expected_bytes == 49152u) {
            printf("PASS adapter: spec lengths equal the assets' actual lengths\n");
        } else {
            printf("FAIL adapter: spec lengths\n");
            failures += 1;
        }
    }

    memset(&fake, 0, sizeof(fake));
    memset(fake.data, 0x44, sizeof(fake.data));
    source.ctx = &fake;
    source.probe = fake_probe;
    source.read_full = fake_read;
    spec.pinned_sha256 = NULL;

    {
        struct {
            uint32_t expected;
            uint32_t probe;
            uint32_t got;
            gr_status want;
            const char *label;
        } cases[] = {
            {49152u, 1024u, 1024u, GR_E_ASSET_TRUNCATED, "expected 49152 / source 1024 -> truncated"},
            {49152u, 49153u, 49153u, GR_E_ASSET_OVERLARGE, "expected 49152 / source 49153 -> overlarge"},
            {49152u, 49152u, 49151u, GR_E_ASSET_TRUNCATED, "probe 49152 / short read 49151 -> truncated"},
            {49152u, 0u, 0u, GR_E_ASSET_TRUNCATED, "empty source -> truncated"},
            {49152u, 49152u, 0u, GR_E_ASSET_TRUNCATED, "EOF read (got 0) -> truncated"},
            {1024u, 49152u, 49152u, GR_E_ASSET_OVERLARGE, "expected 1024 / source 49152 -> overlarge"},
        };
        size_t k;

        for (k = 0u; k < sizeof(cases) / sizeof(cases[0]); ++k) {
            gr_status got_status;

            fake.probe_size = cases[k].probe;
            fake.read_got = cases[k].got;
            spec.expected_bytes = cases[k].expected;
            got_status = gr_asset_load(&source, &spec, &asset, NULL);
            if (got_status == cases[k].want && asset.data == NULL) {
                printf("PASS adapter: %s\n", cases[k].label);
            } else {
                printf("FAIL adapter: %s (got %s)\n", cases[k].label,
                       gr_status_name(got_status));
                failures += 1;
            }
            gr_asset_release(&asset);
        }
    }

    free(code);
    free(exheader);
    free(crs);
    printf("%s adapter self-test: %d failure(s)\n", failures == 0 ? "RESULT PASS" : "RESULT FAIL",
           failures);
    return failures == 0 ? 0 : 1;
}

/* ---------------- capture ------------------------------------------------ */

typedef struct {
    const char *root;
    const char *source_sha;
    uint32_t budget;
    int self_test;
    const char *self_test_files;
    const char *code_path;
    const char *exheader_path;
    const char *crs_path;
    int original_ack;
} options;

static int capture(const options *opt, char *err, size_t err_len)
{
    gr_session session;
    gr_outcome outcome;
    gr_entry_witness pre_w;
    gr_entry_witness post_w;
    gr_asset_source source;
    gr_asset_spec specs[3];
    gr_config config;
    mem_assets assets;
    char hex[3][GR_SHA256_HEX];
    char self_hex[3][GR_SHA256_HEX];
    char data_dir[512];
    uint8_t *code = NULL;
    uint8_t *exheader = NULL;
    uint8_t *crs = NULL;
    gr_status status;
    jbuf j;
    uint32_t i;
    const char *names[MAX_ARTIFACTS];
    uint32_t name_count = 0u;
    artifact_digest digests[MAX_ARTIFACTS];
    char sha_json[MAX_ARTIFACTS * 100u + 64u];
    size_t sha_used = 0u;

    memset(&session, 0, sizeof(session));
    memset(&outcome, 0, sizeof(outcome));
    memset(&assets, 0, sizeof(assets));
    memset(&pre_w, 0, sizeof(pre_w));
    memset(&post_w, 0, sizeof(post_w));
    config.asset_dir = "ux0:/data/mhxx/data";

    if (ensure_data_dir(opt->root, data_dir, sizeof(data_dir), err, err_len) != 0) {
        return 2;
    }

    if (opt->self_test) {
        build_self_test(&code, &exheader, &crs);
        assets.code = code;
        assets.exheader = exheader;
        assets.crs = crs;
        assets.code_len = CODE_LEN;
        assets.exh_len = EXH_LEN;
        assets.crs_len = CRS_LEN;
        source.ctx = &assets;
        source.probe = mem_probe;
        source.read_full = mem_read;
        fill_specs(specs, &assets, self_hex);
        status = gr_session_open_with_specs_profile(&session, &config, &source, specs, NULL,
                                                    &outcome, GR_STACK_PROFILE_CTR_MAIN);
    } else if (opt->self_test_files != NULL) {
        char path[512];
        uint32_t code_len = 0u;
        uint32_t exh_len = 0u;
        uint32_t crs_len = 0u;

        if (snprintf(path, sizeof(path), "%s/code.decompressed.bin", opt->self_test_files) >=
                (int)sizeof(path) ||
            read_file(path, &code, &code_len, err, err_len) != 0 ||
            snprintf(path, sizeof(path), "%s/exheader.bin", opt->self_test_files) >=
                (int)sizeof(path) ||
            read_file(path, &exheader, &exh_len, err, err_len) != 0 ||
            snprintf(path, sizeof(path), "%s/static.crs", opt->self_test_files) >=
                (int)sizeof(path) ||
            read_file(path, &crs, &crs_len, err, err_len) != 0) {
            free(code);
            free(exheader);
            free(crs);
            return 2;
        }
        assets.code = code;
        assets.exheader = exheader;
        assets.crs = crs;
        assets.code_len = code_len;
        assets.exh_len = exh_len;
        assets.crs_len = crs_len;
        source.ctx = &assets;
        source.probe = mem_probe;
        source.read_full = mem_read;
        fill_specs(specs, &assets, hex);
        status = gr_session_open_with_specs_profile(&session, &config, &source, specs, NULL,
                                                    &outcome, GR_STACK_PROFILE_CTR_MAIN);
    } else {
        uint8_t *code_file = NULL;
        uint8_t *exheader_file = NULL;
        uint8_t *crs_file = NULL;
        uint32_t code_len = 0u;
        uint32_t exh_len = 0u;
        uint32_t crs_len = 0u;
        gr_asset_spec real_specs[3];

        if (read_file(opt->code_path, &code_file, &code_len, err, err_len) != 0 ||
            read_file(opt->exheader_path, &exheader_file, &exh_len, err, err_len) != 0 ||
            read_file(opt->crs_path, &crs_file, &crs_len, err, err_len) != 0) {
            free(code_file);
            free(exheader_file);
            free(crs_file);
            return 2;
        }
        gr_sha256_hex_of(code_file, (size_t)code_len, hex[0]);
        gr_sha256_hex_of(exheader_file, (size_t)exh_len, hex[1]);
        gr_sha256_hex_of(crs_file, (size_t)crs_len, hex[2]);
        if (code_len != GR_CODE_BYTES || exh_len != GR_EXHEADER_BYTES || crs_len != GR_CRS_BYTES ||
            strcmp(hex[0], "961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018") != 0 ||
            strcmp(hex[1], "92a234eda9ac75a7ca82b237c94880a757127184be81a6f9f691b1de6cc7ed90") != 0) {
            free(code_file);
            free(exheader_file);
            free(crs_file);
            set_error(err, err_len, "real input is not the pinned code/exheader");
            return 2;
        }
        code = code_file;
        exheader = exheader_file;
        crs = crs_file;
        assets.code = code;
        assets.exheader = exheader;
        assets.crs = crs;
        assets.code_len = code_len;
        assets.exh_len = exh_len;
        assets.crs_len = crs_len;
        source.ctx = &assets;
        source.probe = mem_probe;
        source.read_full = mem_read;
        real_specs[0].label = "code";
        real_specs[0].path = "ux0:/data/mhxx/data/code.decompressed.bin";
        real_specs[0].expected_bytes = code_len;
        real_specs[0].pinned_sha256 = hex[0];
        real_specs[1].label = "exheader";
        real_specs[1].path = "ux0:/data/mhxx/data/exheader.bin";
        real_specs[1].expected_bytes = exh_len;
        real_specs[1].pinned_sha256 = hex[1];
        real_specs[2].label = "static.crs";
        real_specs[2].path = "ux0:/data/mhxx/data/static.crs";
        real_specs[2].expected_bytes = crs_len;
        real_specs[2].pinned_sha256 = hex[2];
        status = gr_session_open_with_specs_profile(&session, &config, &source, real_specs, NULL,
                                                    &outcome, GR_STACK_PROFILE_CTR_MAIN);
    }
    if (status != GR_OK) {
        set_error(err, err_len, "session open failed: %s (%s)", gr_status_name(status),
                  outcome.reason);
        gr_session_close(&session);
        free(code);
        free(exheader);
        free(crs);
        return 3;
    }

    /* Budget-0 step initialises the backend once; no guest instruction runs. */
    status = gr_session_step_with_backend(&session, &gr_backend_entry_ctor_ops, 0u, &outcome, NULL);
    if (status != GR_E_BACKEND_BUDGET || !session.backend_active) {
        set_error(err, err_len, "pre-capture budget-0 init failed: %s (%s)", gr_status_name(status),
                  outcome.reason);
        gr_session_close(&session);
        free(code);
        free(exheader);
        free(crs);
        return 3;
    }
    if (gr_backend_entry_witness(session.backend_self, &pre_w) != GR_OK) {
        set_error(err, err_len, "pre witness unavailable");
        gr_session_close(&session);
        free(code);
        free(exheader);
        free(crs);
        return 3;
    }

    jb_init(&j, MAX_JSON);
    cpu_json(&j, &pre_w, "pre");
    if (write_json(data_dir, "c-cpu-pre.json", &j, err, err_len) != 0) {
        jb_free(&j);
        gr_session_close(&session);
        free(code);
        free(exheader);
        free(crs);
        return 3;
    }
    jb_free(&j);
    if (write_file(data_dir, "c-bss-pre.bin", session.bss, session.layout.bss_bytes, err, err_len) != 0 ||
        write_file(data_dir, "c-bss-word-known-pre.bin", session.bss_known,
                   session.layout.bss_words, err, err_len) != 0 ||
        write_file(data_dir, "c-stack-pre.bin", session.stack, session.stack_len, err, err_len) != 0 ||
        write_file(data_dir, "c-stack-word-known-pre.bin", session.stack_known,
                   session.stack_len / 4u, err, err_len) != 0) {
        gr_session_close(&session);
        free(code);
        free(exheader);
        free(crs);
        return 3;
    }
    {
        uint32_t words = session.stack_len / 4u;
        uint8_t *epochs = (uint8_t *)calloc((size_t)words * 4u, 1u);
        int bad = 0;

        if (epochs == NULL) {
            bad = 1;
            set_error(err, err_len, "out of memory for stack epoch capture");
        } else {
            for (i = 0u; i < words; ++i) {
                uint32_t epoch = 0u;

                if (gr_map_word_epoch(&session.map, pre_w.stack_va + i * 4u, &epoch) != GR_OK) {
                    bad = 1;
                    set_error(err, err_len, "stack epoch slice unavailable at word %lu",
                              (unsigned long)i);
                    break;
                }
                put32(epochs + (size_t)i * 4u, epoch);
            }
        }
        if (!bad) {
            bad = write_file(data_dir, "c-stack-word-epoch-pre.bin", epochs, (size_t)words * 4u,
                             err, err_len) != 0;
        }
        free(epochs);
        if (bad) {
            gr_session_close(&session);
            free(code);
            free(exheader);
            free(crs);
            return 3;
        }
    }

    /* Real budget on the same live backend (init is not repeated). */
    status = gr_session_step_with_backend(&session, &gr_backend_entry_ctor_ops, opt->budget,
                                          &outcome, NULL);
    if (gr_backend_entry_witness(session.backend_self, &post_w) != GR_OK) {
        set_error(err, err_len, "post witness unavailable");
        gr_session_close(&session);
        free(code);
        free(exheader);
        free(crs);
        return 3;
    }

    jb_init(&j, MAX_JSON);
    cpu_json(&j, &post_w, "post");
    if (write_json(data_dir, "c-cpu-post.json", &j, err, err_len) != 0) {
        jb_free(&j);
        gr_session_close(&session);
        free(code);
        free(exheader);
        free(crs);
        return 3;
    }
    jb_free(&j);
    if (write_file(data_dir, "c-bss-post.bin", session.bss, session.layout.bss_bytes, err, err_len) != 0 ||
        write_file(data_dir, "c-bss-word-known-post.bin", session.bss_known,
                   session.layout.bss_words, err, err_len) != 0 ||
        write_file(data_dir, "c-stack-post.bin", session.stack, session.stack_len, err, err_len) != 0 ||
        write_file(data_dir, "c-stack-word-known-post.bin", session.stack_known,
                   session.stack_len / 4u, err, err_len) != 0) {
        gr_session_close(&session);
        free(code);
        free(exheader);
        free(crs);
        return 3;
    }
    {
        uint32_t words = session.stack_len / 4u;
        uint8_t *epochs = (uint8_t *)calloc((size_t)words * 4u, 1u);
        int bad = 0;

        if (epochs == NULL) {
            bad = 1;
            set_error(err, err_len, "out of memory for stack epoch capture");
        } else {
            for (i = 0u; i < words; ++i) {
                uint32_t epoch = 0u;

                if (gr_map_word_epoch(&session.map, post_w.stack_va + i * 4u, &epoch) != GR_OK) {
                    bad = 1;
                    set_error(err, err_len, "stack epoch slice unavailable at word %lu",
                              (unsigned long)i);
                    break;
                }
                put32(epochs + (size_t)i * 4u, epoch);
            }
        }
        if (!bad) {
            bad = write_file(data_dir, "c-stack-word-epoch-post.bin", epochs, (size_t)words * 4u,
                             err, err_len) != 0;
        }
        free(epochs);
        if (bad) {
            gr_session_close(&session);
            free(code);
            free(exheader);
            free(crs);
            return 3;
        }
    }

    jb_init(&j, MAX_JSON);
    jb_add(&j, "{\n");
    jb_add(&j, "  \"driver\": \"%s\",\n", DRIVER_VERSION);
    jb_add(&j, "  \"mode\": \"%s\",\n", opt->self_test ? "generated-synthetic" : "pinned-original");
    jb_add(&j, "  \"source_sha\": \"%s\",\n", opt->source_sha != NULL ? opt->source_sha : "unset");
    jb_add(&j, "  \"budget\": %lu,\n", (unsigned long)opt->budget);
    jb_add(&j, "  \"backend\": \"%s\",\n", outcome.backend_name);
    jb_add(&j, "  \"state\": \"%s\",\n", gr_state_name(outcome.state));
    jb_add(&j, "  \"status\": \"%s\",\n", gr_status_name(outcome.status));
    jb_add(&j, "  \"reason\": \"%s\",\n", outcome.reason);
    jb_add(&j, "  \"instructions_this_call\": %lu,\n", (unsigned long)outcome.instructions_executed);
    jb_add(&j, "  \"cumulative_semantic_steps\": %lu,\n",
           (unsigned long)outcome.guest_semantic_steps);
    jb_add(&j, "  \"memory_writes\": %lu,\n", (unsigned long)outcome.guest_memory_writes);
    jb_add(&j, "  \"c_store_counter_note\": \"producer attestation only; the production API has "
               "no per-store trace, so full write events are produced by the independent UC oracle\",\n");
    jb_add(&j, "  \"live_record_count\": %lu,\n", (unsigned long)post_w.live_record_count);
    jb_add(&j, "  \"stack_policy\": \"%s\",\n", outcome.stack_policy);
    jb_add(&j, "  \"pc\": %lu,\n", (unsigned long)post_w.pc);
    jb_add(&j, "  \"bss\": {\"va\": %lu, \"bytes\": %lu, \"words\": %lu, \"words_known\": %lu},\n",
           (unsigned long)session.layout.bss_va, (unsigned long)session.layout.bss_bytes,
           (unsigned long)session.layout.bss_words, (unsigned long)post_w.bss_words_known);
    jb_add(&j, "  \"stack\": {\"va\": %lu, \"bytes\": %lu, \"words\": %lu, \"words_known\": %lu},\n",
           (unsigned long)post_w.stack_va, (unsigned long)session.stack_len,
           (unsigned long)(session.stack_len / 4u), (unsigned long)post_w.stack_words_known);
    jb_add(&j, "  \"r4\": {\"raw\": %lu, \"known\": %u},\n",
           (unsigned long)post_w.r[4], (unsigned int)((post_w.r_known_mask >> 4) & 1u));
    jb_add(&j, "  \"lr\": %lu,\n", (unsigned long)post_w.r[14]);
    jb_add(&j, "  \"asset_lengths\": {\"code\": %lu, \"exheader\": %lu, \"crs\": %lu},\n",
           (unsigned long)assets.code_len, (unsigned long)assets.exh_len,
           (unsigned long)assets.crs_len);
    jb_add(&j, "  \"inputs\": {\"code_sha256\": \"%s\", \"exheader_sha256\": \"%s\", "
               "\"crs_sha256\": \"%s\"}\n",
           (opt->self_test ? self_hex[0] : hex[0]), (opt->self_test ? self_hex[1] : hex[1]),
           (opt->self_test ? self_hex[2] : hex[2]));
    jb_add(&j, "}\n");
    if (write_json(data_dir, "c-status.json", &j, err, err_len) != 0) {
        jb_free(&j);
        gr_session_close(&session);
        free(code);
        free(exheader);
        free(crs);
        return 3;
    }
    jb_free(&j);

    names[name_count++] = "c-cpu-pre.json";
    names[name_count++] = "c-cpu-post.json";
    names[name_count++] = "c-bss-pre.bin";
    names[name_count++] = "c-bss-post.bin";
    names[name_count++] = "c-bss-word-known-pre.bin";
    names[name_count++] = "c-bss-word-known-post.bin";
    names[name_count++] = "c-stack-pre.bin";
    names[name_count++] = "c-stack-post.bin";
    names[name_count++] = "c-stack-word-known-pre.bin";
    names[name_count++] = "c-stack-word-known-post.bin";
    names[name_count++] = "c-stack-word-epoch-pre.bin";
    names[name_count++] = "c-stack-word-epoch-post.bin";
    names[name_count++] = "c-status.json";
    if (hash_artifacts(data_dir, names, name_count, digests, err, err_len) != 0) {
        gr_session_close(&session);
        free(code);
        free(exheader);
        free(crs);
        return 3;
    }
    for (i = 0u; i < name_count; ++i) {
        int written = snprintf(sha_json + sha_used, sizeof(sha_json) - sha_used, "%s  %s\n",
                               digests[i].sha, digests[i].name);
        if (written < 0 || (size_t)written >= sizeof(sha_json) - sha_used) {
            set_error(err, err_len, "sha list overflow");
            gr_session_close(&session);
            free(code);
            free(exheader);
            free(crs);
            return 3;
        }
        sha_used += (size_t)written;
    }
    if (write_file(data_dir, "c-sha256.txt", sha_json, sha_used, err, err_len) != 0) {
        gr_session_close(&session);
        free(code);
        free(exheader);
        free(crs);
        return 3;
    }

    gr_session_close(&session);
    free(code);
    free(exheader);
    free(crs);
    return 0;
}

static void usage(FILE *out)
{
    fprintf(out,
            "ctor_compare_driver %s (host-only, generated fixtures)\n"
            "usage:\n"
            "  --self-test --out NEW_ROOT [--source-sha HEX] [--budget N]\n"
            "  --self-test-files DIR --out NEW_ROOT [--source-sha HEX] [--budget N]\n"
            "  --self-test-adapter\n"
            "  --code PATH --exheader PATH --crs PATH --out NEW_ROOT --source-sha HEX "
            "--i-understand-original-image [--budget N]\n"
            "The real-input form is PREPARED and not run in this batch; it refuses without "
            "--i-understand-original-image.\n"
            "Output goes to NEW_ROOT/data; an existing NEW_ROOT is refused.\n",
            DRIVER_VERSION);
}

int main(int argc, char **argv)
{
    options opt;
    char err[512];
    int i;
    int rc;

    memset(&opt, 0, sizeof(opt));
    opt.budget = DEFAULT_BUDGET;
    err[0] = '\0';

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(argv[i], "--self-test") == 0) {
            opt.self_test = 1;
        } else if (strcmp(argv[i], "--self-test-adapter") == 0) {
            return adapter_self_test();
        } else if (strcmp(argv[i], "--self-test-files") == 0 && i + 1 < argc) {
            opt.self_test_files = argv[++i];
        } else if (strcmp(argv[i], "--i-understand-original-image") == 0) {
            opt.original_ack = 1;
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            opt.root = argv[++i];
        } else if (strcmp(argv[i], "--code") == 0 && i + 1 < argc) {
            opt.code_path = argv[++i];
        } else if (strcmp(argv[i], "--exheader") == 0 && i + 1 < argc) {
            opt.exheader_path = argv[++i];
        } else if (strcmp(argv[i], "--crs") == 0 && i + 1 < argc) {
            opt.crs_path = argv[++i];
        } else if (strcmp(argv[i], "--source-sha") == 0 && i + 1 < argc) {
            opt.source_sha = argv[++i];
        } else if (strcmp(argv[i], "--budget") == 0 && i + 1 < argc) {
            char *end = NULL;
            unsigned long value = strtoul(argv[++i], &end, 0);

            if (end == NULL || *end != '\0' || value == 0u || value > GR_ENTRY_MAX_SEMANTIC_STEPS) {
                fprintf(stderr, "invalid --budget\n");
                return 2;
            }
            opt.budget = (uint32_t)value;
        } else {
            fprintf(stderr, "unknown or incomplete argument: %s\n", argv[i]);
            usage(stderr);
            return 2;
        }
    }
    if (opt.root == NULL || (opt.self_test && (opt.code_path != NULL || opt.exheader_path != NULL ||
                                               opt.crs_path != NULL)) ||
        (opt.self_test_files != NULL && (opt.self_test || opt.code_path != NULL ||
                                         opt.exheader_path != NULL || opt.crs_path != NULL))) {
        usage(stderr);
        return 2;
    }
    if (!opt.self_test && opt.self_test_files == NULL &&
        (opt.code_path == NULL || opt.exheader_path == NULL || opt.crs_path == NULL ||
         !opt.original_ack)) {
        fprintf(stderr, "real-input mode requires --code/--exheader/--crs and "
                        "--i-understand-original-image; nothing was started\n");
        return 2;
    }

    rc = capture(&opt, err, sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "ctor_compare_driver: %s\n", err[0] != '\0' ? err : "failed");
    } else {
        printf("ctor_compare_driver: capture exported under %s/data\n", opt.root);
    }
    return rc;
}
