/* Physical native CPU file provider for the MHGU Vita runtime.
 *
 * ROOT/PROTOCOL
 *   root "ux0:/data/mhxx/data/native/cpu"; catalog "catalog.mrsc":
 *   header 16 bytes little-endian <4sHHII> = "MRSC", version 1, row bytes 128,
 *   row count, flags 1 (STAGED). File size must be exactly 16 + 128*count.
 *   row 128 bytes:
 *     +0..79   exact original 80-byte ARC entry metadata key
 *              (name[64], typeHash u32 at +64, compressedSize u32 at +68,
 *               sizeFlags u32 at +72, payloadOffset u32 at +76)
 *     +80..111 native member SHA-256 (32 bytes)
 *     +112..119 nativeBytes u64 little-endian
 *     +120..123 kind u32 = 1 (LMT_ORIGINAL_CPU_ABI), 2 (SPK_ORIGINAL_CPU_ABI),
 *              3 (GUI_ORIGINAL_CPU_ABI), 4 (GMD_ORIGINAL_CPU_ABI),
 *              5 (GFD_ORIGINAL_CPU_ABI), 6 (GII_ORIGINAL_CPU_ABI),
 *              7 (BOOT_STREAM, pinned set of original loader inputs)
 *     +124..127 row flags u32 = 0
 *   Rows are strictly ascending and unique by raw 80-byte memcmp, and every
 *   kind keeps this MRSC v1 128-byte record and the exact 80-byte original ARC
 *   entry key. The provider accepts per-kind profiles: kind 1 requires
 *   typeHash 0x76820d81 and 1..16 MiB; kind 2 requires typeHash 0x02358e1a and
 *   1..64 MiB; kinds 3/4 require typeHash 0x22948394/0x242bb29a and 1..16 MiB;
 *   kinds 5/6 require typeHash 0x2d462600/0x07f768af and 1..1 MiB each.
 *   Kind 7 requires 1..16 MiB and the SHA-256 of the full ordered subset
 *   of kind 7 rows, including all keys, sizes and content hashes.
 *   Every kind requires row flags 0 and
 *   (sizeFlags & 0x1fffffff) == nativeBytes. Catalog flags 1 is
 *   STAGED CPU data for individual files only: it never means an active index,
 *   RootReady, resource factory completion, GPU data or a complete game.
 *   Kinds 3/4 GUI/GMD and 5/6 GFD/GII are strict-inflated original CPU members
 *   for the original parsers/factory; they are not GPU-ready and imply no host
 *   UI/render path, no rGUIFont/rGUIIconInfo construction, no guest-layout
 *   update and no resource routing.
 *   Members are only <root>/members/<64 lower-case digest hex>.cpu. There is no
 *   guest path, container/image parser or decompression fallback.
 *
 * OWNERSHIP / FAILURE
 *   NativeCpuStore is an opaque host pointer. At most 64 root slots exist (local
 *   policy); a slot is reserved before native open and is not reused while a
 *   root or failed close is retained. Catalog and member SceUIDs have separate
 *   owned flags; UID 0 is valid. Open failure closes every acquired UID. If a
 *   cleanup close fails, *out remains the retained context, status is IO and the
 *   caller must call close again. close succeeds only when every owned close
 *   returned >=0, then clears *out; a negative close keeps the context, the
 *   failed UID and *out. Only an explicit later close retries; there is no
 *   background retry, double close or free while owned. A mutex lock failure is
 *   fatal under the project FATAL policy, leaving the root table untouched.
 *
 * READ
 *   read_chunk Preads at the locked cursor into the caller's native buffer and
 *   hashes only positive bytes actually returned. Positive short reads are
 *   progress (accumulated toward the request); 0 before expectedBytes is
 *   TRUNCATED, not EOF. capacity 0 is INVALID/no-progress. EOF exists only when
 *   currentBytes == expectedBytes. The final digest is computed once; verified
 *   is true only after all expectedBytes and a matching catalog SHA. IO,
 *   TRUNCATED and HASH_MISMATCH are terminal and never complete native data.
 *   close only closes handles; it never claims resource/GPU readiness.
 *   NativeCpuStoreInfo is a copy and contains no UID or host pointer;
 *   get_info returns OK with the snapshot, or BUSY while a native op is pinned.
 */
#ifndef MHGU_VITA_NATIVE_CPU_STORE_H
#define MHGU_VITA_NATIVE_CPU_STORE_H

#include <stdbool.h>
#include <stdint.h>

#define NATIVE_CPU_STORE_KEY_BYTES 80u
#define NATIVE_CPU_STORE_SHA256_BYTES 32u
#define NATIVE_CPU_STORE_ROOT_SLOTS 64u
#define NATIVE_CPU_STORE_MAX_ROWS 16384u
#define NATIVE_CPU_STORE_MAX_MEMBER_BYTES (16u * 1024u * 1024u)
#define NATIVE_CPU_STORE_MAX_SPK_MEMBER_BYTES (64u * 1024u * 1024u)
#define NATIVE_CPU_STORE_MAX_GFD_MEMBER_BYTES (1u * 1024u * 1024u)
#define NATIVE_CPU_STORE_MAX_GII_MEMBER_BYTES (1u * 1024u * 1024u)
#define NATIVE_CPU_STORE_KIND_LMT 1u
#define NATIVE_CPU_STORE_KIND_SPK 2u
#define NATIVE_CPU_STORE_KIND_GUI 3u
#define NATIVE_CPU_STORE_KIND_GMD 4u
#define NATIVE_CPU_STORE_KIND_GFD 5u
#define NATIVE_CPU_STORE_KIND_GII 6u
#define NATIVE_CPU_STORE_KIND_BOOT_STREAM 7u

