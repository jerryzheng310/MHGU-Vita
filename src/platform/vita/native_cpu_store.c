/* Real sceIo MRSC/native-CPU member provider (see header). */
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/types.h>

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "native_cpu_store.h"
#include "../../runtime/sha256.h"

#define NATIVE_CPU_STORE_ROOT "ux0:/data/mhxx/data/native/cpu"
#define NATIVE_CPU_STORE_PATH_MAX 160u
#define NATIVE_CPU_STORE_HEADER_BYTES 16u
#define NATIVE_CPU_STORE_ROW_BYTES 128u
#define NATIVE_CPU_STORE_LMT_TYPE_HASH 0x76820d81u
#define NATIVE_CPU_STORE_SPK_TYPE_HASH 0x02358e1au
#define NATIVE_CPU_STORE_GUI_TYPE_HASH 0x22948394u
#define NATIVE_CPU_STORE_GMD_TYPE_HASH 0x242bb29au
#define NATIVE_CPU_STORE_GFD_TYPE_HASH 0x2d462600u
#define NATIVE_CPU_STORE_GII_TYPE_HASH 0x07f768afu
#define NATIVE_CPU_STORE_CATALOG_FLAGS 1u
#define NATIVE_CPU_STORE_DECLARED_MASK 0x1fffffffu
#define NATIVE_CPU_STORE_CATALOG_NAME "/catalog.mrsc"
#define NATIVE_CPU_STORE_MEMBER_DIR "/members/"
#define NATIVE_CPU_STORE_MEMBER_EXT ".cpu"

struct NativeCpuStore {
    bool used;
    bool busy;
    bool snapshot_valid;
    bool verified;
    bool hash_finalized;
    bool catalog_owned;
    bool member_owned;
    NativeCpuStoreState state;
    NativeCpuStoreStatus terminal_status;
    NativeCpuStoreStep step;
    int32_t last_native_rc;
    SceUID catalog_fd;
    SceUID member_fd;
    uint8_t source_key[NATIVE_CPU_STORE_KEY_BYTES];
    uint8_t expected_sha256[NATIVE_CPU_STORE_SHA256_BYTES];
    uint64_t expected_bytes;
    uint64_t current_bytes;
    uint32_t catalog_rows;
    uint32_t catalog_flags;
    uint32_t type_hash;
    uint32_t declared_size;
    uint32_t kind;
    uint32_t row_flags;
    gr_sha256_ctx hash;
    /* Read-ahead window over the member stream (native_cpu_store_read_chunk only): one malloc'd
     * buffer of RA_BYTES at RA_OFF..RA_OFF+RA_LEN, filled by a single large sceIoPread.  The digest
     * bytes are hashed when the window is filled, in stream order, and current_bytes still advances
     * only by what the caller is served -- the digest is over the same bytes in the same order, and
     * a bug here can only make the final digest check fail, never pass wrongly. */
    uint8_t *ra;
    uint64_t ra_off;   /* member offset of ra[0] */
    uint32_t ra_len;   /* valid bytes in ra */
};

static NativeCpuStore g_roots[NATIVE_CPU_STORE_ROOT_SLOTS];
static pthread_mutex_t g_roots_lock = PTHREAD_MUTEX_INITIALIZER;

static _Noreturn void store_fatal(const char *what, int rc)
{
    fprintf(stderr, "FATAL: native_cpu_store: %s failed (%d)\n", what, rc);
    abort();
}

static void roots_lock(void)
{
    int rc = pthread_mutex_lock(&g_roots_lock);
    if (rc != 0) {
        store_fatal("mutex lock", rc);
    }
}

static void roots_unlock(void)
{
    int rc = pthread_mutex_unlock(&g_roots_lock);
    if (rc != 0) {
        store_fatal("mutex unlock", rc);
    }
}

static NativeCpuStore *root_lookup_locked(NativeCpuStore *candidate)
{
    size_t i;

    for (i = 0u; i < NATIVE_CPU_STORE_ROOT_SLOTS; i++) {
        if (candidate == &g_roots[i]) {
            return g_roots[i].used ? &g_roots[i] : NULL;
        }
    }
    return NULL;
}

static bool path_append(char *dst, size_t cap, size_t *used, const char *src)
{
    size_t length = strlen(src);

    if (*used >= cap || length >= cap - *used) {
        return false;
    }
    memcpy(dst + *used, src, length);
    *used += length;
    dst[*used] = '\0';
    return true;
}

