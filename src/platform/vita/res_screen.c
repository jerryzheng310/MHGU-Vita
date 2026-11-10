/* On-screen startup failure message, written straight into a frame buffer.

   Runs only when resource validation fails, before the AOT program is mapped, so the user
   sees why the port stopped instead of having to read a log file.

   This path deliberately contains no GXM at all.  Three device runs on Vita3K showed that
   every GXM route to this one message depends on something the emulator does not implement
   faithfully, and each attempt moved the failure one call later instead of removing it:

     - sceGxmMapVertexUsseMemory / sceGxmMapFragmentUsseMemory are stubbed there
       ("always return success") and never write the returned USSE offset;
     - sceGxmDraw and sceGxmDisplayQueueAddEntry returned SCE_GXM_ERROR_INVALID_POINTER;
     - sceGxmShaderPatcherCreate logged "Empty hostAllocCallback" and the guest then jumped
       to PC 0, i.e. the whole process died instead of just losing the message.

   A frame buffer needs none of that: the message is baked offline into one RGBA image
   (tools/vita/bake_res_screen.py), copied into a memory block, and handed to
   sceDisplaySetFrameBuf.  Nothing here calls a function pointer, so the worst outcome is a
   logged failure and a black screen, never a crash.  The GXM owner (ngx) is untouched: it
   still owns sceGxmInitialize and the context for the game itself.

   Memory type: SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW first, because that is where frame
   buffers live on real hardware, and USER_RW_UNCACHE as a fallback.  The main memory
   fallback is what the previous version got wrong in the other direction: it asked for
   CDRAM while GXM rings still held it and got 0x80024309
   (SCE_KERNEL_ERROR_NO_FREE_PHYSICAL_PAGE_CDRAM).  No ring is allocated here any more.

   Every SDK result is reported by name and code; a silent early return is what made the
   first version undiagnosable. */

#include <psp2/display.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/types.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "res_screen.h"
#include <psp2/ctrl.h>

#include "res_screen_image.h"
#include "res_screen_font.h"

#define RS_W 960u
#define RS_H 544u
#define RS_FB_BYTES (RS_W * RS_H * 4u)
#define RS_HOLD_MICROS 2000000u /* the game cannot continue; hold, but do not hang */
#define RS_TEXT_HOLD_MICROS 15000000u /* a probe frame is meant to be read or photographed */
#define RS_TEXT_WAIT_MICROS 120000000u /* hold a probe frame up to 120 s, or until START is pressed */
#define RS_BG 0x18u              /* the same dark grey as before */

/* Console-first, exactly like the runtime trace: the device console gets the line before
   anything else is attempted, and the length comes from the terminating NUL because
   sceClibVsnprintf's return value is not trustworthy on every implementation. */
extern void mhgu_aot_log_line(const char *line);

