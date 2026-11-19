/* Full GXM on-screen menu: the one real GXM text path in the port.
 *
 * res_screen.c proved that a message can go to the screen without any GXM at all, and this
 * module is what is built when GXM must actually do the drawing.  Every requirement here
 * that looks odd is a scar from a device run, and each is quoted in the place it constrains:
 *
 *   - every GPU block is USER_RW_UNCACHE, never CDRAM: a CDRAM request while the GXM rings
 *     still hold CDRAM returns 0x80024309 (SCE_KERNEL_ERROR_NO_FREE_PHYSICAL_PAGE_CDRAM);
 *   - the patcher's hostAllocCallback must be a real function that hands out memory: the
 *     first build left it empty, sceGxmShaderPatcherCreate logged "Empty hostAllocCallback"
 *     and the guest then jumped to PC 0, i.e. the whole process died instead of losing a
 *     menu;
 *   - sceGxmDraw must be handed a real index pointer even for a run whose vertex count is
 *     implied by the strip layout: a NULL indexData returned SCE_GXM_ERROR_INVALID_POINTER;
 *   - the display queue was refused on the device (sceGxmDisplayQueueAddEntry returned
 *     SCE_GXM_ERROR_INVALID_POINTER), so presentation is sceGxmFinish +
 *     sceDisplaySetFrameBuf, the same way res_screen presents.
 *
 * The provider (native_gxm.h) owns sceGxmInitialize, its five ring blocks and the context;
 * this module borrows that context, creates everything of its own, and unwinds exactly what
 * it created (programs, render target, patcher, blocks, then borrow_end).  Every SDK result
 * is reported by name and code; a silent early return is what made the first version
 * undiagnosable. */

#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h> /* v219: presenter wait + frame-time floor */
#include <psp2/types.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "debug_ui_gxp.h"
#include "gxm_menu.h"
#include "native_gxm.h"
#include "render_config.h"
#include "res_screen_font.h"

#define GXMM_W 960u
#define GXMM_H 544u
#define GXMM_FB_BYTES (GXMM_W * GXMM_H * 4u)
/* v228: the colour buffer is CDRAM and the BLOCK is rounded to CDRAM's 256 KiB allocation
 * granularity, while the rendered payload and the surface stay GXMM_W x GXMM_H.  This is
 * exactly the v57/v58 fix the device-accepted scene already carries (gxm_scene.c's
 * GS_COLOR_MEM_TYPE / GS_COLOR_ALLOC_BYTES); this module never inherited it, and the device
 * said so twice over: the un-rounded 2,088,960-byte CDRAM request was refused 0x80024309
 * (PHYMEM partition), the USER_RW_UNCACHE fallback then made every sceGxmDraw answer
 * 0x805b001f and every sceDisplaySetFrameBuf answer 0x80024003
 * (VARANGE_IS_NOT_PHYSICAL_CONTINUOUS).  One root cause, both symptoms. */
/* v232: the accepted scene's readback instrument.  A 32x32 RAW32 linear block, written ONLY
 * by the GPU transfer engine and read through its own uncached CPU mapping -- never through
 * the CDRAM alias (the accepted scene states that rule explicitly).  Two windows per probed
 * frame: the screen centre and the top-left corner. */
#define GXMM_PROBE_W 32u
#define GXMM_PROBE_H 32u
#define GXMM_PROBE_BYTES (2u * 4096u)
#define GXMM_COLOR_MEM_TYPE SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW
#define GXMM_COLOR_ALLOC_BYTES ((GXMM_FB_BYTES + 0x3FFFFu) & ~0x3FFFFu)
#define GXMM_BG 0x18u /* the same dark grey as res_screen */

#define GXMM_MAX_LINES 12u
#define GXMM_MAX_COLS 96u /* 960 pixels / 10 pixel cells: the grid is exactly screen wide */
#define GXMM_MARG_X 0u /* (960 - 96*10)/2; there is no room for a horizontal margin */
#define GXMM_MARG_Y ((GXMM_H - GXMM_MAX_LINES * RES_FONT_CELL_H) / 2u) /* 140, fixed */
#define GXMM_LABEL_Y 8u /* the ETC1 path's one text row sits at the top, over the quad */
#define GXMM_MAX_QUADS (GXMM_MAX_LINES * GXMM_MAX_COLS)
#define GXMM_VERT_BYTES (GXMM_MAX_QUADS * 4u * 24u)
#define GXMM_IDX_BYTES ((GXMM_MAX_QUADS * 4u * 2u + 0xFFFu) & ~0xFFFu) /* page-rounded: UNCACHED blocks allocate at 4 KiB granularity (measured 0x80024b05 at 9216) */
#define GXMM_ATLAS_BYTES ((RES_FONT_W * RES_FONT_H * 4u + 0xFFFu) & ~0xFFFu) /* page-rounded: 640x22x4 is 13.75 pages (measured 0x80024b05) */
#define GXMM_UBUF_BYTES 0x4000u /* vertex + fragment default uniform buffers (16 + 4 floats) */
#define GXMM_USSE_BYTES 0x10000u /* one patcher USSE block per stage; both GXP are < 400 bytes */
#define GXMM_HOST_BYTES 0x10000u /* the CPU block the hostAlloc callback bumps out of */
#define GXMM_FRAME_BUDGET 600u
/* The operable UI keeps the screen until the combo, not the 10-second text budget: a menu you
   can drive needs minutes, not 600 frames.  The cap stays (a runaway frame loop must not hang
   the device forever) but at 30 minutes of vblanks. */
#define GXMM_UI_FRAME_BUDGET 108000u

/* ---- The offline native title-menu pack (gxm_menu_show_ui) -------------------------------
 * The format is in gxm_menu.h; the numbers here are this reader's own bounds, and each one is
 * tied to a real limit instead of a taste:
 *   - 16384 quads is 65536 vertices, the most a U16 index source can address (the vertex and
 *     index blocks are then sized from the pack's own quad_count inside that bound, never from
 *     the text path's GXMM_VERT_BYTES, which is sized by GXMM_MAX_LINES);
 *   - 2048 draws per frame leaves the 1 MiB GXM parameter buffer room for the per-draw uniform
 *     writes: a per-sprite draw per texture is exactly what vita2d does on this hardware;
 *   - 4096 for one texture edge keeps width*height*4 inside 32 bits and is the dimension
 *     field's practical cap.  The payload is already block-swizzled, so the dimensions must be
 *     powers of two: tools/mhxx/tex_gxm.py refuses anything else, so a pack that needs a
 *     different layout has to pad or split before it can exist;
 *   - the pack may not be larger than 2 GiB because every offset/size in it is a u32 and this
 *     reader subtracts instead of adding to prove each range (no wrapped sum can pass).
 * A pack that violates any of them is refused as a whole with the numbers in the log: no
 * partial table, no truncated quad list, no substitute geometry. */
#define GXMM_PACK_HDR_BYTES 36u
#define GXMM_PACK_TEX_BYTES 20u
#define GXMM_PACK_QUAD_BYTES 48u /* stride from the format; the named fields are bytes 0..43 */
#define GXMM_PACK_MAX_BYTES 0x7FFFFFFFu
#define GXMM_UI_MAX_TEX 256u
#define GXMM_UI_MAX_QUADS 16384u
#define GXMM_UI_MAX_DRAWS 2048u
#define GXMM_UI_MAX_TEX_DIM 4096u
#define GXMM_UI_PAGE_MASK 0xFFFu /* USER_RW_UNCACHE blocks allocate at 4 KiB granularity */
/* The default-uniform pool: one reserve/write/bind pair PER DRAW, so the pool has to grow with
   the draw count instead of staying at the text path's 16 KiB.  256 B per visible quad plus a
   page-rounded 16 KiB floor is the gxm_scene figure (55 per-Draw reservations inside 0x4000 B,
   i.e. at most ~298 B each, accepted on hardware); the floor keeps a small pack at the size the
   accepted paths use. */
#define GXMM_UI_UBUF_PER_DRAW 0x100u
#define GXMM_UI_UBUF_FLOOR 0x4000u
#define GXMM_UI_WHITE_DIM 16u /* power of two, the swizzled layout's own requirement */
#define GXMM_UI_WHITE_BYTES 0x1000u
#define GXMM_UI_VERTEX_BYTES 24u /* pos float4 @0 + uv float2 @16, the shared GXP contract */
#define GXMM_UI_TEX_NONE 0xFFFFFFFFu
#define GXMM_UI_FLAG_VISIBLE 1u

/* Console-first, exactly like the runtime trace: the device console gets the line before
   anything else is attempted, and the length comes from the terminating NUL because
   sceClibVsnprintf's return value is not trustworthy on every implementation. */
extern void mhgu_aot_log_line(const char *line);

static void gm_log(const char *fmt, ...) {
    char line[192];
    va_list ap;
    size_t n;

    va_start(ap, fmt);
    (void)sceClibVsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    line[sizeof line - 1] = '\0';
    for (n = 0; n < sizeof line && line[n] != '\0'; n++) {
    }
    sceClibPrintf("%.*s\n", (int)n, line);
    if (n + 1u < sizeof line && line[n] != '\n') {
        line[n] = '\n';
        line[n + 1u] = '\0';
    }
    mhgu_aot_log_line(line);
}

/* Every GPU-visible block of this module.  kind says how the block is un-wound: a plain
   block is just freed, a mapped one is unmapped first, and the two USSE blocks go through
   their own unmap calls. */
typedef enum {
    GXM_BLK_NONE = 0,
    GXM_BLK_PLAIN,  /* CPU only, uncached, never GXM-mapped (the hostAlloc backing) */
    GXM_BLK_GXM,    /* uncached + sceGxmMapMemory */
    GXM_BLK_VUSSE,  /* uncached + sceGxmMapVertexUsseMemory */
    GXM_BLK_FUSSE   /* uncached + sceGxmMapFragmentUsseMemory */
} GxmBlkKind;

typedef struct GxmBlk {
    SceUID uid;
    void *base;
    SceSize bytes;
    GxmBlkKind kind;
    bool acquired;
    unsigned int usse_offset; /* only for the two USSE kinds; taken from the map call */
} GxmBlk;

#define GXM_BLK_COUNT 8u

static GxmBlk s_blks[GXM_BLK_COUNT];
static GxmBlk s_ubc_blk; /* v34: the BC3 bytes staged into CDRAM for the GPU */
static GxmBlk s_probe_blk;  /* v232: GPU-written RAW32 readback block (uncached, never CDRAM) */
static bool s_probe_ok;
static GxmBlk s_color2_blk; /* v223: the second colour buffer -- a real double buffer, the one
                               piece of the vita2d shape that was still missing: alternating
                               present addresses, never the same address twice in a row */
static SceGxmColorSurface s_color2;
static bool s_color2_ok;
enum {
    B_COLOR = 0, /* the display frame buffer and the GXM color surface share it */
    B_VERTS,      /* the dynamic vertex table, rebuilt every frame */
    B_INDEX,      /* the U16 index table (4 indices per glyph, one strip per run) */
    B_ATLAS,      /* the font mask expanded once to RGBA8 */
    B_UBUF,       /* the patcher buffer memory the uniform buffers are reserved from */
    B_VUSSE,      /* the vertex-stage USSE block for the patcher */
    B_FUSSE,      /* the fragment-stage USSE block for the patcher */
    B_HOST        /* the CPU block the hostAlloc callback bumps out of */
};

static bool s_borrowed;
static SceGxmContext *s_ctx;
static SceGxmShaderPatcher *s_patcher;
static SceGxmVertexProgram *s_vp;
static SceGxmFragmentProgram *s_fp;
static SceGxmRenderTarget *s_rt;
static SceUID s_rt_driver = (SceUID)-1; /* valid when this module allocated it */
static SceGxmColorSurface s_color;
static SceGxmDepthStencilSurface s_depth;
static SceGxmTexture s_tex;
static SceGxmTexture s_etc1_tex;
static bool s_ubc_mode;   /* v26: the probe texture is UBC3 (no EXTENDED gate), not ETC1 */
static const SceGxmProgramParameter *s_mvp_param;   /* v32: looked up once, uploaded per scene */
static const SceGxmProgramParameter *s_tint_param;
static unsigned int s_mvp_comp;
static unsigned int s_tint_comp;
static const float gxmm_identity[16] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f,
                                        0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
static const float gxmm_white[4] = {1.0f, 1.0f, 1.0f, 1.0f}; /* a descriptor over the caller's CDRAM; never freed here */
static bool s_ctrl_fail_logged;

/* v220: the display queue's flip callback -- the vita2d shape.  The queue is the ONE
   channel that advances Vita3K's renderer frame (sceGxmDisplayQueueAddEntry -> NewFrame ->
   frame_timestamp++); a raw sceDisplaySetFrameBuf never advances it, so a loop that
   presents directly piles every scene into one renderer frame and the emulator's
   scene-count grow path crashes the host (measured: ACCESS_VIOLATION at scene 4).  The
   historical device refusal (AddEntry INVALID_POINTER) was the NULL sync objects, not the
   queue; with real objects both platforms take it.  The data is the colour-buffer address
   the entry rendered into.  Runs on the display thread: silent, flip only. */
static void gxmm_display_queue_cb(const void *cb_data) {
    /* v230: deliberately does NOT set the frame buffer.  The queue entry exists for the
     * renderer's frame accounting (AddEntry -> NewFrame); the visible flip is the direct
     * SetFrameBuf + wait + GetFrameBuf handoff in the render path, which is the accepted
     * scene's shape.  A callback that ALSO sets the buffer runs asynchronously on the
     * display thread and can point the panel at a buffer the render loop has already begun
     * clearing for a later frame -- a second, racing writer of the scanout address.  One
     * writer only.  The callback must stay non-NULL: sceGxmInitialize refuses a NULL one. */
    (void)cb_data;
}

/* v220: the display-queue flip state.  One colour buffer, two alternating sync objects:
   the queue gets proper old/new sequencing while the static, re-rendered menu content
   makes single-buffer tearing invisible.  Any AddEntry failure clears s_queue_mode for
   good and the run continues on the direct sceGxmFinish + SetFrameBuf path. */
static SceGxmSyncObject *s_flip_sync[2];
static void *s_flip_data;
static bool s_queue_mode;
static unsigned int s_flip_seq;
static SceGxmColorSurface *s_ui_target; /* v223: this frame's back buffer surface */
static void *s_ui_fb_base;              /* v223: this frame's back buffer address */

/* The patcher's host memory, one owned CPU block with a bump cursor.  The callback is a real
   static function, because an empty hostAllocCallback is what made Vita3K branch to PC 0 on
   a real run ("Empty hostAllocCallback" logged, then the process died). */
typedef struct GxmHostAlloc {
    unsigned char *base;
    SceSize size;
    SceSize used;
} GxmHostAlloc;

static GxmHostAlloc s_host_alloc;

static void *gxmm_host_alloc(void *user, SceSize size) {
    unsigned char *p;

    (void)user;
    size = (SceSize)((size + 15u) & ~(SceSize)15u); /* 16-byte aligned chunks */
    if (s_host_alloc.used + size > s_host_alloc.size) {
        return NULL; /* the patcher then reports its own real failure code */
    }
    p = s_host_alloc.base + s_host_alloc.used;
    s_host_alloc.used += size;
    return p;
}

static void gxmm_host_free(void *user, void *mem) {
    (void)user;
    (void)mem;
    /* Deliberate no-op: the patcher only frees at program release, and the programs are
       released before the whole block is freed at teardown.  A real free here would punch a
       hole the next patch could collide with. */
}

bool gxm_menu_skip_held(void) {
    SceCtrlData data;
    int rc;

    rc = sceCtrlPeekBufferPositive(0, &data, 1);
    if (rc < 1) {
        /* A failed peek is logged once (the loop would otherwise flood the console every
           frame) and then counts as not held, never as held. */
        if (!s_ctrl_fail_logged) {
            s_ctrl_fail_logged = true;
            gm_log("[gxm-menu] ctrl peek failed rc=0x%x", (unsigned)rc);
        }
        return false;
    }
    /* v227: the original's own buttons, not an invented combination.  MHGU is a Switch
     * title: A (the RIGHT face button) decides, B (the BOTTOM face button) cancels, and +
     * starts.  On the Vita those physical positions are CIRCLE, CROSS and START, so the
     * original FUNCTIONS map to the buttons in the same places -- no new chord is defined.
     * A movie is skipped with the decide button or +, which is what this reports. */
    return (data.buttons & (SCE_CTRL_CIRCLE | SCE_CTRL_START)) != 0u;
}

/* Allocate one of the module's blocks.  The default type is USER_RW_UNCACHE (an older
   measurement saw CDRAM answer 0x80024309 while the GXM rings still held it); the scanout
   buffers ask for CDRAM explicitly through gxmm_blk_alloc_typed, which the CG's own CDRAM
   scanouts proved works under this provider in the very same device run. */
/* v227: the display scanout buffer MUST be physically continuous.  Measured on the device:
 * sceDisplaySetFrameBuf answered 0x80024003 = SCE_KERNEL_ERROR_VARANGE_IS_NOT_PHYSICAL_CONTINUOUS
 * for every one of 1819 menu frames, because the colour buffer was USER_RW_UNCACHE (virtually
 * contiguous, physically scattered).  The CG never hit this: its scanout blocks are
 * USER_CDRAM_RW.  So the alloc takes an explicit type and the two colour buffers use CDRAM,
 * exactly like the CG and like vita2d.  Textures and vertex/uniform blocks stay USER_RW_UNCACHE:
 * only the scanout has this requirement. */