static bool build_catalog_path(char out[NATIVE_CPU_STORE_PATH_MAX], bool player)
{
    size_t used = 0u;

    out[0] = '\0';
    return path_append(out, NATIVE_CPU_STORE_PATH_MAX, &used,
                       NATIVE_CPU_STORE_ROOT) &&
           path_append(out, NATIVE_CPU_STORE_PATH_MAX, &used,
                       player ? "/player.mrsc" : NATIVE_CPU_STORE_CATALOG_NAME);
}

static bool build_member_path(
    char out[NATIVE_CPU_STORE_PATH_MAX],
    const uint8_t digest[NATIVE_CPU_STORE_SHA256_BYTES])
{
    static const char hex[] = "0123456789abcdef";
    char pair[3];
    size_t used = 0u;
    size_t i;

    out[0] = '\0';
    if (!path_append(out, NATIVE_CPU_STORE_PATH_MAX, &used,
                     NATIVE_CPU_STORE_ROOT)) {
        return false;
    }
    if (!path_append(out, NATIVE_CPU_STORE_PATH_MAX, &used,
                     NATIVE_CPU_STORE_MEMBER_DIR)) {
        return false;
    }
    for (i = 0u; i < NATIVE_CPU_STORE_SHA256_BYTES; i++) {
        pair[0] = hex[(digest[i] >> 4) & 0x0fu];
        pair[1] = hex[digest[i] & 0x0fu];
        pair[2] = '\0';
        if (!path_append(out, NATIVE_CPU_STORE_PATH_MAX, &used, pair)) {
            return false;
        }
    }
    return path_append(out, NATIVE_CPU_STORE_PATH_MAX, &used,
                       NATIVE_CPU_STORE_MEMBER_EXT);
}

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64(const uint8_t *p)
{
    return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4u) << 32);
}

static NativeCpuStoreStatus read_exact_at(NativeCpuStore *store, SceUID fd,
                                          void *dst, uint32_t size,
                                          uint64_t offset,
                                          NativeCpuStoreStep step)
{
    uint8_t *out = (uint8_t *)dst;
    uint32_t done = 0u;

    store->step = step;
    while (done < size) {
        uint64_t at;
        int rc;

        if (offset > UINT64_MAX - (uint64_t)done) {
            return NATIVE_CPU_STORE_STATUS_FORMAT;
        }
        at = offset + (uint64_t)done;
        if (at > (uint64_t)INT64_MAX) {
            return NATIVE_CPU_STORE_STATUS_FORMAT;
        }
        rc = sceIoPread(fd, out + done, (SceSize)(size - done), (SceOff)at);
        store->last_native_rc = rc;
        if (rc < 0) {
            return NATIVE_CPU_STORE_STATUS_IO;
        }
        if (rc == 0) {
            return NATIVE_CPU_STORE_STATUS_TRUNCATED;
        }
        if ((uint32_t)rc > size - done) {
            return NATIVE_CPU_STORE_STATUS_FORMAT;
        }
        done += (uint32_t)rc;
    }
    return NATIVE_CPU_STORE_STATUS_OK;
}

typedef struct NativeCpuStoreProfile {
    uint32_t kind;
    uint32_t type_hash;
    uint64_t max_bytes;
} NativeCpuStoreProfile;

static const NativeCpuStoreProfile g_store_profiles[] = {
    {NATIVE_CPU_STORE_KIND_LMT, NATIVE_CPU_STORE_LMT_TYPE_HASH,
     (uint64_t)NATIVE_CPU_STORE_MAX_MEMBER_BYTES},
    {NATIVE_CPU_STORE_KIND_SPK, NATIVE_CPU_STORE_SPK_TYPE_HASH,
     (uint64_t)NATIVE_CPU_STORE_MAX_SPK_MEMBER_BYTES},
    {NATIVE_CPU_STORE_KIND_GUI, NATIVE_CPU_STORE_GUI_TYPE_HASH,
     (uint64_t)NATIVE_CPU_STORE_MAX_MEMBER_BYTES},
    {NATIVE_CPU_STORE_KIND_GMD, NATIVE_CPU_STORE_GMD_TYPE_HASH,
     (uint64_t)NATIVE_CPU_STORE_MAX_MEMBER_BYTES},
    {NATIVE_CPU_STORE_KIND_GFD, NATIVE_CPU_STORE_GFD_TYPE_HASH,
     (uint64_t)NATIVE_CPU_STORE_MAX_GFD_MEMBER_BYTES},
    {NATIVE_CPU_STORE_KIND_GII, NATIVE_CPU_STORE_GII_TYPE_HASH,
     (uint64_t)NATIVE_CPU_STORE_MAX_GII_MEMBER_BYTES},
    /* Type and key are constrained by the ordered row digest in load_catalog. */
    {NATIVE_CPU_STORE_KIND_BOOT_STREAM, 0u, NATIVE_CPU_STORE_MAX_MEMBER_BYTES},
};

