/* Real sceIo reader + 256 KiB CDRAM GXM descriptor -- see title_texture.h. */
#include "title_texture.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/sysmem.h>

#include <string.h>

#include "../../runtime/sha256.h"

#define TITLE_TEXTURE_PATH_MAX 192u
#define TITLE_TEXTURE_READ_CHUNK 0x10000u
#define TITLE_TEXTURE_PROBE_CHUNK 0x1000u /* fixed stack scan, no CDRAM block */
#define TITLE_TEXTURE_KEY_TYPE_OFF 0x40u /* typeHash in the raw 80-byte ARC key */
#define TITLE_TEXTURE_OFF_MAGIC 0x00u
#define TITLE_TEXTURE_OFF_VERSION 0x04u
#define TITLE_TEXTURE_OFF_KEY 0x08u
#define TITLE_TEXTURE_OFF_WIDTH 0x58u
#define TITLE_TEXTURE_OFF_HEIGHT 0x5cu
#define TITLE_TEXTURE_OFF_FORMAT 0x60u
#define TITLE_TEXTURE_OFF_LEVEL0 0x64u
#define TITLE_TEXTURE_OFF_MIPS 0x68u
#define TITLE_TEXTURE_OFF_PAYLOAD 0x6cu
#define TITLE_TEXTURE_OFF_SHA 0x70u
#define TITLE_TEXTURE_MAGIC 0x00585454u /* b'TTX\0' little endian */

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static bool build_path(char out[TITLE_TEXTURE_PATH_MAX], const char *root,
                       const uint8_t key[TITLE_TEXTURE_KEY_BYTES])
{
    char hex[GR_SHA256_HEX];
    size_t used = strlen(root);

    if (used == 0u || used + 1u + 64u + 4u + 1u > TITLE_TEXTURE_PATH_MAX) {
        return false;
    }
    memcpy(out, root, used);
    if (out[used - 1u] != '/') {
        out[used++] = '/';
    }
    gr_sha256_hex_of(key, TITLE_TEXTURE_KEY_BYTES, hex);
    memcpy(out + used, hex, 64u);
    used += 64u;
    memcpy(out + used, ".ttx", 5u);
    return true;
}

/* The exact byte count the dimensions demand in the GXM-swizzled level 0.
 * Dimensions are the TEX one-hot powers of two; BC needs whole 4x4 blocks. */
static bool expected_bytes(uint32_t width, uint32_t height, uint32_t format,
                           uint32_t *out_bytes)
{
    uint64_t bytes;

    if (width == 0u || height == 0u ||
        width > TITLE_TEXTURE_MAX_DIM || height > TITLE_TEXTURE_MAX_DIM ||
        (width & (width - 1u)) != 0u || (height & (height - 1u)) != 0u) {
        return false;
    }
    if (format == TITLE_TEXTURE_FORMAT_RGBA8) {
        bytes = (uint64_t)width * (uint64_t)height * 4u;
    } else if (format == TITLE_TEXTURE_FORMAT_BC1 ||
               format == TITLE_TEXTURE_FORMAT_BC3) {
        if ((width & 3u) != 0u || (height & 3u) != 0u) {
            return false;
        }
        bytes = (uint64_t)(width / 4u) * (uint64_t)(height / 4u) *
                (format == TITLE_TEXTURE_FORMAT_BC1 ? 8u : 16u);
    } else {
        return false;
    }
    if (bytes == 0u || bytes > TITLE_TEXTURE_MAX_PAYLOAD_BYTES) {
        return false;
    }
    *out_bytes = (uint32_t)bytes;
    return true;
}

/* v2 whole chain: square RGBA8 2^n, every stored level down to 1x1, GXM
 * swizzled levels tightly concatenated.  All arithmetic is 64-bit and the
 * whole chain is capped by the same payload bound as v1. */
