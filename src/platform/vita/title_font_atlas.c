/* Runtime GXM atlas table for the original font paging blit -- see title_font_atlas.h.
 *
 * The one piece of arithmetic here is the GXM swizzle.  For a square power-of-two grid with
 * bw = width, bh = height (a 1x1-texel "block" of 4 bytes for uncompressed RGBA8),
 * s = min(bw, bh), n = log2(s):
 *
 *   dst_texel = interleave(y & (s-1) at even bits, x & (s-1) at odd bits)
 *             | ((x >> n) << (2 * n))                    [the bw >= bh case]
 *
 * which is tools/mhxx/tex_gxm.py block_index() lines 123..140 verbatim in C, with the
 * 1x1-block RGBA8 raster that module documents at its LAYOUT_PROFILE_RGBA8 (the same
 * formula the offline RGBA8 sheets are packed with, whose address algebra is cross-checked
 * against vitaGL's gpu_utils.c Morton scan).  The interleaved x and y bits occupy disjoint
 * bit positions, so the row loop precomputes the x part once per width and ORs the y part
 * per row: identical result, one pass over the bytes.
 */
#include "title_font_atlas.h"

#include <pthread.h>
#include <stddef.h>
#include <string.h>

#include <psp2/kernel/sysmem.h>

#define TITLE_FONT_ATLAS_ROW_BYTES (TITLE_FONT_ATLAS_MAX_DIM * 4u)
#define TITLE_FONT_ATLAS_GXM_NAME "mhgu_font_atlas"

typedef struct TitleFontAtlasGen {
    SceUID uid;         /* -1 when none */
    void *base;         /* owned CDRAM base, NULL when none */
    uint32_t bytes;     /* 256 KiB-rounded allocation size */
    bool uid_owned;
    bool mapped;
    SceGxmTexture texture;
} TitleFontAtlasGen;

typedef struct TitleFontAtlasEntry {
    bool used;
    uint32_t guest_low;
    TitleFontAtlasInfo info;
    TitleFontAtlasGen live;   /* the generation the binding resolves to */
    TitleFontAtlasGen retired;/* the previous generation, waiting for a real GPU finish */
} TitleFontAtlasEntry;

static TitleFontAtlasEntry g_entries[TITLE_FONT_ATLAS_MAX];
static TitleFontAtlasStats g_stats;
static uint64_t g_revision;
static char g_last_error[96] = "no failure recorded";
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
/* One source row, filled by the caller's io and scattered into the new generation.  The
 * atlas is written by the one thread that runs NVN; the mutex makes that serialisation
 * explicit instead of assumed. */
static uint8_t g_row[TITLE_FONT_ATLAS_ROW_BYTES];
static uint32_t g_dst_x[TITLE_FONT_ATLAS_MAX_DIM];

static TitleFontAtlasResult fma_result(TitleFontAtlasStatus status, int native_error) {
    TitleFontAtlasResult r;

    r.status = status;
    r.native_error = native_error;
    return r;
}

static void fma_note(const char *why) {
    size_t i = 0;

    for (; i + 1 < sizeof g_last_error && why[i] != '\0'; i++) g_last_error[i] = why[i];
    g_last_error[i] = '\0';
}

/* Lock discipline, stated instead of assumed: a failed lock never lets a caller into the
 * table.  The real pthread rc travels back as native_error, and no state changes. */
static int fma_lock(void) { return pthread_mutex_lock(&g_lock); }

static void fma_unlock(void) {
    (void)pthread_mutex_unlock(&g_lock);
}

static bool fma_is_pot(uint32_t v) { return v != 0u && (v & (v - 1u)) == 0u; }

static uint32_t fma_log2(uint32_t v) {
    uint32_t n = 0u;

    while ((1u << n) < v) n++;
    return n;
}

/* Odd-bit spread of the low n bits of x: tex_gxm.py's `morton |= ((x_low >> bit) & 1) <<
 * (2*bit + 1)` part, and the long-axis band that rides above it. */
static uint32_t fma_spread_x(uint32_t x, uint32_t low, uint32_t n) {
    uint32_t bit;
    uint32_t out = (x >> n) << (2u * n);

    for (bit = 0u; bit < n; bit++)
        out |= ((x & low) >> bit & 1u) << (2u * bit + 1u);
    return out;
}

/* Even-bit spread of the low n bits of y: the same loop with 2*bit. */
static uint32_t fma_spread_y(uint32_t y, uint32_t low, uint32_t n) {
    uint32_t bit;
    uint32_t out = 0u;

    for (bit = 0u; bit < n; bit++)
        out |= ((y & low) >> bit & 1u) << (2u * bit);
    return out;
}

