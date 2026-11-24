/* title_font_atlas -- the runtime GXM side of the rGUIFont dynamic font atlas.

 * WHAT THIS IS.  The original paging blit (0xd82704, caller LR 0xda1e14) copies one
 * resident font_festa page into a dynamic atlas the rGUIFont object builds for itself
 * ([font+0x78][slot], constructed by 0xd0804c(0x210,0x10) plus 0xd09098 with count = 1 /
 * src = 0 -- the same pixel-less low ABI this project's single-level seam uses).  The last
 * step of that blit is the NVN upload: commit (0xd82974 / 0xd82be8) reaches
 * 0xd0ad48 nvnTextureWriteTexels(low+0x3c, low+0x1f8 view, low+0x1fc region) and
 * 0xd0ad68 nvnTextureFlushTexels.  This module is the native answer to that upload: it
 * reads the atlas low's own linear CPU staging, moves those bytes into GXM swizzled order
 * in owned CDRAM, builds the real SceGxmTexture descriptor, and registers
 * guest_low -> (descriptor, info) BEFORE returning, so the glyph draws that follow in the
 * same original pass (the font update runs before glyph draw) can resolve the atlas by the
 * low they will sample.
 *
 * WHAT THIS IS NOT.  It is not title_texture_binding and it does not touch it: the TTX
 * single-level associate/acquire/release/collect semantics are unchanged, no TTX key, file
 * or SHA is involved, and no entry here was produced by the reviewed factory seam.  These
 * bytes are runtime-produced by the game, so there is no payload hash to state and none is
 * invented.  It renders nothing, decodes no glyph, binds no texture to a draw, and claims
 * no visual acceptance: it makes the atlas samplable in principle and proves the binding
 * exists.  Nothing here reads guest memory either -- see TitleFontAtlasIo.
 *
 * IDENTITY AND TRUST.  guest_low is the 32-bit AArch32 low record, never a host pointer.
 * The caller (src/aot/hle/nvn.c) owns every guest read and must have proved, before
 * calling publish: [low] == 0x19914a8 (the low vptr), texture == low + 0x40,
 * [low+0x3c] == [low+0x34] == texture (0xd08b74/0xd08bb0/0xd08bb4 write both fields with
 * the same NVNtexture address, and the consumer 0xdc21bc reads low+0x34, so the surface
 * this module uploads is the surface the game samples), the region is exactly level 0 of
 * this texture's own full extent, the low's format field is the RGBA8 code, and the
 * staging span is readable for width*height*4 bytes.  publish re-checks only what it owns:
 * non-zero arguments, the dimension limits, and a square power-of-two shape -- GXM
 * swizzled textures need it (tools/mhxx/tex_gxm.py block_grid) -- and refuses everything
 * else.  A refusal never changes an existing entry and never leaks a block.
 *
 * LAYOUT.  The staging row stride is width*4: that is the pitch the original map helper
 * hands out for an uncompressed format (0xd0ab54, one stride per texel row) and the pitch
 * the game's own row memcpy used to fill this buffer (0xd82ad4 / 0xd82b0c write out[0] with
 * that stride), which is also the proof the staging really is linear and not GOB layout.
 * The destination is one GXM-swizzled level 0: the Morton/band permutation of
 * tools/mhxx/tex_gxm.py block_index() applied with a 1x1-texel block of 4 bytes, so the
 * block size, the byte count and the format are the RGBA8 case of the same formula the
 * offline packer uses for its RGBA8 sheets.  sceGxmTextureInitSwizzled with mipCount = 1:
 * the atlas low is a single-level object (count = 1 at 0xd09098) and no mip of it exists.
 *
 * LIFECYCLE.  One entry per guest_low, at most TITLE_FONT_ATLAS_MAX live.  CDRAM is
 * allocated per atlas in 256 KiB granules.  A re-publish allocates the new generation
 * first; the previous one becomes the entry's single retired generation and is freed ONLY
 * by title_font_atlas_collect(true), i.e. after the caller's real GPU finish -- the same
 * contract title_texture_binding_release/collect are driven under from the frame owner
 * (src/aot/hle/title_movie_present.c).  A second re-publish while a retired generation is
 * still waiting is refused (FULL) rather than leaking or freeing live memory, so the
 * upload can simply be retried after the next finish.  With no frame owner calling collect
 * nothing is ever freed: entries and their blocks are retained for the process, which is
 * the documented outcome, not a leak this module hides.  A failed map or InitSwizzled frees
 * the never-published new block (or unmaps then frees it) and leaves the old generation
 * registered, so a failed upload can never unmap a surface a draw may still be sampling --
 * and a block that was never published is by definition referenced by no submitted command,
 * which is why releasing it needs no finish.  collect with no proven finish frees nothing
 * and returns OK; it never reports a failure the caller did not cause.
 */
#ifndef MHGU_VITA_TITLE_FONT_ATLAS_H
#define MHGU_VITA_TITLE_FONT_ATLAS_H

#include <psp2/gxm.h>

#include <stdbool.h>
#include <stdint.h>

/* Ten resident font_festa pages exist (docs/formats/title-font-resident.md); one entry per
 * atlas low is enough, and a table that is full is a counted refusal, never an eviction. */