static bool rgba8_chain_bytes(uint32_t width, uint32_t height, uint32_t mips,
                              uint64_t *out_bytes)
{
    uint64_t total = 0u;
    uint32_t dim;
    uint32_t levels = 1u;

    if (width == 0u || height == 0u || width != height ||
        width > TITLE_TEXTURE_MAX_DIM ||
        (width & (width - 1u)) != 0u) {
        return false;
    }
    if (mips < 1u || mips > TITLE_TEXTURE_MAX_MIPS) {
        return false;
    }
    for (dim = width; dim > 1u; dim >>= 1) {
        levels++;
    }
    if (levels != mips) {
        return false; /* not complete to 1x1 */
    }
    for (dim = width; dim > 0u; dim >>= 1) {
        total += (uint64_t)dim * (uint64_t)dim * 4u;
        if (total > TITLE_TEXTURE_MAX_PAYLOAD_BYTES) {
            return false;
        }
    }
    if (total == 0u) {
        return false;
    }
    *out_bytes = total;
    return true;
}

bool title_texture_info_complete_chain(const TitleTextureInfo *info)
{
    uint32_t level0;
    uint64_t chain;

    if (info == NULL) {
        return false;
    }
    if (info->version == TITLE_TEXTURE_VERSION_V1) {
        if (info->source_mips != 1u) {
            return false; /* historical mip0-only record: never downgraded */
        }
        if (!expected_bytes(info->width, info->height, info->format, &level0)) {
            return false;
        }
        return info->level0_bytes == level0 && info->payload_bytes == level0;
    }
    if (info->version == TITLE_TEXTURE_VERSION_V2) {
        if (info->format != TITLE_TEXTURE_FORMAT_RGBA8) {
            return false;
        }
        if (!rgba8_chain_bytes(info->width, info->height, info->source_mips,
                               &chain)) {
            return false;
        }
        return (uint64_t)info->level0_bytes ==
                   (uint64_t)info->width * (uint64_t)info->height * 4u &&
               (uint64_t)info->payload_bytes == chain;
    }
    return false;
}

static SceGxmTextureFormat gxm_format(uint32_t format)
{
    if (format == TITLE_TEXTURE_FORMAT_BC1) {
        return SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR;
    }
    if (format == TITLE_TEXTURE_FORMAT_BC3) {
        return SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR;
    }
    return SCE_GXM_TEXTURE_FORMAT_A8B8G8R8; /* == U8U8U8U8_ABGR */
}

static TitleTextureStatus read_exact(SceUID fd, void *dst, uint32_t bytes,
                                     uint64_t offset, int *native_error)
{
    uint8_t *out = (uint8_t *)dst;
    uint32_t done = 0u;

    while (done < bytes) {
        int rc = sceIoPread(fd, out + done, (SceSize)(bytes - done),
                            (SceOff)(offset + done));
        if (rc < 0) {
            if (native_error != NULL) {
                *native_error = rc;
            }
            return TITLE_TEXTURE_IO;
        }
        if (rc == 0) {
            return TITLE_TEXTURE_TRUNCATED;
        }
        done += (uint32_t)rc;
    }
    return TITLE_TEXTURE_OK;
}