static bool gxmm_blk_alloc_typed(GxmBlk *b, const char *name, SceSize bytes, GxmBlkKind kind,
                                 SceKernelMemBlockType type) {
    SceKernelAllocMemBlockOpt opt;
    SceUID uid;
    int rc;

    memset(&opt, 0, sizeof opt);
    opt.size = (SceSize)sizeof opt;
    uid = sceKernelAllocMemBlock(name, type, bytes, &opt);
    if (uid < 0) {
        gm_log("[gxm-menu] alloc %s failed rc=0x%x", name, (unsigned)uid);
        return false;
    }
    rc = sceKernelGetMemBlockBase(uid, &b->base);
    if (rc != 0 || b->base == NULL) {
        gm_log("[gxm-menu] getbase %s failed rc=0x%x", name, (unsigned)rc);
        (void)sceKernelFreeMemBlock(uid);
        return false;
    }
    b->uid = uid;
    b->bytes = bytes;
    b->kind = kind;
    b->acquired = true;
    return true;
}

static bool gxmm_blk_alloc(GxmBlk *b, const char *name, SceSize bytes, GxmBlkKind kind) {
    return gxmm_blk_alloc_typed(b, name, bytes, kind,
                                SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE);
}

static bool gxmm_blk_map(GxmBlk *b, const char *label, SceGxmMemoryAttribFlags attrib) {
    int rc;

    rc = sceGxmMapMemory(b->base, b->bytes, attrib);
    if (rc != 0) {
        gm_log("[gxm-menu] %s failed rc=0x%x", label, (unsigned)rc);
        return false;
    }
    b->kind = GXM_BLK_GXM; /* the unwind path unmaps it */
    return true;
}

static bool gxmm_blk_map_usse(GxmBlk *b, bool vertex_stage, const char *label) {
    int rc;

    if (vertex_stage) {
        rc = sceGxmMapVertexUsseMemory(b->base, b->bytes, &b->usse_offset);
    } else {
        rc = sceGxmMapFragmentUsseMemory(b->base, b->bytes, &b->usse_offset);
    }
    if (rc != 0) {
        gm_log("[gxm-menu] %s failed rc=0x%x", label, (unsigned)rc);
        return false;
    }
    /* The returned offset is the only consumer of the USSE map: it goes into the patcher
       params and nothing else depends on it. */
    b->kind = vertex_stage ? GXM_BLK_VUSSE : GXM_BLK_FUSSE;
    return true;
}

/* One glyph run: a stretch of consecutive non-space cells.  count is the number of indices
   (= 4 per glyph) and idx is the index offset in the index table; the matching vertices
   start at vert * 24 bytes in the vertex table. */
typedef struct GxmRun {
    unsigned int vert;
    unsigned int idx;
    unsigned int count;
} GxmRun;

static GxmRun s_runs[GXMM_MAX_LINES];
static unsigned int s_run_count;

/* Lays every glyph of the message into the vertex and index tables.  Called once per frame
   ("rebuilding only the vertex data"): the tables are the same size and shape every time,
   the GPU is idle between sceGxmFinish and the next BeginScene, and the buffers are
   uncached, so overwriting them here is the only per-frame geometry work.
 *
 * Positions are pixel coordinates divided by the viewport scales: the mandated viewport
 * (0, 543, 0, 959, 0, 1) implements clip_x = 543 * x and clip_y = 959 * y, so a pixel (px,
 * py) lands exactly at (px/543, py/959), and the identity mvp in the shader passes the
 * position through untouched.  UVs are the glyph cell's exact slice of the 640x22 atlas
 * strip (u = cell/64 .. (cell+1)/64, v = 0..1), which the point filter samples without
 * bleeding past the cell.  y_base places row 0 (the menu's fixed margin, or the ETC1
 * label's top row) and vn_start/in_start let a caller append runs after geometry it
 * already wrote (the ETC1 quad at indices 0..3). */
static void gxmm_build_text(const char *const *lines, unsigned int nlines, unsigned int y_base,
                            unsigned int vn_start, unsigned int in_start) {
    float *v = (float *)s_blks[B_VERTS].base;
    unsigned short *idx = (unsigned short *)s_blks[B_INDEX].base;
    unsigned int vn = vn_start;
    unsigned int in = in_start;
    unsigned int row;
    unsigned int col;
    unsigned int run_vert;
    unsigned int run_idx;
    unsigned int run_count;

    for (row = 0u; row < nlines; row++) {
        const char *line = (lines != NULL && lines[row] != NULL) ? lines[row] : "";
        run_vert = 0u;
        run_idx = 0u;
        run_count = 0u;
        for (col = 0u; col < GXMM_MAX_COLS; col++) {
            unsigned char c = (unsigned char)line[col];
            unsigned int cell;
            float x0, y0;
            float u0, u1;
            unsigned int k;

            if (c == (unsigned char)'\0') {
                break;
            }
            if (c >= (unsigned char)'a' && c <= (unsigned char)'z') {
                c -= (unsigned char)('a' - 'A'); /* ASCII-only text, uppercased */
            }
            if (c < 32u || c > 95u) {
                c = 32u; /* everything outside printable ASCII is a space */
            }
            if (c == 32u) {
                /* A space ends the run: it draws nothing and breaks the strip. */
                if (run_count != 0u && s_run_count < GXMM_MAX_LINES) {
                    s_runs[s_run_count].vert = run_vert;
                    s_runs[s_run_count].idx = run_idx;
                    s_runs[s_run_count].count = run_count;
                    s_run_count++;
                }
                run_count = 0u;
                continue;
            }
            cell = c - 32u; /* res_font_mask cell index: first character is 32 */
            x0 = (float)(GXMM_MARG_X + col * RES_FONT_CELL_W);
            y0 = (float)(y_base + row * RES_FONT_CELL_H);
            u0 = (float)(cell * RES_FONT_CELL_W) / (float)RES_FONT_W;
            u1 = (float)(cell * RES_FONT_CELL_W + RES_FONT_CELL_W) / (float)RES_FONT_W;
            if (run_count == 0u) {
                run_vert = vn;
                run_idx = in;
            }
            /* One vertex per corner, TL TR BR BL: that is one triangle strip per glyph, and
               consecutive glyphs share no vertices, so the whole run is one legal strip and
               one sceGxmDraw call. */
            for (k = 0u; k < 4u; k++) {
                float px, py, u, vv;
                if (k == 0u) {
                    px = x0;
                    py = y0;
                    u = u0;
                    vv = 0.0f;
                } else if (k == 1u) {
                    px = x0 + (float)RES_FONT_CELL_W;
                    py = y0;
                    u = u1;
                    vv = 0.0f;
                } else if (k == 2u) {
                    px = x0 + (float)RES_FONT_CELL_W;
                    py = y0 + (float)RES_FONT_CELL_H;
                    u = u1;
                    vv = 1.0f;
                } else {
                    px = x0;
                    py = y0 + (float)RES_FONT_CELL_H;
                    u = u0;
                    vv = 1.0f;
                }
                v[vn * 6u + 0u] = (px / (float)GXMM_W) * 2.0f - 1.0f;
                v[vn * 6u + 1u] = (py / (float)GXMM_H) * 2.0f - 1.0f;
                v[vn * 6u + 2u] = 0.0f;
                v[vn * 6u + 3u] = 1.0f;
                v[vn * 6u + 4u] = u;
                v[vn * 6u + 5u] = vv;
                idx[in++] = (unsigned short)(vn);
                vn++;
            }
            run_count += 4u;
        }
        if (run_count != 0u && s_run_count < GXMM_MAX_LINES) {
            s_runs[s_run_count].vert = run_vert;
            s_runs[s_run_count].idx = run_idx;
            s_runs[s_run_count].count = run_count;
            s_run_count++;
        }
    }
}

/* The text menu: every row at the fixed margin, starting at vertex/index 0. */
static void gxmm_build_geometry(const char *const *lines, unsigned int nlines) {
    s_run_count = 0u;
    gxmm_build_text(lines, nlines, GXMM_MARG_Y, 0u, 0u);
}

/* The ETC1 background: the whole screen as one triangle-strip quad, uv 0..1.  It uses
   the same vertex/index tables and the same shader contract as the glyph quads (float4
   position at offset 0, float2 uv at offset 16, stride 24), so it is the same geometry
   mechanism with a different extent, not a second pipeline. */
static void gxmm_build_etc1_quad(void) {
    float *v = (float *)s_blks[B_VERTS].base;
    unsigned short *idx = (unsigned short *)s_blks[B_INDEX].base;
    static const float px[4] = {0.0f, (float)GXMM_W, (float)GXMM_W, 0.0f};
    static const float py[4] = {0.0f, 0.0f, (float)GXMM_H, (float)GXMM_H};
    static const float uu[4] = {0.0f, 1.0f, 1.0f, 0.0f};
    static const float vv[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    unsigned int k;

    for (k = 0u; k < 4u; k++) {
        v[k * 6u + 0u] = (px[k] / (float)GXMM_W) * 2.0f - 1.0f;
        v[k * 6u + 1u] = (py[k] / (float)GXMM_H) * 2.0f - 1.0f;
        v[k * 6u + 2u] = 0.0f;
        v[k * 6u + 3u] = 1.0f;
        v[k * 6u + 4u] = uu[k];
        v[k * 6u + 5u] = vv[k];
        idx[k] = (unsigned short)k;
    }
    s_runs[0].vert = 0u;
    s_runs[0].idx = 0u;
    s_runs[0].count = 4u;
    s_run_count = 1u;
}

/* Quad first (run 0), then the label row at the top.  A NULL/empty label leaves the
   quad alone: the texture is the message then. */
static void gxmm_build_etc1_geometry(const char *label) {
    gxmm_build_etc1_quad();
    if (label != NULL && label[0] != '\0') {
        gxmm_build_text(&label, 1u, GXMM_LABEL_Y, 4u, 4u);
    }
}

/* Renders and presents one frame.  Returns the sceDisplaySetFrameBuf rc: 0 means the frame
   was actually presented.  In ETC1 mode run 0 is the full-screen quad textured from the
   ETC1 sampler; the label runs that follow are drawn with the font atlas, so the fragment
   texture is switched between the two draws inside the one scene (scenesPerFrame is 1). */
/* v34: a failed in-scene call must still END the scene, or every later
   BeginScene answers WITHIN_SCENE (0x805b0007, measured on hardware as an
   unbounded retry storm). */
static int gxmm_scene_abort(int rc) {
    int rc2 = sceGxmEndScene(s_ctx, NULL, NULL);
    if (rc2 != 0) {
        gm_log("[gxm-menu] abort end scene rc=0x%x (after rc=0x%x)", (unsigned)rc2, (unsigned)rc);
    }
    return rc;
}


static int gxmm_render_frame(const char *const *lines, unsigned int nlines, bool etc1,
                             const char *etc1_label) {
    int rc;
    unsigned int i;
    unsigned int first_run = 0u;
    SceDisplayFrameBuf fb;

    /* The background fill is the CPU's job: the buffer is cleared before BeginScene and no
       clear call is needed as long as the target is memset. */
    memset(s_blks[B_COLOR].base, (int)GXMM_BG, GXMM_FB_BYTES);
    if (etc1) {
        gxmm_build_etc1_geometry(etc1_label);
    } else {
        gxmm_build_geometry(lines, nlines); /* rebuilding only the vertex (and index) data */
    }

    rc = sceGxmBeginScene(s_ctx, 0u, s_rt, NULL, NULL,
                          s_queue_mode ? s_flip_sync[s_flip_seq & 1u] : NULL,
                          &s_color, &s_depth);
    if (rc != 0) {
        gm_log("[gxm-menu] begin scene failed rc=0x%x", (unsigned)rc);
        return rc;
    }
    sceGxmSetVertexProgram(s_ctx, s_vp); /* void in the SDK; no invented rc */
    sceGxmSetFragmentProgram(s_ctx, s_fp);
    /* v32: uniform reservation and upload happen inside the scene, per frame
       (the hardware's contract; see the note in gxmm_show_common). */
    {
        void *vbuf = NULL;
        void *fbuf = NULL;
        rc = sceGxmReserveVertexDefaultUniformBuffer(s_ctx, &vbuf);
        if (rc != 0 || vbuf == NULL) {
            gm_log("[gxm-menu] reserve vertex uniform buffer failed rc=0x%x", (unsigned)rc);
            return gxmm_scene_abort(rc);
        }
        rc = sceGxmSetUniformDataF(vbuf, s_mvp_param, 0u, s_mvp_comp, gxmm_identity);
        if (rc != 0) {
            gm_log("[gxm-menu] set mvp uniform failed rc=0x%x", (unsigned)rc);
            return gxmm_scene_abort(rc);
        }
        /* v229: no rebind of the reserved ring pointer (see the UI path note). */
        rc = 0;
        (void)vbuf;
        if (rc != 0) {
            gm_log("[gxm-menu] set vertex default uniform buffer failed rc=0x%x", (unsigned)rc);
            return gxmm_scene_abort(rc);
        }
        rc = sceGxmReserveFragmentDefaultUniformBuffer(s_ctx, &fbuf);
        if (rc != 0 || fbuf == NULL) {
            gm_log("[gxm-menu] reserve fragment uniform buffer failed rc=0x%x", (unsigned)rc);
            return gxmm_scene_abort(rc);
        }
        rc = sceGxmSetUniformDataF(fbuf, s_tint_param, 0u, s_tint_comp, gxmm_white);
        if (rc != 0) {
            gm_log("[gxm-menu] set tint uniform failed rc=0x%x", (unsigned)rc);
            return gxmm_scene_abort(rc);
        }
        /* v229: no rebind of the reserved ring pointer (see the UI path note). */
        rc = 0;
        (void)fbuf;
        if (rc != 0) {
            gm_log("[gxm-menu] set fragment default uniform buffer failed rc=0x%x", (unsigned)rc);
            return gxmm_scene_abort(rc);
        }
    }
    sceGxmSetViewport(s_ctx, 480.0f, 480.0f, 272.0f, 272.0f, 0.5f, 0.5f); /* v232: the accepted scene's viewport */
    rc = sceGxmSetVertexStream(s_ctx, 0u, s_blks[B_VERTS].base);
    if (rc != 0) {
        gm_log("[gxm-menu] set vertex stream failed rc=0x%x", (unsigned)rc);
        return gxmm_scene_abort(rc);
    }
    rc = sceGxmSetFragmentTexture(s_ctx, 0u, &s_tex);
    if (rc != 0) {
        gm_log("[gxm-menu] set fragment texture failed rc=0x%x", (unsigned)rc);
        return gxmm_scene_abort(rc);
    }
    /* One draw call per text run, always handed the real index pointer: Vita3K returned
       SCE_GXM_ERROR_INVALID_POINTER for a NULL indexData even when the count was implied. */
    if (etc1) {
        rc = sceGxmSetFragmentTexture(s_ctx, 0u, &s_etc1_tex);
        if (rc != 0) {
            gm_log("[gxm-menu] set etc1 fragment texture failed rc=0x%x", (unsigned)rc);
            return gxmm_scene_abort(rc);
        }
        rc = sceGxmDraw(s_ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16,
                        (const unsigned short *)s_blks[B_INDEX].base + s_runs[0].idx,
                        s_runs[0].count);
        if (rc != 0) {
            gm_log("[gxm-menu] draw %s quad failed rc=0x%x", s_ubc_mode ? "ubc" : "etc1", (unsigned)rc);
            return gxmm_scene_abort(rc);
        }
        first_run = 1u;
        if (first_run < s_run_count) {
            /* The label: switch the same sampler back to the font atlas. */
            rc = sceGxmSetFragmentTexture(s_ctx, 0u, &s_tex);
            if (rc != 0) {
                gm_log("[gxm-menu] set label fragment texture failed rc=0x%x", (unsigned)rc);
                return gxmm_scene_abort(rc);
            }
        }
    }
    for (i = first_run; i < s_run_count; i++) {
        rc = sceGxmDraw(s_ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16,
                        (const unsigned short *)s_blks[B_INDEX].base + s_runs[i].idx,
                        s_runs[i].count);
        if (rc != 0) {
            gm_log("[gxm-menu] draw run %u failed rc=0x%x", i, (unsigned)rc);
            return gxmm_scene_abort(rc);
        }
    }
    rc = sceGxmEndScene(s_ctx, NULL, NULL);
    if (rc != 0) {
        gm_log("[gxm-menu] end scene failed rc=0x%x", (unsigned)rc);
        return rc;
    }
    sceGxmFinish(s_ctx); /* void in the SDK; this is the whole presentation barrier */

    memset(&fb, 0, sizeof fb);
    fb.size = sizeof fb;
    fb.base = s_blks[B_COLOR].base;
    fb.pitch = GXMM_W;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = GXMM_W;
    fb.height = GXMM_H;
    /* v220: flip through the display queue when active (the UI path explains why);
       the direct path stays exactly what the device accepted for the text menus. */
    if (s_queue_mode) {
        SceGxmSyncObject *const new_sync = s_flip_sync[s_flip_seq & 1u];
        SceGxmSyncObject *const old_sync = s_flip_sync[(s_flip_seq ^ 1u) & 1u];
        s_flip_data = s_ui_fb_base; /* v223: each entry carries THIS frame's address */
        const int add_rc = sceGxmDisplayQueueAddEntry(old_sync, new_sync, &s_flip_data);
        s_flip_seq++;
        if (add_rc != 0) {
            gm_log("[gxm-menu] display queue entry failed rc=0x%x; direct presentation from here",
                   (unsigned)add_rc);
            s_queue_mode = false;
        }
    }
    if (!s_queue_mode) {
        rc = sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
        if (rc != 0) {
            gm_log("[gxm-menu] set frame buffer failed rc=0x%x", (unsigned)rc);
            return rc;
        }
        /* v219: a NEXTFRAME set is waited for, never fire-and-forget. */
        rc = sceDisplayWaitSetFrameBuf();
        if (rc != 0) {
            gm_log("[gxm-menu] wait set frame buffer rc=0x%x (continue)", (unsigned)rc);
        }
    }
    return 0;
}

/* ---- native title-menu UI pack ------------------------------------------------------- */

/* Every GPU-visible block of the UI path, with its own unwind: a mapped block is unmapped
   before it is freed, exactly like the text path's blocks.  These are kept apart from
   s_blks[] on purpose: the text and ETC1 paths must keep their measured block set and their
   allocation sizes, so nothing here is added to their array or their teardown loop. */
typedef struct GxmUiBlk {
    SceUID uid;
    void *base;
    SceSize bytes;
    bool acquired;
    bool mapped;
} GxmUiBlk;

/* One texture of the pack: its GPU block, the descriptor built from the payload and the
   dimensions the format document carried (kept for the log lines). */
typedef struct GxmUiTex {
    GxmUiBlk blk;
    unsigned int width;
    unsigned int height;
    unsigned int format; /* 0 BC1, 1 BC3, 2 RGBA8 */
    SceGxmTexture tex;
} GxmUiTex;

static GxmUiBlk s_ui_tab_blk;   /* the pack's tex + quad tables, copied once (CPU only) */
static GxmUiBlk s_ui_desc_blk;  /* the GxmUiTex array */
static GxmUiBlk s_ui_white_blk; /* the white texture a tint-only quad samples */
static GxmUiTex *s_ui_tex;
static const unsigned char *s_ui_tex_tab;
static const unsigned char *s_ui_quad_tab;
static unsigned int s_ui_tex_count;
static unsigned int s_ui_quad_count;
static unsigned int s_ui_draw_count; /* quads with the visible flag */
static unsigned int s_ui_file_bytes;
static unsigned int s_ui_screen_w;
static unsigned int s_ui_screen_h;
static unsigned int s_ui_vert_bytes; /* sized from quad_count, page-rounded */
static unsigned int s_ui_idx_bytes;
static SceUID s_ui_fd = (SceUID)-1;
static SceGxmTexture s_ui_white_tex;
static bool s_ui_ready;
/* Operable-menu state: the cursor is an index into the selectable quad list (indices into
   the pack's quad table), rebuilt from the accepted pack; "selectable" is a visual criterion
   (visible, at least 24x16 px, not a near-full-screen backdrop), because the pack carries no
   semantic item list -- the log says the index, never an invented item name.  A select press
   flashes the quad for a fixed frame count through the same draw path (no new geometry). */
static unsigned int s_ui_sel[512u];
static unsigned int s_ui_sel_count;
static unsigned int s_ui_cursor;
static unsigned int s_ui_flash; /* frames left of a select flash */
static unsigned int s_ui_frames; /* rendered UI frames: the cursor pulse clock */
static bool s_ui_exit; /* v227: the original decide/cancel/+ asked to leave the title menu */
static unsigned int s_ui_draw_ok;   /* v229: real sceGxmDraw successes this frame */
static unsigned int s_ui_draw_fail; /* v229: real sceGxmDraw refusals this frame */
/* A stage window: when s_ui_stage_count is nonzero only quads [first, first+count) draw, the
   cursor stays off (a stage is a still, not an operable list), and the loop budget is the
   caller's.  The full show uses 0 = all quads with the operable cursor. */
static unsigned int s_ui_stage_first;
static unsigned int s_ui_stage_count;
static unsigned int s_ui_budget;
static unsigned int s_ui_move_edges; /* one log per direction, capped */
static unsigned int s_ui_presses;    /* one log per select, capped */

/* Little-endian reads spelled out byte by byte: the pack is little-endian by definition and
   this ARM target happens to be too, but the layout of a packed C struct is a compiler
   decision, so the parser never overlays one on the file. */
static uint32_t gxmm_ui_rd_u32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static float gxmm_ui_rd_f32(const unsigned char *p) {
    uint32_t bits = gxmm_ui_rd_u32(p);
    float f;

    memcpy(&f, &bits, sizeof f);
    return f;
}

/* A quad field is usable only when it is a real number: NaN compares unequal to itself and an
   infinity is caught by the magnitude bound.  1e9 is far outside any authored 1280x720 screen
   coordinate or UV, so this is a garbage check, not a layout opinion. */
static bool gxmm_ui_num_ok(float v) {
    return (v == v) && (v > -1.0e9f) && (v < 1.0e9f);
}

static bool gxmm_ui_pow2(unsigned int v) {
    return v != 0u && (v & (v - 1u)) == 0u;
}

static bool gxmm_ui_page_round(unsigned int bytes, unsigned int *out) {
    if (bytes == 0u || bytes > 0x7FFFF000u) {
        return false;
    }
    *out = (bytes + GXMM_UI_PAGE_MASK) & ~(unsigned int)GXMM_UI_PAGE_MASK;
    return true;
}

/* The payload length the dimensions themselves demand, in the tight (and, for these formats,
   identically sized) block-swizzled layout: BC1 8 B per 4x4 block, BC3 16 B, RGBA8 4 B per
   texel.  Width and height are bounded to 4096 and powers of two before this runs, so the
   product cannot wrap. */
static unsigned int gxmm_ui_tex_need(unsigned int w, unsigned int h, unsigned int format) {
    if (format == 2u) {
        return w * h * 4u;
    }
    return (w / 4u) * (h / 4u) * (format == 0u ? 8u : 16u);
}

/* USER_RW_UNCACHE, never CDRAM: a CDRAM request while the GXM rings still hold CDRAM is
   0x80024309, the same scar the text path carries.  bytes must already be page-rounded. */
static bool gxmm_ui_blk_alloc(GxmUiBlk *b, const char *name, SceSize bytes) {
    SceKernelAllocMemBlockOpt opt;
    SceUID uid;
    int rc;

    memset(&opt, 0, sizeof opt);
    opt.size = (SceSize)sizeof opt;
    uid = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, bytes, &opt);
    if (uid < 0) {
        gm_log("[gxm-menu] ui alloc %s (%u B) failed rc=0x%x", name, (unsigned)bytes,
               (unsigned)uid);
        return false;
    }
    rc = sceKernelGetMemBlockBase(uid, &b->base);
    if (rc != 0 || b->base == NULL) {
        gm_log("[gxm-menu] ui getbase %s failed rc=0x%x", name, (unsigned)rc);
        (void)sceKernelFreeMemBlock(uid);
        return false;
    }
    b->uid = uid;
    b->bytes = bytes;
    b->acquired = true;
    b->mapped = false;
    return true;
}