_Static_assert(NATIVE_CPU_STORE_MAX_MEMBER_BYTES == 16u * 1024u * 1024u,
               "small native member cap (LMT/GUI/GMD) must stay 16 MiB");
_Static_assert(NATIVE_CPU_STORE_MAX_SPK_MEMBER_BYTES == 64u * 1024u * 1024u,
               "SPK native member cap is 64 MiB");

typedef struct NativeCpuStore NativeCpuStore;

typedef enum NativeCpuStoreStatus {
    NATIVE_CPU_STORE_STATUS_NOT_STARTED = 0,
    NATIVE_CPU_STORE_STATUS_OK = 1,
    NATIVE_CPU_STORE_STATUS_INVALID = 2,
    NATIVE_CPU_STORE_STATUS_NOT_FOUND = 3,
    NATIVE_CPU_STORE_STATUS_FORMAT = 4,
    NATIVE_CPU_STORE_STATUS_RANGE = 5,
    NATIVE_CPU_STORE_STATUS_BUSY = 6,
    NATIVE_CPU_STORE_STATUS_IO = 7,
    NATIVE_CPU_STORE_STATUS_TRUNCATED = 8,
    NATIVE_CPU_STORE_STATUS_HASH_MISMATCH = 9,
    NATIVE_CPU_STORE_STATUS_STATE = 10,
    NATIVE_CPU_STORE_STATUS_EXHAUSTED = 11
} NativeCpuStoreStatus;

typedef enum NativeCpuStoreState {
    NATIVE_CPU_STORE_STATE_EMPTY = 0,
    NATIVE_CPU_STORE_STATE_OPENING = 1,
    NATIVE_CPU_STORE_STATE_READY = 2,
    NATIVE_CPU_STORE_STATE_VERIFIED = 3,
    NATIVE_CPU_STORE_STATE_FAILED = 4,
    NATIVE_CPU_STORE_STATE_PENDING_CLOSE = 5,
    NATIVE_CPU_STORE_STATE_BUSY = 6
} NativeCpuStoreState;

typedef enum NativeCpuStoreStep {
    NATIVE_CPU_STORE_STEP_NONE = 0,
    NATIVE_CPU_STORE_STEP_CATALOG_STAT = 1,
    NATIVE_CPU_STORE_STEP_CATALOG_OPEN = 2,
    NATIVE_CPU_STORE_STEP_CATALOG_HEADER = 3,
    NATIVE_CPU_STORE_STEP_CATALOG_ROW = 4,
    NATIVE_CPU_STORE_STEP_KEY_SEARCH = 5,
    NATIVE_CPU_STORE_STEP_MEMBER_STAT = 6,
    NATIVE_CPU_STORE_STEP_MEMBER_OPEN = 7,
    NATIVE_CPU_STORE_STEP_MEMBER_READ = 8,
    NATIVE_CPU_STORE_STEP_HASH_FINAL = 9,
    NATIVE_CPU_STORE_STEP_CATALOG_CLOSE = 10,
    NATIVE_CPU_STORE_STEP_MEMBER_CLOSE = 11
} NativeCpuStoreStep;

typedef struct NativeCpuStoreInfo {
    NativeCpuStoreStatus status;
    NativeCpuStoreState state;
    NativeCpuStoreStep step;
    uint8_t source_key[NATIVE_CPU_STORE_KEY_BYTES];
    uint8_t expected_sha256[NATIVE_CPU_STORE_SHA256_BYTES];
    uint64_t expected_bytes;
    uint64_t current_bytes;
    uint32_t catalog_rows;
    uint32_t catalog_flags;
    uint32_t kind;
    uint32_t row_flags;
    uint32_t type_hash;
    uint32_t declared_size;
    /* negative SDK error, or 0 for nonnegative; no Open UID/positive byte counts exported */
    int32_t last_native_rc;
    bool snapshot_valid;
    bool busy;
    bool verified;
    bool hash_finalized;
} NativeCpuStoreInfo;

NativeCpuStoreStatus native_cpu_store_open_key(
    const uint8_t key[NATIVE_CPU_STORE_KEY_BYTES], NativeCpuStore **out_store);

NativeCpuStoreStatus native_cpu_store_get_info(NativeCpuStore *store,
                                               NativeCpuStoreInfo *out_info);

NativeCpuStoreStatus native_cpu_store_read_chunk(NativeCpuStore *store, void *dst,
                                                 uint32_t capacity,
                                                 uint32_t *out_bytes);

/* Reuse only an entire SHA-verified member held in this handle's private
 * buffer. Returns false without changing any state if unavailable. */
bool native_cpu_store_rewind_verified_window(NativeCpuStore *store);

NativeCpuStoreStatus native_cpu_store_close(NativeCpuStore **store);

#endif /* MHGU_VITA_NATIVE_CPU_STORE_H */
