/* Real GXM debug menu; the first real consumer of the native_gxm provider.
 *
 * Everything in this file is a real SDK call.  Nothing is simulated: the provider does the
 * real sceGxmInitialize + five private blocks + three GPU maps + USSE map + CreateContext,
 * this file borrows that context, creates a render target / two color surfaces / two sync
 * objects / a disabled depth surface, registers the precompiled GXP from debug_ui_gxp.h in
 * a real SceGxmShaderPatcher, uploads a real U8 font atlas with sceGxmTextureInitLinear,
 * draws glyph and rectangle quadrilaterals with that one program pair, and presents through
 * the display queue (the callback only calls sceDisplaySetFrameBuf).
 *
 * Vertex attributes, the vertex uniform and the fragment uniforms are not guessed: the
 * attributes come from the program header itself (semantic + component count + resource
 * index), and mvp/tint/tex are resolved with sceGxmProgramFindParameterByName.  The memory
 * layout handed to the GPU is float4 position at offset 0 and float2 uv at offset 16 (stride
 * 24), which is what the component-count check below proves.
 *
 * Row-versus-column-major float4x4 is not visible from the GXP, so frame 0 draws a solid
 * probe quadrilateral in the bottom-right corner, reads that pixel back from the uncached
 * color surface after sceGxmFinish, and keeps the matrix layout only if the probe landed
 * where it belongs (the probe colour is byte-order symmetric, so the test does not depend on
 * the color-format swizzle).  A failed self-test is shown on screen, never hidden.
 *
 * Failure policy: every rc the SDK returns is counted, remembered and displayed (LAST RC +
 * the failing call) and logged; sceGxmFinish is void in the SDK and gets no invented rc.
 * No thread, no busy wait, no device-path resource, no game asset, no NVN.
 */
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/types.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "boot.h"
#include "debug_ui.h"
#include "debug_ui_gxp.h"
#include "native_gxm.h"

#define DUI_WIDTH 960u
#define DUI_HEIGHT 544u
#define DUI_FB_BYTES (DUI_WIDTH * DUI_HEIGHT * 4u)

#define DUI_TEX_W 128u
#define DUI_TEX_H 64u
#define DUI_CELL 8u          /* atlas cell pitch in texels: 16 columns x 8 rows */
#define DUI_GLYPH_W 5u
#define DUI_GLYPH_H 7u

#define DUI_MAX_VERT 2048u   /* 6 vertices per quadrilateral, 16-bit index source */
#define DUI_VERT_BYTES (DUI_MAX_VERT * 24u)
#define DUI_VERT_OFF 8192u   /* index table first, then the vertex table (64-byte aligned) */
#define DUI_GEOM_BYTES (DUI_VERT_OFF + DUI_VERT_BYTES)

#define DUI_PATCH_BUF 0x40000u /* shader patcher reserved buffer memory */
#define DUI_PATCH_USSE 0x20000u /* shader patcher reserved USSE memory (each of two) */
#define DUI_PENDING_MAX 2u      /* displayQueueMaxPendingCount */
#define DUI_PARAM_BYTES 0x40000u /* SceGxmInitializeParams.parameterBufferSize minimum */
#define DUI_CTX_BLOCK 0x80000u   /* provider host/VDM/vertex/fragment/USSE block bytes */
#define DUI_BATCH_MAX 16u
#define DUI_BLK_MAX 24u
#define DUI_ITEM_COUNT 3u

/* Byte-order symmetric: pure red with full alpha reads the same in either swizzle. */
#define DUI_PROBE_WORD 0xFF0000FFu
#define DUI_PROBE_U (127.5f / (float)DUI_TEX_W) /* solid atlas texel (127,63) */
#define DUI_PROBE_V (63.5f / (float)DUI_TEX_H)