static TitleTextureStatus parse_header(const uint8_t *header,
                                       const uint8_t key[TITLE_TEXTURE_KEY_BYTES],
                                       TitleTexture *out)
{
    uint32_t version = rd_u32(header + TITLE_TEXTURE_OFF_VERSION);
    uint32_t level0 = 0u;
    uint64_t chain = 0u;

    if (rd_u32(header + TITLE_TEXTURE_OFF_MAGIC) != TITLE_TEXTURE_MAGIC ||
        (version != TITLE_TEXTURE_VERSION_V1 &&
         version != TITLE_TEXTURE_VERSION_V2)) {
        return TITLE_TEXTURE_FORMAT;
    }
    if (memcmp(header + TITLE_TEXTURE_OFF_KEY, key, TITLE_TEXTURE_KEY_BYTES) != 0) {
        return TITLE_TEXTURE_KEY;
    }
    out->version = version;
    out->width = rd_u32(header + TITLE_TEXTURE_OFF_WIDTH);
    out->height = rd_u32(header + TITLE_TEXTURE_OFF_HEIGHT);
    out->format = rd_u32(header + TITLE_TEXTURE_OFF_FORMAT);
    out->level0_bytes = rd_u32(header + TITLE_TEXTURE_OFF_LEVEL0);
    out->source_mips = rd_u32(header + TITLE_TEXTURE_OFF_MIPS);
    out->payload_bytes = rd_u32(header + TITLE_TEXTURE_OFF_PAYLOAD);
    memcpy(out->key, header + TITLE_TEXTURE_OFF_KEY, TITLE_TEXTURE_KEY_BYTES);
    memcpy(out->sha256, header + TITLE_TEXTURE_OFF_SHA, TITLE_TEXTURE_SHA_BYTES);

    if (version == TITLE_TEXTURE_VERSION_V1) {
        /* Historical v1: only level 0 is stored.  source_mips > 1 is a real
         * mip0-only record, not a complete chain; never reinterpret it. */
        if (!expected_bytes(out->width, out->height, out->format, &level0) ||
            out->source_mips < 1u ||
            out->source_mips > TITLE_TEXTURE_MAX_SOURCE_MIPS ||
            out->level0_bytes != level0 || out->payload_bytes != level0) {
            return TITLE_TEXTURE_FORMAT;
        }
        out->mip0_only = out->source_mips > 1u;
        return TITLE_TEXTURE_OK;
    }

    /* v2: square RGBA8 2^n, every level through 1x1, exact whole-chain
     * lengths.  A v2 record that is not complete is malformed, not a mip0
     * file, and is refused outright. */
    if (out->format != TITLE_TEXTURE_FORMAT_RGBA8 ||
        !rgba8_chain_bytes(out->width, out->height, out->source_mips, &chain) ||
        (uint64_t)out->level0_bytes !=
            (uint64_t)out->width * (uint64_t)out->height * 4u ||
        (uint64_t)out->payload_bytes != chain) {
        return TITLE_TEXTURE_FORMAT;
    }
    out->mip0_only = false;
    return TITLE_TEXTURE_OK;
}