static void gxmm_ui_blk_free(GxmUiBlk *b) {
    int rc;

    if (!b->acquired) {
        return;
    }
    if (b->mapped) {
        rc = sceGxmUnmapMemory(b->base);
        if (rc != 0) {
            gm_log("[gxm-menu] ui unmap block failed rc=0x%x", (unsigned)rc);
        }
        b->mapped = false;
    }
    rc = sceKernelFreeMemBlock(b->uid);
    if (rc != 0) {
        gm_log("[gxm-menu] ui free block failed rc=0x%x", (unsigned)rc);
    }
    b->acquired = false;
    b->base = NULL;
    b->bytes = 0u;
    b->uid = (SceUID)-1;
}

/* A short pread is a real failure: the payload is not where the table says it is, and a
   half-filled texture would sample as garbage instead of reporting anything. */
static bool gxmm_ui_pread(SceUID fd, void *dst, unsigned int bytes, unsigned int off,
                          const char *what) {
    int rc;

    if (bytes == 0u) {
        return true;
    }
    if (off > s_ui_file_bytes || bytes > s_ui_file_bytes - off) {
        gm_log("[gxm-menu] ui %s outside the pack (off=%u bytes=%u file=%u)", what, off, bytes,
               s_ui_file_bytes);
        return false;
    }
    rc = sceIoPread(fd, dst, (SceSize)bytes, (SceOff)off);
    if (rc < 0) {
        gm_log("[gxm-menu] ui read %s failed rc=0x%x (off=%u bytes=%u)", what, (unsigned)rc,
               off, bytes);
        return false;
    }
    if ((unsigned int)rc != bytes) {
        gm_log("[gxm-menu] ui read %s short rc=%d want=%u (off=%u)", what, rc, bytes, off);
        return false;
    }
    return true;
}

/* Back to "nothing of the UI path is owned".  Called at the top of gxmm_show_common, before
   anything is acquired, so the text/ETC1 paths run through it as a no-op. */
static void gxmm_ui_reset_state(void) {
    memset(&s_ui_tab_blk, 0, sizeof s_ui_tab_blk);
    memset(&s_ui_desc_blk, 0, sizeof s_ui_desc_blk);
    memset(&s_ui_white_blk, 0, sizeof s_ui_white_blk);
    memset(&s_ui_white_tex, 0, sizeof s_ui_white_tex);
    s_ui_tex = NULL;
    s_ui_tex_tab = NULL;
    s_ui_quad_tab = NULL;
    s_ui_tex_count = 0u;
    s_ui_quad_count = 0u;
    s_ui_draw_count = 0u;
    s_ui_file_bytes = 0u;
    s_ui_screen_w = 0u;
    s_ui_screen_h = 0u;
    s_ui_vert_bytes = 0u;
    s_ui_idx_bytes = 0u;
    s_ui_fd = (SceUID)-1;
    s_ui_ready = false;
    s_ui_sel_count = 0u;
    s_ui_cursor = 0u;
    s_ui_flash = 0u;
    s_ui_move_edges = 0u;
    s_ui_presses = 0u;
    s_ui_frames = 0u;
    s_ui_exit = false;
    s_flip_seq = 0u;
    s_color2_ok = false; /* set again when this show's second buffer maps */
    s_probe_ok = false;
    /* v223: the stage window and budget are NOT reset here -- gxmm_show_common calls this
       at its top, which would wipe what gxm_menu_show_ui_stage set BEFORE calling in (the
       measured effect: every stage ran as the full interactive view with the 30-minute
       budget instead of its own window and 240 frames).  Each entry point owns them now:
       show_ui zeroes them, show_ui_stage sets them. */
}

/* Unwinds the whole UI path.  Idempotent and safe when nothing was acquired, which is what
   lets the early failure paths (provider start, borrow) call it without testing anything. */
static void gxmm_ui_release(void) {
    unsigned int i;
    int rc;

    if (s_ui_tex != NULL) {
        for (i = 0u; i < s_ui_tex_count; i++) {
            gxmm_ui_blk_free(&s_ui_tex[i].blk);
        }
        s_ui_tex = NULL;
    }
    gxmm_ui_blk_free(&s_ui_white_blk);
    gxmm_ui_blk_free(&s_ui_desc_blk);
    gxmm_ui_blk_free(&s_ui_tab_blk);
    if (s_ui_fd >= 0) {
        rc = sceIoClose(s_ui_fd);
        if (rc != 0) {
            gm_log("[gxm-menu] ui pack close failed rc=0x%x", (unsigned)rc);
        }
        s_ui_fd = (SceUID)-1;
    }
    s_ui_tex_tab = NULL;
    s_ui_quad_tab = NULL;
    s_ui_tex_count = 0u;
    s_ui_quad_count = 0u;
    s_ui_draw_count = 0u;
    s_ui_file_bytes = 0u;
    s_ui_screen_w = 0u;
    s_ui_screen_h = 0u;
    s_ui_vert_bytes = 0u;
    s_ui_idx_bytes = 0u;
    s_ui_ready = false;
}

/* Opens the pack, validates every header field, table range and payload range, and copies the
   two tables into one block.  Runs BEFORE the provider is started and before the borrow, so a
   deployment that has no pack costs no GXM state at all; the GPU blocks and the texture
   descriptors are built later, inside the borrow, by gxmm_ui_textures_load. */
