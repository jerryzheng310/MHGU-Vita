/* Offline movie resource-key catalog -- real sceIo implementation.
 * See movie_catalog.h for the format and ownership contract. */
#include "movie_catalog.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>

#include <stdlib.h>
#include <string.h>

typedef struct MovieCatalogEntry {
    char key[MOVIE_CATALOG_KEY_BYTES];
    char dir[MOVIE_CATALOG_DIR_BYTES];
} MovieCatalogEntry;

/* The on-disk record is exactly key[64] + dir[96]. */
typedef char movie_catalog_entry_size_check[
    (sizeof(MovieCatalogEntry) == MOVIE_CATALOG_RECORD_BYTES) ? 1 : -1];

struct MovieCatalog {
    int ready;
    SceUID fd;
    int fd_open;
    char *root;
    size_t root_len;
    MovieCatalogEntry *entries;
    uint32_t count;
};

static MovieCatalogResult set_result(MovieCatalogStatus *status,
                                     MovieCatalogResult result,
                                     int native_error, uint32_t bytes_read)
{
    if (status != NULL) {
        status->result = result;
        status->native_error = native_error;
        status->bytes_read = bytes_read;
    }
    return result;
}

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int join_path(char *dst, size_t cap, const char *root,
                     const char *name)
{
    size_t used = 0;
    size_t index = 0;

    if (dst == NULL || root == NULL || name == NULL || cap == 0u) {
        return 0;
    }
    while (root[used] != '\0') {
        if (used + 1u >= cap) {
            return 0;
        }
        dst[used] = root[used];
        used++;
    }
    if (used == 0u || dst[used - 1u] != '/') {
        if (used + 1u >= cap) {
            return 0;
        }
        dst[used] = '/';
        used++;
    }
    while (name[index] != '\0') {
        if (used + 1u >= cap) {
            return 0;
        }
        dst[used] = name[index];
        used++;
        index++;
    }
    dst[used] = '\0';
    return 1;
}

static int field_nul(const char *field, size_t cap, size_t *out_len)
{
    size_t index = 0;
    size_t tail;

    while (index < cap && field[index] != '\0') {
        index++;
    }
    if (index == cap) {
        return 0;
    }
    for (tail = index + 1u; tail < cap; tail++) {
        if (field[tail] != '\0') {
            return 0;
        }
    }
    if (out_len != NULL) {
        *out_len = index;
    }
    return 1;
}

static int key_char(unsigned char value)
{
    return (value >= (unsigned char)'a' && value <= (unsigned char)'z') ||
           (value >= (unsigned char)'A' && value <= (unsigned char)'Z') ||
           (value >= (unsigned char)'0' && value <= (unsigned char)'9') ||
           value == (unsigned char)'.' ||
           value == (unsigned char)'_' ||
           value == (unsigned char)'-';
}

static int lower_hex(unsigned char value)
{
    return (value >= (unsigned char)'0' && value <= (unsigned char)'9') ||
           (value >= (unsigned char)'a' && value <= (unsigned char)'f');
}

static int canonical_key_bytes(const char *key, size_t len,
                               size_t *out_len)
{
    const size_t prefix_len = sizeof(MOVIE_CATALOG_KEY_PREFIX) - 1u;
    const char *name;
    size_t name_len;
    size_t index;

    if (key == NULL || len < prefix_len + 5u ||
        len >= MOVIE_CATALOG_KEY_BYTES) {
        return 0;
    }
    if (memcmp(key, MOVIE_CATALOG_KEY_PREFIX, prefix_len) != 0) {
        return 0;
    }
    name = key + prefix_len;
    name_len = len - prefix_len;
    if (name[0] == '.') {
        return 0;
    }
    if (memcmp(name + name_len - 4u, ".mp4", 4u) != 0) {
        return 0;
    }
    for (index = 0; index < name_len; index++) {
        if (!key_char((unsigned char)name[index])) {
            return 0;
        }
    }
    if (out_len != NULL) {
        *out_len = len;
    }
    return 1;
}

static int canonical_key(const char *key, size_t *out_len)
{
    if (key == NULL) {
        return 0;
    }
    return canonical_key_bytes(key, strlen(key), out_len);
}