TitleTextureStatus title_texture_load(const char *root,
                                      const uint8_t key[TITLE_TEXTURE_KEY_BYTES],
                                      const TitleTextureInfo *expected,
                                      TitleTexture *out, int *native_error)
{
    char path[TITLE_TEXTURE_PATH_MAX];
    uint8_t header[TITLE_TEXTURE_HEADER_BYTES];
    uint8_t expected_key[TITLE_TEXTURE_KEY_BYTES];
    uint8_t digest[TITLE_TEXTURE_SHA_BYTES];
    SceKernelAllocMemBlockOpt opt;
    SceIoStat st;
    TitleTextureStatus status;
    gr_sha256_ctx hash;
    SceUID fd = (SceUID)-1;
    SceUID uid;
    void *base = NULL;
    SceSize block_bytes;
    TitleTextureInfo want;
    uint64_t rounded;
    uint32_t done = 0u;
    int rc;

    if (native_error != NULL) {
        *native_error = 0;
    }
    if (root == NULL || key == NULL || expected == NULL || out == NULL ||
        root[0] == '\0') {
        return TITLE_TEXTURE_INVALID;
    }
    /* expected is the probe's complete metadata.  Copy it before clearing
     * *out; only a complete v1 single-level or v2 whole-chain record may pass.
     * A v1 source_mips > 1 record is mip0-only and is refused here, never
     * downgraded or reinterpreted as v2. */
    want = *expected;
    if (!title_texture_info_complete_chain(&want)) {
        return TITLE_TEXTURE_INVALID;
    }
    if (out->uid_owned || out->mapped) {
        return TITLE_TEXTURE_STATE; /* release the previous owner first */
    }
    /* Copy the key before clearing *out: the caller may pass out->key itself. */
    memcpy(expected_key, key, TITLE_TEXTURE_KEY_BYTES);
    memset(out, 0, sizeof *out);
    out->uid = (SceUID)-1;
    if (!build_path(path, root, expected_key)) {
        return TITLE_TEXTURE_INVALID;
    }

    memset(&st, 0, sizeof st);
    rc = sceIoGetstat(path, &st);
    if (rc < 0) {
        if (native_error != NULL) {
            *native_error = rc;
        }
        return TITLE_TEXTURE_IO;
    }
    if (!SCE_S_ISREG(st.st_mode) || st.st_size < (SceOff)TITLE_TEXTURE_HEADER_BYTES) {
        return TITLE_TEXTURE_FORMAT;
    }
    fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) {
        if (native_error != NULL) {
            *native_error = fd;
        }
        return TITLE_TEXTURE_IO;
    }
    status = read_exact(fd, header, TITLE_TEXTURE_HEADER_BYTES, 0u, native_error);
    if (status != TITLE_TEXTURE_OK) {
        goto done;
    }
    status = parse_header(header, expected_key, out);
    if (status != TITLE_TEXTURE_OK) {
        goto done;
    }
    if ((uint64_t)st.st_size !=
        (uint64_t)TITLE_TEXTURE_HEADER_BYTES + (uint64_t)out->payload_bytes) {
        status = TITLE_TEXTURE_FORMAT;
        goto done;
    }
    /* Same fd, parsed header, before any CDRAM allocation: the file must be
     * the exact probed TEX and every one of its metadata fields must still
     * match the complete-chain identity. */
    if (rd_u32(expected_key + TITLE_TEXTURE_KEY_TYPE_OFF) != TITLE_TEXTURE_TYPE_TEX) {
        status = TITLE_TEXTURE_KEY;
        goto done;
    }
    if (out->version != want.version ||
        out->width != want.width || out->height != want.height ||
        out->format != want.format ||
        out->source_mips != want.source_mips ||
        out->level0_bytes != want.level0_bytes ||
        out->payload_bytes != want.payload_bytes) {
        status = TITLE_TEXTURE_FORMAT;
        goto done;
    }
    if (memcmp(out->sha256, want.sha256, TITLE_TEXTURE_SHA_BYTES) != 0) {
        status = TITLE_TEXTURE_HASH;
        goto done;
    }

    /* The 256 KiB rounding covers the whole chain, in 64 bits, before the
     * SceSize cast.  The payload cap above bounds it well below 2^32. */
    rounded = ((uint64_t)out->payload_bytes +
               (uint64_t)(TITLE_TEXTURE_CDRAM_ALIGN - 1u)) &
              ~(uint64_t)(TITLE_TEXTURE_CDRAM_ALIGN - 1u);
    if (rounded == 0u || rounded > 0xffffffffu) {
        status = TITLE_TEXTURE_FORMAT;
        goto done;
    }
    block_bytes = (SceSize)rounded;
    memset(&opt, 0, sizeof opt);
    opt.size = (SceSize)sizeof opt;
    uid = sceKernelAllocMemBlock("mhgu_title_tex",
                                 SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                                 block_bytes, &opt);
    if (uid < 0) {
        if (native_error != NULL) {
            *native_error = uid;
        }
        status = TITLE_TEXTURE_ALLOC;
        goto done;
    }
    out->uid = uid;
    out->uid_owned = true;
    out->block_bytes = block_bytes;
    rc = sceKernelGetMemBlockBase(uid, &base);
    if (rc < 0 || base == NULL) {
        if (native_error != NULL && rc < 0) {
            *native_error = rc;
        }
        status = TITLE_TEXTURE_ALLOC;
        goto done;
    }
    out->base = base;

    gr_sha256_init(&hash);
    while (done < out->payload_bytes) {
        uint32_t chunk = out->payload_bytes - done;
        if (chunk > TITLE_TEXTURE_READ_CHUNK) {
            chunk = TITLE_TEXTURE_READ_CHUNK;
        }
        rc = sceIoPread(fd, (uint8_t *)base + done, (SceSize)chunk,
                        (SceOff)((uint64_t)TITLE_TEXTURE_HEADER_BYTES + done));
        if (rc < 0) {
            if (native_error != NULL) {
                *native_error = rc;
            }
            status = TITLE_TEXTURE_IO;
            goto done;
        }
        if (rc == 0) {
            status = TITLE_TEXTURE_TRUNCATED;
            goto done;
        }
        gr_sha256_update(&hash, (const uint8_t *)base + done, (size_t)rc);
        done += (uint32_t)rc;
    }
    gr_sha256_final(&hash, digest);
    if (memcmp(digest, out->sha256, TITLE_TEXTURE_SHA_BYTES) != 0) {
        status = TITLE_TEXTURE_HASH;
        goto done;
    }

    rc = sceGxmMapMemory(base, block_bytes, SCE_GXM_MEMORY_ATTRIB_READ);
    if (rc < 0) {
        if (native_error != NULL) {
            *native_error = rc;
        }
        status = TITLE_TEXTURE_GXM;
        goto done;
    }
    out->mapped = true;
    memset(&out->texture, 0, sizeof out->texture);
    /* mipCount is a level count: v2 passes source_mips (complete chain),
     * v1 passes 1.  mip0-only v1 never reaches this point. */
    rc = sceGxmTextureInitSwizzled(&out->texture, base, gxm_format(out->format),
                                   out->width, out->height,
                                   out->version == TITLE_TEXTURE_VERSION_V2
                                       ? out->source_mips
                                       : 1u);
    if (rc < 0) {
        if (native_error != NULL) {
            *native_error = rc;
        }
        status = TITLE_TEXTURE_GXM;
        goto done;
    }
    status = TITLE_TEXTURE_OK;