static const NativeCpuStoreProfile *profile_for_kind(uint32_t kind)
{
    size_t i;

    for (i = 0u; i < sizeof g_store_profiles / sizeof g_store_profiles[0]; i++) {
        if (g_store_profiles[i].kind == kind) {
            return &g_store_profiles[i];
        }
    }
    return NULL;
}

static NativeCpuStoreStatus validate_row(
    const uint8_t row[NATIVE_CPU_STORE_ROW_BYTES],
    uint8_t digest[NATIVE_CPU_STORE_SHA256_BYTES], uint64_t *native_bytes)
{
    uint64_t bytes = rd_u64(row + 112u);
    uint32_t kind = rd_u32(row + 120u);
    uint32_t row_flags = rd_u32(row + 124u);
    uint32_t type_hash = rd_u32(row + 64u);
    uint32_t size_flags = rd_u32(row + 72u);
    uint32_t declared_size = size_flags & NATIVE_CPU_STORE_DECLARED_MASK;
    const NativeCpuStoreProfile *profile = profile_for_kind(kind);

    if (profile == NULL || row_flags != 0u) {
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }
    if (bytes == 0u || bytes > profile->max_bytes) {
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }
    if (kind != NATIVE_CPU_STORE_KIND_BOOT_STREAM && type_hash != profile->type_hash) {
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }
    if ((uint64_t)declared_size != bytes) {
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }
    if (digest != NULL) {
        memcpy(digest, row + 80u, NATIVE_CPU_STORE_SHA256_BYTES);
    }
    if (native_bytes != NULL) {
        *native_bytes = bytes;
    }
    return NATIVE_CPU_STORE_STATUS_OK;
}

/* The two pinned catalogs share some top-level directories. Choose the
 * catalog here, then require an exact 80-byte key and full row-set hash. */
static bool player_key(const uint8_t *key)
{
    uint32_t type = rd_u32(key + 64u);
    return !memcmp(key, "player\\", 7u) || !memcmp(key, "neko\\mot\\", 9u) ||
           !memcmp(key, "shell\\", 6u) ||
           !memcmp(key, "weapon\\w01\\one134\\", 18u) ||
           !memcmp(key, "weapon\\common\\", 14u) ||
           (!memcmp(key, "weapon\\", 7u) &&
            (type == 0x233a2c4du || type == NATIVE_CPU_STORE_LMT_TYPE_HASH)) ||
           (!memcmp(key, "effect\\", 7u) && memcmp(key + 7u, "pec\\", 4u)) ||
           !memcmp(key, "sound\\call\\", 11u) || !memcmp(key, "sound\\pts\\", 10u);
}

/* Immutable for the life of the process. Pin both whole MRSC files,
 * including headers and non-stream rows, before publishing either table.
 * The opener still owns its descriptor through normal close/error cleanup. */
static const uint8_t catalog_sha[2][32] = {
    {
        0x11, 0x69, 0x00, 0xfe, 0xf1, 0x1d, 0x98, 0x71,
        0x8d, 0x8e, 0xa3, 0xf2, 0xd5, 0xa5, 0x5a, 0xdd,
        0xa7, 0xa8, 0xe4, 0x34, 0xbe, 0xfa, 0x76, 0x80,
        0x26, 0x26, 0x79, 0x70, 0x4d, 0x0d, 0xf3, 0x92,
    },
    {
        0x08, 0xea, 0xfb, 0x94, 0x71, 0x92, 0xee, 0xfe,
        0x23, 0xd3, 0x28, 0x9d, 0xfa, 0x36, 0x71, 0xb2,
        0x63, 0xf9, 0x2c, 0xef, 0x19, 0xd9, 0x6b, 0x01,
        0x2d, 0xa0, 0x3d, 0xba, 0x71, 0x23, 0xdb, 0x05,
    },
};