static int dir_valid_bytes(const char *dir, size_t len)
{
    const size_t prefix_len = sizeof(MOVIE_CATALOG_DIR_PREFIX) - 1u;
    size_t index;

    if (dir == NULL || len != MOVIE_CATALOG_DIR_VALUE_BYTES) {
        return 0;
    }
    if (memcmp(dir, MOVIE_CATALOG_DIR_PREFIX, prefix_len) != 0) {
        return 0;
    }
    for (index = prefix_len; index < len; index++) {
        if (!lower_hex((unsigned char)dir[index])) {
            return 0;
        }
    }
    return 1;
}

static int key_cmp(const char *left, size_t left_len,
                   const char *right, size_t right_len)
{
    size_t common = (left_len < right_len) ? left_len : right_len;
    int result = memcmp(left, right, common);

    if (result != 0) {
        return result;
    }
    if (left_len < right_len) {
        return -1;
    }
    if (left_len > right_len) {
        return 1;
    }
    return 0;
}

static MovieCatalogResult pread_exact(SceUID fd, void *dst, size_t size,
                                      uint64_t offset, int *native_error,
                                      uint32_t *bytes_read)
{
    int rc;

    if (native_error != NULL) {
        *native_error = 0;
    }
    if (bytes_read != NULL) {
        *bytes_read = 0;
    }
    if (size > (size_t)UINT32_MAX || offset > (uint64_t)INT64_MAX) {
        return MOVIE_CATALOG_FORMAT;
    }
    rc = sceIoPread(fd, dst, (SceSize)size, (SceOff)offset);
    if (rc < 0) {
        if (native_error != NULL) {
            *native_error = rc;
        }
        return MOVIE_CATALOG_NATIVE_IO;
    }
    if (bytes_read != NULL) {
        *bytes_read = (uint32_t)rc;
    }
    if ((size_t)rc != size) {
        return MOVIE_CATALOG_NATIVE_IO;
    }
    return MOVIE_CATALOG_OK;
}

static MovieCatalogResult open_fail(MovieCatalog **out_catalog,
                                    MovieCatalog *catalog,
                                    MovieCatalogResult failure,
                                    int native_error, uint32_t bytes_read,
                                    MovieCatalogStatus *status)
{
    MovieCatalogStatus close_status;
    MovieCatalogResult close_result;

    close_status.result = MOVIE_CATALOG_STATE;
    close_status.native_error = 0;
    close_status.bytes_read = 0;
    close_result = movie_catalog_close(&catalog, &close_status);
    if (close_result == MOVIE_CATALOG_OK) {
        *out_catalog = NULL;
        return set_result(status, failure, native_error, bytes_read);
    }
    *out_catalog = catalog;
    return set_result(status, MOVIE_CATALOG_NATIVE_IO,
                      close_status.native_error, bytes_read);
}