static void rs_log(const char *fmt, ...) {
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

#define RS_STEP(call, label)                            \
    do {                                                \
        rc = (call);                                    \
        if (rc < 0) {                                   \
            rs_log("[res-screen] %s failed rc=0x%x", (label), (unsigned)rc); \
            goto out;                                   \
        }                                               \
    } while (0)

/* One frame buffer block, kept allocated for the life of the process: a frame buffer that
   is still on screen must not be freed, and this call is the last thing before exit. */
static SceUID g_fb_uid = -1;
static void *g_fb_base;

static int fb_alloc(void) {
    SceKernelAllocMemBlockOpt opt;
    int kinds[2];
    unsigned int k;
    SceUID uid;
    int rc;

    /* CDRAM first (the real frame buffer memory), plain main memory second. */
    kinds[0] = (int)SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW;
    kinds[1] = (int)SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    for (k = 0u; k < 2u; k++) {
        memset(&opt, 0, sizeof opt);
        opt.size = (SceSize)sizeof opt;
        /* CDRAM blocks allocate at 256 KiB granularity: 960x544x4 is 2,088,960,
         * which drew 0x80024309 on both platforms (measured); round up, and keep
         * the same page-rounded size for the UNCACHE fallback so SetFrameBuf's
         * requirements cannot depend on the kind that happened to allocate. */
        SceSize want = (SceSize)((RS_FB_BYTES + 0x3FFFFu) & ~0x3FFFFu);
        uid = sceKernelAllocMemBlock("mhgu_res_fb", (SceKernelMemBlockType)kinds[k],
                                     want, &opt);
        if (uid < 0) {
            rs_log("[res-screen] alloc frame buffer kind=%d failed rc=0x%x", kinds[k],
                   (unsigned)uid);
            continue;
        }
        rc = sceKernelGetMemBlockBase(uid, &g_fb_base);
        if (rc < 0) {
            rs_log("[res-screen] getbase frame buffer failed rc=0x%x", (unsigned)rc);
            (void)sceKernelFreeMemBlock(uid);
            continue;
        }
        g_fb_uid = uid;
        rs_log("[res-screen] frame buffer kind=%d uid=%d base=%p", kinds[k], (int)uid,
               g_fb_base);
        return 0;
    }
    return -1;
}

ResScreenStatus res_screen_show(const char *line1, const char *line2) {
    SceDisplayFrameBuf fb;
    unsigned int y;
    unsigned int x0 = (RS_W - RES_MSG_W) / 2u;
    unsigned int y0 = (RS_H - RES_MSG_H) / 2u;
    int rc = -1;

    (void)line1;
    (void)line2; /* the wording is baked into res_screen_image.h */

    if (fb_alloc() != 0) {
        return RES_SCREEN_UNAVAILABLE;
    }

    /* The image is opaque RGBA byte per byte, which is exactly how
       SCE_DISPLAY_PIXELFORMAT_A8B8G8R8 reads memory (the SDK's RGBA8 macro puts red in the
       low byte), so each row is one copy and no channel swap is needed. */
    memset(g_fb_base, (int)RS_BG, RS_FB_BYTES);
    for (y = 0u; y < (unsigned int)RES_MSG_H; y++) {
        memcpy((unsigned char *)g_fb_base + ((y0 + y) * RS_W + x0) * 4u,
               res_msg_rgba + (size_t)y * RES_MSG_PITCH, (size_t)RES_MSG_W * 4u);
    }

    memset(&fb, 0, sizeof fb);
    fb.size = sizeof fb;
    fb.base = g_fb_base;
    fb.pitch = RS_W;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = RS_W;
    fb.height = RS_H;
    RS_STEP(sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME), "SetFrameBuf");

    rs_log("[res-screen] message shown: %ux%u image %ux%u at (%u,%u), fb uid=%d kept",
           RS_W, RS_H, (unsigned int)RES_MSG_W, (unsigned int)RES_MSG_H, x0, y0,
           (int)g_fb_uid);
    rc = (int)sceKernelDelayThread(RS_HOLD_MICROS);
    if (rc < 0) {
        rs_log("[res-screen] delay failed rc=0x%x", (unsigned)rc);
    }
    rc = 0;

out:
    return (rc == 0) ? RES_SCREEN_SHOWN : RES_SCREEN_UNAVAILABLE;
}

/* ---------------------------------------------------------------------------
 * Text frames: the same frame buffer path as the baked message, but the pixels come from the
 * generated glyph mask in res_screen_font.h (8-bit alpha, 10x22 cells, ASCII 32..127).  Nothing here
 * invents a glyph: a character outside the mask is drawn as a space, and a line longer than
 * RES_SCREEN_MAX_COLS is truncated rather than wrapped.
 * ------------------------------------------------------------------------- */

static void rs_put_pixel(unsigned char *base, unsigned int x, unsigned int y, unsigned int argb)
{
    unsigned int v;

    if (x >= RS_W || y >= RS_H) {
        return;
    }
    v = argb;
    memcpy(base + ((size_t)y * RS_W + x) * 4u, &v, 4u);
}