#define TITLE_FONT_ATLAS_MAX 10u
/* Level-0 cap: 1024x1024 RGBA8 = 4 MiB, the page size the resident census proved.  Anything
 * larger is refused instead of allocating an unbounded CDRAM block. */
#define TITLE_FONT_ATLAS_MAX_DIM 1024u
#define TITLE_FONT_ATLAS_MAX_LEVEL0 (1024u * 1024u * 4u)
/* Same numbering as TITLE_TEXTURE_FORMAT_RGBA8, so a later consumer can compare the two
 * tables with one enum; it is NOT the NVN/low format code (the low's RGBA8 code is 0x7). */
#define TITLE_FONT_ATLAS_FORMAT_RGBA8 2u
#define TITLE_FONT_ATLAS_CDRAM_ALIGN 0x40000u

typedef enum TitleFontAtlasStatus {
    TITLE_FONT_ATLAS_OK = 0,
    TITLE_FONT_ATLAS_INVALID = 1,     /* a NULL/zero argument the caller must have checked */
    TITLE_FONT_ATLAS_UNSUPPORTED = 2, /* not a square power-of-two RGBA8 level 0 in range */
    TITLE_FONT_ATLAS_FULL = 3,        /* no free entry, or the retired generation still waits */
    TITLE_FONT_ATLAS_ROW = 4,         /* the caller's row reader failed mid-copy */
    TITLE_FONT_ATLAS_ALLOC = 5,       /* real AllocMemBlock / GetMemBlockBase / Free rc */
    TITLE_FONT_ATLAS_GXM = 6,         /* real MapMemory / InitSwizzled / UnmapMemory rc */
    TITLE_FONT_ATLAS_RETAINED = 7,    /* collect refused; the block stays owned for a retry */
    TITLE_FONT_ATLAS_LOCK = 8         /* real pthread rc */
} TitleFontAtlasStatus;

typedef struct TitleFontAtlasResult {
    TitleFontAtlasStatus status;
    int native_error; /* real SceKernel/sceGxm/pthread rc; 0 for a local refusal */
} TitleFontAtlasResult;

/* The dynamic identity a later glyph draw needs.  There is deliberately no SHA and no key:
 * these bytes come from the running game, not from a verified TTX file. */
typedef struct TitleFontAtlasInfo {
    uint32_t format;       /* TITLE_FONT_ATLAS_FORMAT_RGBA8 */
    uint32_t width;
    uint32_t height;
    uint32_t level0_bytes; /* width*height*4, the GXM-swizzled byte count in CDRAM */
    uint32_t generation;   /* nonzero, per low: +1 for each accepted publish */
    uint64_t revision;     /* monotonic across the table, never reused */
} TitleFontAtlasInfo;

typedef struct TitleFontAtlasBinding {
    uint32_t guest_low;             /* the low whose +0x34/+0x3c name the sampled surface */
    TitleFontAtlasInfo info;
    const SceGxmTexture *texture;   /* borrowed; stable while this generation is live */
} TitleFontAtlasBinding;

/* The caller's guest window.  read copies exactly `bytes` from a guest address the caller
 * already proved readable; it is called once per source row, on the caller's thread, with
 * this module's lock held, and must not re-enter this module.  This module never reads
 * guest memory by itself, so it stays testable without an AOT bridge. */
typedef struct TitleFontAtlasIo {
    bool (*read)(uint32_t guest, void *dst, uint32_t bytes);
} TitleFontAtlasIo;

/* Exact counters, read by the caller's log/report only. */
typedef struct TitleFontAtlasStats {
    uint32_t publish_ok;
    uint32_t publish_refused;
    uint32_t lookup_hit;
    uint32_t lookup_miss;
    uint32_t retire_ok;
    uint32_t retire_retained;
} TitleFontAtlasStats;

/* Publish one atlas generation.  src_guest/src_bytes are the low's linear staging (the
 * caller proved [low+0x18] ? [low+0x18] : [low+0x1c4] and src_bytes >= width*height*4);
 * the row stride is width*4, as the header states.  out may be NULL; when non-NULL it
 * receives the binding that is already registered when this call returns OK. */
TitleFontAtlasResult title_font_atlas_publish(uint32_t guest_low, uint32_t width,
                                              uint32_t height, uint32_t src_guest,
                                              uint32_t src_bytes,
                                              const TitleFontAtlasIo *io,
                                              TitleFontAtlasBinding *out);

/* Lookup only: true with *out filled when one live entry names this low.  It never
 * allocates, never loads, never calls GXM and never revives a retired generation. */
bool title_font_atlas_lookup(uint32_t guest_low, TitleFontAtlasBinding *out);

/* Free at most the retired generation of every entry.  gpu_quiesced false (the caller has
 * no proven finish) frees nothing and returns OK with zero retired; true frees what is
 * retired, and a real Unmap/Free failure keeps that block and reports RETAINED with the
 * real rc.  The frame owner calls this exactly where it releases the TTX leases. */
TitleFontAtlasResult title_font_atlas_collect(bool gpu_quiesced);

void title_font_atlas_get_stats(TitleFontAtlasStats *out);

/* Never NULL; the reason of the last failed publish or collect, "no failure recorded"
 * before one. */
const char *title_font_atlas_last_error(void);

#endif /* MHGU_VITA_TITLE_FONT_ATLAS_H */