static void fma_gen_clear(TitleFontAtlasGen *g) {
    memset(g, 0, sizeof *g);
    g->uid = (SceUID)-1;
}

/* Unmap then free, exactly the owner rule title_texture_release uses: a failed unmap keeps
 * mapped + uid, a failed free keeps uid, and nothing is declared gone that the kernel did
 * not confirm. */
static TitleFontAtlasResult fma_gen_release(TitleFontAtlasGen *g, bool gpu_finished) {
    int rc;

    if (!g->uid_owned && !g->mapped) {
        fma_gen_clear(g);
        return fma_result(TITLE_FONT_ATLAS_OK, 0);
    }
    if (!gpu_finished) return fma_result(TITLE_FONT_ATLAS_RETAINED, 0);
    if (g->mapped && (!g->uid_owned || g->base == NULL))
        return fma_result(TITLE_FONT_ATLAS_RETAINED, 0);
    if (g->mapped) {
        rc = sceGxmUnmapMemory(g->base);
        if (rc < 0) return fma_result(TITLE_FONT_ATLAS_RETAINED, rc);
        g->mapped = false;
    }
    if (g->uid_owned) {
        rc = sceKernelFreeMemBlock(g->uid);
        if (rc < 0) return fma_result(TITLE_FONT_ATLAS_RETAINED, rc);
    }
    fma_gen_clear(g);
    return fma_result(TITLE_FONT_ATLAS_OK, 0);
}

/* Retire the live generation into the entry's single waiting slot.  False when one is
 * already waiting, which is the FULL case: live GPU memory is never dropped here. */
static bool fma_retire_locked(TitleFontAtlasEntry *e) {
    if (e->retired.uid_owned || e->retired.mapped) return false;
    e->retired = e->live;
    fma_gen_clear(&e->live);
    return true;
}

static TitleFontAtlasEntry *fma_find_locked(uint32_t guest_low) {
    unsigned int i;

    for (i = 0u; i < TITLE_FONT_ATLAS_MAX; i++)
        if (g_entries[i].used && g_entries[i].guest_low == guest_low) return &g_entries[i];
    return NULL;
}

static TitleFontAtlasEntry *fma_free_locked(void) {
    unsigned int i;

    for (i = 0u; i < TITLE_FONT_ATLAS_MAX; i++)
        if (!g_entries[i].used) return &g_entries[i];
    return NULL;
}