done:
    rc = sceIoClose(fd);
    if (status == TITLE_TEXTURE_OK && rc < 0) {
        if (native_error != NULL) {
            *native_error = rc;
        }
        status = TITLE_TEXTURE_IO;
    }
    return status;
}

/* No GXM call, no CDRAM block: only this frame's fixed header/chunk buffers. */
TitleTextureStatus title_texture_probe(const char *root,
                                      const uint8_t key[TITLE_TEXTURE_KEY_BYTES],
                                      TitleTextureInfo *info, int *native_error)
{
    char path[TITLE_TEXTURE_PATH_MAX];
    uint8_t header[TITLE_TEXTURE_HEADER_BYTES];
    uint8_t expected_key[TITLE_TEXTURE_KEY_BYTES];
    uint8_t chunk[TITLE_TEXTURE_PROBE_CHUNK];
    uint8_t digest[TITLE_TEXTURE_SHA_BYTES];
    TitleTexture scratch; /* parse_header scratch only; never mapped or initialized */
    TitleTextureStatus status;
    gr_sha256_ctx hash;
    SceIoStat st;
    SceUID fd = (SceUID)-1;
    uint32_t done = 0u;
    int rc;

    if (native_error != NULL) {
        *native_error = 0;
    }
    if (info == NULL) {
        return TITLE_TEXTURE_INVALID;
    }
    /* Copy before clearing info: the caller may overlap info with key. */
    if (key != NULL) {
        memcpy(expected_key, key, TITLE_TEXTURE_KEY_BYTES);
    }
    memset(info, 0, sizeof *info);
    if (root == NULL || key == NULL || root[0] == '\0') {
        return TITLE_TEXTURE_INVALID;
    }
    if (!build_path(path, root, expected_key)) {
        return TITLE_TEXTURE_INVALID;
    }

    memset(&st, 0, sizeof st);
    rc = sceIoGetstat(path, &st);
    if (rc < 0) {
        if (native_error != NULL) {
            *native_error = rc;
        }
        return TITLE_TEXTURE_IO;
    }
    if (!SCE_S_ISREG(st.st_mode) || st.st_size < (SceOff)TITLE_TEXTURE_HEADER_BYTES) {
        return TITLE_TEXTURE_FORMAT;
    }
    fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) {
        if (native_error != NULL) {
            *native_error = fd;
        }
        return TITLE_TEXTURE_IO;
    }
    memset(&scratch, 0, sizeof scratch);
    scratch.uid = (SceUID)-1;
    status = read_exact(fd, header, TITLE_TEXTURE_HEADER_BYTES, 0u, native_error);
    if (status != TITLE_TEXTURE_OK) {
        goto done;
    }
    status = parse_header(header, expected_key, &scratch);
    if (status != TITLE_TEXTURE_OK) {
        goto done;
    }
    if (rd_u32(expected_key + TITLE_TEXTURE_KEY_TYPE_OFF) != TITLE_TEXTURE_TYPE_TEX) {
        status = TITLE_TEXTURE_KEY;
        goto done;
    }
    if ((uint64_t)st.st_size !=
        (uint64_t)TITLE_TEXTURE_HEADER_BYTES + (uint64_t)scratch.payload_bytes) {
        status = TITLE_TEXTURE_FORMAT;
        goto done;
    }

    gr_sha256_init(&hash);
    while (done < scratch.payload_bytes) {
        uint32_t bytes = scratch.payload_bytes - done;
        if (bytes > TITLE_TEXTURE_PROBE_CHUNK) {
            bytes = TITLE_TEXTURE_PROBE_CHUNK;
        }
        status = read_exact(fd, chunk, bytes,
                            (uint64_t)TITLE_TEXTURE_HEADER_BYTES + done,
                            native_error);
        if (status != TITLE_TEXTURE_OK) {
            goto done;
        }
        gr_sha256_update(&hash, chunk, (size_t)bytes);
        done += bytes;
    }
    gr_sha256_final(&hash, digest);
    if (memcmp(digest, scratch.sha256, TITLE_TEXTURE_SHA_BYTES) != 0) {
        status = TITLE_TEXTURE_HASH;
        goto done;
    }

    status = TITLE_TEXTURE_OK;