static bool gxmm_ui_pack_open(const char *path) {
    unsigned char hdr[GXMM_PACK_HDR_BYTES];
    SceOff fsize;
    unsigned int version;
    unsigned int coord;
    unsigned int tex_off;
    unsigned int quad_off;
    unsigned int page_bytes;
    unsigned int i;

    s_ui_fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (s_ui_fd < 0) {
        gm_log("[gxm-menu] ui pack open %s failed rc=0x%x (not deployed)", path,
               (unsigned)s_ui_fd);
        s_ui_fd = (SceUID)-1;
        return false;
    }
    fsize = sceIoLseek(s_ui_fd, 0, SCE_SEEK_END);
    if (fsize < (SceOff)GXMM_PACK_HDR_BYTES || fsize > (SceOff)GXMM_PACK_MAX_BYTES) {
        gm_log("[gxm-menu] ui pack %s size=%lld refused (need %u..%u bytes, rc=0x%x)", path,
               (long long)fsize, (unsigned)GXMM_PACK_HDR_BYTES, (unsigned)GXMM_PACK_MAX_BYTES,
               (unsigned)SCE_GXM_ERROR_INVALID_VALUE);
        goto fail;
    }
    s_ui_file_bytes = (unsigned int)fsize;
    if (!gxmm_ui_pread(s_ui_fd, hdr, GXMM_PACK_HDR_BYTES, 0u, "header")) {
        goto fail;
    }
    if (memcmp(hdr, "MENU", 4u) != 0) {
        gm_log("[gxm-menu] ui pack magic %02x%02x%02x%02x != 'MENU'", (unsigned)hdr[0],
               (unsigned)hdr[1], (unsigned)hdr[2], (unsigned)hdr[3]);
        goto fail;
    }
    version = gxmm_ui_rd_u32(hdr + 4u);
    s_ui_screen_w = gxmm_ui_rd_u32(hdr + 8u);
    s_ui_screen_h = gxmm_ui_rd_u32(hdr + 12u);
    s_ui_tex_count = gxmm_ui_rd_u32(hdr + 16u);
    s_ui_quad_count = gxmm_ui_rd_u32(hdr + 20u);
    tex_off = gxmm_ui_rd_u32(hdr + 24u);
    quad_off = gxmm_ui_rd_u32(hdr + 28u);
    coord = gxmm_ui_rd_u32(hdr + 32u);
    gm_log("[gxm-menu] ui pack %s bytes=%u v=%u screen=%ux%u coord=%u tex=%u@%u quad=%u@%u",
           path, s_ui_file_bytes, version, s_ui_screen_w, s_ui_screen_h, coord, s_ui_tex_count,
           tex_off, s_ui_quad_count, quad_off);
    if (version != 1u) {
        gm_log("[gxm-menu] ui pack version=%u refused (this reader implements 1)", version);
        goto fail;
    }
    if (s_ui_screen_w == 0u || s_ui_screen_h == 0u || s_ui_screen_w > 16384u ||
        s_ui_screen_h > 16384u) {
        gm_log("[gxm-menu] ui pack screen=%ux%u refused (prescale source)", s_ui_screen_w,
               s_ui_screen_h);
        goto fail;
    }
    if (coord != 0u) {
        /* 0 = absolute screen pixels is the only mode the format defines; a pack that wants a
           different coordinate space needs a reader for it, not a guess here. */
        gm_log("[gxm-menu] ui pack coord_mode=%u refused (only 0 = absolute screen px)", coord);
        goto fail;
    }
    if (s_ui_tex_count > GXMM_UI_MAX_TEX) {
        gm_log("[gxm-menu] ui pack tex_count=%u refused (bound %u)", s_ui_tex_count,
               (unsigned)GXMM_UI_MAX_TEX);
        goto fail;
    }
    if (s_ui_quad_count == 0u || s_ui_quad_count > GXMM_UI_MAX_QUADS) {
        gm_log("[gxm-menu] ui pack quad_count=%u refused (bound %u: 4 vertices each must stay "
               "inside a U16 index source)", s_ui_quad_count, (unsigned)GXMM_UI_MAX_QUADS);
        goto fail;
    }
    /* Subtraction, not offset+size: a wrapped 32-bit sum must not pass as "inside the file". */
    if (tex_off < GXMM_PACK_HDR_BYTES || tex_off > s_ui_file_bytes ||
        s_ui_tex_count > (s_ui_file_bytes - tex_off) / GXMM_PACK_TEX_BYTES) {
        gm_log("[gxm-menu] ui pack tex table %u+%u*20 outside file=%u refused", tex_off,
               s_ui_tex_count, s_ui_file_bytes);
        goto fail;
    }
    if (quad_off < GXMM_PACK_HDR_BYTES || quad_off > s_ui_file_bytes ||
        s_ui_quad_count > (s_ui_file_bytes - quad_off) / GXMM_PACK_QUAD_BYTES) {
        gm_log("[gxm-menu] ui pack quad table %u+%u*48 outside file=%u refused", quad_off,
               s_ui_quad_count, s_ui_file_bytes);
        goto fail;
    }
    if (quad_off < tex_off + s_ui_tex_count * GXMM_PACK_TEX_BYTES) {
        gm_log("[gxm-menu] ui pack tables overlap (tex %u+%u*20, quad %u)", tex_off,
               s_ui_tex_count, quad_off);
        goto fail;
    }

    /* Both tables into one owned block: tex entries first, then the quad entries. */
    if (!gxmm_ui_page_round(s_ui_tex_count * GXMM_PACK_TEX_BYTES +
                                s_ui_quad_count * GXMM_PACK_QUAD_BYTES,
                            &page_bytes)) {
        gm_log("[gxm-menu] ui pack table size overflow refused");
        goto fail;
    }
    if (!gxmm_ui_blk_alloc(&s_ui_tab_blk, "gxmm_ui_tab", (SceSize)page_bytes)) {
        goto fail;
    }
    s_ui_tex_tab = (const unsigned char *)s_ui_tab_blk.base;
    s_ui_quad_tab = s_ui_tex_tab + s_ui_tex_count * GXMM_PACK_TEX_BYTES;
    if (!gxmm_ui_pread(s_ui_fd, (void *)s_ui_tex_tab,
                       s_ui_tex_count * GXMM_PACK_TEX_BYTES, tex_off, "tex table") ||
        !gxmm_ui_pread(s_ui_fd, (void *)s_ui_quad_tab,
                       s_ui_quad_count * GXMM_PACK_QUAD_BYTES, quad_off, "quad table")) {
        goto fail;
    }

    /* Every texture entry: format, power-of-two dimensions (the block-swizzled payload has no
       other shape), the length its own dimensions demand, and the payload range in the file. */
    for (i = 0u; i < s_ui_tex_count; i++) {
        const unsigned char *e = s_ui_tex_tab + (size_t)i * GXMM_PACK_TEX_BYTES;
        unsigned int w = gxmm_ui_rd_u32(e + 0u);
        unsigned int h = gxmm_ui_rd_u32(e + 4u);
        unsigned int format = gxmm_ui_rd_u32(e + 8u);
        unsigned int bytes = gxmm_ui_rd_u32(e + 12u);
        unsigned int off = gxmm_ui_rd_u32(e + 16u);
        unsigned int need;

        if (format > 2u) {
            gm_log("[gxm-menu] ui tex%u format=%u refused (0=BC1 1=BC3 2=RGBA8)", i, format);
            goto fail;
        }
        if (w == 0u || h == 0u || w > GXMM_UI_MAX_TEX_DIM || h > GXMM_UI_MAX_TEX_DIM) {
            gm_log("[gxm-menu] ui tex%u %ux%u refused (1..%u)", i, w, h,
                   (unsigned)GXMM_UI_MAX_TEX_DIM);
            goto fail;
        }
        if (!gxmm_ui_pow2(w) || !gxmm_ui_pow2(h) ||
            (format != 2u && (((w & 3u) != 0u) || ((h & 3u) != 0u)))) {
            gm_log("[gxm-menu] ui tex%u %ux%u format=%u refused: the swizzled block layout needs "
                   "power-of-two dims (multiples of 4 for BC)", i, w, h, format);
            goto fail;
        }
        need = gxmm_ui_tex_need(w, h, format);
        if (bytes < need) {
            gm_log("[gxm-menu] ui tex%u %ux%u format=%u payload=%u refused (needs %u B)", i, w,
                   h, format, bytes, need);
            goto fail;
        }
        if (off > s_ui_file_bytes || bytes > s_ui_file_bytes - off) {
            gm_log("[gxm-menu] ui tex%u payload %u@%u outside file=%u refused", i, bytes, off,
                   s_ui_file_bytes);
            goto fail;
        }
        gm_log("[gxm-menu] ui tex%u %ux%u %s payload=%u@%u (need %u)", i, w, h,
               format == 0u ? "UBC1_ABGR (BC1)" : format == 1u ? "UBC3_ABGR (BC3)"
                                                           : "A8B8G8R8 (RGBA8)",
               bytes, off, need);
    }

    /* The descriptors live in their own block; a pack with no textures (every quad a tint) is
       legal and then there is nothing to allocate. */
    if (s_ui_tex_count != 0u) {
        unsigned int desc_bytes = s_ui_tex_count * (unsigned int)sizeof(GxmUiTex);
        if (!gxmm_ui_page_round(desc_bytes, &page_bytes) ||
            !gxmm_ui_blk_alloc(&s_ui_desc_blk, "gxmm_ui_desc", (SceSize)page_bytes)) {
            goto fail;
        }
        memset(s_ui_desc_blk.base, 0, page_bytes);
        s_ui_tex = (GxmUiTex *)s_ui_desc_blk.base;
        for (i = 0u; i < s_ui_tex_count; i++) {
            s_ui_tex[i].blk.uid = (SceUID)-1;
            s_ui_tex[i].blk.acquired = false;
            s_ui_tex[i].blk.mapped = false;
        }
    }

    /* Every quad: eight real numbers, a texture index that exists or the tint-only sentinel, and
       no undefined flag bits.  A misaligned or differently strided table fails here instead of
       drawing noise, which is the whole reason the fields are checked one by one. */
    s_ui_draw_count = 0u;
    for (i = 0u; i < s_ui_quad_count; i++) {
        const unsigned char *e = s_ui_quad_tab + (size_t)i * GXMM_PACK_QUAD_BYTES;
        unsigned int tex_index;
        unsigned int flags;
        unsigned int k;

        for (k = 0u; k < 8u; k++) {
            float f = gxmm_ui_rd_f32(e + k * 4u);
            if (!gxmm_ui_num_ok(f)) {
                gm_log("[gxm-menu] ui quad%u field%u is not a finite number; pack refused", i, k);
                goto fail;
            }
        }
        tex_index = gxmm_ui_rd_u32(e + 36u);
        flags = gxmm_ui_rd_u32(e + 40u);
        if (tex_index != GXMM_UI_TEX_NONE && tex_index >= s_ui_tex_count) {
            gm_log("[gxm-menu] ui quad%u tex_index=%u but the pack carries %u; refused", i,
                   tex_index, s_ui_tex_count);
            goto fail;
        }
        if ((flags & ~(unsigned int)GXMM_UI_FLAG_VISIBLE) != 0u) {
            gm_log("[gxm-menu] ui quad%u flags=0x%x has undefined bits; refused", i, flags);
            goto fail;
        }
        if ((flags & GXMM_UI_FLAG_VISIBLE) != 0u) {
            s_ui_draw_count++;
            /* The selectable set: visible, a real target (>= 24x16 px) and not a near-full-screen
               backdrop.  The pack has no item semantics; this is a visual criterion and the log
               below states the count and the first index, never an item name. */
            {
                float qw = gxmm_ui_rd_f32(e + 8u);
                float qh = gxmm_ui_rd_f32(e + 12u);
                if (qw >= 24.0f && qh >= 16.0f &&
                    (qw * qh) < 0.9f * (float)s_ui_screen_w * (float)s_ui_screen_h &&
                    s_ui_sel_count < (unsigned)(sizeof s_ui_sel / sizeof s_ui_sel[0])) {
                    s_ui_sel[s_ui_sel_count++] = i;
                }
            }
        }
    }
    if (s_ui_draw_count == 0u) {
        gm_log("[gxm-menu] ui pack has no quad with the visible flag; nothing to draw, refused");
        goto fail;
    }
    if (s_ui_draw_count > GXMM_UI_MAX_DRAWS) {
        gm_log("[gxm-menu] ui pack would submit %u draws per frame; bound is %u (the GXM "
               "parameter buffer is 1 MiB); refused", s_ui_draw_count,
               (unsigned)GXMM_UI_MAX_DRAWS);
        goto fail;
    }

    /* The shared vertex/index blocks are sized from the text path's line count; the UI path
       needs one 24 B vertex per corner of every quad and one U16 index per corner. */
    if (!gxmm_ui_page_round(s_ui_quad_count * 4u * GXMM_UI_VERTEX_BYTES, &s_ui_vert_bytes) ||
        !gxmm_ui_page_round(s_ui_quad_count * 4u * 2u, &s_ui_idx_bytes)) {
        gm_log("[gxm-menu] ui vertex/index size overflow refused");
        goto fail;
    }
    gm_log("[gxm-menu] ui pack accepted: %u quads (%u visible), %u textures, screen %ux%u, "
           "verts=%u idx=%u B", s_ui_quad_count, s_ui_draw_count, s_ui_tex_count,
           s_ui_screen_w, s_ui_screen_h, s_ui_vert_bytes, s_ui_idx_bytes);
    gm_log("[gxm-menu] ui selectable quads: %u (cursor starts at quad %u; the pack carries no "
           "item names, so the cursor is reported by quad index only)", s_ui_sel_count,
           s_ui_sel_count != 0u ? s_ui_sel[0] : 0xFFFFFFFFu);
    return true;

fail:
    gxmm_ui_release();
    return false;
}

/* 16x16 white A8B8G8R8, sampled by a quad whose texture index is the tint-only sentinel: the
   fragment program computes tex2D(tex, uv) * tint, so a white source makes the tint the colour.
   16x16 and not 1x1 because the swizzled layout is defined over power-of-two block grids. */
