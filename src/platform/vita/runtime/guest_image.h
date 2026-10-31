/* Guest image loader: length gate -> full read -> independent SHA-256 compare.
 *
 * Everything here is fail closed.  A file that is missing, shorter than the
 * pinned length, longer than the pinned length, short-read, out of memory, or
 * hashing to something else than the pinned digest never reaches the guest
 * address map.
 */
#ifndef MHXX_GUEST_IMAGE_H
#define MHXX_GUEST_IMAGE_H

#include "asset_io.h"
#include "log.h"
#include "runtime.h"
#include "sha256.h"

#include <stdint.h>

typedef struct {
    const char *label;         /* diagnostic label, e.g. "code"            */
    const char *path;          /* ux0:data/mhxx/<file>                     */
    uint32_t expected_bytes;   /* pinned length, matched exactly            */
    const char *pinned_sha256; /* 64 lower-case hex chars, or NULL (skip)   */
} gr_asset_spec;

typedef struct {
    const gr_asset_spec *spec;
    uint8_t *data;      /* owned; NULL unless loaded                     */
    uint32_t len;       /* bytes actually read into data                 */
    char sha256[GR_SHA256_HEX];
    int length_verified; /* 1 = size matched the pinned length exactly   */
    int hash_verified;   /* 1 = matched pinned digest, 0 = mismatch,
                          * -1 = not computed (no pinned digest)         */
    gr_status status;
} gr_asset;

/* Load and validate one asset. On any non-OK status the asset is released and
 * left in a safe (data == NULL) state, so the caller has one uniform cleanup. */
gr_status gr_asset_load(const gr_asset_source *source, const gr_asset_spec *spec, gr_asset *asset,
                        const gr_log *log);

void gr_asset_release(gr_asset *asset);

#endif /* MHXX_GUEST_IMAGE_H */
