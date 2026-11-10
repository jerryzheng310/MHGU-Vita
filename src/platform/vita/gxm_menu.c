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
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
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

/* The display queue was refused on the device (sceGxmDisplayQueueAddEntry returned
   SCE_GXM_ERROR_INVALID_POINTER), so this callback is never actually invoked; it exists so
   the provider's real non-NULL callback check passes, and presentation goes through
   sceGxmFinish + sceDisplaySetFrameBuf instead. */
static void gxmm_display_queue_cb(const void *cb_data) {
    (void)cb_data;
}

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

bool gxm_menu_combo_held(void) {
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
    return (data.buttons & (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_START)) ==
           (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_START);
}

/* Allocate one of the module's blocks.  USER_RW_UNCACHE on purpose: CDRAM returns
   0x80024309 while the GXM rings still hold it. */
static bool gxmm_blk_alloc(GxmBlk *b, const char *name, SceSize bytes, GxmBlkKind kind) {
    SceKernelAllocMemBlockOpt opt;
    SceUID uid;
    int rc;

    memset(&opt, 0, sizeof opt);
    opt.size = (SceSize)sizeof opt;
    uid = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, bytes, &opt);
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
                v[vn * 6u + 0u] = px / 543.0f;
                v[vn * 6u + 1u] = py / 959.0f;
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
        v[k * 6u + 0u] = px[k] / 543.0f;
        v[k * 6u + 1u] = py[k] / 959.0f;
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

    rc = sceGxmBeginScene(s_ctx, 0u, s_rt, NULL, NULL, NULL, &s_color, &s_depth);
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
        rc = sceGxmSetVertexDefaultUniformBuffer(s_ctx, vbuf);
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
        rc = sceGxmSetFragmentDefaultUniformBuffer(s_ctx, fbuf);
        if (rc != 0) {
            gm_log("[gxm-menu] set fragment default uniform buffer failed rc=0x%x", (unsigned)rc);
            return gxmm_scene_abort(rc);
        }
    }
    sceGxmSetViewport(s_ctx, 0.0f, 543.0f, 0.0f, 959.0f, 0.0f, 1.0f);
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
    rc = sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    if (rc != 0) {
        gm_log("[gxm-menu] set frame buffer failed rc=0x%x", (unsigned)rc);
        return rc;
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

/* The shared body of gxm_menu_show and gxm_menu_show_etc1: one provider start, one
   borrow, one block/patcher/GXP/font setup, one teardown.  etc1_data != NULL selects the
   ETC1 texture and the quad; the text menu passes NULL and draws only glyph runs. */
static GxmMenuStatus gxmm_show_common(const char *const *lines, unsigned int nlines,
                                      const void *etc1_data, int etc1_w, int etc1_h,
                                      unsigned int etc1_mip_count, const char *etc1_label) {
    const bool etc1 = (etc1_data != NULL);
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

    if (!etc1 && lines == NULL) {
        gm_log("[gxm-menu] null lines failed rc=0x%x", (unsigned)SCE_GXM_ERROR_INVALID_POINTER);
        return GXM_MENU_UNAVAILABLE;
    }
    if (nlines > GXMM_MAX_LINES) {
        nlines = GXMM_MAX_LINES;
    }

    memset(s_blks, 0, sizeof s_blks);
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
    cfg.init.displayQueueMaxPendingCount = 2u;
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
        return GXM_MENU_UNAVAILABLE;
    }
    s_borrowed = true;

    /* 3. The module's own blocks: color surface (also the display frame buffer), vertex and
       index tables, the font atlas, the patcher buffer memory, both USSE blocks and the
       CPU block the hostAlloc callback bumps out of.  All USER_RW_UNCACHE, GPU-visible ones
       mapped with sceGxmMapMemory(READ), the two USSE blocks through their own map calls
       whose returned offsets feed the patcher and nothing else. */
    if (!gxmm_blk_alloc(&s_blks[B_COLOR], "gxmm_color", GXMM_FB_BYTES, GXM_BLK_NONE) ||
        !gxmm_blk_map(&s_blks[B_COLOR], "map color buffer",
                     (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                               SCE_GXM_MEMORY_ATTRIB_WRITE))) {
        /* v33: the color surface is the GPU's render TARGET -- it is written by
         * the GPU, so a read-only map was wrong (measured: BeginScene answered
         * INVALID_VALUE on hardware for every frame). */
        goto teardown;
    }
    if (!gxmm_blk_alloc(&s_blks[B_VERTS], "gxmm_verts", GXMM_VERT_BYTES, GXM_BLK_NONE) ||
        !gxmm_blk_map(&s_blks[B_VERTS], "map vertex buffer", SCE_GXM_MEMORY_ATTRIB_READ)) {
        goto teardown;
    }
    if (!gxmm_blk_alloc(&s_blks[B_INDEX], "gxmm_index", GXMM_IDX_BYTES, GXM_BLK_NONE) ||
        !gxmm_blk_map(&s_blks[B_INDEX], "map index buffer", SCE_GXM_MEMORY_ATTRIB_READ)) {
        goto teardown;
    }
    if (!gxmm_blk_alloc(&s_blks[B_ATLAS], "gxmm_atlas", GXMM_ATLAS_BYTES, GXM_BLK_NONE) ||
        !gxmm_blk_map(&s_blks[B_ATLAS], "map atlas buffer", SCE_GXM_MEMORY_ATTRIB_READ)) {
        goto teardown;
    }
    if (!gxmm_blk_alloc(&s_blks[B_UBUF], "gxmm_ubuf", GXMM_UBUF_BYTES, GXM_BLK_NONE) ||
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
        s_mvp_comp = sceGxmProgramParameterGetComponentCount(s_mvp_param);
        if (s_mvp_comp > 16u) {
            s_mvp_comp = 16u;
        }
        s_tint_comp = sceGxmProgramParameterGetComponentCount(s_tint_param);
        if (s_tint_comp > 4u) {
            s_tint_comp = 4u;
        }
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
    sceGxmDepthStencilSurfaceInitDisabled(&s_depth);

    /* 9-10. Render and present, then re-render every vblank until the combo is pressed
       together (edge-detected from its state at entry, so an already-held combo needs a
       release first) or the 600-frame budget runs out. */
    combo_was = gxm_menu_combo_held();
    for (unsigned int frame = 0u; frame < GXMM_FRAME_BUDGET; frame++) {
        rc = gxmm_render_frame(lines, nlines, etc1, etc1_label);
        if (rc == 0) {
            presented++;
        }
        if (frame + 1u >= GXMM_FRAME_BUDGET) {
            break;
        }
        rc = sceDisplayWaitVblankStart();
        if (rc != 0) {
            gm_log("[gxm-menu] wait vblank start failed rc=0x%x", (unsigned)rc);
        }
        combo_now = gxm_menu_combo_held();
        if (combo_now && !combo_was) {
            break; /* the false->true edge */
        }
        combo_was = combo_now;
    }

teardown:
    return gxmm_teardown(presented > 0u);
}

GxmMenuStatus gxm_menu_show(const char *const *lines, unsigned int nlines) {
    return gxmm_show_common(lines, nlines, NULL, 0, 0, 0u, NULL);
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
    r = gxmm_show_common(NULL, 0u, ubc_data, w, h, 1u, label);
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
    return gxmm_show_common(NULL, 0u, etc1_data, w, h, mip_count, label);
}