done:
    rc = sceIoClose(fd);
    if (rc < 0) {
        if (native_error != NULL && *native_error == 0) {
            *native_error = rc;
        }
        if (status == TITLE_TEXTURE_OK) {
            status = TITLE_TEXTURE_IO;
        }
    }
    if (status == TITLE_TEXTURE_OK) {
        info->version = scratch.version;
        info->width = scratch.width;
        info->height = scratch.height;
        info->format = scratch.format;
        info->source_mips = scratch.source_mips;
        info->level0_bytes = scratch.level0_bytes;
        info->payload_bytes = scratch.payload_bytes;
        memcpy(info->sha256, scratch.sha256, TITLE_TEXTURE_SHA_BYTES);
    }
    return status;
}

TitleTextureStatus title_texture_release(TitleTexture *texture, bool gpu_finished,
                                         int *native_error)
{
    int rc;

    if (native_error != NULL) {
        *native_error = 0;
    }
    if (texture == NULL) {
        return TITLE_TEXTURE_INVALID;
    }
    if (!texture->uid_owned && !texture->mapped) {
        memset(texture, 0, sizeof *texture);
        texture->uid = (SceUID)-1;
        return TITLE_TEXTURE_OK;
    }
    if (!gpu_finished) {
        return TITLE_TEXTURE_STATE; /* caller has not finished the real GPU */
    }
    if (texture->mapped && (!texture->uid_owned || texture->base == NULL)) {
        return TITLE_TEXTURE_STATE;
    }
    if (texture->mapped) {
        rc = sceGxmUnmapMemory(texture->base);
        if (rc < 0) {
            if (native_error != NULL) {
                *native_error = rc;
            }
            return TITLE_TEXTURE_GXM; /* keep mapped + uid for retry */
        }
        texture->mapped = false;
    }
    if (texture->uid_owned) {
        rc = sceKernelFreeMemBlock(texture->uid);
        if (rc < 0) {
            if (native_error != NULL) {
                *native_error = rc;
            }
            return TITLE_TEXTURE_ALLOC; /* keep uid for retry */
        }
        texture->uid_owned = false;
    }
    memset(texture, 0, sizeof *texture);
    texture->uid = (SceUID)-1;
    return TITLE_TEXTURE_OK;
}