static bool gxmm_ui_white_load(void) {
    int rc;

    if (!gxmm_ui_blk_alloc(&s_ui_white_blk, "gxmm_ui_white", (SceSize)GXMM_UI_WHITE_BYTES)) {
        return false;
    }
    /* v227: the tint-only quad's white texture is BC1, not RGBA8.  Measured on the device:
     * sceGxmDraw answered 0x805b001f for the 16x16 A8B8G8R8 swizzled white texture on all 240
     * frames of the first flow screen, while every BC1/BC3 pack texture in the menu drew fine.
     * A BC1 block of two identical RGB565 white endpoints and all-zero indices decodes to white
     * in every texel, so filling the whole block with that one 8-byte pattern is white under
     * ANY swizzle order -- no layout arithmetic is needed or claimed. */
    {
        static const unsigned char white_bc1[8] = {0xFFu, 0xFFu, 0xFFu, 0xFFu,
                                                   0x00u, 0x00u, 0x00u, 0x00u};
        unsigned char *dst = (unsigned char *)s_ui_white_blk.base;
        for (SceSize off = 0u; off + 8u <= (SceSize)GXMM_UI_WHITE_BYTES; off += 8u) {
            memcpy(dst + off, white_bc1, sizeof white_bc1);
        }
    }
    rc = sceGxmMapMemory(s_ui_white_blk.base, s_ui_white_blk.bytes, SCE_GXM_MEMORY_ATTRIB_READ);
    if (rc != 0) {
        gm_log("[gxm-menu] ui white map failed rc=0x%x", (unsigned)rc);
        return false;
    }
    s_ui_white_blk.mapped = true;
    memset(&s_ui_white_tex, 0, sizeof s_ui_white_tex);
    rc = sceGxmTextureInitSwizzled(&s_ui_white_tex, s_ui_white_blk.base,
                                   SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR, GXMM_UI_WHITE_DIM,
                                   GXMM_UI_WHITE_DIM, 1u);
    if (rc != 0) {
        gm_log("[gxm-menu] ui white texture init failed rc=0x%x", (unsigned)rc);
        return false;
    }
    rc = sceGxmTextureSetMinFilter(&s_ui_white_tex, SCE_GXM_TEXTURE_FILTER_POINT);
    if (rc == 0) {
        rc = sceGxmTextureSetMagFilter(&s_ui_white_tex, SCE_GXM_TEXTURE_FILTER_POINT);
    }
    if (rc == 0) {
        rc = sceGxmTextureSetUAddrMode(&s_ui_white_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    }
    if (rc == 0) {
        rc = sceGxmTextureSetVAddrMode(&s_ui_white_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    }
    if (rc != 0) {
        gm_log("[gxm-menu] ui white texture state failed rc=0x%x", (unsigned)rc);
        return false;
    }
    return true;
}

/* Loads one GPU block per pack texture, in a page-rounded USER_RW_UNCACHE block that is mapped
   READ before the descriptor is built: sceGxmTextureInitSwizzled only, because InitLinear
   answered 0x805b0009 (UNSUPPORTED) on the device for a compressed surface.  The payload is
   copied straight from the pack into the mapped block, so no ordinary heap memory is ever
   sampled by the GPU.  Filters are LINEAR min/mag like gxm_scene's accepted sheet path (a
   1280x720 source prescaled to 960x544 is a downscale; POINT aliases), with CLAMP instead of
   that path's REPEAT because a UI quad's UVs are a 0..1 slice of its own texture, not tiled
   scene coordinates. */
static bool gxmm_ui_textures_load(void) {
    unsigned int i;

    for (i = 0u; i < s_ui_tex_count; i++) {
        GxmUiTex *t = &s_ui_tex[i];
        const unsigned char *e = s_ui_tex_tab + (size_t)i * GXMM_PACK_TEX_BYTES;
        unsigned int w = gxmm_ui_rd_u32(e + 0u);
        unsigned int h = gxmm_ui_rd_u32(e + 4u);
        unsigned int format = gxmm_ui_rd_u32(e + 8u);
        unsigned int bytes = gxmm_ui_rd_u32(e + 12u);
        unsigned int off = gxmm_ui_rd_u32(e + 16u);
        unsigned int page_bytes;
        SceGxmTextureFormat gxf;
        int rc;

        t->width = w;
        t->height = h;
        t->format = format;
        /* v236: a stage show draws only its own quad window, so map only the textures that
         * window references.  The flow pack carries four 2 MiB textures (8 MiB mapped) while
         * the menu maps 3.8 MiB, and every flow draw is refused 0x805b001f -- a code next to
         * the INVALID_TEXTURE_* family -- while the menu's draws all succeed.  Loading one
         * stage's texture at a time both cuts the mapped footprint to what is actually
         * sampled and separates "too much texture memory" from "this one texture format".
         * Skipped entries stay zeroed and are never sampled: the stage draws only its own
         * quads, and those reference only loaded textures. */
        if (s_ui_stage_count != 0u) {
            bool needed = false;
            unsigned int qend = s_ui_stage_first + s_ui_stage_count;
            if (qend > s_ui_quad_count) {
                qend = s_ui_quad_count;
            }
            for (unsigned int q = s_ui_stage_first; q < qend; q++) {
                const unsigned char *qe = s_ui_quad_tab + (size_t)q * GXMM_PACK_QUAD_BYTES;
                if (gxmm_ui_rd_u32(qe + 36u) == i) {
                    needed = true;
                    break;
                }
            }
            if (!needed) {
                gm_log("[gxm-menu] ui tex%u %ux%u not referenced by stage quads [%u..%u): "
                       "not mapped", i, w, h, s_ui_stage_first, qend);
                continue;
            }
        }
        if (!gxmm_ui_page_round(bytes, &page_bytes) ||
            !gxmm_ui_blk_alloc(&t->blk, "gxmm_ui_tex", (SceSize)page_bytes)) {
            return false;
        }
        if (!gxmm_ui_pread(s_ui_fd, t->blk.base, bytes, off, "texture payload")) {
            return false;
        }
        rc = sceGxmMapMemory(t->blk.base, t->blk.bytes, SCE_GXM_MEMORY_ATTRIB_READ);
        if (rc != 0) {
            gm_log("[gxm-menu] ui tex%u map failed rc=0x%x", i, (unsigned)rc);
            return false;
        }
        t->blk.mapped = true;
        gxf = format == 0u ? SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR
                           : format == 1u ? SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR
                                          : SCE_GXM_TEXTURE_FORMAT_A8B8G8R8;
        memset(&t->tex, 0, sizeof t->tex);
        rc = sceGxmTextureInitSwizzled(&t->tex, t->blk.base, gxf, w, h, 1u);
        if (rc != 0) {
            gm_log("[gxm-menu] ui tex%u swizzled init failed rc=0x%x", i, (unsigned)rc);
            return false;
        }
        rc = sceGxmTextureSetMinFilter(&t->tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
        if (rc == 0) {
            rc = sceGxmTextureSetMagFilter(&t->tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
        }
        if (rc == 0) {
            rc = sceGxmTextureSetUAddrMode(&t->tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
        }
        if (rc == 0) {
            rc = sceGxmTextureSetVAddrMode(&t->tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
        }
        if (rc != 0) {
            gm_log("[gxm-menu] ui tex%u filter/address failed rc=0x%x", i, (unsigned)rc);
            return false;
        }
        gm_log("[gxm-menu] ui tex%u %ux%u fmt=%u base=%08x bytes=%u in block %u B, swizzled, "
               "clamp, linear", i, t->width, t->height, t->format,
               (unsigned)(uintptr_t)t->blk.base, bytes, page_bytes);
    }
    return true;
}

/* Writes all four corners of every quad into the shared vertex block (one 24 B vertex per
   corner: pos float4 at offset 0, uv float2 at offset 16) and the matching U16 indices.  The
   position convention is the accepted one from gxmm_build_etc1_quad: a target pixel (px, py)
   is (px/543, py/959), which the mandated viewport (0, 543, 0, 959, 0, 1) turns back into
   exactly that pixel.  The pack's coordinates are its own screen size, so every corner is
   prescaled by 960/screen_w and 544/screen_h first.  Quads are in ascending priority:
   drawing them in file order is what lets a later quad cover an earlier one, and no sorting,
   merging or batching happens here - one quad is one draw with its own uniforms. */
static void gxmm_ui_build_geometry(void) {
    float *v = (float *)s_blks[B_VERTS].base;
    unsigned short *idx = (unsigned short *)s_blks[B_INDEX].base;
    float sx = (float)GXMM_W / (float)s_ui_screen_w;
    float sy = (float)GXMM_H / (float)s_ui_screen_h;
    unsigned int i;
    unsigned int k;

    for (i = 0u; i < s_ui_quad_count; i++) {
        const unsigned char *e = s_ui_quad_tab + (size_t)i * GXMM_PACK_QUAD_BYTES;
        float x = gxmm_ui_rd_f32(e + 0u) * sx;
        float y = gxmm_ui_rd_f32(e + 4u) * sy;
        float w = gxmm_ui_rd_f32(e + 8u) * sx;
        float h = gxmm_ui_rd_f32(e + 12u) * sy;
        float u0 = gxmm_ui_rd_f32(e + 16u);
        float v0 = gxmm_ui_rd_f32(e + 20u);
        float u1 = gxmm_ui_rd_f32(e + 24u);
        float v1 = gxmm_ui_rd_f32(e + 28u);
        float px[4];
        float py[4];
        float uu[4];
        float vv[4];

        /* A negative width/height is a mirrored quad, which the authored tables may contain:
           the corner is x + w, so the geometry follows the sign and the UVs stay paired with
           the corners they were authored for. */
        px[0] = x;
        px[1] = x + w;
        px[2] = x + w;
        px[3] = x;
        py[0] = y;
        py[1] = y;
        py[2] = y + h;
        py[3] = y + h;
        uu[0] = u0;
        uu[1] = u1;
        uu[2] = u1;
        uu[3] = u0;
        vv[0] = v0;
        vv[1] = v0;
        vv[2] = v1;
        vv[3] = v1;
        for (k = 0u; k < 4u; k++) {
            float *p = v + ((size_t)i * 4u + k) * 6u;
            unsigned int vn = i * 4u + k;

            /* v232: NDC for the accepted viewport (480,480,272,272,.5,.5):
             * window = offset + scale * ndc, so ndc = (pixel / extent) * 2 - 1 maps
             * [0,extent] onto [-1,1] -- the whole screen, no clipping.  The old
             * px/543 with scale 543 put every pixel right of column 543 outside the
             * clip volume, which silently threw away most of the menu. */
            p[0] = (px[k] / (float)GXMM_W) * 2.0f - 1.0f;
            p[1] = (py[k] / (float)GXMM_H) * 2.0f - 1.0f;
            p[2] = 0.0f;
            p[3] = 1.0f;
            p[4] = uu[k];
            p[5] = vv[k];
            idx[i * 4u + k] = (unsigned short)vn;
        }
    }
}

/* One quad's draw, repeated for every visible quad: reserve, write and bind the vertex default
   uniform buffer, then the fragment one, then the texture, then the draw.  This is the v64
   accepted per-Draw lifecycle (the hardware answered NOT_WITHIN_SCENE 0x805b0006 for an
   upload hoisted out of the scene), so it is not lifted out of the loop and the two draws do
   not share a reservation.  The index pointer is always the real address of that quad's four
   indices: a NULL indexData returned SCE_GXM_ERROR_INVALID_POINTER on the device. */
static int gxmm_ui_draw_one(unsigned int index, const SceGxmTexture *tex, const float *tint) {
    void *vbuf = NULL;
    void *fbuf = NULL;
    int rc;

    rc = sceGxmReserveVertexDefaultUniformBuffer(s_ctx, &vbuf);
    if (rc != 0 || vbuf == NULL) {
        gm_log("[gxm-menu] ui quad%u reserve vertex uniform failed rc=0x%x", index,
               (unsigned)rc);
        return gxmm_scene_abort(rc);
    }
    rc = sceGxmSetUniformDataF(vbuf, s_mvp_param, 0u, s_mvp_comp, gxmm_identity);
    if (rc != 0) {
        gm_log("[gxm-menu] ui quad%u set mvp uniform failed rc=0x%x", index, (unsigned)rc);
        return gxmm_scene_abort(rc);
    }
    /* v229: NO sceGxmSetVertexDefaultUniformBuffer here.  The device-accepted scene's
     * per-draw sequence is Reserve -> write -> ReserveF -> write -> SetFragmentTexture ->
     * Draw, and it deliberately does NOT rebind the reserved ring pointers.  This module
     * did rebind them, and every sceGxmDraw answered 0x805b001f on the device while the
     * same GXP programs drew 56/56 in the accepted scene.  The reservation already binds
     * the buffer for this draw. */
    rc = sceGxmReserveFragmentDefaultUniformBuffer(s_ctx, &fbuf);
    if (rc != 0 || fbuf == NULL) {
        gm_log("[gxm-menu] ui quad%u reserve fragment uniform failed rc=0x%x", index,
               (unsigned)rc);
        return gxmm_scene_abort(rc);
    }
    rc = sceGxmSetUniformDataF(fbuf, s_tint_param, 0u, s_tint_comp, tint);
    if (rc != 0) {
        gm_log("[gxm-menu] ui quad%u set tint uniform failed rc=0x%x", index, (unsigned)rc);
        return gxmm_scene_abort(rc);
    }
    /* v229: no fragment rebind either -- see the vertex note above. */
    rc = sceGxmSetFragmentTexture(s_ctx, 0u, tex);
    if (rc != 0) {
        gm_log("[gxm-menu] ui quad%u set fragment texture failed rc=0x%x", index, (unsigned)rc);
        return gxmm_scene_abort(rc);
    }
    rc = sceGxmDraw(s_ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16,
                    (const unsigned short *)s_blks[B_INDEX].base + index * 4u, 4u);
    if (rc != 0) {
        /* v227: a refused draw is reported and the quad is SKIPPED -- the scene itself is
         * still valid, so ending it here (the old behaviour) threw away every other quad of
         * the screen because one backdrop could not be drawn.  Logged for the first few
         * occurrences only: the loop would otherwise print one line per quad per frame. */
        static unsigned int s_draw_fail_logged;
        if (s_draw_fail_logged < 6u) {
            s_draw_fail_logged++;
            gm_log("[gxm-menu] ui quad%u draw failed rc=0x%x (quad skipped, frame continues)",
                   index, (unsigned)rc);
        }
        return rc;
    }
    return 0;
}

/* One UI frame: the background stays a CPU memset of the colour block (no clear call, exactly
   like every other path here), then one scene with one draw per visible quad, then
   sceGxmFinish + sceDisplaySetFrameBuf as the presentation (the device refused the display
   queue).  Every in-scene failure goes through gxmm_scene_abort so the scene is ended and the
   next frame cannot answer WITHIN_SCENE (0x805b0007). */
/* One control poll for the operable menu, on the ORIGINAL button functions (see
 * gxm_menu_skip_held for the position mapping): the D-pad moves the cursor, CIRCLE is the
 * original A (decide) and CROSS is the original B (cancel), START is the original +.  Decide
 * flashes the selection and then leaves the menu the way choosing a title item does; cancel
 * and + leave it too.  Everything is reported by quad index: the pack carries no item names
 * and none are invented here, so no item ACTION is claimed either. */
static void gxmm_ui_input(unsigned int frame) {
    SceCtrlData data;
    int rc;
    unsigned int before = s_ui_cursor;

    rc = sceCtrlPeekBufferPositive(0, &data, 1);
    if (rc < 1) {
        if (!s_ctrl_fail_logged) {
            s_ctrl_fail_logged = true;
            gm_log("[gxm-menu] ctrl peek failed rc=0x%x", (unsigned)rc);
        }
        return;
    }
    if (s_ui_sel_count > 0u) {
        if (data.buttons & (SCE_CTRL_UP | SCE_CTRL_LEFT)) {
            s_ui_cursor = (s_ui_cursor + s_ui_sel_count - 1u) % s_ui_sel_count;
        }
        if (data.buttons & (SCE_CTRL_DOWN | SCE_CTRL_RIGHT)) {
            s_ui_cursor = (s_ui_cursor + 1u) % s_ui_sel_count;
        }
        if (s_ui_cursor != before && s_ui_move_edges < 8u) {
            s_ui_move_edges++;
            gm_log("[gxm-menu] ui cursor -> quad %u (of %u selectable) at frame %u",
                   s_ui_sel[s_ui_cursor], s_ui_sel_count, frame);
        }
        if (data.buttons & SCE_CTRL_CIRCLE) { /* the original A: decide */
            if (s_ui_flash == 0u && s_ui_presses < 8u) {
                s_ui_presses++;
                gm_log("[gxm-menu] ui decide (original A = CIRCLE) on quad %u; no item action "
                       "is claimed: the pack has no item semantics", s_ui_sel[s_ui_cursor]);
            }
            s_ui_flash = 20u;
            s_ui_exit = true; /* choosing a title item leaves the title screen */
        }
    }
    if (data.buttons & SCE_CTRL_CROSS) { /* the original B: cancel */
        if (s_ui_presses < 8u) {
            s_ui_presses++;
            gm_log("[gxm-menu] ui cancel (original B = CROSS): leaving the title menu");
        }
        s_ui_exit = true;
    }
    if (data.buttons & SCE_CTRL_START) { /* the original + */
        gm_log("[gxm-menu] ui start (original + = START): leaving the title menu");
        s_ui_exit = true;
    }
    if (s_ui_flash > 0u) {
        s_ui_flash--;
    }
}

static int gxmm_render_frame_ui(void) {
    int rc;
    unsigned int i;
    SceDisplayFrameBuf fb;

    s_ui_frames++; /* the pulse clock; also the honest frame counter for the log */
    /* v223: the back buffer alternates every frame -- the present address is never the
       same twice in a row, exactly the vita2d double-buffer contract. */
    {
        const bool use2 = s_color2_ok && (s_flip_seq & 1u) != 0u;
        s_ui_target = use2 ? &s_color2 : &s_color;
        s_ui_fb_base = use2 ? s_color2_blk.base : s_blks[B_COLOR].base;
    }
    memset(s_ui_fb_base, (int)GXMM_BG, GXMM_FB_BYTES);
    rc = sceGxmBeginScene(s_ctx, 0u, s_rt, NULL, NULL, NULL, s_ui_target, &s_depth);
    if (rc != 0) {
        gm_log("[gxm-menu] ui begin scene failed rc=0x%x", (unsigned)rc);
        return rc;
    }
    sceGxmSetVertexProgram(s_ctx, s_vp); /* void in the SDK; no invented rc */
    sceGxmSetFragmentProgram(s_ctx, s_fp);
    sceGxmSetCullMode(s_ctx, SCE_GXM_CULL_NONE); /* v229: as the accepted scene sets it */
    sceGxmSetViewport(s_ctx, 480.0f, 480.0f, 272.0f, 272.0f, 0.5f, 0.5f); /* v232: the accepted scene's viewport */
    rc = sceGxmSetVertexStream(s_ctx, 0u, s_blks[B_VERTS].base);
    if (rc != 0) {
        gm_log("[gxm-menu] ui set vertex stream failed rc=0x%x", (unsigned)rc);
        return gxmm_scene_abort(rc);
    }
    s_ui_draw_ok = 0u;
    s_ui_draw_fail = 0u;
    for (i = 0u; i < s_ui_quad_count; i++) {
        const unsigned char *e = s_ui_quad_tab + (size_t)i * GXMM_PACK_QUAD_BYTES;
        const SceGxmTexture *tex;
        uint32_t rgba;
        uint32_t tex_index;
        float tint[4];

        if (s_ui_stage_count != 0u &&
            (i < s_ui_stage_first || i >= s_ui_stage_first + s_ui_stage_count)) {
            continue; /* a stage window draws only its own quads */
        }
        if ((gxmm_ui_rd_u32(e + 40u) & GXMM_UI_FLAG_VISIBLE) == 0u) {
            continue;
        }
        rgba = gxmm_ui_rd_u32(e + 32u);
        tex_index = gxmm_ui_rd_u32(e + 36u);
        tint[0] = (float)((rgba >> 24) & 0xFFu) / 255.0f;
        tint[1] = (float)((rgba >> 16) & 0xFFu) / 255.0f;
        tint[2] = (float)((rgba >> 8) & 0xFFu) / 255.0f;
        tint[3] = (float)(rgba & 0xFFu) / 255.0f;
        tex = (tex_index == GXMM_UI_TEX_NONE) ? &s_ui_white_tex : &s_ui_tex[tex_index].tex;
        rc = gxmm_ui_draw_one(i, tex, tint);
        if (rc != 0) {
            /* A state error (reserve/uniform/texture) already ended the scene inside
             * draw_one, so the frame is over; a refused DRAW did not, and the remaining
             * quads still belong on the screen.  sceGxmEndScene below is the judge: it
             * answers WITHIN_SCENE only if the scene is somehow still open. */
            if (rc == (int)SCE_GXM_ERROR_WITHIN_SCENE) {
                return rc;
            }
            s_ui_draw_fail++;
            continue;
        }
        s_ui_draw_ok++;
    }
    /* The cursor highlight is the OPERABLE view only: a stage window is a still, not a list.
       The selected quad is drawn a SECOND time through the same vertex and index bytes, with
       a tint that pulses between the quad's own colour and white (a select flash holds it
       near full white).  Same per-draw uniform lifecycle, no new geometry. */
    if (s_ui_sel_count > 0u && s_ui_stage_count == 0u) {
        unsigned int sel = s_ui_sel[s_ui_cursor];
        const unsigned char *e = s_ui_quad_tab + (size_t)sel * GXMM_PACK_QUAD_BYTES;
        uint32_t rgba = gxmm_ui_rd_u32(e + 32u);
        uint32_t tex_index = gxmm_ui_rd_u32(e + 36u);
        const SceGxmTexture *tex =
            (tex_index == GXMM_UI_TEX_NONE) ? &s_ui_white_tex : &s_ui_tex[tex_index].tex;
        float pulse = (float)((s_ui_frames >> 3) & 1u) * 0.5f + 0.25f;
        float tint[4];

        if (s_ui_flash > 0u) {
            pulse = 0.9f;
        }
        tint[0] = (float)((rgba >> 24) & 0xFFu) / 255.0f + pulse;
        tint[1] = (float)((rgba >> 16) & 0xFFu) / 255.0f + pulse;
        tint[2] = (float)((rgba >> 8) & 0xFFu) / 255.0f + pulse;
        tint[3] = 1.0f;
        if (tint[0] > 1.5f) tint[0] = 1.5f;
        if (tint[1] > 1.5f) tint[1] = 1.5f;
        if (tint[2] > 1.5f) tint[2] = 1.5f;
        rc = gxmm_ui_draw_one(sel, tex, tint);
        if (rc != 0) {
            return rc;
        }
    }
    rc = sceGxmEndScene(s_ctx, NULL, NULL);
    if (rc != 0) {
        gm_log("[gxm-menu] ui end scene failed rc=0x%x", (unsigned)rc);
        return rc;
    }
    /* v220/v222: AddEntry is what advances the renderer frame on Vita3K (NewFrame), so it
       stays even though the direct present below does the visible flip: the queue entry is
       for the emulator's frame accounting, the direct NEXTFRAME set is the presentation the
       device accepted, and a queue callback that also flips the same address is benign on
       both platforms.  A queue failure only stops the accounting, never the present. */
    if (s_queue_mode) {
        SceGxmSyncObject *const new_sync = s_flip_sync[s_flip_seq & 1u];
        SceGxmSyncObject *const old_sync = s_flip_sync[(s_flip_seq ^ 1u) & 1u];
        const int add_rc = sceGxmDisplayQueueAddEntry(old_sync, new_sync, &s_flip_data);
        s_flip_seq++;
        if (add_rc != 0) {
            gm_log("[gxm-menu] display queue entry failed rc=0x%x; frame accounting from here is direct",
                   (unsigned)add_rc);
            s_queue_mode = false;
        } else if (s_ui_frames <= 8u) {
            gm_log("[gxm-menu] ui frame %u queue entry rc=0", s_ui_frames);
        }
    }
    sceGxmFinish(s_ctx); /* void in the SDK; this is the whole presentation barrier */
    /* v232: GROUND TRUTH.  Draws returning 0 and a latched frame buffer still showed pure
     * black, so the one thing never measured is whether the GPU actually wrote pixels.  The
     * accepted scene's instrument does exactly this: TransferCopy a window of the drawn back
     * buffer into an uncached RAW32 block, TransferFinish, then read that block (never the
     * CDRAM alias).  Two windows: centre and top-left. */
    if (s_probe_ok && s_ui_frames <= 3u) {
        const uint32_t bg_word = (uint32_t)(unsigned char)GXMM_BG * 0x01010101u;
        const unsigned int wx[2] = {(GXMM_W - GXMM_PROBE_W) / 2u, 0u};
        const unsigned int wy[2] = {(GXMM_H - GXMM_PROBE_H) / 2u, 0u};
        for (unsigned int k = 0u; k < 2u; k++) {
            unsigned int *dst = (unsigned int *)s_probe_blk.base + k * (GXMM_PROBE_W * GXMM_PROBE_H);
            int copy_rc, fin_rc;
            unsigned int diff = 0u;
            for (unsigned int q = 0u; q < GXMM_PROBE_W * GXMM_PROBE_H; q++) {
                dst[q] = 0xA55AA55Au; /* sentinel: distinguishes "not written" from "background" */
            }
            copy_rc = sceGxmTransferCopy(GXMM_PROBE_W, GXMM_PROBE_H, 0u, 0u,
                                         SCE_GXM_TRANSFER_COLORKEY_NONE,
                                         SCE_GXM_TRANSFER_FORMAT_RAW32, SCE_GXM_TRANSFER_LINEAR,
                                         s_ui_fb_base, (int)wx[k], (int)wy[k],
                                         (int32_t)(GXMM_W * 4u),
                                         SCE_GXM_TRANSFER_FORMAT_RAW32, SCE_GXM_TRANSFER_LINEAR,
                                         dst, 0u, 0u, (int32_t)(GXMM_PROBE_W * 4u), NULL, 0u, NULL);
            fin_rc = sceGxmTransferFinish();
            if (copy_rc == 0 && fin_rc == 0) {
                unsigned int sentinel = 0u;
                for (unsigned int q = 0u; q < GXMM_PROBE_W * GXMM_PROBE_H; q++) {
                    const unsigned int v = ((volatile const unsigned int *)dst)[q];
                    if (v == 0xA55AA55Au) { sentinel++; }
                    else if (v != bg_word) { diff++; }
                }
                gm_log("[gxm-menu] frame %u GPU readback win%u (%u,%u): %u/1024 non-background, "
                       "%u untouched, first=%08x", s_ui_frames, k, wx[k], wy[k], diff, sentinel,
                       ((volatile const unsigned int *)dst)[0]);
            } else {
                gm_log("[gxm-menu] frame %u GPU readback win%u unavailable copy_rc=0x%x finish_rc=0x%x",
                       s_ui_frames, k, (unsigned)copy_rc, (unsigned)fin_rc);
            }
        }
    }
    if (s_ui_frames <= 3u) {
        /* v229: the honest per-frame measurement is the SDK's own return codes, not a CPU
         * read of the colour buffer.  The accepted scene states why: verification counts are
         * read from an uncached block, NEVER from the CDRAM alias -- so the old probe (which
         * read CDRAM directly) could not prove anything either way and is gone. */
        gm_log("[gxm-menu] frame %u draws: %u ok, %u refused (of %u quads)",
               s_ui_frames, s_ui_draw_ok, s_ui_draw_fail, s_ui_quad_count);
    }
    memset(&fb, 0, sizeof fb);
    fb.size = sizeof fb;
    fb.base = s_ui_fb_base;
    fb.pitch = GXMM_W;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = GXMM_W;
    fb.height = GXMM_H;
    rc = sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    if (rc != 0) {
        gm_log("[gxm-menu] ui set frame buffer failed rc=0x%x", (unsigned)rc);
        return rc;
    }
    /* v219: wait for the NEXTFRAME set to complete; on hardware the call is the standard
       flip-completion wait. */
    rc = sceDisplayWaitSetFrameBuf();
    if (rc != 0) {
        gm_log("[gxm-menu] ui wait set frame buffer rc=0x%x (continue)", (unsigned)rc);
    }
    /* v230: the accepted scene's present is a real HANDOFF, not a fire-and-forget set:
     * after the wait, GetFrameBuf(IMMEDIATE) must report the requested base, with exactly
     * one extra vblank wait + re-query as the retry.  This module never verified the latch,
     * so a set that the panel did not take looked identical to success -- 32/32 quads drawn,
     * set rc=0, and still nothing on screen.  The latched base is logged for the first frames:
     * it is the measurement that says whether the panel is scanning OUR buffer. */
    {
        SceDisplayFrameBuf cur;
        int get_rc;
        memset(&cur, 0, sizeof cur);
        cur.size = (SceSize)sizeof cur;
        get_rc = sceDisplayGetFrameBuf(&cur, SCE_DISPLAY_SETBUF_IMMEDIATE);
        if (get_rc == 0 && cur.base != fb.base) {
            (void)sceDisplayWaitVblankStartMulti(1u);
            memset(&cur, 0, sizeof cur);
            cur.size = (SceSize)sizeof cur;
            get_rc = sceDisplayGetFrameBuf(&cur, SCE_DISPLAY_SETBUF_IMMEDIATE);
        }
        if (s_ui_frames <= 3u) {
            gm_log("[gxm-menu] frame %u handoff: requested=%08x latched=%08x get_rc=0x%x %s",
                   s_ui_frames, (unsigned)(uintptr_t)fb.base,
                   (unsigned)(uintptr_t)cur.base, (unsigned)get_rc,
                   (get_rc == 0 && cur.base == fb.base) ? "LATCHED" : "NOT-LATCHED");
        }
    }
    if (s_ui_frames <= 8u) {
        gm_log("[gxm-menu] ui frame %u presented (set rc=0, wait-set rc=0x%x)",
               s_ui_frames, (unsigned)rc);
    }
    return 0;
}

/* Unwinds everything the module acquired, in reverse creation order, then hands the context
   back to the provider.  Called on every exit path after a successful borrow, including the
   plain failure paths, so nothing created here ever leaks. */
static GxmMenuStatus gxmm_teardown(bool any_presented) {
    int rc;
    unsigned int i;
    mhgu_aot_result r;

    /* v220: drain the display queue before anything it can reference goes away, then
       release the flip sync objects.  The queue callback holds only the colour-buffer
       address; Finish guarantees no pending entry can flip after the block is freed. */
    if (s_flip_sync[0] != NULL || s_flip_sync[1] != NULL) {
        (void)sceGxmDisplayQueueFinish();
        if (s_flip_sync[0] != NULL) {
            (void)sceGxmSyncObjectDestroy(s_flip_sync[0]);
            s_flip_sync[0] = NULL;
        }
        if (s_flip_sync[1] != NULL) {
            (void)sceGxmSyncObjectDestroy(s_flip_sync[1]);
            s_flip_sync[1] = NULL;
        }
        s_queue_mode = false;
        s_flip_seq = 0u;
    }

    if (s_fp != NULL) {
        rc = sceGxmShaderPatcherReleaseFragmentProgram(s_patcher, s_fp);
        if (rc != 0) {
            gm_log("[gxm-menu] release fragment program failed rc=0x%x", (unsigned)rc);
        }
        s_fp = NULL;
    }
    if (s_vp != NULL) {
        rc = sceGxmShaderPatcherReleaseVertexProgram(s_patcher, s_vp);
        if (rc != 0) {
            gm_log("[gxm-menu] release vertex program failed rc=0x%x", (unsigned)rc);
        }
        s_vp = NULL;
    }
    if (s_rt != NULL) {
        rc = sceGxmDestroyRenderTarget(s_rt);
        if (rc != 0) {
            gm_log("[gxm-menu] destroy render target failed rc=0x%x", (unsigned)rc);
        }
        s_rt = NULL;
    }
    if (s_rt_driver != (SceUID)-1) {
        rc = sceKernelFreeMemBlock(s_rt_driver);
        if (rc != 0) {
            gm_log("[gxm-menu] free render target driver block failed rc=0x%x", (unsigned)rc);
        }
        s_rt_driver = (SceUID)-1;
    }
    if (s_patcher != NULL) {
        rc = sceGxmShaderPatcherDestroy(s_patcher);
        if (rc != 0) {
            gm_log("[gxm-menu] destroy patcher failed rc=0x%x", (unsigned)rc);
        }
        s_patcher = NULL;
    }
    /* v223: the second colour buffer.  The queue was drained and the syncs destroyed
       above, so nothing can flip to this address anymore. */
    if (s_color2_blk.acquired) {
        if (s_color2_blk.kind == GXM_BLK_GXM) {
            rc = sceGxmUnmapMemory(s_color2_blk.base);
            if (rc != 0) {
                gm_log("[gxm-menu] unmap colour buffer 2 failed rc=0x%x", (unsigned)rc);
            }
        }
        rc = sceKernelFreeMemBlock(s_color2_blk.uid);
        if (rc != 0) {
            gm_log("[gxm-menu] free colour buffer 2 failed rc=0x%x", (unsigned)rc);
        }
        s_color2_blk.acquired = false;
        s_color2_blk.base = NULL;
        s_color2_ok = false;
    }
    if (s_probe_blk.acquired) {
        if (s_probe_blk.kind == GXM_BLK_GXM) {
            (void)sceGxmUnmapMemory(s_probe_blk.base);
        }
        (void)sceKernelFreeMemBlock(s_probe_blk.uid);
        s_probe_blk.acquired = false;
        s_probe_blk.base = NULL;
        s_probe_ok = false;
    }
    if (s_ubc_blk.acquired) {
        rc = sceKernelFreeMemBlock(s_ubc_blk.uid);
        if (rc != 0) {
            gm_log("[gxm-menu] free ubc cdram block failed rc=0x%x", (unsigned)rc);
        }
        s_ubc_blk.acquired = false;
        s_ubc_blk.base = NULL;
    }
    for (i = GXM_BLK_COUNT; i > 0u; i--) {
        GxmBlk *b = &s_blks[i - 1u];
        if (!b->acquired) {
            continue;
        }
        if (b->kind == GXM_BLK_GXM) {
            rc = sceGxmUnmapMemory(b->base);
            if (rc != 0) {
                gm_log("[gxm-menu] unmap block %u failed rc=0x%x", i - 1u, (unsigned)rc);
            }
        } else if (b->kind == GXM_BLK_VUSSE) {
            rc = sceGxmUnmapVertexUsseMemory(b->base);
            if (rc != 0) {
                gm_log("[gxm-menu] unmap vertex usse block failed rc=0x%x", (unsigned)rc);
            }
        } else if (b->kind == GXM_BLK_FUSSE) {
            rc = sceGxmUnmapFragmentUsseMemory(b->base);
            if (rc != 0) {
                gm_log("[gxm-menu] unmap fragment usse block failed rc=0x%x", (unsigned)rc);
            }
        }
        rc = sceKernelFreeMemBlock(b->uid);
        if (rc != 0) {
            gm_log("[gxm-menu] free block %u failed rc=0x%x", i - 1u, (unsigned)rc);
        }
        b->acquired = false;
    }
    /* The UI path's own blocks and its open pack file: unmapped and freed while the GXM
       context is still borrowed (an unmap needs the context), and a no-op when the UI path
       never ran, which is what keeps the text/ETC1 teardown byte-for-byte what it was. */
    gxmm_ui_release();
    /* The color block still backs the last presented frame; the display queue is not in use
       (it was refused), so the next SetFrameBuf from the game simply replaces this buffer.
       Freeing it here is what the teardown spec asks for.
       After borrow_end the context belongs to the provider again; its reserved default
       uniform buffers pointed into the just-freed buffer block, and the next consumer must
       re-reserve them (the game's own per-frame path does). */
    if (s_borrowed) {
        r = ngx_borrow_end();
        if (r.status != MHGU_AOT_OK) {
            gm_log("[gxm-menu] borrow_end failed status=%d rc=0x%x", (int)r.status,
                   (unsigned)r.platform_error);
        }
        s_borrowed = false;
    }
    return any_presented ? GXM_MENU_SHOWN : GXM_MENU_UNAVAILABLE;
}

/* The shared body of gxm_menu_show, gxm_menu_show_etc1, gxm_menu_show_ubc and
   gxm_menu_show_ui: one provider start, one borrow, one block/patcher/GXP/font setup, one
   teardown.  etc1_data != NULL selects the ETC1/UBC texture and the quad; the text menu passes
   NULL and draws only glyph runs.  ui_pack_path != NULL selects the offline title-menu pack:
   its tables are read and validated before the provider is even started, its GPU blocks and
   textures are built inside the borrow, and its geometry replaces the glyph runs.  The three
   older paths pass NULL and keep their exact code path: every UI decision below is either an
   `if (ui)` or a value that selects the same constant the path always used. */
static GxmMenuStatus gxmm_show_common(const char *const *lines, unsigned int nlines,
                                      const void *etc1_data, int etc1_w, int etc1_h,
                                      unsigned int etc1_mip_count, const char *etc1_label,
                                      const char *ui_pack_path) {
    const bool etc1 = (etc1_data != NULL);
    const bool ui = (ui_pack_path != NULL);
    SceSize vert_bytes;
    SceSize idx_bytes;
    SceSize ubuf_bytes;
    NgxConfig cfg;
    NgxInfo info;
    mhgu_aot_result r;
    SceGxmShaderPatcherParams pp;
    SceGxmShaderPatcherId vs_id;
    SceGxmShaderPatcherId fs_id;
    SceGxmVertexAttribute attrs[2];
    SceGxmVertexStream streams[1];
    SceGxmBlendInfo blend;
    SceGxmRenderTargetParams rt;
    unsigned int drv_size = 0u;
    SceUID drv_uid;
    unsigned int presented = 0u;
    bool combo_was;
    bool combo_now;
    int rc;

    if (!etc1 && !ui && lines == NULL) {
        gm_log("[gxm-menu] null lines failed rc=0x%x", (unsigned)SCE_GXM_ERROR_INVALID_POINTER);
        return GXM_MENU_UNAVAILABLE;
    }
    if (nlines > GXMM_MAX_LINES) {
        nlines = GXMM_MAX_LINES;
    }

    memset(s_blks, 0, sizeof s_blks);
    gxmm_ui_reset_state(); /* no-op for the text/ETC1 paths: nothing of the UI path is owned */
    /* The pack is opened and fully validated here, before the provider is started and before
       the borrow: a deployment without the pack must not leave GXM initialized or a single
       block mapped, and its failure is already fully logged by the reader. */
    if (ui && !gxmm_ui_pack_open(ui_pack_path)) {
        return GXM_MENU_UNAVAILABLE;
    }
    /* The UI path needs one 24 B vertex per corner of every quad in the pack; the text path's
       blocks are sized by GXMM_MAX_LINES and keep exactly that size.  The uniform pool grows
       with the same reasoning: the UI path reserves one default-uniform pair PER DRAW, which
       the text path's 16 KiB pool was not sized for. */
    vert_bytes = ui ? (SceSize)s_ui_vert_bytes : (SceSize)GXMM_VERT_BYTES;
    idx_bytes = ui ? (SceSize)s_ui_idx_bytes : (SceSize)GXMM_IDX_BYTES;
    if (ui) {
        unsigned int ub = GXMM_UI_UBUF_FLOOR + s_ui_draw_count * GXMM_UI_UBUF_PER_DRAW;
        ubuf_bytes = (SceSize)((ub + GXMM_UI_PAGE_MASK) & ~(unsigned int)GXMM_UI_PAGE_MASK);
    } else {
        ubuf_bytes = (SceSize)GXMM_UBUF_BYTES;
    }
    s_borrowed = false;
    s_ctx = NULL;
    s_patcher = NULL;
    s_vp = NULL;
    s_fp = NULL;
    s_rt = NULL;
    s_rt_driver = (SceUID)-1;
    s_run_count = 0u;
    s_ctrl_fail_logged = false;
    memset(&s_host_alloc, 0, sizeof s_host_alloc);

    /* 1. The provider.  A real NgxConfig: res_screen itself allocates no GXM blocks (it is a
       raw frame buffer), so the provider's five blocks take the SDK's own figures - host at
       the minimum the provider's validation accepts, the three rings and the USSE ring at the
       SDK defaults.  USER_RW throughout: never CDRAM (0x80024309 while the rings hold it).
       Both MHGU_AOT_OK and MHGU_AOT_ERR_ALREADY are usable: in the ALREADY case the provider
       already owns GXM and its own blocks are the live ones. */
    memset(&cfg, 0, sizeof cfg);
    /* Diagnostic v15 behaviour change, named in the log: the ETC1 path initializes GXM
       with DEFAULT|EXTENDED_FORMAT (ETC1 requires EXTENDED_FORMAT), while the text menu
       keeps DEFAULT.  The provider passes the accepted set to sceGxmInitialize unchanged
       and records its real rc; a device that refuses EXTENDED_FORMAT shows up as that rc
       instead of a silent fallback. */
    cfg.init.flags = (etc1 && !s_ubc_mode)
        ? (unsigned int)(SCE_GXM_INITIALIZE_FLAG_DEFAULT |
                         SCE_GXM_INITIALIZE_FLAG_EXTENDED_FORMAT)
        : (unsigned int)SCE_GXM_INITIALIZE_FLAG_DEFAULT;
    if (etc1) {
        gm_log("[gxm-menu] %s init flags=0x%x (%s; text menu keeps 0x%x)",
               s_ubc_mode ? "ubc" : "etc1", (unsigned)cfg.init.flags,
               s_ubc_mode ? "DEFAULT: UBC needs no EXTENDED gate" : "DEFAULT|EXTENDED_FORMAT for ETC1",
               (unsigned)SCE_GXM_INITIALIZE_FLAG_DEFAULT);
    }
    cfg.init.displayQueueMaxPendingCount = 16u; /* v222: the emulator's hard max; a slow or
       stalled display consumer gets 16 entries of headroom instead of 2 before AddEntry
       would block the render loop */
    cfg.init.displayQueueCallback = gxmm_display_queue_cb;
    cfg.init.displayQueueCallbackDataSize = sizeof(void *);
    /* v29: the documented minimum 0x40000 passed API validation on hardware but the
     * driver answered SCE_GXM_ERROR_DRIVER (0x805b0017, measured); 1 MiB is the
     * vita2d/official-sample value that real hardware has always accepted. */
    cfg.init.parameterBufferSize = 0x100000;
    /* v19 fix: the SDK's own minimum (2048) is not a 4 KiB page multiple, and
     * USER_RW blocks are allocated at page granularity -- 2048 drew 0x80024b05
     * (measured on Vita3K; the same rule holds on hardware).  One page is the
     * smallest valid size that still satisfies the minimum. */
    cfg.blocks[NGX_BLOCK_HOST].bytes = 0x1000u;
    cfg.blocks[NGX_BLOCK_HOST].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg.blocks[NGX_BLOCK_VDM].bytes = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_VDM].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg.blocks[NGX_BLOCK_VERTEX].bytes = SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_VERTEX].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg.blocks[NGX_BLOCK_FRAGMENT].bytes = SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_FRAGMENT].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg.blocks[NGX_BLOCK_USSE].bytes = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_USSE].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    /* The rings are CPU-written and GPU-read; the driver may also write the vertex and VDM
       rings, so a read-only map is too strict for them. */
    cfg.attrs[0] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    cfg.attrs[1] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    cfg.attrs[2] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    r = ngx_start(&cfg);
    if (r.status != MHGU_AOT_OK && r.status != MHGU_AOT_ERR_ALREADY && etc1) {
        /* v18 two-probe design: an initialize-time refusal of EXTENDED_FORMAT (the
         * device's real rc, already logged by ngx_start's last_raw) is followed by a
         * DEFAULT retry, so the ETC1 texture calls themselves still get measured and
         * displayed if this device accepts them without the extended mode. */
        gm_log("[gxm-menu] init with flags=0x%x refused (rc=0x%x); retrying ngx_start with DEFAULT",
               (unsigned)cfg.init.flags, (unsigned)r.platform_error);
        cfg.init.flags = (unsigned int)SCE_GXM_INITIALIZE_FLAG_DEFAULT;
        r = ngx_start(&cfg);
    }
    if (r.status != MHGU_AOT_OK && r.status != MHGU_AOT_ERR_ALREADY) {
        /* Anything else is a failure that must report NgxInfo.last_step and last_block. */
        if (ngx_query(&info).status == MHGU_AOT_OK && info.snapshot_valid) {
            gm_log("[gxm-menu] ngx_start failed rc=0x%x step=%d block=%d",
                   (unsigned)r.platform_error, (int)info.last_step, (unsigned)info.last_block);
        } else {
            gm_log("[gxm-menu] ngx_start failed rc=0x%x", (unsigned)r.platform_error);
        }
        /* Nothing was borrowed and no block of this module exists yet; the only thing the UI
           path can still own here is the open pack and its two table blocks. */
        gxmm_ui_release();
        return GXM_MENU_UNAVAILABLE;
    }
    if (r.status == MHGU_AOT_ERR_ALREADY && etc1) {
        gm_log("[gxm-menu] provider was already initialized; ETC1 inherits that context's flags "
               "(EXTENDED_FORMAT is not re-applied by this call)");
    }

    /* 2. Borrow the context.  From here on every exit path runs the full teardown, which
       ends in borrow_end. */
    r = ngx_borrow_begin(&s_ctx);
    if (r.status != MHGU_AOT_OK) {
        gm_log("[gxm-menu] borrow_begin failed rc=0x%x", (unsigned)r.platform_error);
        gxmm_ui_release(); /* the pack and its table blocks; no GXM block exists yet */
        return GXM_MENU_UNAVAILABLE;
    }
    s_borrowed = true;

    /* 3. The module's own blocks: color surface (also the display frame buffer), vertex and
       index tables, the font atlas, the patcher buffer memory, both USSE blocks and the
       CPU block the hostAlloc callback bumps out of.  All USER_RW_UNCACHE, GPU-visible ones
       mapped with sceGxmMapMemory(READ), the two USSE blocks through their own map calls
       whose returned offsets feed the patcher and nothing else. */
    /* No USER_RW_UNCACHE fallback, exactly as the accepted scene: a physically scattered
     * colour buffer cannot be drawn into or scanned out, so falling back to it only turns
     * one clear allocation failure into thousands of misleading per-frame refusals. */
    if (!gxmm_blk_alloc_typed(&s_blks[B_COLOR], "gxmm_color", GXMM_COLOR_ALLOC_BYTES,
                              GXM_BLK_NONE, GXMM_COLOR_MEM_TYPE)) {
        gm_log("[gxm-menu] colour CDRAM alloc refused (%u bytes, 256 KiB-rounded): no menu "
               "frame is possible without a physically continuous colour buffer",
               (unsigned)GXMM_COLOR_ALLOC_BYTES);
        goto teardown;
    }
    if (!gxmm_blk_map(&s_blks[B_COLOR], "map color buffer",
                     (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                               SCE_GXM_MEMORY_ATTRIB_WRITE))) {
        /* v33: the color surface is the GPU's render TARGET -- it is written by
         * the GPU, so a read-only map was wrong (measured: BeginScene answered
         * INVALID_VALUE on hardware for every frame). */
        goto teardown;
    }
    /* v223: the second colour buffer.  Failure is not fatal: the presenter falls back to
       the single buffer the device already accepted. */
    if (gxmm_blk_alloc_typed(&s_color2_blk, "gxmm_color2", GXMM_COLOR_ALLOC_BYTES,
                             GXM_BLK_NONE, GXMM_COLOR_MEM_TYPE) &&
        gxmm_blk_map(&s_color2_blk, "map colour buffer 2",
                     (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                               SCE_GXM_MEMORY_ATTRIB_WRITE))) {
        s_color2_ok = true;
    } else if (s_color2_blk.acquired) {
        gm_log("[gxm-menu] colour buffer 2 alloc/map failed; single-buffer presentation");
        (void)sceKernelFreeMemBlock(s_color2_blk.uid);
        s_color2_blk.acquired = false;
        s_color2_blk.base = NULL;
    }
    /* v232: the readback probe block.  Optional: without it the run still presents, it just
     * cannot say whether the GPU wrote anything. */
    if (gxmm_blk_alloc(&s_probe_blk, "gxmm_probe", GXMM_PROBE_BYTES, GXM_BLK_NONE) &&
        gxmm_blk_map(&s_probe_blk, "map probe block",
                     (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                               SCE_GXM_MEMORY_ATTRIB_WRITE))) {
        s_probe_ok = true;
    } else if (s_probe_blk.acquired) {
        gm_log("[gxm-menu] probe block map failed; no GPU readback this run");
        (void)sceKernelFreeMemBlock(s_probe_blk.uid);
        s_probe_blk.acquired = false;
        s_probe_blk.base = NULL;
    }
    if (!gxmm_blk_alloc(&s_blks[B_VERTS], "gxmm_verts", vert_bytes, GXM_BLK_NONE) ||
        !gxmm_blk_map(&s_blks[B_VERTS], "map vertex buffer", SCE_GXM_MEMORY_ATTRIB_READ)) {
        goto teardown;
    }
    if (!gxmm_blk_alloc(&s_blks[B_INDEX], "gxmm_index", idx_bytes, GXM_BLK_NONE) ||
        !gxmm_blk_map(&s_blks[B_INDEX], "map index buffer", SCE_GXM_MEMORY_ATTRIB_READ)) {
        goto teardown;
    }
    if (!gxmm_blk_alloc(&s_blks[B_ATLAS], "gxmm_atlas", GXMM_ATLAS_BYTES, GXM_BLK_NONE) ||
        !gxmm_blk_map(&s_blks[B_ATLAS], "map atlas buffer", SCE_GXM_MEMORY_ATTRIB_READ)) {
        goto teardown;
    }
    if (!gxmm_blk_alloc(&s_blks[B_UBUF], "gxmm_ubuf", ubuf_bytes, GXM_BLK_NONE) ||
        !gxmm_blk_map(&s_blks[B_UBUF], "map uniform buffer", SCE_GXM_MEMORY_ATTRIB_READ)) {
        goto teardown;
    }
    if (!gxmm_blk_alloc(&s_blks[B_VUSSE], "gxmm_vus", GXMM_USSE_BYTES, GXM_BLK_NONE) ||
        !gxmm_blk_map_usse(&s_blks[B_VUSSE], true, "map vertex usse buffer")) {
        goto teardown;
    }
    if (!gxmm_blk_alloc(&s_blks[B_FUSSE], "gxmm_fus", GXMM_USSE_BYTES, GXM_BLK_NONE) ||
        !gxmm_blk_map_usse(&s_blks[B_FUSSE], false, "map fragment usse buffer")) {
        goto teardown;
    }
    if (!gxmm_blk_alloc(&s_blks[B_HOST], "gxmm_host", GXMM_HOST_BYTES, GXM_BLK_PLAIN)) {
        goto teardown;
    }
    s_host_alloc.base = (unsigned char *)s_blks[B_HOST].base;
    s_host_alloc.size = s_blks[B_HOST].bytes;
    s_host_alloc.used = 0u;

    /* 4. The patcher, with every field of SceGxmShaderPatcherParams filled deliberately:
       hostAlloc/hostFree are real static functions (the exact omission that made Vita3K
       branch to PC 0), the direct buffer and USSE memories are given, and the alloc
       callbacks for those two stay NULL because they only run when the matching direct
       memory is absent. */
    memset(&pp, 0, sizeof pp);
    pp.userData = &s_host_alloc;
    pp.hostAllocCallback = gxmm_host_alloc;
    pp.hostFreeCallback = gxmm_host_free;
    pp.bufferMem = s_blks[B_UBUF].base;
    pp.bufferMemSize = s_blks[B_UBUF].bytes;
    pp.vertexUsseMem = s_blks[B_VUSSE].base;
    pp.vertexUsseMemSize = s_blks[B_VUSSE].bytes;
    pp.vertexUsseOffset = s_blks[B_VUSSE].usse_offset;
    pp.fragmentUsseMem = s_blks[B_FUSSE].base;
    pp.fragmentUsseMemSize = s_blks[B_FUSSE].bytes;
    pp.fragmentUsseOffset = s_blks[B_FUSSE].usse_offset;
    rc = sceGxmShaderPatcherCreate(&pp, &s_patcher);
    if (rc != 0) {
        gm_log("[gxm-menu] patcher create failed rc=0x%x", (unsigned)rc);
        goto teardown;
    }

    /* 5. Register the two precompiled GXP programs, then create the vertex program with the
       stream contract the shader was compiled against (in_pos float4 at offset 0, in_uv
       float2 at offset 16, one stream of stride 24, 16-bit index source) and the fragment
       program with the default state: a 32-bit uchar4 output, no multisampling, no
       blending.  The register call is typed in the SDK header as const SceGxmProgram *, but
       SceGxmProgram is opaque and a GXP is a raw byte image (magic "XPG"), so the bytes are
       passed through the cast every port uses for exactly this reason. */
    rc = sceGxmShaderPatcherRegisterProgram(s_patcher,
                                            (const SceGxmProgram *)(const void *)debug_ui_vs_gxp,
                                            &vs_id);
    if (rc != 0) {
        gm_log("[gxm-menu] register vertex program failed rc=0x%x", (unsigned)rc);
        goto teardown;
    }
    rc = sceGxmShaderPatcherRegisterProgram(s_patcher,
                                            (const SceGxmProgram *)(const void *)debug_ui_fs_gxp,
                                            &fs_id);
    if (rc != 0) {
        gm_log("[gxm-menu] register fragment program failed rc=0x%x", (unsigned)rc);
        goto teardown;
    }
    /* v30: the register indices are QUERIED from the GXP's own parameter table,
     * never hardcoded.  The hardcoded 0/1 passed Vita3K but the real driver
     * answered INVALID_VALUE (0x805b0003, measured) -- semantic-to-register
     * assignment belongs to the compiler, and the only contract-safe source is
     * the program itself. */
    {
        const SceGxmProgramParameter *p_pos =
            sceGxmProgramFindParameterByName((const SceGxmProgram *)(const void *)debug_ui_vs_gxp, "in_pos");
        const SceGxmProgramParameter *p_uv =
            sceGxmProgramFindParameterByName((const SceGxmProgram *)(const void *)debug_ui_vs_gxp, "in_uv");
        if (p_pos == NULL || p_uv == NULL) {
            gm_log("[gxm-menu] vertex inputs not found in the GXP (pos=%d uv=%d)",
                   p_pos != NULL, p_uv != NULL);
            goto teardown;
        }
        memset(&attrs[0], 0, sizeof(attrs[0]));
        attrs[0].streamIndex = 0u;
        attrs[0].offset = 0u;
        attrs[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
        attrs[0].componentCount = 4u;
        attrs[0].regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(p_pos);
        attrs[1].streamIndex = 0u;
        attrs[1].offset = 16u;
        attrs[1].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
        attrs[1].componentCount = 2u;
        attrs[1].regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(p_uv);
        gm_log("[gxm-menu] vertex regs queried: in_pos=%u in_uv=%u",
               (unsigned)attrs[0].regIndex, (unsigned)attrs[1].regIndex);
    }
    streams[0].stride = 24u;
    streams[0].indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    rc = sceGxmShaderPatcherCreateVertexProgram(s_patcher, vs_id, attrs, 2u, streams, 1u, &s_vp);
    if (rc != 0) {
        gm_log("[gxm-menu] create vertex program failed rc=0x%x", (unsigned)rc);
        goto teardown;
    }
    memset(&blend, 0, sizeof blend);
    blend.colorMask = SCE_GXM_COLOR_MASK_ALL;
    blend.colorFunc = SCE_GXM_BLEND_FUNC_NONE;
    blend.alphaFunc = SCE_GXM_BLEND_FUNC_NONE;
    blend.colorSrc = SCE_GXM_BLEND_FACTOR_ZERO;
    blend.colorDst = SCE_GXM_BLEND_FACTOR_ZERO;
    blend.alphaSrc = SCE_GXM_BLEND_FACTOR_ZERO;
    blend.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;
    if (ui) {
        /* The UI pack's layers are authored with transparency (the original menu art is a
           stack of alpha masks), and with blending disabled the source replaces the
           destination, so every transparent texel would paint its stored colour.  source-over
           is set for the UI path ONLY; the text/ETC1 paths keep the byte-for-byte blend state
           they were accepted with, and an opaque texel (alpha 1) renders identically either
           way. */
        blend.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
        blend.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
        blend.colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
        blend.colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
        blend.alphaDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        gm_log("[gxm-menu] ui blend source-over (SRC_ALPHA/ONE_MINUS_SRC_ALPHA); the text and "
               "etc1 paths keep BLEND_FUNC_NONE");
    }
    rc = sceGxmShaderPatcherCreateFragmentProgram(s_patcher, fs_id,
                                                  SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
                                                  MHGU_RENDER_MSAA, &blend,
                                                  sceGxmVertexProgramGetProgram(s_vp), &s_fp);
    if (rc != 0) {
        gm_log("[gxm-menu] create fragment program failed rc=0x%x", (unsigned)rc);
        goto teardown;
    }

    /* 6. The texture: the 640x22 mask strip expanded once into an RGBA8 atlas (white ink,
       the mask byte as alpha) in the mapped block.  Format, layout, filters and address
       modes exactly as specified: U8U8U8U8_RGBA, linear, point min and mag, clamp on both
       axes. */
    {
        size_t i;
        unsigned char *atlas = (unsigned char *)s_blks[B_ATLAS].base;
        for (i = 0u; i < (size_t)RES_FONT_W * (size_t)RES_FONT_H; i++) {
            atlas[i * 4u + 0u] = 0xFFu;
            atlas[i * 4u + 1u] = 0xFFu;
            atlas[i * 4u + 2u] = 0xFFu;
            atlas[i * 4u + 3u] = res_font_mask[i];
        }
    }
    rc = sceGxmTextureInitLinear(&s_tex, s_blks[B_ATLAS].base,
                                  SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_RGBA, RES_FONT_W,
                                  RES_FONT_H, 1u);
    if (rc != 0) {
        gm_log("[gxm-menu] texture init failed rc=0x%x", (unsigned)rc);
        goto teardown;
    }
    rc = sceGxmTextureSetMinFilter(&s_tex, SCE_GXM_TEXTURE_FILTER_POINT);
    if (rc != 0) {
        gm_log("[gxm-menu] texture set min filter failed rc=0x%x", (unsigned)rc);
        goto teardown;
    }
    rc = sceGxmTextureSetMagFilter(&s_tex, SCE_GXM_TEXTURE_FILTER_POINT);
    if (rc != 0) {
        gm_log("[gxm-menu] texture set mag filter failed rc=0x%x", (unsigned)rc);
        goto teardown;
    }
    rc = sceGxmTextureSetUAddrMode(&s_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    if (rc != 0) {
        gm_log("[gxm-menu] texture set u addr failed rc=0x%x", (unsigned)rc);
        goto teardown;
    }
    rc = sceGxmTextureSetVAddrMode(&s_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    if (rc != 0) {
        gm_log("[gxm-menu] texture set v addr failed rc=0x%x", (unsigned)rc);
        goto teardown;
    }

    /* 6b. The ETC1 texture (diagnostic v15): a descriptor over the caller's fully-loaded,
       byte-exact blob in CDRAM (aot_main owns that block and frees it after this call).
       Swizzled layout, ETC1 1BGR, the converted level-0 dims and the caller's mip count,
       then the same filter/address settings as the font atlas.  Every SDK rc is named; a
       non-zero one takes the normal teardown path and returns UNAVAILABLE. */
    if (etc1) {
        if (!s_ubc_mode &&
            cfg.init.flags != (unsigned int)(SCE_GXM_INITIALIZE_FLAG_DEFAULT |
                                             SCE_GXM_INITIALIZE_FLAG_EXTENDED_FORMAT)) {
            /* v22 guard: the context ended up DEFAULT (EXTENDED_FORMAT was refused,
             * rc already logged).  Calling sceGxmTextureInitSwizzled with ETC1_1BGR
             * under a DEFAULT context does not return an error -- it crashes the
             * whole process (measured: Vita3K dies at this exact call; the real
             * device black-screens the same way).  Skip the call, name the reason,
             * and let the verification end with every measurement it did take. */
            gm_log("[gxm-menu] ETC1 texture init SKIPPED: context is DEFAULT (EXTENDED_FORMAT "
                   "refused); the ETC1_1BGR texture call crashes instead of returning an rc\n");
            goto teardown;
        }
        if (s_ubc_mode) {
            /* v34: the hardware answered 0x805b001f at the draw while the BC3
             * bytes lived in .rodata (US virtual memory).  The proven-on-device
             * GXM path (res_screen) keeps sampled image data in CDRAM and
             * vita2d allocates every texture in CDRAM: stage the original
             * bytes into a CDRAM block and point the texture there. */
            unsigned int need = (unsigned int)etc1_w * (unsigned int)etc1_h; /* UBC3 = 1 byte/px */
            unsigned int cdb = (need + 0x3FFFFu) & ~0x3FFFFu; /* CDRAM granularity 256 KiB, measured */
            int arc;
            if (cdb == 0u) {
                cdb = 0x40000u;
            }
            s_ubc_blk.uid = sceKernelAllocMemBlock("gxmm_ubc_cdram",
                                                   SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                                                   cdb, NULL);
            if (s_ubc_blk.uid < 0) {
                gm_log("[gxm-menu] ubc cdram stage alloc failed rc=0x%x", (unsigned)s_ubc_blk.uid);
                goto teardown;
            }
            arc = sceKernelGetMemBlockBase(s_ubc_blk.uid, &s_ubc_blk.base);
            if (arc != 0 || s_ubc_blk.base == NULL) {
                gm_log("[gxm-menu] ubc cdram stage base failed rc=0x%x", (unsigned)arc);
                (void)sceKernelFreeMemBlock(s_ubc_blk.uid);
                s_ubc_blk.acquired = false;
                goto teardown;
            }
            s_ubc_blk.bytes = cdb;
            s_ubc_blk.kind = GXM_BLK_NONE;
            s_ubc_blk.acquired = true;
            sceClibMemcpy(s_ubc_blk.base, etc1_data, need);
            etc1_data = s_ubc_blk.base;
            gm_log("[gxm-menu] ubc staged to cdram base=%08x bytes=%u",
                   (unsigned)(uintptr_t)etc1_data, cdb);
        }
        memset(&s_etc1_tex, 0, sizeof s_etc1_tex);
        gm_log("[gxm-menu] %s texture data=%08x %dx%d mips=%u format=%s swizzled",
               s_ubc_mode ? "ubc" : "etc1", (unsigned)(uintptr_t)etc1_data, etc1_w, etc1_h,
               etc1_mip_count, s_ubc_mode ? "UBC3_1BGR" : "ETC1_1BGR");
        rc = sceGxmTextureInitSwizzled(&s_etc1_tex, etc1_data,
                                       s_ubc_mode ? SCE_GXM_TEXTURE_FORMAT_UBC3_1BGR
                                                  : SCE_GXM_TEXTURE_FORMAT_ETC1_1BGR,
                                       (unsigned)etc1_w, (unsigned)etc1_h, etc1_mip_count);
        if (rc != 0) {
            gm_log("[gxm-menu] %s texture init failed rc=0x%x", s_ubc_mode ? "ubc" : "etc1", (unsigned)rc);
            goto teardown;
        }
        rc = sceGxmTextureSetMinFilter(&s_etc1_tex, SCE_GXM_TEXTURE_FILTER_POINT);
        if (rc != 0) {
            gm_log("[gxm-menu] etc1 texture set min filter failed rc=0x%x", (unsigned)rc);
            goto teardown;
        }
        rc = sceGxmTextureSetMagFilter(&s_etc1_tex, SCE_GXM_TEXTURE_FILTER_POINT);
        if (rc != 0) {
            gm_log("[gxm-menu] etc1 texture set mag filter failed rc=0x%x", (unsigned)rc);
            goto teardown;
        }
        rc = sceGxmTextureSetUAddrMode(&s_etc1_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
        if (rc != 0) {
            gm_log("[gxm-menu] etc1 texture set u addr failed rc=0x%x", (unsigned)rc);
            goto teardown;
        }
        rc = sceGxmTextureSetVAddrMode(&s_etc1_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
        if (rc != 0) {
            gm_log("[gxm-menu] etc1 texture set v addr failed rc=0x%x", (unsigned)rc);
            goto teardown;
        }
    }

    /* 6c. The native title-menu pack: the 16x16 white source for tint-only quads, one GPU
       block per pack texture (payload preaded straight into a mapped USER_RW_UNCACHE block,
       sceGxmTextureInitSwizzled only), then the quad geometry into the vertex/index blocks
       that were sized from this pack's own quad_count.  Any failure here is a real, logged
       refusal that runs the full teardown; nothing is drawn from a half-loaded pack. */
    if (ui) {
        if (!gxmm_ui_white_load() || !gxmm_ui_textures_load()) {
            goto teardown;
        }
        gxmm_ui_build_geometry();
        s_ui_ready = true;
        gm_log("[gxm-menu] ui ready: %u quads (%u visible), %u textures, %ux%u -> %ux%u",
               s_ui_quad_count, s_ui_draw_count, s_ui_tex_count, s_ui_screen_w, s_ui_screen_h,
               (unsigned)GXMM_W, (unsigned)GXMM_H);
    }

    /* 7. Uniforms through sceGxmSetUniformDataF: the vertex default buffer gets the
       identity mvp (resolved by name from the program, never guessed), the fragment default
       buffer gets the white tint.  The texture is a sampler parameter, and sampler slots
       are bound with sceGxmSetFragmentTexture, which is the real API for them. */
    /* v32: the parameters are resolved by name once; the RESERVE and upload moved
       into gxmm_render_frame, inside the scene -- the real hardware answered
       SCE_GXM_ERROR_NOT_WITHIN_SCENE (0x805b0006, measured) for the outside-scene
       call that Vita3K silently accepted. */
    {
        const SceGxmProgram *vprog = sceGxmVertexProgramGetProgram(s_vp);
        const SceGxmProgram *fprog = sceGxmFragmentProgramGetProgram(s_fp);
        s_mvp_param = (vprog != NULL) ? sceGxmProgramFindParameterByName(vprog, "mvp") : NULL;
        s_tint_param = (fprog != NULL) ? sceGxmProgramFindParameterByName(fprog, "tint") : NULL;
        if (s_mvp_param == NULL || s_tint_param == NULL) {
            gm_log("[gxm-menu] uniform param not found (mvp=%d tint=%d) rc=0x%x",
                   s_mvp_param != NULL, s_tint_param != NULL,
                   (unsigned)SCE_GXM_ERROR_INVALID_VALUE);
            goto teardown;
        }
        /* v233: THE root cause of the black menu, and the accepted scene documents the trap
         * in its own comment: "A matrix parameter reports 4 components (one row); the upload
         * still writes all 16 floats, which is what the SDK expects."  This module took the
         * queried count at face value, so sceGxmSetUniformDataF wrote only the FIRST ROW of
         * the MVP and left the other twelve floats uninitialized.  The vertex shader then
         * multiplied every position by a garbage matrix, every triangle landed outside the
         * clip volume, and the GPU rasterized nothing -- while sceGxmDraw still returned 0.
         * That is exactly what the device measured: 32 ok / 0 refused draws, a LATCHED frame
         * buffer, and a GPU readback of 0/1024 non-background pixels with 0 untouched.
         * Force the sizes this shader pair was compiled with, as the accepted scene does. */
        {
            const unsigned int q_mvp = sceGxmProgramParameterGetComponentCount(s_mvp_param);
            const unsigned int q_tint = sceGxmProgramParameterGetComponentCount(s_tint_param);
            gm_log("[gxm-menu] uniform sizes queried mvp=%u tint=%u; uploading mvp=16 tint=4 "
                   "(a matrix parameter reports one row)", q_mvp, q_tint);
        }
        s_mvp_comp = 16u;
        s_tint_comp = 4u;
    }

    /* 8. The render target: a real driver block when the query and the allocation succeed,
       and (SceUID)-1 otherwise so the SDK allocates its own.  One render target, no depth. */
    memset(&rt, 0, sizeof rt);
    rt.width = (uint16_t)GXMM_W;
    rt.height = (uint16_t)GXMM_H;
    rt.scenesPerFrame = 1u;
    /* render_config.h owns this value and records why it is off: at 4x, one colour+depth pair costs
       16.7 MB instead of 4.2 MB, which pushes the texture budget under the heaviest modelled scene. */
    rt.multisampleMode = MHGU_RENDER_MSAA;
    rt.driverMemBlock = (SceUID)-1;
    gm_log("[gxm-menu] render target %ux%u msaa=%d", (unsigned)GXMM_W, (unsigned)GXMM_H,
           (int)MHGU_RENDER_MSAA);
    /* v33: the driver memory stays SDK-internal (driverMemBlock -1): the
     * self-managed block was never GPU-mapped and BeginScene refused on
     * hardware; the SDK's own allocation is the vita2d-proven shape. */
    (void)drv_size;
    (void)drv_uid;
    rc = sceGxmCreateRenderTarget(&rt, &s_rt);
    if (rc != 0) {
        gm_log("[gxm-menu] create render target failed rc=0x%x", (unsigned)rc);
        goto teardown;
    }
    rc = sceGxmColorSurfaceInit(&s_color, SCE_GXM_COLOR_FORMAT_A8B8G8R8,
                                 SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                 SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, GXMM_W, GXMM_H, GXMM_W,
                                 s_blks[B_COLOR].base);
    if (rc != 0) {
        gm_log("[gxm-menu] color surface init failed rc=0x%x", (unsigned)rc);
        goto teardown;
    }
    if (s_color2_ok) {
        rc = sceGxmColorSurfaceInit(&s_color2, SCE_GXM_COLOR_FORMAT_A8B8G8R8,
                                    SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                    SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, GXMM_W, GXMM_H, GXMM_W,
                                    s_color2_blk.base);
        if (rc != 0) {
            gm_log("[gxm-menu] colour surface 2 init failed rc=0x%x; single-buffer",
                   (unsigned)rc);
            s_color2_ok = false;
        }
    }
    sceGxmDepthStencilSurfaceInitDisabled(&s_depth);

    /* v220: the flip sync objects for the display queue (see gxmm_display_queue_cb).
       Their creation is not a failure condition: without them the presenter simply keeps
       the direct path that the device accepted for v16/v64. */
    {
        int sync_rc = sceGxmSyncObjectCreate(&s_flip_sync[0]);
        if (sync_rc == 0) {
            sync_rc = sceGxmSyncObjectCreate(&s_flip_sync[1]);
            if (sync_rc != 0) {
                (void)sceGxmSyncObjectDestroy(s_flip_sync[0]);
                s_flip_sync[0] = NULL;
            }
        }
        if (sync_rc == 0) {
            s_queue_mode = true;
            s_flip_data = s_blks[B_COLOR].base;
            s_flip_seq = 0u;
            gm_log("[gxm-menu] display queue active (2 flip sync objects)");
        } else {
            s_flip_sync[1] = NULL;
            gm_log("[gxm-menu] sync object create failed rc=0x%x; direct presentation",
                   (unsigned)sync_rc);
        }
    }

    /* 9-10. Render and present, then re-render every vblank until the combo is pressed
       together (edge-detected from its state at entry, so an already-held combo needs a
       release first) or the 600-frame budget runs out. */
    combo_was = gxm_menu_skip_held();
    {
        const unsigned int budget = s_ui_budget != 0u ? s_ui_budget : GXMM_UI_FRAME_BUDGET;
        for (unsigned int frame = 0u; frame < budget; frame++) {
            const SceInt64 frame_start_us = sceKernelGetSystemTimeWide();
            if (frame < 8u || (frame & 63u) == 0u) {
                gm_log("[gxm-menu] ui loop frame %u start (rendered so far %u)",
                       frame, presented);
            }
        /* One dispatch, not two renders: the UI path re-issues one draw per visible quad per
           frame from geometry that was built once (s_ui_ready is the proof that build
           succeeded); the text/ETC1 paths call exactly the function they always called. */
        if (ui) {
            rc = s_ui_ready ? gxmm_render_frame_ui()
                            : (int)SCE_GXM_ERROR_INVALID_VALUE;
        } else {
            rc = gxmm_render_frame(lines, nlines, etc1, etc1_label);
        }
        if (rc == 0) {
            presented++;
            if (frame < 8u || (frame & 63u) == 0u) {
                gm_log("[gxm-menu] ui loop frame %u rendered ok (total %u)", frame, presented);
            }
        }
        if (frame + 1u >= budget) {
            break;
        }
        const SceInt64 frame_t0 = frame_start_us;
        rc = sceDisplayWaitVblankStart();
        if (rc != 0) {
            gm_log("[gxm-menu] wait vblank start failed rc=0x%x", (unsigned)rc);
        }
        /* v219: a hard 15ms floor per frame.  On hardware the vblank wait already
           paces 16.6ms so this never triggers; on an emulator whose vblank wait
           returns early it caps the loop at one scene per display frame, which is
           exactly the contract scenesPerFrame=1 describes. */
        {
            const SceInt64 now = sceKernelGetSystemTimeWide();
            const SceInt64 spent = now - frame_t0;
            if (spent < 15000) {
                (void)sceKernelDelayThread((SceUInt)(15000 - (SceUInt32)spent));
            }
        }
        if (ui && s_ui_stage_count == 0u) {
            gxmm_ui_input(frame); /* cursor movement and select, from real port-0 samples */
        }
        if (ui && s_ui_exit) {
            break; /* the original decide / cancel / + left the title menu */
        }
        combo_now = gxm_menu_skip_held();
        if (combo_now && !combo_was) {
            break; /* the false->true edge */
        }
        combo_was = combo_now;
        }
    }

teardown:
    return gxmm_teardown(presented > 0u);
}

GxmMenuStatus gxm_menu_show(const char *const *lines, unsigned int nlines) {
    return gxmm_show_common(lines, nlines, NULL, 0, 0, 0u, NULL, NULL);
}

GxmMenuStatus gxm_menu_show_ubc(const void *ubc_data, int w, int h, const char *label) {
    /* v26 UBC probe: the same display pipeline with the probe texture in UBC3_1BGR
     * (original Switch BC3 bytes, pass-through).  No EXTENDED_FORMAT gate applies:
     * that is exactly the claim under test. */
    GxmMenuStatus r;
    if (ubc_data == NULL || w <= 0 || h <= 0) {
        gm_log("[gxm-menu] ubc invalid argument data=%08x %dx%d",
               (unsigned)(uintptr_t)ubc_data, w, h);
        return GXM_MENU_UNAVAILABLE;
    }
    s_ubc_mode = true;
    r = gxmm_show_common(NULL, 0u, ubc_data, w, h, 1u, label, NULL);
    s_ubc_mode = false;
    return r;
}

GxmMenuStatus gxm_menu_show_etc1(const void *etc1_data, int w, int h, unsigned int mip_count,
                                 const char *label) {
    if (etc1_data == NULL || w <= 0 || h <= 0 || mip_count == 0u) {
        gm_log("[gxm-menu] etc1 invalid argument data=%08x %dx%d mips=%u rc=0x%x",
               (unsigned)(uintptr_t)etc1_data, w, h, mip_count,
               (unsigned)SCE_GXM_ERROR_INVALID_VALUE);
        return GXM_MENU_UNAVAILABLE;
    }
    return gxmm_show_common(NULL, 0u, etc1_data, w, h, mip_count, label, NULL);
}

GxmMenuStatus gxm_menu_show_ui(const char *pack_path) {
    s_ui_stage_first = 0u;
    s_ui_stage_count = 0u;
    s_ui_budget = 0u; /* the interactive default applies */
    if (pack_path == NULL || pack_path[0] == '\0') {
        gm_log("[gxm-menu] ui invalid argument pack=%08x: no path, nothing read",
               (unsigned)(uintptr_t)pack_path);
        return GXM_MENU_UNAVAILABLE;
    }
    /* The full operable view: every visible quad, the cursor, the interactive budget
       (the stage/budget fields were zeroed at the function top). */
    /* The pack is the only geometry and the only failure source: the reader validates it
       before the provider is started and logs the numbers it refused on, and the frame loop
       below draws exactly what it accepted. */
    return gxmm_show_common(NULL, 0u, NULL, 0, 0, 0u, NULL, pack_path);
}

/* v238: one original screen, shown through the FULL show path on the caller's clock.
 * The stage-window variant below is the only renderer path never accepted on the device:
 * every flow draw answered 0x805b001f (a code absent from both the VitaSDK and Vita3K error
 * enums) while this full path draws the title menu 25/25.  The boot screens are therefore
 * split by GUI root node offline -- one pack per original screen, each a Polygon backdrop
 * plus its own textured quad -- and shown here with stage_count 0, so no unproven variant
 * remains in the boot sequence.  A nonzero frame_budget auto-advances; the cursor and input
 * stay active because this IS the full show, and a boot screen simply runs out its clock. */
GxmMenuStatus gxm_menu_show_ui_timed(const char *pack_path, unsigned int frame_budget) {
    s_ui_stage_first = 0u;
    s_ui_stage_count = 0u;   /* full show: every visible quad, no stage window */
    s_ui_budget = frame_budget != 0u ? frame_budget : GXMM_FRAME_BUDGET;
    if (pack_path == NULL || pack_path[0] == '\0') {
        gm_log("[gxm-menu] ui timed invalid argument pack=%08x: no path, nothing read",
               (unsigned)(uintptr_t)pack_path);
        return GXM_MENU_UNAVAILABLE;
    }
    return gxmm_show_common(NULL, 0u, NULL, 0, 0, 0u, NULL, pack_path);
}

GxmMenuStatus gxm_menu_show_ui_stage(const char *pack_path, unsigned int first_quad,
                                     unsigned int quad_count, unsigned int frame_budget) {
    if (pack_path == NULL || pack_path[0] == '\0') {
        gm_log("[gxm-menu] ui stage invalid argument pack=%08x: no path, nothing read",
               (unsigned)(uintptr_t)pack_path);
        return GXM_MENU_UNAVAILABLE;
    }
    /* A stage window draws quads [first, first+count) as a still: no cursor, the budget is the
       caller's (a boot screen advances on its own clock).  The window is validated against
       the pack AFTER it is opened inside gxmm_show_common, so an out-of-range window is
       reported there by this same log discipline; here only the degenerate window is
       refused up front. */
    if (quad_count == 0u) {
        gm_log("[gxm-menu] ui stage window [%u..%u) has zero width: refused", first_quad,
               first_quad + quad_count);
        return GXM_MENU_UNAVAILABLE;
    }
    s_ui_stage_first = first_quad;
    s_ui_stage_count = quad_count;
    s_ui_budget = frame_budget != 0u ? frame_budget : GXMM_FRAME_BUDGET;
    return gxmm_show_common(NULL, 0u, NULL, 0, 0, 0u, NULL, pack_path);
}