static NativeCpuStoreStatus load_catalog(
    NativeCpuStore *store, bool player, uint8_t *rows, uint32_t capacity)
{
    char path[NATIVE_CPU_STORE_PATH_MAX];
    SceIoStat st;
    uint8_t header[NATIVE_CPU_STORE_HEADER_BYTES];
    uint64_t file_bytes;
    uint64_t expected_file_bytes;
    uint16_t version;
    uint16_t record_bytes;
    uint32_t count;
    uint32_t flags;
    NativeCpuStoreStatus r;
    SceUID fd;
    int rc;

    if (!build_catalog_path(path, player)) {
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }
    memset(&st, 0, sizeof st);
    store->step = NATIVE_CPU_STORE_STEP_CATALOG_STAT;
    rc = sceIoGetstat(path, &st);
    store->last_native_rc = rc;
    if (rc < 0) {
        return NATIVE_CPU_STORE_STATUS_IO;
    }
    if (!SCE_S_ISREG(st.st_mode) || st.st_size < 0) {
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }
    file_bytes = (uint64_t)st.st_size;

    store->step = NATIVE_CPU_STORE_STEP_CATALOG_OPEN;
    fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    store->last_native_rc = fd;
    if (fd < 0) {
        return NATIVE_CPU_STORE_STATUS_IO;
    }
    store->catalog_fd = fd;
    store->catalog_owned = true;

    r = read_exact_at(store, fd, header, NATIVE_CPU_STORE_HEADER_BYTES, 0u,
                      NATIVE_CPU_STORE_STEP_CATALOG_HEADER);
    if (r != NATIVE_CPU_STORE_STATUS_OK) {
        return r;
    }
    if (memcmp(header, "MRSC", 4u) != 0) {
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }
    version = rd_u16(header + 4u);
    record_bytes = rd_u16(header + 6u);
    count = rd_u32(header + 8u);
    flags = rd_u32(header + 12u);
    if (version != 1u || record_bytes != NATIVE_CPU_STORE_ROW_BYTES ||
        flags != NATIVE_CPU_STORE_CATALOG_FLAGS) {
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }
    if (count != capacity || count > NATIVE_CPU_STORE_MAX_ROWS) {
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }
    expected_file_bytes =
        NATIVE_CPU_STORE_HEADER_BYTES +
        (uint64_t)record_bytes * (uint64_t)count;
    if (expected_file_bytes != file_bytes) {
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }
    store->catalog_rows = count;
    store->catalog_flags = flags;

    r = read_exact_at(store, fd, rows, count * record_bytes, sizeof header,
                      NATIVE_CPU_STORE_STEP_CATALOG_ROW);
    if (r != NATIVE_CPU_STORE_STATUS_OK) return r;
    gr_sha256_ctx hash;
    uint8_t digest[32];
    gr_sha256_init(&hash);
    gr_sha256_update(&hash, header, sizeof header);
    gr_sha256_update(&hash, rows, count * record_bytes);
    gr_sha256_final(&hash, digest);
    if (memcmp(digest, catalog_sha[player], sizeof digest))
        return NATIVE_CPU_STORE_STATUS_HASH_MISMATCH;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *row = rows + i * record_bytes;
        if (i && memcmp(row - record_bytes, row, NATIVE_CPU_STORE_KEY_BYTES) >= 0)
            return NATIVE_CPU_STORE_STATUS_FORMAT;
        if (player && (!player_key(row) ||
                       (rd_u32(row + 120u) != NATIVE_CPU_STORE_KIND_BOOT_STREAM &&
                        rd_u32(row + 120u) != NATIVE_CPU_STORE_KIND_LMT)))
            return NATIVE_CPU_STORE_STATUS_FORMAT;
        r = validate_row(row, NULL, NULL);
        if (r != NATIVE_CPU_STORE_STATUS_OK) return r;
    }
    return NATIVE_CPU_STORE_STATUS_OK;
}

static NativeCpuStoreStatus open_catalog_and_find(
    NativeCpuStore *store, const uint8_t key[NATIVE_CPU_STORE_KEY_BYTES])
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static bool ready[2];
    static uint8_t boot_rows[5752 * NATIVE_CPU_STORE_ROW_BYTES];
    static uint8_t player_rows[1426 * NATIVE_CPU_STORE_ROW_BYTES];
    const bool player = player_key(key);
    uint8_t *rows = player ? player_rows : boot_rows;
    uint32_t count = (player ? sizeof player_rows : sizeof boot_rows) / NATIVE_CPU_STORE_ROW_BYTES;
    NativeCpuStoreStatus status = NATIVE_CPU_STORE_STATUS_OK;
    int rc = pthread_mutex_lock(&lock);
    if (rc) store_fatal("catalog lock", rc);
    if (!ready[player]) {
        status = load_catalog(store, player, rows, count);
        ready[player] = status == NATIVE_CPU_STORE_STATUS_OK;
    }
    rc = pthread_mutex_unlock(&lock);
    if (rc) store_fatal("catalog unlock", rc);
    if (status != NATIVE_CPU_STORE_STATUS_OK) return status;

    store->catalog_flags = NATIVE_CPU_STORE_CATALOG_FLAGS;
    store->catalog_rows = count;
    store->step = NATIVE_CPU_STORE_STEP_KEY_SEARCH;
    uint32_t lo = 0, hi = count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const uint8_t *match = rows + mid * NATIVE_CPU_STORE_ROW_BYTES;
        int cmp = memcmp(key, match, NATIVE_CPU_STORE_KEY_BYTES);
        if (cmp < 0) hi = mid;
        else if (cmp > 0) lo = mid + 1;
        else {
            store->type_hash = rd_u32(match + 64u);
            store->declared_size = rd_u32(match + 72u) & NATIVE_CPU_STORE_DECLARED_MASK;
            store->kind = rd_u32(match + 120u);
            store->row_flags = rd_u32(match + 124u);
            return validate_row(match, store->expected_sha256, &store->expected_bytes);
        }
    }
    return NATIVE_CPU_STORE_STATUS_NOT_FOUND;
}