TitleFontAtlasResult title_font_atlas_publish(uint32_t guest_low, uint32_t width,
                                              uint32_t height, uint32_t src_guest,
                                              uint32_t src_bytes,
                                              const TitleFontAtlasIo *io,
                                              TitleFontAtlasBinding *out) {
    TitleFontAtlasEntry *e;
    TitleFontAtlasGen fresh;
    SceKernelAllocMemBlockOpt opt;
    uint64_t need;
    uint64_t rounded;
    uint32_t short_edge;
    uint32_t n;
    uint32_t low_mask;
    uint32_t row_bytes = width * 4u;
    uint32_t y;
    int rc;

    rc = fma_lock();
    if (rc != 0) {
        fma_note("publish: mutex lock failed");
        return fma_result(TITLE_FONT_ATLAS_LOCK, rc);
    }
    fma_gen_clear(&fresh);
    if (guest_low == 0u || io == NULL || io->read == NULL || width == 0u || height == 0u) {
        g_stats.publish_refused++;
        fma_note("publish: invalid argument");
        fma_unlock();
        return fma_result(TITLE_FONT_ATLAS_INVALID, 0);
    }
    /* Fail closed on anything GXM swizzled storage cannot carry: the dimension cap, the
     * square power-of-two shape (tex_gxm.py block_grid refuses a non-power-of-two grid) and
     * the 4-byte texel the whole contract assumes. */
    if (width > TITLE_FONT_ATLAS_MAX_DIM || height > TITLE_FONT_ATLAS_MAX_DIM ||
        width != height || !fma_is_pot(width)) {
        g_stats.publish_refused++;
        fma_note("publish: shape is not a square power-of-two atlas within the cap");
        fma_unlock();
        return fma_result(TITLE_FONT_ATLAS_UNSUPPORTED, 0);
    }
    need = (uint64_t)width * (uint64_t)height * 4u;
    if (need > (uint64_t)TITLE_FONT_ATLAS_MAX_LEVEL0 || (uint64_t)src_bytes < need) {
        g_stats.publish_refused++;
        fma_note("publish: staging is smaller than one RGBA8 level 0");
        fma_unlock();
        return fma_result(TITLE_FONT_ATLAS_UNSUPPORTED, 0);
    }
    e = fma_find_locked(guest_low);
    if (e == NULL) {
        e = fma_free_locked();
        if (e == NULL) {
            g_stats.publish_refused++;
            fma_note("publish: the atlas table is full");
            fma_unlock();
            return fma_result(TITLE_FONT_ATLAS_FULL, 0);
        }
        memset(e, 0, sizeof *e);
        e->used = true;
        e->guest_low = guest_low;
        fma_gen_clear(&e->live);
        fma_gen_clear(&e->retired);
    } else if (e->retired.uid_owned || e->retired.mapped) {
        /* The previous generation is still inside an unfinished frame.  Refuse now, before
         * allocating: nothing of the entry changes and nothing leaks. */
        g_stats.publish_refused++;
        fma_note("publish: the previous generation awaits a GPU finish");
        fma_unlock();
        return fma_result(TITLE_FONT_ATLAS_FULL, 0);
    }

    /* 256 KiB granule, the same rounding rule title_texture.c applies to a CDRAM texture. */
    rounded = (need + (uint64_t)(TITLE_FONT_ATLAS_CDRAM_ALIGN - 1u)) &
              ~(uint64_t)(TITLE_FONT_ATLAS_CDRAM_ALIGN - 1u);
    memset(&opt, 0, sizeof opt);
    opt.size = (SceSize)sizeof opt;
    fresh.uid = sceKernelAllocMemBlock(TITLE_FONT_ATLAS_GXM_NAME,
                                      SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                                      (SceSize)rounded, &opt);
    if (fresh.uid < 0) {
        g_stats.publish_refused++;
        fma_note("publish: CDRAM allocation refused");
        fma_unlock();
        return fma_result(TITLE_FONT_ATLAS_ALLOC, (int)fresh.uid);
    }
    fresh.uid_owned = true;
    fresh.bytes = (uint32_t)rounded;
    rc = sceKernelGetMemBlockBase(fresh.uid, &fresh.base);
    if (rc < 0 || fresh.base == NULL) {
        /* Releasing here is safe and not a broken finish rule: this block was never
         * mapped and never published, so no submitted command can reference it -- the
         * gpu_finished contract exists for surfaces a draw may still be reading. */
        (void)fma_gen_release(&fresh, true);
        g_stats.publish_refused++;
        fma_note(rc < 0 ? "publish: GetMemBlockBase refused"
                        : "publish: GetMemBlockBase returned a NULL base");
        fma_unlock();
        return fma_result(TITLE_FONT_ATLAS_ALLOC, rc);
    }

    /* Swizzle every source row into the new block.  A failed row abandons the whole
     * publish: the new block was never mapped and never published, so the old generation
     * stays registered and the block is freed here. */
    short_edge = width < height ? width : height;
    n = fma_log2(short_edge);
    low_mask = short_edge - 1u;
    for (y = 0u; y < width; y++) g_dst_x[y] = fma_spread_x(y, low_mask, n);
    for (y = 0u; y < height; y++) {
        uint32_t sy = fma_spread_y(y, low_mask, n);
        uint32_t x;
        const uint8_t *src_row;

        if (!io->read(src_guest + (uint32_t)((uint64_t)y * (uint64_t)row_bytes), g_row,
                      row_bytes)) {
            (void)fma_gen_release(&fresh, true);
            g_stats.publish_refused++;
            fma_note("publish: the caller's row read failed");
            fma_unlock();
            return fma_result(TITLE_FONT_ATLAS_ROW, 0);
        }
        src_row = g_row;
        for (x = 0u; x < width; x++) {
            uint8_t *dst = (uint8_t *)fresh.base + (size_t)((g_dst_x[x] | sy) * 4u);
            dst[0] = src_row[x * 4u + 0u];
            dst[1] = src_row[x * 4u + 1u];
            dst[2] = src_row[x * 4u + 2u];
            dst[3] = src_row[x * 4u + 3u];
        }
    }

    rc = sceGxmMapMemory(fresh.base, (SceSize)rounded, SCE_GXM_MEMORY_ATTRIB_READ);
    if (rc < 0) {
        (void)fma_gen_release(&fresh, true);
        g_stats.publish_refused++;
        fma_note("publish: sceGxmMapMemory refused");
        fma_unlock();
        return fma_result(TITLE_FONT_ATLAS_GXM, rc);
    }
    fresh.mapped = true;
    /* mipCount is a level count (title_texture.h's note on sceGxmTextureInitSwizzled); the
     * atlas low carries exactly one level, because 0xd09098 built it with count = 1. */
    rc = sceGxmTextureInitSwizzled(&fresh.texture, fresh.base,
                                   SCE_GXM_TEXTURE_FORMAT_A8B8G8R8, width, height, 1u);
    if (rc < 0) {
        (void)fma_gen_release(&fresh, true);
        g_stats.publish_refused++;
        fma_note("publish: sceGxmTextureInitSwizzled refused");
        fma_unlock();
        return fma_result(TITLE_FONT_ATLAS_GXM, rc);
    }

    /* Publish.  The old generation moves to the waiting slot; the entry is never left
     * without a surface on a failure path, so a lookup after a failed publish still sees the
     * bytes the last successful upload produced. */
    if (e->live.uid_owned || e->live.mapped) {
        if (!fma_retire_locked(e)) {
            (void)fma_gen_release(&fresh, true);
            g_stats.publish_refused++;
            fma_note("publish: the previous generation awaits a GPU finish");
            fma_unlock();
            return fma_result(TITLE_FONT_ATLAS_FULL, 0);
        }
    }
    e->live = fresh;
    e->info.format = TITLE_FONT_ATLAS_FORMAT_RGBA8;
    e->info.width = width;
    e->info.height = height;
    e->info.level0_bytes = (uint32_t)need;
    e->info.generation = e->info.generation + 1u;
    e->info.revision = ++g_revision;
    g_stats.publish_ok++;
    fma_note("no failure recorded");
    if (out != NULL) {
        out->guest_low = guest_low;
        out->info = e->info;
        out->texture = &e->live.texture;
    }
    fma_unlock();
    return fma_result(TITLE_FONT_ATLAS_OK, 0);
}

