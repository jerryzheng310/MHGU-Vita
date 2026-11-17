#include "sha256.h"

#include <string.h>

/*
 * Portable SHA-256 (FIPS 180-4). Same API, same context layout and the same
 * digests as the straightforward implementation it replaces; the work per
 * 64-byte block is what changed:
 *
 *  1. Whole blocks are compressed straight out of the caller's buffer. The old
 *     version memcpy'd every single block into ctx->block first (one memcpy
 *     call per 64 bytes when hashing a large file), which is pure overhead.
 *
 *  2. The 64 rounds run eight at a time using the "rotating argument names"
 *     formulation, so no register shuffling instructions are emitted, and the
 *     round loop body is large enough to amortise the loop bookkeeping while
 *     still fitting in the register file - a fully unrolled block makes the
 *     compiler spill the chaining variables instead of keeping them live.
 *
 *  3. Ch(e,f,g) is evaluated as g ^ (e & (f ^ g)) instead of
 *     (e & f) ^ (~e & g), which removes one operation per round.
 *
 *  4. The big-endian word load is written as a byte shuffle, which both GCC and
 *     Clang turn into a single unaligned word load plus a byte-reverse
 *     (`rev` on ARMv7, `bswap` on x86) - no per-byte loads and no endianness
 *     check in the source.
 *
 * Everything here is plain C11: no assembly, no intrinsics, no libm, no
 * allocation, no NEON assumption.
 */

static const uint32_t K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

/* Big-endian word load: endian neutral and alignment safe (the compilers
 * recognise the byte shuffle and emit ldr+rev / mov+bswap). */
static uint32_t load_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

#define ROTR32(x, n) (((x) >> (n)) | ((x) << (32u - (n))))

#define CH(x, y, z) ((z) ^ ((x) & ((y) ^ (z))))
#define MAJ(x, y, z) (((x) & (y)) ^ ((x) & (z)) ^ ((y) & (z)))
#define BSIG0(x) (ROTR32((x), 2u) ^ ROTR32((x), 13u) ^ ROTR32((x), 22u))
#define BSIG1(x) (ROTR32((x), 6u) ^ ROTR32((x), 11u) ^ ROTR32((x), 25u))
#define SSIG0(x) (ROTR32((x), 7u) ^ ROTR32((x), 18u) ^ ((x) >> 3u))
#define SSIG1(x) (ROTR32((x), 17u) ^ ROTR32((x), 19u) ^ ((x) >> 10u))

/*
 * One round. The eight chaining variables are passed in their current roles and
 * the macro updates d and h in place, so the caller just rotates the argument
 * names by one position for the next round (eight rounds bring the names back
 * to their original order).
 */
#define ROUND(a, b, c, d, e, f, g, h, i)                                      \
    do {                                                                      \
        uint32_t t1_ = (h) + BSIG1(e) + CH((e), (f), (g)) + K[i] + w[i];       \
        uint32_t t2_ = BSIG0(a) + MAJ((a), (b), (c));                          \
        (d) += t1_;                                                           \
        (h) = t1_ + t2_;                                                      \
    } while (0)

#define ROUNDS8(i)                                                            \
    ROUND(a, b, c, d, e, f, g, h, (i) + 0);                                    \
    ROUND(h, a, b, c, d, e, f, g, (i) + 1);                                    \
    ROUND(g, h, a, b, c, d, e, f, (i) + 2);                                    \
    ROUND(f, g, h, a, b, c, d, e, (i) + 3);                                    \
    ROUND(e, f, g, h, a, b, c, d, (i) + 4);                                    \
    ROUND(d, e, f, g, h, a, b, c, (i) + 5);                                    \
    ROUND(c, d, e, f, g, h, a, b, (i) + 6);                                    \
    ROUND(b, c, d, e, f, g, h, a, (i) + 7)

/*
 * Compress nblocks 64-byte blocks taken directly from data into state.
 * data may be unaligned; it is never written to.
 */
static void compress_n(uint32_t state[8], const uint8_t *data, size_t nblocks)
{
    uint32_t w[64];
    uint32_t a, b, c, d, e, f, g, h;
    int i;

    while (nblocks-- > 0u) {
        for (i = 0; i < 16; ++i) {
            w[i] = load_be32(data + (size_t)i * 4u);
        }
        for (i = 16; i < 64; ++i) {
            w[i] = w[i - 16] + SSIG0(w[i - 15]) + w[i - 7] + SSIG1(w[i - 2]);
        }
        data += 64u;

        a = state[0];
        b = state[1];
        c = state[2];
        d = state[3];
        e = state[4];
        f = state[5];
        g = state[6];
        h = state[7];

        for (i = 0; i < 64; i += 8) {
            ROUNDS8(i);
        }

        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    }
}