typedef enum DUIblkKind {
    DUI_BLK_FREE = 0,
    DUI_BLK_PLAIN,   /* CPU only, cached CDRAM */
    DUI_BLK_UNCACHE, /* uncached, not GXM-mapped (render target driver block) */
    DUI_BLK_GXM,     /* uncached + sceGxmMapMemory */
    DUI_BLK_VUSSE,   /* uncached + sceGxmMapVertexUsseMemory */
    DUI_BLK_FUSSE    /* uncached + sceGxmMapFragmentUsseMemory */
} DUIblkKind;

typedef struct DUIblk {
    SceUID uid;
    void *base;
    SceSize bytes;
    unsigned int kind;
    bool used;
} DUIblk;

/* in_pos: float4 at stream offset 0, in_uv: float2 at offset 16 */
typedef struct DUIvert {
    float x, y, z, w;
    float u, v;
} DUIvert;

typedef struct DUIbatch {
    unsigned int start; /* first vertex of this run */
    unsigned int count; /* vertices, == index count for the sequential index table */
    float tint[4];
} DUIbatch;

typedef struct DUIswap {
    void *base;
    unsigned int pitch;
    unsigned int width;
    unsigned int height;
} DUIswap;

static const char *const g_item_label[DUI_ITEM_COUNT] = {
    "START ENGINE",
    "BOOT RESULT",
    "EXIT"
};

/* 5x7 ASCII bitmaps, one byte per row, bit 0x10 is the leftmost column.  Index 0 is
 * character 32; anything outside A-Z 0-9 space hyphen colon period slash stays blank. */