static void rs_draw_char(unsigned char *base, unsigned int x, unsigned int y, unsigned int scale,
                         char ch)
{
    unsigned int cell;
    unsigned int row;
    unsigned int col;
    unsigned int ink;

    /* v2/v3 had the second test the wrong way round (`< FIRST + 96`), so every printable character was
       skipped and the frame came out blank: the device showed black for a moment and returned to LiveArea.
       The mask holds ASCII 32..127, so a character is drawable only inside that window. */
    if ((unsigned int)ch < RES_FONT_FIRST || (unsigned int)ch >= RES_FONT_FIRST + 96u) {
        return;                             /* outside the generated mask: draw nothing */
    }
    cell = ((unsigned int)ch - RES_FONT_FIRST) * RES_FONT_CELL_W;
    for (row = 0u; row < RES_FONT_CELL_H; row++) {
        for (col = 0u; col < RES_FONT_CELL_W; col++) {
            ink = res_font_mask[(size_t)row * RES_FONT_W + cell + col];
            if (ink < 128u) {
                continue;
            }
            /* Nearest-neighbour scaling keeps the stems crisp for a photograph. */
            unsigned int dy;
            unsigned int dx;
            for (dy = 0u; dy < scale; dy++) {
                for (dx = 0u; dx < scale; dx++) {
                    rs_put_pixel(base, x + col * scale + dx, y + row * scale + dy, 0xFFFFFFFFu);
                }
            }
        }
    }
}

/* Holds the frame until START is pressed, so the numbers can be read or photographed instead of flashing
 * past.  Input is polled with the real call; if the pad is not available the frame is still held for the
 * full budget, because a held frame is the fallback that costs nothing. */
static int rs_wait_start(unsigned int budget_micros)
{
    SceCtrlData pad;
    unsigned int waited = 0u;
    int rc;

    while (waited < budget_micros) {
        rc = sceCtrlReadBufferPositive(0x300, &pad, 1);
        if (rc < 0) {
            rs_log("[res-screen] sceCtrlReadBufferPositive rc=0x%x, holding instead", (unsigned)rc);
            return (int)sceKernelDelayThread(budget_micros);
        }
        if ((pad.buttons & SCE_CTRL_START) != 0u) {
            return 0;
        }
        rc = (int)sceKernelDelayThread(50000u);
        if (rc < 0) {
            return rc;
        }
        waited += 50000u;
    }
    return 0;
}

ResScreenStatus res_screen_show_lines(const char *const *lines, int count)
{
    SceDisplayFrameBuf fb;
    unsigned char *base;
    unsigned int i;
    unsigned int scale = 2u;
    unsigned int top = 12u;
    unsigned int step = RES_FONT_CELL_H * scale + 6u;
    int rc = -1;

    if (lines == 0 || count <= 0) {
        return RES_SCREEN_UNAVAILABLE;
    }
    if (fb_alloc() != 0) {
        return RES_SCREEN_UNAVAILABLE;
    }

    base = (unsigned char *)g_fb_base;
    memset(base, (int)RS_BG, RS_FB_BYTES);
    if (count > RES_SCREEN_MAX_LINES) {
        count = RES_SCREEN_MAX_LINES;
    }
    for (i = 0u; i < (unsigned int)count; i++) {
        const char *s = lines[i];
        unsigned int x = 12u;
        int n = 0;

        if (s == 0) {
            continue;
        }
        while (*s != '\0' && n < RES_SCREEN_MAX_COLS) {
            rs_draw_char(base, x, top + i * step, scale, *s);
            x += RES_FONT_CELL_W * scale;
            n++;
            s++;
        }
    }

    memset(&fb, 0, sizeof fb);
    fb.size = sizeof fb;
    fb.base = g_fb_base;
    fb.pitch = RS_W;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = RS_W;
    fb.height = RS_H;
    RS_STEP(sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME), "SetFrameBuf(lines)");

    rs_log("[res-screen] %d text lines shown (scale %u), waiting for START", count, scale);
    rc = rs_wait_start(RS_TEXT_WAIT_MICROS);
    rs_log("[res-screen] wait finished with rc=0x%x", (unsigned)rc);
    rc = 0;

out:
    return (rc == 0) ? RES_SCREEN_SHOWN : RES_SCREEN_UNAVAILABLE;
}