static NativeCpuStoreStatus open_member(NativeCpuStore *store)
{
    char path[NATIVE_CPU_STORE_PATH_MAX];
    SceIoStat st;
    SceUID fd;
    int rc;

    if (!build_member_path(path, store->expected_sha256)) {
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }
    memset(&st, 0, sizeof st);
    store->step = NATIVE_CPU_STORE_STEP_MEMBER_STAT;
    rc = sceIoGetstat(path, &st);
    store->last_native_rc = rc;
    if (rc < 0) {
        /* The requested member is not present. The caller still really closes
         * the catalog; only a failing catalog close turns this into IO. */
        return NATIVE_CPU_STORE_STATUS_NOT_FOUND;
    }
    if (!SCE_S_ISREG(st.st_mode) || st.st_size < 0) {
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }
    if ((uint64_t)st.st_size != store->expected_bytes) {
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }

    store->step = NATIVE_CPU_STORE_STEP_MEMBER_OPEN;
    fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    store->last_native_rc = fd;
    if (fd < 0) {
        return NATIVE_CPU_STORE_STATUS_IO;
    }
    store->member_fd = fd;
    store->member_owned = true;
    return NATIVE_CPU_STORE_STATUS_OK;
}

static NativeCpuStoreStatus finalize_locked(NativeCpuStore *store)
{
    uint8_t digest[NATIVE_CPU_STORE_SHA256_BYTES];

    if (store->hash_finalized) {
        return store->terminal_status;
    }
    if (store->current_bytes != store->expected_bytes) {
        return NATIVE_CPU_STORE_STATUS_STATE;
    }
    store->step = NATIVE_CPU_STORE_STEP_HASH_FINAL;
    /* A complete private read-ahead window may be consumed again.
     * Finalize a copy so the hash of that immutable window stays intact. */
    gr_sha256_ctx hash = store->hash;
    gr_sha256_final(&hash, digest);
    store->hash_finalized = true;
    if (memcmp(digest, store->expected_sha256,
               NATIVE_CPU_STORE_SHA256_BYTES) == 0) {
        store->verified = true;
        store->state = NATIVE_CPU_STORE_STATE_VERIFIED;
        store->terminal_status = NATIVE_CPU_STORE_STATUS_OK;
        return NATIVE_CPU_STORE_STATUS_OK;
    }
    store->verified = false;
    store->state = NATIVE_CPU_STORE_STATE_FAILED;
    store->terminal_status = NATIVE_CPU_STORE_STATUS_HASH_MISMATCH;
    return NATIVE_CPU_STORE_STATUS_HASH_MISMATCH;
}

/* Only called with store->busy set and no table lock held: native IO must not
 * run under g_roots_lock. A negative close keeps that owned flag and UID. */
static int close_owned_fds(NativeCpuStore *store)
{
    int first_error = 0;

    if (store->member_owned) {
        int rc;
        store->step = NATIVE_CPU_STORE_STEP_MEMBER_CLOSE;
        rc = sceIoClose(store->member_fd);
        store->last_native_rc = rc;
        if (rc >= 0) {
            store->member_owned = false;
            store->member_fd = -1;
        } else {
            first_error = rc;
        }
    }
    if (store->catalog_owned) {
        int rc;
        store->step = NATIVE_CPU_STORE_STEP_CATALOG_CLOSE;
        rc = sceIoClose(store->catalog_fd);
        store->last_native_rc = rc;
        if (rc >= 0) {
            store->catalog_owned = false;
            store->catalog_fd = -1;
        } else if (first_error == 0) {
            first_error = rc;
        }
    }
    return first_error;
}

/* The table is static, so clearing a slot never frees a pointer a caller may
 * still hold. Only call this after every owned UID closed with rc >= 0. */
