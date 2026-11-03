#include "guest_image.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

static void asset_reset(gr_asset *asset, const gr_asset_spec *spec)
{
    asset->spec = spec;
    asset->data = NULL;
    asset->len = 0u;
    asset->sha256[0] = '\0';
    asset->length_verified = 0;
    asset->hash_verified = -1;
    asset->status = GR_OK;
}

void gr_asset_release(gr_asset *asset)
{
    if (asset == NULL) {
        return;
    }
    free(asset->data);
    asset->data = NULL;
    asset->len = 0u;
}

gr_status gr_asset_load(const gr_asset_source *source, const gr_asset_spec *spec, gr_asset *asset,
                        const gr_log *log)
{
    uint32_t size = 0u;
    uint32_t got = 0u;
    gr_status status;

    if (source == NULL || spec == NULL || asset == NULL || source->probe == NULL ||
        source->read_full == NULL) {
        return GR_E_INVALID_ARG;
    }
    asset_reset(asset, spec);

    status = source->probe(source->ctx, spec->path, &size);
    if (status != GR_OK) {
        gr_log_emit(log, "%s: missing or unreadable: %s", spec->label, spec->path);
        asset->status = status;
        return status;
    }
    gr_log_emit(log, "%s: present, size=%lu expected=%lu", spec->label, (unsigned long)size,
                (unsigned long)spec->expected_bytes);

    /* Exact-length gate: a short file is truncated, a long file is overlarge.
     * Both are rejected rather than "clamped" so a wrong input can never be
     * silently executed. */
    if (size < spec->expected_bytes) {
        gr_log_emit(log, "%s: REJECT truncated (%lu < %lu)", spec->label, (unsigned long)size,
                    (unsigned long)spec->expected_bytes);
        asset->status = GR_E_ASSET_TRUNCATED;
        return GR_E_ASSET_TRUNCATED;
    }
    if (size > spec->expected_bytes) {
        gr_log_emit(log, "%s: REJECT overlarge (%lu > %lu)", spec->label, (unsigned long)size,
                    (unsigned long)spec->expected_bytes);
        asset->status = GR_E_ASSET_OVERLARGE;
        return GR_E_ASSET_OVERLARGE;
    }

    asset->data = (uint8_t *)malloc((size_t)spec->expected_bytes);
    if (asset->data == NULL) {
        gr_log_emit(log, "%s: REJECT out of memory (%lu bytes)", spec->label,
                    (unsigned long)spec->expected_bytes);
        asset->status = GR_E_OUT_OF_MEMORY;
        return GR_E_OUT_OF_MEMORY;
    }

    status = source->read_full(source->ctx, spec->path, asset->data, spec->expected_bytes, &got);
    asset->len = got;
    if (status != GR_OK) {
        gr_log_emit(log, "%s: REJECT read failed (%s after %lu bytes)", spec->label,
                    gr_status_name(status), (unsigned long)got);
        gr_asset_release(asset);
        asset->status = status;
        return status;
    }
    if (got != spec->expected_bytes) {
        /* The file changed size between probe and read: treat as truncation. */
        gr_log_emit(log, "%s: REJECT short read (%lu of %lu)", spec->label, (unsigned long)got,
                    (unsigned long)spec->expected_bytes);
        gr_asset_release(asset);
        asset->status = GR_E_ASSET_TRUNCATED;
        return GR_E_ASSET_TRUNCATED;
    }
    asset->length_verified = 1;
    gr_log_emit(log, "%s: length verified, %lu bytes", spec->label, (unsigned long)got);

    if (spec->pinned_sha256 == NULL) {
        gr_log_emit(log, "%s: hash NOT checked (no pinned digest)", spec->label);
        asset->status = GR_OK;
        return GR_OK;
    }

    gr_sha256_hex_of(asset->data, (size_t)asset->len, asset->sha256);
    gr_log_emit(log, "%s: sha256=%s", spec->label, asset->sha256);
    if (!gr_sha256_hex_equals(asset->sha256, spec->pinned_sha256)) {
        gr_log_emit(log, "%s: REJECT hash mismatch (pinned=%s)", spec->label, spec->pinned_sha256);
        asset->hash_verified = 0;
        gr_asset_release(asset);
        asset->status = GR_E_HASH_MISMATCH;
        return GR_E_HASH_MISMATCH;
    }
    asset->hash_verified = 1;
    gr_log_emit(log, "%s: hash verified against pinned digest", spec->label);
    asset->status = GR_OK;
    return GR_OK;
}
