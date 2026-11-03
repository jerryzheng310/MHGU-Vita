/* Portable SHA-256 (FIPS 180-4). Implemented here so the runtime does not
 * depend on a crypto library that the VitaSDK does not ship, and so a host
 * build can be tested against published vectors. */
#ifndef MHXX_SHA256_H
#define MHXX_SHA256_H

#include <stddef.h>
#include <stdint.h>

/* Deliberately dependency free: no OpenSSL/mbedTLS on the Vita target. */

#define GR_SHA256_BYTES 32
#define GR_SHA256_HEX 65 /* 64 hex chars + NUL */

typedef struct {
    uint32_t state[8];
    uint64_t total_bits;
    uint8_t block[64];
    size_t block_len;
} gr_sha256_ctx;

void gr_sha256_init(gr_sha256_ctx *ctx);
void gr_sha256_update(gr_sha256_ctx *ctx, const void *data, size_t len);
void gr_sha256_final(gr_sha256_ctx *ctx, uint8_t out[GR_SHA256_BYTES]);

/* One-shot helper: hex digest (lower case) into out[GR_SHA256_HEX]. */
void gr_sha256_hex_of(const void *data, size_t len, char out[GR_SHA256_HEX]);

/* Case-sensitive compare of a 64-char lower-case hex digest. Returns 1 on match. */
int gr_sha256_hex_equals(const char *a, const char *b);

#endif /* MHXX_SHA256_H */