MovieCatalogResult movie_catalog_open(const char *root,
                                      MovieCatalog **out_catalog,
                                      MovieCatalogStatus *status)
{
    MovieCatalog *catalog = NULL;
    MovieCatalogResult failure = MOVIE_CATALOG_FORMAT;
    MovieCatalogResult result;
    uint8_t header[MOVIE_CATALOG_HEADER_BYTES];
    char path[MOVIE_CATALOG_PATH_MAX];
    SceIoStat st;
    uint64_t file_size;
    uint64_t expected;
    uint32_t count;
    uint32_t record_bytes;
    uint32_t index;
    size_t root_len;
    int native_error = 0;
    uint32_t bytes_read = 0;
    int rc;

    if (status != NULL) {
        status->result = MOVIE_CATALOG_STATE;
        status->native_error = 0;
        status->bytes_read = 0;
    }
    if (out_catalog == NULL) {
        return MOVIE_CATALOG_STATE;
    }
    if (*out_catalog != NULL) {
        return set_result(status, MOVIE_CATALOG_STATE, 0, 0);
    }
    *out_catalog = NULL;
    if (root == NULL || root[0] == '\0') {
        return set_result(status, MOVIE_CATALOG_STATE, 0, 0);
    }

    root_len = strlen(root);
    if (root_len > (size_t)MOVIE_CATALOG_PATH_MAX -
                   (size_t)(1u + MOVIE_CATALOG_DIR_VALUE_BYTES + 1u)) {
        return set_result(status, MOVIE_CATALOG_FORMAT, 0, 0);
    }

    catalog = (MovieCatalog *)calloc(1u, sizeof *catalog);
    if (catalog == NULL) {
        return set_result(status, MOVIE_CATALOG_ALLOC, 0, 0);
    }
    catalog->fd = -1;
    catalog->root_len = root_len;
    catalog->root = (char *)malloc(root_len + 1u);
    if (catalog->root == NULL) {
        failure = MOVIE_CATALOG_ALLOC;
        goto fail;
    }
    memcpy(catalog->root, root, root_len + 1u);

    if (!join_path(path, sizeof path, catalog->root, "catalog.bin")) {
        failure = MOVIE_CATALOG_FORMAT;
        goto fail;
    }
    memset(&st, 0, sizeof st);
    rc = sceIoGetstat(path, &st);
    if (rc < 0) {
        native_error = rc;
        failure = MOVIE_CATALOG_NATIVE_IO;
        goto fail;
    }
    if (!SCE_S_ISREG(st.st_mode) || st.st_size < 0) {
        failure = MOVIE_CATALOG_FORMAT;
        goto fail;
    }
    file_size = (uint64_t)st.st_size;
    if (file_size < (uint64_t)MOVIE_CATALOG_HEADER_BYTES) {
        failure = MOVIE_CATALOG_FORMAT;
        goto fail;
    }

    catalog->fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (catalog->fd < 0) {
        native_error = (int)catalog->fd;
        failure = MOVIE_CATALOG_NATIVE_IO;
        goto fail;
    }
    catalog->fd_open = 1;

    result = pread_exact(catalog->fd, header, sizeof header, 0u,
                         &native_error, &bytes_read);
    if (result != MOVIE_CATALOG_OK) {
        failure = result;
        goto fail;
    }
    bytes_read = 0;

    if (memcmp(header, MOVIE_CATALOG_MAGIC, 4u) != 0 ||
        rd_u16(header + 4) != (uint16_t)MOVIE_CATALOG_VERSION ||
        rd_u16(header + 6) != (uint16_t)MOVIE_CATALOG_HEADER_BYTES) {
        failure = MOVIE_CATALOG_FORMAT;
        goto fail;
    }
    count = rd_u32(header + 8);
    record_bytes = rd_u32(header + 12);
    if (count < MOVIE_CATALOG_MIN_ENTRIES ||
        count > MOVIE_CATALOG_MAX_ENTRIES) {
        failure = MOVIE_CATALOG_FORMAT;
        goto fail;
    }
    if (record_bytes != MOVIE_CATALOG_RECORD_BYTES) {
        failure = MOVIE_CATALOG_FORMAT;
        goto fail;
    }
    expected = (uint64_t)MOVIE_CATALOG_HEADER_BYTES +
               (uint64_t)count * (uint64_t)MOVIE_CATALOG_RECORD_BYTES;
    if (file_size != expected) {
        failure = MOVIE_CATALOG_FORMAT;
        goto fail;
    }

    catalog->entries = (MovieCatalogEntry *)calloc(
        (size_t)count, sizeof *catalog->entries);
    if (catalog->entries == NULL) {
        failure = MOVIE_CATALOG_ALLOC;
        goto fail;
    }
    result = pread_exact(catalog->fd, catalog->entries,
                         (size_t)count * sizeof *catalog->entries,
                         (uint64_t)MOVIE_CATALOG_HEADER_BYTES,
                         &native_error, &bytes_read);
    if (result != MOVIE_CATALOG_OK) {
        failure = result;
        goto fail;
    }
    bytes_read = 0;

    for (index = 0; index < count; index++) {
        MovieCatalogEntry *entry = &catalog->entries[index];
        size_t key_len = 0;
        size_t dir_len = 0;

        if (!field_nul(entry->key, MOVIE_CATALOG_KEY_BYTES, &key_len) ||
            !field_nul(entry->dir, MOVIE_CATALOG_DIR_BYTES, &dir_len) ||
            !canonical_key_bytes(entry->key, key_len, NULL) ||
            !dir_valid_bytes(entry->dir, dir_len)) {
            failure = MOVIE_CATALOG_FORMAT;
            goto fail;
        }
        if (index > 0u) {
            MovieCatalogEntry *previous = &catalog->entries[index - 1u];
            size_t previous_len = strlen(previous->key);
            if (key_cmp(previous->key, previous_len,
                        entry->key, key_len) >= 0) {
                failure = MOVIE_CATALOG_FORMAT;
                goto fail;
            }
        }
    }

    catalog->count = count;
    catalog->ready = 1;
    *out_catalog = catalog;
    return set_result(status, MOVIE_CATALOG_OK, 0, 0);

fail:
    return open_fail(out_catalog, catalog, failure, native_error,
                     bytes_read, status);
}

