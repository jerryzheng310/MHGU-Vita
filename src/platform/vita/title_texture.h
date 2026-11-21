/* title_texture -- one staged original title TEX at the real GXM boundary.
 *
 * The offline producer is tools/mhxx/stage_title_textures.py.  It reads only the
 * real warning_eng.arc and title_eng.arc, strict-inflates each TEX, converts
 * level 0 to GXM order, and writes one file named
 * <sha256(exact 80-byte raw ARC entry key)>.ttx.  This module reads that file
 * with real sceIo; it never reads an ARC/ROMFS image, parses GUI data, draws,
 * presents, restores NVN, changes an original game object or calls anything
 * active.
 *
 * File layout (little endian, 144-byte header, then the payload):
 *
 *   +0x00  4s   b'TTX\0'
 *   +0x04  u32  version = 1
 *   +0x08  80s  exact raw ARC entry key (name[64], typeHash, compressedSize,
 *               sizeFlags, payloadOffset)
 *   +0x58  u32  width
 *   +0x5c  u32  height
 *   +0x60  u32  format (0 BC1, 1 BC3, 2 RGBA8)
 *   +0x64  u32  level0_bytes  converted GXM-swizzled level-0 length
 *   +0x68  u32  source_mips   original TEX mip count
 *   +0x6c  u32  payload_bytes must equal level0_bytes; nothing follows it
 *   +0x70  32s  SHA-256(payload)
 *   =0x90
 *
 * Only level 0 is present.  source_mips > 1 (the three real RGBA8
 * HD_dl00_HQ/HD_dl01_HQ/HD_dl02_HQ sheets, 11/11/9 levels) means this object is
 * mip0-only: it is not a complete mip chain and must not be called complete or
 * active.  source_mips == 1 is that texture's complete chain.
 *
 * Load checks the name derived from the caller's key, the expected probe
 * metadata (dimensions/format/source_mips/payload_bytes/SHA-256), header
 * magic/version, the exact key, format and power-of-two dimensions, the exact
 * payload length the dimensions demand, and SHA-256(payload), all before
 * mapping or initializing GXM.  The payload is copied into a 256 KiB-rounded
 * USER_CDRAM_RW block, mapped READ, and bound with sceGxmTextureInitSwizzled
 * (BC1 UBC1_ABGR, BC3 UBC3_ABGR, RGBA8 A8B8G8R8 == U8U8U8U8_ABGR, the same
 * format the existing gxm_menu/gxm_scene ABGR paths use).  This layer issues no
 * draw or present.
 *
 * Probe performs the same pre-GXM validation with no GXM call and no CDRAM
 * block: the key's raw ARC type hash must be TEX (0x241f5deb), the header key
 * must match, the whole file must be exactly header + payload_bytes, and
 * SHA-256(payload) is scanned through a fixed 4 KiB sceIo buffer.  It fills
 * TitleTextureInfo, including the verified payload SHA-256, only on
 * TITLE_TEXTURE_OK; failure returns its real status.  It never rebuilds or
 * substitutes a TEX on the host.
 *
 * OWNERSHIP:
 *   - Initialize TitleTexture with {0}; load sets uid to -1.
 *   - Success sets uid_owned/mapped and a valid texture descriptor.  The caller
 *     owns both resources.
 *   - Failure after allocation/mapping retains uid_owned/mapped in *out; the
 *     loader never frees a block it has already acquired.  The caller must call
 *     title_texture_release later (after the GPU-finish rule below).
 *   - title_texture_release is legal only after the caller's real sceGxmFinish
 *     and after no draw/present references this texture.  gpu_finished is that
 *     caller contract; false leaves every owner field untouched and returns
 *     TITLE_TEXTURE_STATE.  A failed unmap keeps mapped+uid; a failed free keeps
 *     uid.  A later release retries only what remains.
 */
#ifndef MHGU_VITA_TITLE_TEXTURE_H
#define MHGU_VITA_TITLE_TEXTURE_H

#include <psp2/gxm.h>
#include <psp2/types.h>

#include <stdbool.h>
#include <stdint.h>