static void release_slot_locked(NativeCpuStore *store)
{
    uint8_t *ra = store->ra;
    memset(store, 0, sizeof *store);
    store->catalog_fd = -1;
    store->member_fd = -1;
    store->state = NATIVE_CPU_STORE_STATE_EMPTY;
    store->terminal_status = NATIVE_CPU_STORE_STATUS_NOT_STARTED;
    store->step = NATIVE_CPU_STORE_STEP_NONE;
    if (ra != NULL) free(ra);  /* freed after the memset: the pointer was already copied out */
}

NativeCpuStoreStatus native_cpu_store_open_key(
    const uint8_t key[NATIVE_CPU_STORE_KEY_BYTES], NativeCpuStore **out_store)
{
    NativeCpuStore *store = NULL;
    NativeCpuStoreStatus r;
    int close_rc;
    size_t i;

    if (out_store == NULL) {
        return NATIVE_CPU_STORE_STATUS_INVALID;
    }
    *out_store = NULL;
    if (key == NULL) {
        return NATIVE_CPU_STORE_STATUS_INVALID;
    }

    roots_lock();
    for (i = 0u; i < NATIVE_CPU_STORE_ROOT_SLOTS; i++) {
        if (!g_roots[i].used) {
            store = &g_roots[i];
            break;
        }
    }
    if (store == NULL) {
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_EXHAUSTED;
    }
    memset(store, 0, sizeof *store);
    store->catalog_fd = -1;
    store->member_fd = -1;
    store->used = true;
    store->busy = true;
    store->state = NATIVE_CPU_STORE_STATE_OPENING;
    store->terminal_status = NATIVE_CPU_STORE_STATUS_NOT_STARTED;
    store->step = NATIVE_CPU_STORE_STEP_NONE;
    memcpy(store->source_key, key, NATIVE_CPU_STORE_KEY_BYTES);
    gr_sha256_init(&store->hash);
    roots_unlock();

    r = open_catalog_and_find(store, key);
    if (r == NATIVE_CPU_STORE_STATUS_OK) {
        r = open_member(store);
    }
    if (r == NATIVE_CPU_STORE_STATUS_OK) {
        roots_lock();
        store->snapshot_valid = true;
        store->state = NATIVE_CPU_STORE_STATE_READY;
        store->terminal_status = NATIVE_CPU_STORE_STATUS_OK;
        store->busy = false;
        /* The read-ahead window is an optimization, never a gate: a failed allocation leaves ra NULL
         * and native_cpu_store_read_chunk falls back to the direct per-request pread.  One window per
         * live store (the boot path holds a handful), freed by release_slot_locked. */
        if (store->ra == NULL) {
            store->ra = malloc(store->expected_bytes < 128u * 1024u
                               ? (size_t)store->expected_bytes : 128u * 1024u);
            if (store->ra != NULL) {
                store->ra_off = 0u;
                store->ra_len = 0u;
            }
        }
        *out_store = store;
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_OK;
    }

    store->snapshot_valid = false;
    close_rc = close_owned_fds(store);
    roots_lock();
    if (close_rc < 0) {
        store->state = NATIVE_CPU_STORE_STATE_PENDING_CLOSE;
        store->terminal_status = NATIVE_CPU_STORE_STATUS_IO;
        store->busy = false;
        *out_store = store;
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_IO;
    }
    release_slot_locked(store);
    *out_store = NULL;
    roots_unlock();
    return r;
}

NativeCpuStoreStatus native_cpu_store_get_info(NativeCpuStore *store,
                                               NativeCpuStoreInfo *out_info)
{
    NativeCpuStore *s;

    if (out_info == NULL) {
        return NATIVE_CPU_STORE_STATUS_INVALID;
    }
    memset(out_info, 0, sizeof *out_info);
    out_info->status = NATIVE_CPU_STORE_STATUS_NOT_STARTED;
    out_info->state = NATIVE_CPU_STORE_STATE_EMPTY;
    out_info->step = NATIVE_CPU_STORE_STEP_NONE;
    if (store == NULL) {
        out_info->status = NATIVE_CPU_STORE_STATUS_INVALID;
        return NATIVE_CPU_STORE_STATUS_INVALID;
    }

    roots_lock();
    s = root_lookup_locked(store);
    if (s == NULL) {
        roots_unlock();
        out_info->status = NATIVE_CPU_STORE_STATUS_INVALID;
        return NATIVE_CPU_STORE_STATUS_INVALID;
    }
    if (s->busy) {
        out_info->status = NATIVE_CPU_STORE_STATUS_BUSY;
        out_info->state = NATIVE_CPU_STORE_STATE_BUSY;
        out_info->busy = true;
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_BUSY;
    }
    out_info->status = s->terminal_status;
    out_info->state = s->state;
    out_info->step = s->step;
    memcpy(out_info->source_key, s->source_key,
           NATIVE_CPU_STORE_KEY_BYTES);
    memcpy(out_info->expected_sha256, s->expected_sha256,
           NATIVE_CPU_STORE_SHA256_BYTES);
    out_info->expected_bytes = s->expected_bytes;
    out_info->current_bytes = s->current_bytes;
    out_info->catalog_rows = s->catalog_rows;
    out_info->catalog_flags = s->catalog_flags;
    out_info->kind = s->kind;
    out_info->row_flags = s->row_flags;
    out_info->type_hash = s->type_hash;
    out_info->declared_size = s->declared_size;
    out_info->last_native_rc = s->last_native_rc < 0 ? s->last_native_rc : 0;
    out_info->snapshot_valid = s->snapshot_valid;
    out_info->busy = false;
    out_info->verified = s->verified;
    out_info->hash_finalized = s->hash_finalized;
    roots_unlock();
    return NATIVE_CPU_STORE_STATUS_OK;
}