static void compress(gr_sha256_ctx *ctx, const uint8_t block[64])
{
    compress_n(ctx->state, block, 1u);
}

void gr_sha256_init(gr_sha256_ctx *ctx)
{
    ctx->state[0] = 0x6a09e667u;
    ctx->state[1] = 0xbb67ae85u;
    ctx->state[2] = 0x3c6ef372u;
    ctx->state[3] = 0xa54ff53au;
    ctx->state[4] = 0x510e527fu;
    ctx->state[5] = 0x9b05688cu;
    ctx->state[6] = 0x1f83d9abu;
    ctx->state[7] = 0x5be0cd19u;
    ctx->total_bits = 0u;
    ctx->block_len = 0u;
}

void gr_sha256_update(gr_sha256_ctx *ctx, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;

    if (len == 0u) {
        return;
    }
    ctx->total_bits += (uint64_t)len * 8u;

    /* Top up the pending partial block first. */
    if (ctx->block_len != 0u) {
        size_t room = 64u - ctx->block_len;
        size_t take = (len < room) ? len : room;

        memcpy(ctx->block + ctx->block_len, p, take);
        ctx->block_len += take;
        p += take;
        len -= take;
        if (ctx->block_len < 64u) {
            return;
        }
        compress(ctx, ctx->block);
        ctx->block_len = 0u;
    }

    /* Bulk of the input: compress whole blocks in place, no staging copy. */
    if (len >= 64u) {
        size_t nblocks = len / 64u;
        size_t consumed = nblocks * 64u;

        compress_n(ctx->state, p, nblocks);
        p += consumed;
        len -= consumed;
    }

    /* Trailing partial block, if any. */
    if (len != 0u) {
        memcpy(ctx->block, p, len);
        ctx->block_len = len;
    }
}

void gr_sha256_final(gr_sha256_ctx *ctx, uint8_t out[GR_SHA256_BYTES])
{
    uint64_t bits = ctx->total_bits;
    size_t i;

    /* Padding: 0x80, then zeros until 56 mod 64, then the 64-bit bit length. */
    ctx->block[ctx->block_len++] = 0x80u;
    if (ctx->block_len > 56u) {
        while (ctx->block_len < 64u) {
            ctx->block[ctx->block_len++] = 0x00u;
        }
        compress(ctx, ctx->block);
        ctx->block_len = 0u;
    }
    while (ctx->block_len < 56u) {
        ctx->block[ctx->block_len++] = 0x00u;
    }
    for (i = 0; i < 8u; ++i) {
        ctx->block[56u + i] = (uint8_t)(bits >> (56u - 8u * i));
    }
    compress(ctx, ctx->block);

    for (i = 0; i < 8u; ++i) {
        out[i * 4u + 0u] = (uint8_t)(ctx->state[i] >> 24);
        out[i * 4u + 1u] = (uint8_t)(ctx->state[i] >> 16);
        out[i * 4u + 2u] = (uint8_t)(ctx->state[i] >> 8);
        out[i * 4u + 3u] = (uint8_t)(ctx->state[i]);
    }
}

void gr_sha256_hex_of(const void *data, size_t len, char out[GR_SHA256_HEX])
{
    static const char hex[] = "0123456789abcdef";
    uint8_t digest[GR_SHA256_BYTES];
    gr_sha256_ctx ctx;
    size_t i;

    gr_sha256_init(&ctx);
    gr_sha256_update(&ctx, data, len);
    gr_sha256_final(&ctx, digest);
    for (i = 0; i < GR_SHA256_BYTES; ++i) {
        out[i * 2u] = hex[(digest[i] >> 4) & 0x0fu];
        out[i * 2u + 1u] = hex[digest[i] & 0x0fu];
    }
    out[64] = '\0';
}

int gr_sha256_hex_equals(const char *a, const char *b)
{
    if (a == NULL || b == NULL) {
        return 0;
    }
    /* Fixed 64-character compare; both strings must be NUL terminated. */
    return strncmp(a, b, 64u) == 0 && a[64] == '\0' && b[64] == '\0';
}