#define TITLE_TEXTURE_KEY_BYTES 80u
#define TITLE_TEXTURE_SHA_BYTES 32u
#define TITLE_TEXTURE_HEADER_BYTES 144u
#define TITLE_TEXTURE_MAX_PAYLOAD_BYTES (32u * 1024u * 1024u)
#define TITLE_TEXTURE_MAX_DIM 4096u
#define TITLE_TEXTURE_CDRAM_ALIGN 0x40000u
#define TITLE_TEXTURE_FORMAT_BC1 0u
#define TITLE_TEXTURE_FORMAT_BC3 1u
#define TITLE_TEXTURE_FORMAT_RGBA8 2u
#define TITLE_TEXTURE_TYPE_TEX 0x241f5debu /* raw ARC entry type hash for TEX */
#define TITLE_TEXTURE_ROOT "ux0:/data/mhxx/data/native/title"

typedef enum TitleTextureStatus {
    TITLE_TEXTURE_OK = 0,
    TITLE_TEXTURE_INVALID = 1,
    TITLE_TEXTURE_IO = 2,
    TITLE_TEXTURE_FORMAT = 3,
    TITLE_TEXTURE_KEY = 4,
    TITLE_TEXTURE_HASH = 5,
    TITLE_TEXTURE_ALLOC = 6,
    TITLE_TEXTURE_GXM = 7,
    TITLE_TEXTURE_TRUNCATED = 8,
    TITLE_TEXTURE_STATE = 9
} TitleTextureStatus;

typedef struct TitleTextureInfo {
    uint32_t width;
    uint32_t height;
    uint32_t format;             /* TITLE_TEXTURE_FORMAT_* */
    uint32_t source_mips;
    uint32_t payload_bytes;
    uint8_t sha256[TITLE_TEXTURE_SHA_BYTES]; /* verified SHA-256(payload) */
} TitleTextureInfo;

typedef struct TitleTexture {
    SceUID uid;                  /* owned block, -1 while none */
    void *base;                  /* owned block base */
    SceSize block_bytes;         /* 256 KiB-rounded CDRAM allocation */
    bool uid_owned;
    bool mapped;
    bool mip0_only;              /* source_mips > 1: not a complete chain */
    uint32_t width;
    uint32_t height;
    uint32_t format;             /* TITLE_TEXTURE_FORMAT_* */
    uint32_t level0_bytes;       /* converted level-0 length */
    uint32_t payload_bytes;      /* file payload length, == level0_bytes */
    uint32_t source_mips;
    uint8_t key[TITLE_TEXTURE_KEY_BYTES];
    uint8_t sha256[TITLE_TEXTURE_SHA_BYTES];
    SceGxmTexture texture;
} TitleTexture;

/* Lazy load is called only by title_texture_binding, with the complete probe
 * metadata it saved at associate time.  expected must describe one complete
 * single-level texture (source_mips == 1) and its verified payload SHA.  After
 * reading the TTX header from the same fd and before any CDRAM allocation, the
 * loader rejects a key whose raw ARC type is not TEX and any header whose
 * dimensions/format/source_mips/payload_bytes/SHA differ from expected.  It
 * still hashes the payload itself; probe metadata never replaces that check.
 * root/<sha256(key)>.ttx is opened with real sceIo.  native_error receives the
 * real negative SceIo/SceKernel/sceGxm rc for IO/ALLOC/GXM failures and 0
 * otherwise (NULL is allowed). */
TitleTextureStatus title_texture_load(const char *root,
                                      const uint8_t key[TITLE_TEXTURE_KEY_BYTES],
                                      const TitleTextureInfo *expected,
                                      TitleTexture *out, int *native_error);

/* Verify root/<sha256(key)>.ttx without GXM or a CDRAM allocation.  The key
 * must carry raw ARC type 0x241f5deb, the header key must match, the file must
 * be exactly header + payload, and SHA-256(payload) must match.  info is
 * zeroed on every failure; native_error receives the real negative SceIo rc
 * for IO/close failures and 0 otherwise (NULL is allowed). */
TitleTextureStatus title_texture_probe(const char *root,
                                      const uint8_t key[TITLE_TEXTURE_KEY_BYTES],
                                      TitleTextureInfo *info, int *native_error);

/* Call only after the caller's real GPU finish.  false is refused without
 * touching any owner. */
TitleTextureStatus title_texture_release(TitleTexture *texture, bool gpu_finished,
                                         int *native_error);

#endif /* MHGU_VITA_TITLE_TEXTURE_H */