bool native_cpu_store_rewind_verified_window(NativeCpuStore *store)
{
    roots_lock();
    NativeCpuStore *s = root_lookup_locked(store);
    bool complete = s && !s->busy && s->snapshot_valid && s->member_owned &&
                    s->state == NATIVE_CPU_STORE_STATE_VERIFIED &&
                    s->verified && s->hash_finalized && s->current_bytes == s->expected_bytes &&
                    s->ra && s->ra_off == 0 && s->ra_len == s->expected_bytes;
    if (complete) {
        /* read_chunk will only copy already hashed bytes. Keep the
         * progress and verification status specific to this new pass. */
        s->current_bytes = 0;
        s->state = NATIVE_CPU_STORE_STATE_READY;
        s->verified = s->hash_finalized = false;
    }
    roots_unlock();
    return complete;
}

NativeCpuStoreStatus native_cpu_store_read_chunk(NativeCpuStore *store,
                                                 void *dst, uint32_t capacity,
                                                 uint32_t *out_bytes)
{
    NativeCpuStore *s;
    uint64_t remaining;
    uint64_t start;
    uint32_t want;
    uint32_t done;
    uint8_t *out;
    NativeCpuStoreStatus terminal;
    SceUID fd;
    int last_rc;

    if (out_bytes == NULL) {
        return NATIVE_CPU_STORE_STATUS_INVALID;
    }
    *out_bytes = 0u;
    if (store == NULL || dst == NULL || capacity == 0u) {
        return NATIVE_CPU_STORE_STATUS_INVALID;
    }

    roots_lock();
    s = root_lookup_locked(store);
    if (s == NULL) {
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_INVALID;
    }
    if (s->busy) {
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_BUSY;
    }
    if (!s->snapshot_valid || !s->member_owned) {
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_STATE;
    }
    if (s->state == NATIVE_CPU_STORE_STATE_FAILED) {
        NativeCpuStoreStatus failed = s->terminal_status;
        roots_unlock();
        return failed;
    }
    if (s->state == NATIVE_CPU_STORE_STATE_PENDING_CLOSE) {
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_IO;
    }
    if (s->state != NATIVE_CPU_STORE_STATE_READY &&
        s->state != NATIVE_CPU_STORE_STATE_VERIFIED) {
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_STATE;
    }
    if (s->verified) {
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_OK;
    }
    if (s->current_bytes >= s->expected_bytes) {
        NativeCpuStoreStatus r;
        if (!s->hash_finalized &&
            s->current_bytes == s->expected_bytes) {
            r = finalize_locked(s);
        } else if (s->hash_finalized) {
            r = s->terminal_status;
        } else {
            r = NATIVE_CPU_STORE_STATUS_STATE;
        }
        roots_unlock();
        return r;
    }

    remaining = s->expected_bytes - s->current_bytes;
    want = capacity;
    if ((uint64_t)want > remaining) {
        want = (uint32_t)remaining;
    }
    if (want == 0u) {
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_OK;
    }
    start = s->current_bytes;
    if (start > (uint64_t)INT64_MAX) {
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_FORMAT;
    }
    fd = s->member_fd;
    s->busy = true;
    s->step = NATIVE_CPU_STORE_STEP_MEMBER_READ;
    roots_unlock();

    out = (uint8_t *)dst;
    done = 0u;
    last_rc = 0;
    terminal = NATIVE_CPU_STORE_STATUS_OK;

    /* Read-ahead window: one 128 KiB fill serves many 16 KiB consumer requests from RAM, so the member
     * verification pays ~460 large preads instead of ~3600 small ones.  The bytes are hashed when the
     * window is filled (stream order, the same bytes as before -- only the moment of hashing moves),
     * and current_bytes still advances only by what the caller is served.  A window that could not be
     * allocated keeps the direct per-request pread: the same bytes, the same digest, more syscalls. */
    if (s->ra != NULL) {
        enum { RA_BYTES = 128u * 1024u };
        while (done < want) {
            uint64_t at = start + (uint64_t)done;
            uint32_t left = want - done;
            if (s->ra_off <= at && at < s->ra_off + (uint64_t)s->ra_len) {
                uint64_t have = s->ra_off + (uint64_t)s->ra_len - at;
                uint32_t take = left < have ? left : (uint32_t)have;
                memcpy(out + done, s->ra + (size_t)(at - s->ra_off), (size_t)take);
                done += take;
                continue;
            }
            if (at > (uint64_t)INT64_MAX) {
                terminal = NATIVE_CPU_STORE_STATUS_FORMAT;
                break;
            }
            {
                uint64_t fill = (uint64_t)RA_BYTES;
                uint64_t to_end = s->expected_bytes - at;
                int rc;
                if (fill > to_end) fill = to_end;
                if (fill == 0u) {
                    terminal = NATIVE_CPU_STORE_STATUS_TRUNCATED;
                    break;
                }
                rc = sceIoPread(fd, s->ra, (SceSize)fill, (SceOff)at);
                last_rc = rc;
                if (rc < 0) {
                    terminal = NATIVE_CPU_STORE_STATUS_IO;
                    break;
                }
                if (rc == 0) {
                    terminal = NATIVE_CPU_STORE_STATUS_TRUNCATED;
                    break;
                }
                s->ra_off = at;
                s->ra_len = (uint32_t)rc;
                gr_sha256_update(&s->hash, s->ra, (size_t)rc);
            }
        }
    } else {
        while (done < want) {
            uint64_t at;
            int rc;

            if (start > UINT64_MAX - (uint64_t)done) {
                terminal = NATIVE_CPU_STORE_STATUS_FORMAT;
                break;
            }
            at = start + (uint64_t)done;
            if (at > (uint64_t)INT64_MAX) {
                terminal = NATIVE_CPU_STORE_STATUS_FORMAT;
                break;
            }
            rc = sceIoPread(fd, out + done, (SceSize)(want - done), (SceOff)at);
            last_rc = rc;
            if (rc < 0) {
                terminal = NATIVE_CPU_STORE_STATUS_IO;
                break;
            }
            if (rc == 0) {
                terminal = NATIVE_CPU_STORE_STATUS_TRUNCATED;
                break;
            }
            if ((uint32_t)rc > want - done) {
                terminal = NATIVE_CPU_STORE_STATUS_FORMAT;
                break;
            }
            gr_sha256_update(&s->hash, out + done, (size_t)rc);
            done += (uint32_t)rc;
        }
    }

    roots_lock();
    s->current_bytes += (uint64_t)done;
    s->last_native_rc = last_rc;
    if (terminal != NATIVE_CPU_STORE_STATUS_OK) {
        s->state = NATIVE_CPU_STORE_STATE_FAILED;
        s->terminal_status = terminal;
        s->busy = false;
        *out_bytes = done;
        roots_unlock();
        return terminal;
    }
    if (s->current_bytes == s->expected_bytes) {
        NativeCpuStoreStatus r = finalize_locked(s);
        s->busy = false;
        *out_bytes = done;
        roots_unlock();
        return r;
    }
    s->busy = false;
    *out_bytes = done;
    roots_unlock();
    return NATIVE_CPU_STORE_STATUS_OK;
}

NativeCpuStoreStatus native_cpu_store_close(NativeCpuStore **store)
{
    NativeCpuStore *s;
    int close_rc;

    if (store == NULL || *store == NULL) {
        return NATIVE_CPU_STORE_STATUS_INVALID;
    }
    roots_lock();
    s = root_lookup_locked(*store);
    if (s == NULL) {
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_INVALID;
    }
    if (s->busy) {
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_BUSY;
    }
    s->busy = true;
    roots_unlock();

    close_rc = close_owned_fds(s);

    roots_lock();
    if (close_rc < 0) {
        s->state = NATIVE_CPU_STORE_STATE_PENDING_CLOSE;
        s->terminal_status = NATIVE_CPU_STORE_STATUS_IO;
        s->busy = false;
        roots_unlock();
        return NATIVE_CPU_STORE_STATUS_IO;
    }
    release_slot_locked(s);
    *store = NULL;
    roots_unlock();
    return NATIVE_CPU_STORE_STATUS_OK;
}
