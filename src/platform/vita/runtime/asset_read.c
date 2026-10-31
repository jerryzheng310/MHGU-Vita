#include "asset_read.h"

#include <stddef.h>

gr_status gr_read_exact(gr_byte_reader *reader, uint8_t *dst, uint32_t len, uint32_t *got)
{
    uint32_t total = 0u;
    uint8_t probe = 0u;
    int n;

    if (got != NULL) {
        *got = 0u;
    }
    if (reader == NULL || reader->read == NULL || dst == NULL || len == 0u) {
        return GR_E_INVALID_ARG;
    }

    while (total < len) {
        n = reader->read(reader->ctx, dst + total, len - total);
        if (n < 0) {
            if (got != NULL) {
                *got = total;
            }
            return GR_E_ASSET_IO;
        }
        if (n == 0) {
            /* EOF before the expected length: the file is short. */
            if (got != NULL) {
                *got = total;
            }
            return GR_E_ASSET_TRUNCATED;
        }
        total += (uint32_t)n;
    }

    /* Exactly len bytes are in hand. Now prove the input really ends here, on
     * this same reader (i.e. the same open descriptor on the device). */
    n = reader->read(reader->ctx, &probe, 1u);
    if (got != NULL) {
        *got = total;
    }
    if (n < 0) {
        return GR_E_ASSET_IO;
    }
    if (n > 0) {
        return GR_E_ASSET_OVERLARGE;
    }
    return GR_OK;
}

static int scripted_read(void *ctx, uint8_t *dst, uint32_t len)
{
    gr_scripted_reader *script = (gr_scripted_reader *)ctx;
    uint32_t want;
    uint32_t i;

    if (script == NULL) {
        return -1;
    }
    if (script->error_at >= 0 && script->calls == script->error_at) {
        script->calls += 1;
        return -1;
    }
    script->calls += 1;
    if (script->remaining == 0u) {
        return 0;
    }
    want = script->remaining;
    if (want > len) {
        want = len;
    }
    if (script->chunk != 0u && want > script->chunk) {
        want = script->chunk;
    }
    for (i = 0; i < want; ++i) {
        dst[i] = (uint8_t)(0x10u + i);
    }
    script->remaining -= want;
    return (int)want;
}

void gr_byte_reader_scripted(gr_byte_reader *reader, gr_scripted_reader *script)
{
    if (reader == NULL) {
        return;
    }
    reader->ctx = script;
    reader->read = scripted_read;
}