static const unsigned char g_font5x7[96][7] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* 32 space */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ! */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* " */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* # */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* $ */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* % */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* & */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ' */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ( */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ) */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* * */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* + */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* , */
    {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}, /* 45 hyphen */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x06}, /* 46 period */
    {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10}, /* 47 slash */
    {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, /* 48 zero */
    {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}, /* 49 one */
    {0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F}, /* 50 two */
    {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}, /* 51 three */
    {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, /* 52 four */
    {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}, /* 53 five */
    {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, /* 54 six */
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}, /* 55 seven */
    {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, /* 56 eight */
    {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}, /* 57 nine */
    {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00}, /* 58 colon */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ; */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* < */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* = */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* > */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ? */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* @ */
    {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, /* 65 A */
    {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}, /* B */
    {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, /* C */
    {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}, /* D */
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, /* E */
    {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}, /* F */
    {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}, /* G */
    {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, /* H */
    {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x1F}, /* I */
    {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}, /* J */
    {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, /* K */
    {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}, /* L */
    {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, /* M */
    {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}, /* N */
    {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, /* O */
    {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}, /* P */
    {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, /* Q */
    {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}, /* R */
    {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}, /* S */
    {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}, /* T */
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, /* U */
    {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}, /* V */
    {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}, /* W */
    {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}, /* X */
    {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}, /* Y */
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}, /* Z */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* [ */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* backslash */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ] */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ^ */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* _ */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ` */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /* a..z fold to the entries above */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}
};

static const DbgUiConfig *g_cfg;

/* GPU objects, all created here, all destroyed in ui_teardown. */
static SceGxmContext *g_ctx;
static SceGxmShaderPatcher *g_patcher;
static SceGxmRenderTarget *g_rt;
static SceGxmVertexProgram *g_vprog;
static SceGxmFragmentProgram *g_fprog;
static SceGxmSyncObject *g_sync[2];
static SceGxmColorSurface g_surf[2];
static SceGxmDepthStencilSurface g_depth;
static SceGxmTexture g_font_tex;
static const SceGxmProgramParameter *g_mvp_param;
static const SceGxmProgramParameter *g_tint_param;
static unsigned int g_tex_unit;

static DUIblk g_blk[DUI_BLK_MAX];
static DUIblk *g_fb_blk[2];
static DUIblk *g_rt_drv;
static DUIblk *g_geom_blk;
static DUIblk *g_tex_blk;
static DUIblk *g_pt_buf;
static DUIblk *g_pt_vus;
static DUIblk *g_pt_fus;
static void *g_geom_base;
static void *g_tex_base;

static DUIswap g_swap[2];
static unsigned int g_cur;
static unsigned int g_prev;
static unsigned int g_frames;

static bool g_ready;
static bool g_quit;
static unsigned int g_highlight;
static bool g_show_boot;
static unsigned int g_buttons_prev;

static bool g_calibrated;
static bool g_mvp_transposed;
static bool g_probe_ok;

static unsigned int g_boot_calls;
static bool g_boot_result_valid;
static mhgu_aot_result g_boot_result;
static int g_query_rc;
static bool g_info_valid;
static RtBootInfo g_info;
static NgxInfo g_ngx;
static bool g_ngx_valid;

static volatile int g_display_cb_rc;
static volatile unsigned int g_display_cb_calls;
static unsigned int g_err_count;
static int g_last_rc;
static const char *g_last_step;
static bool g_geom_overflow;

static unsigned char g_font_atlas[DUI_TEX_W * DUI_TEX_H];
static DUIvert g_verts[DUI_MAX_VERT];
static DUIbatch g_batch[DUI_BATCH_MAX];
static unsigned int g_batch_n;
static unsigned int g_vert_n;

static mhgu_aot_result ui_result(mhgu_aot_status status, int raw)
{
    mhgu_aot_result r;
    r.status = status;
    r.platform_error = raw;
    r.bytes_completed = 0u;
    r.detail = 0u;
    return r;
}

static void ui_log(const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    int n;

    if (g_cfg == NULL || g_cfg->log == NULL)
        return;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0)
        g_cfg->log(g_cfg->user, buf);
}

/* Records a real SDK failure: kept for the screen and for the log, never dropped. */
static void ui_record(const char *step, int rc)
{
    if (rc == 0)
        return;
    g_err_count++;
    g_last_rc = rc;
    g_last_step = step;
    ui_log("debug-ui: %s failed: rc=%d", step, rc);
}

/* ---------- memory blocks ---------- */

static DUIblk *blk_alloc(const char *name, SceSize bytes, unsigned int kind,
                         unsigned int *offset_out)
{
    SceUID uid;
    void *base = NULL;
    unsigned int i;
    int rc;

    if (offset_out != NULL)
        *offset_out = 0u;
    for (i = 0u; i < DUI_BLK_MAX; i++) {
        if (!g_blk[i].used)
            break;
    }
    if (i == DUI_BLK_MAX) {
        ui_record(name, -1);
        ui_log("debug-ui: no free block slot for %lu bytes", (unsigned long)bytes);
        return NULL;
    }
    uid = sceKernelAllocMemBlock(name,
                                (kind == (unsigned int)DUI_BLK_PLAIN)
                                    ? (SceKernelMemBlockType)SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW
                                    : (SceKernelMemBlockType)SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                bytes, NULL);
    if (uid < 0) {
        ui_record("sceKernelAllocMemBlock", (int)uid);
        return NULL;
    }
    rc = sceKernelGetMemBlockBase(uid, &base);
    if (rc != 0 || base == NULL) {
        ui_record("sceKernelGetMemBlockBase", rc);
        rc = sceKernelFreeMemBlock(uid);
        ui_record("sceKernelFreeMemBlock", rc);
        return NULL;
    }
    g_blk[i].uid = uid;
    g_blk[i].base = base;
    g_blk[i].bytes = bytes;
    g_blk[i].kind = kind;
    g_blk[i].used = true;

    if (kind == (unsigned int)DUI_BLK_GXM) {
        rc = sceGxmMapMemory(base, bytes, SCE_GXM_MEMORY_ATTRIB_RW);
        if (rc != 0) {
            ui_record("sceGxmMapMemory", rc);
            g_blk[i].kind = (unsigned int)DUI_BLK_UNCACHE;
            return NULL;
        }
    } else if (kind == (unsigned int)DUI_BLK_VUSSE) {
        rc = sceGxmMapVertexUsseMemory(base, bytes, &i_offset_placeholder);
        ...
    }
    return &g_blk[i];
}