bool title_font_atlas_lookup(uint32_t guest_low, TitleFontAtlasBinding *out) {
    const TitleFontAtlasEntry *e;
    bool found = false;

    if (guest_low == 0u || out == NULL) return false;
    if (fma_lock() != 0) {
        fma_note("lookup: mutex lock failed");
        memset(out, 0, sizeof *out);
        return false;
    }
    e = fma_find_locked(guest_low);
    if (e != NULL && (e->live.uid_owned || e->live.mapped)) {
        out->guest_low = e->guest_low;
        out->info = e->info;
        out->texture = &e->live.texture;
        found = true;
        g_stats.lookup_hit++;
    } else {
        memset(out, 0, sizeof *out);
        g_stats.lookup_miss++;
    }
    fma_unlock();
    return found;
}

TitleFontAtlasResult title_font_atlas_collect(bool gpu_quiesced) {
    TitleFontAtlasResult r = fma_result(TITLE_FONT_ATLAS_OK, 0);
    unsigned int i;
    int rc;

    if (!gpu_quiesced) return r;  /* no proven finish: free nothing, claim nothing */
    rc = fma_lock();
    if (rc != 0) {
        fma_note("collect: mutex lock failed");
        return fma_result(TITLE_FONT_ATLAS_LOCK, rc);
    }
    for (i = 0u; i < TITLE_FONT_ATLAS_MAX; i++) {
        TitleFontAtlasEntry *e = &g_entries[i];
        TitleFontAtlasResult one;

        if (!e->used) continue;
        if (!e->retired.uid_owned && !e->retired.mapped) continue;
        one = fma_gen_release(&e->retired, gpu_quiesced);
        if (one.status == TITLE_FONT_ATLAS_OK) {
            g_stats.retire_ok++;
            continue;
        }
        /* Only a REAL Unmap/Free failure lands here (an unproven finish returned
         * above): the block, its mapping and its uid are kept, with the real rc. */
        g_stats.retire_retained++;
        if (r.status == TITLE_FONT_ATLAS_OK) r = one;
    }
    if (r.status != TITLE_FONT_ATLAS_OK) fma_note("collect: a retired generation is retained");
    fma_unlock();
    return r;
}

void title_font_atlas_get_stats(TitleFontAtlasStats *out) {
    if (out == NULL) return;
    if (fma_lock() != 0) {
        memset(out, 0, sizeof *out);
        return;
    }
    *out = g_stats;
    fma_unlock();
}

const char *title_font_atlas_last_error(void) { return g_last_error; }