MovieCatalogResult movie_catalog_info_count(const MovieCatalog *catalog,
                                            uint32_t *out_count,
                                            MovieCatalogStatus *status)
{
    if (status != NULL) {
        status->result = MOVIE_CATALOG_STATE;
        status->native_error = 0;
        status->bytes_read = 0;
    }
    if (catalog == NULL || !catalog->ready || out_count == NULL) {
        return set_result(status, MOVIE_CATALOG_STATE, 0, 0);
    }
    *out_count = catalog->count;
    return set_result(status, MOVIE_CATALOG_OK, 0, 0);
}

MovieCatalogResult movie_catalog_lookup(const MovieCatalog *catalog,
                                        const char *key,
                                        char *out_directory,
                                        uint32_t capacity,
                                        MovieCatalogStatus *status)
{
    const char *canonical;
    size_t key_len = 0;
    size_t root_len;
    size_t dir_len;
    size_t needed;
    uint32_t low;
    uint32_t high;
    uint32_t count;
    uint32_t mid;
    size_t cursor;

    if (status != NULL) {
        status->result = MOVIE_CATALOG_STATE;
        status->native_error = 0;
        status->bytes_read = 0;
    }
    if (catalog == NULL || !catalog->ready) {
        return set_result(status, MOVIE_CATALOG_STATE, 0, 0);
    }
    if (out_directory == NULL) {
        return set_result(status, MOVIE_CATALOG_STATE, 0, 0);
    }
    if (key == NULL) {
        return set_result(status, MOVIE_CATALOG_STATE, 0, 0);
    }

    canonical = key;
    if (strncmp(key, "app:/", 5u) == 0) {
        canonical = key + 5;
    } else if (key[0] == '/') {
        if (key[1] == '/') {
            return set_result(status, MOVIE_CATALOG_FORMAT, 0, 0);
        }
        canonical = key + 1;
    }
    if (!canonical_key(canonical, &key_len)) {
        return set_result(status, MOVIE_CATALOG_FORMAT, 0, 0);
    }

    count = catalog->count;
    low = 0;
    high = count;
    while (low < high) {
        const MovieCatalogEntry *entry;
        size_t entry_len;
        int order;

        mid = low + (high - low) / 2u;
        entry = &catalog->entries[mid];
        entry_len = strlen(entry->key);
        order = key_cmp(canonical, key_len, entry->key, entry_len);
        if (order == 0) {
            root_len = catalog->root_len;
            dir_len = strlen(entry->dir);
            needed = root_len +
                     ((root_len > 0u && catalog->root[root_len - 1u] == '/')
                          ? 0u : 1u) +
                     dir_len + 1u;
            if (needed > (size_t)MOVIE_CATALOG_PATH_MAX) {
                return set_result(status, MOVIE_CATALOG_FORMAT, 0, 0);
            }
            if ((size_t)capacity < needed) {
                return set_result(status, MOVIE_CATALOG_RANGE, 0, 0);
            }
            memcpy(out_directory, catalog->root, root_len);
            cursor = root_len;
            if (root_len == 0u ||
                catalog->root[root_len - 1u] != '/') {
                out_directory[cursor] = '/';
                cursor++;
            }
            memcpy(out_directory + cursor, entry->dir, dir_len);
            cursor += dir_len;
            out_directory[cursor] = '\0';
            return set_result(status, MOVIE_CATALOG_OK, 0, 0);
        }
        if (order < 0) {
            high = mid;
        } else {
            low = mid + 1u;
        }
    }
    return set_result(status, MOVIE_CATALOG_NOT_FOUND, 0, 0);
}

MovieCatalogResult movie_catalog_close(MovieCatalog **catalog,
                                       MovieCatalogStatus *status)
{
    MovieCatalog *current;
    int rc;

    if (status != NULL) {
        status->result = MOVIE_CATALOG_STATE;
        status->native_error = 0;
        status->bytes_read = 0;
    }
    if (catalog == NULL || *catalog == NULL) {
        return set_result(status, MOVIE_CATALOG_STATE, 0, 0);
    }
    current = *catalog;
    current->ready = 0;

    if (current->fd_open) {
        rc = sceIoClose(current->fd);
        if (rc < 0) {
            return set_result(status, MOVIE_CATALOG_NATIVE_IO, rc, 0);
        }
        current->fd_open = 0;
        current->fd = -1;
    }

    free(current->root);
    free(current->entries);
    free(current);
    *catalog = NULL;
    return set_result(status, MOVIE_CATALOG_OK, 0, 0);
}
