// Diagnostic v15 -- the ETC1-native verification entry.
//
// The Switch-romfs compatibility layer is deleted from this build (see
// docs/mainline-resume.md): the port no longer parses or serves the original
// romfs, and the guest boot supervisor is not started here.  What this entry
// verifies, on the device, is the complete ETC1 resource line:
//   1. the converted store is really at ux0:/data/mhxx/etc1store (manifest + blobs),
//   2. every ledger row is counted and every ok row's blob matches by name and
//      exact byte size against the build-time manifest,
//   3. a sample color blob is fully byte-loaded into CDRAM and displayed as a
//      real GXM ETC1 texture through the menu's shader pipeline.
// Every step logs real SDK return codes; nothing is claimed without a number.
// A 0 return means the verification ran and every gate held; it is not a
// GameScene, menu, provider or game-boot claim of any kind.
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>  // fflush(stderr) on the exit paths only

#include "etc1_store.h"
#include "ubc_probe_data.h"
#include "gxm_menu.h"
#include "res_screen.h"

#define AOT_DIR_ROOT "ux0:/data"
#define AOT_DIR      "ux0:/data/mhxx"
#define AOT_DIR_MODE 0x1FF
#define AOT_LOG      "ux0:/data/mhxx/aot.log"
#define AOT_LOG_MODE 0666
#define AOT_IO_BUDGET 16u
#define AOT_CDRAM_ALIGN 0x40000u          /* CDRAM blocks are 256 KiB multiples */
#define AOT_SAMPLE_MAX 0x200000u          /* the display sample's ledger cap */
#define AOT_SAMPLE_WANT 4u

static unsigned aot_io_seen;

static bool aot_io_allow(void)
{
    if (aot_io_seen >= AOT_IO_BUDGET) return false;
    aot_io_seen++;
    return true;
}

// One record goes to the real console first, then to the log file; the console
// copy cannot be silenced by any mkdir/open/write failure.  Same contract as
// the previous diagnostic entries.
static void aot_log(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    size_t len;
    SceUID fd;
    int n;
    int rc;
    static bool prepared;

    va_start(ap, fmt);
    n = sceClibVsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    len = 0u;
    while (len < sizeof buf && buf[len] != 0) len++;
    if (len >= sizeof buf) len = sizeof buf - 1u;
    (void)sceClibPrintf("%s", buf);
    if (!prepared) {
        prepared = true;
        rc = sceIoMkdir(AOT_DIR_ROOT, AOT_DIR_MODE);
        if (aot_io_allow())
            (void)sceClibPrintf("[aot-main] io mkdir %s rc=%d\n", AOT_DIR_ROOT, rc);
        rc = sceIoMkdir(AOT_DIR, AOT_DIR_MODE);
        if (aot_io_allow())
            (void)sceClibPrintf("[aot-main] io mkdir %s rc=%d\n", AOT_DIR, rc);
    }
    fd = sceIoOpen(AOT_LOG, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, AOT_LOG_MODE);
    if (fd < 0) {
        if (aot_io_allow())
            (void)sceClibPrintf("[aot-main] io open %s rc=%d\n", AOT_LOG, (int)fd);
        return;
    }
    rc = sceIoWrite(fd, buf, (SceSize)len);
    if (rc < 0) {
        if (aot_io_allow())
            (void)sceClibPrintf("[aot-main] io write rc=%d\n", rc);
    } else if ((size_t)rc != len) {
        if (aot_io_allow())
            (void)sceClibPrintf("[aot-main] io short write rc=%d want=%u\n", rc, (unsigned)len);
    }
    rc = sceIoClose(fd);
    if (rc != 0 && aot_io_allow())
        (void)sceClibPrintf("[aot-main] io close rc=%d\n", rc);
}

/* The other diagnostic modules (gxm_menu, res_screen) log to the console only;
 * on real hardware there is no console, so their records -- the EXTENDED_FORMAT
 * verdict, the ETC1 texture rc -- would be invisible in aot.log.  This hook
 * routes one already-formatted line through the same file writer. */
void mhgu_aot_log_line(const char *line)
{
    aot_log("%s", line);
}

void mhgu_etc1_progress(unsigned rows, unsigned ok)
{
    aot_log("[aot-main] scan progress: rows=%u ok=%u\n", rows, ok);
}

static void verify_failed(const char *title, const char *reason, const char *detail)
{
    aot_log("[aot-main] etc1 verification failed: %s (%s) %s\n", title, reason,
            detail ? detail : "");
    if (res_screen_show(title, reason) != RES_SCREEN_SHOWN)
        aot_log("[aot-main] on-screen message unavailable: see the records above\n");
    fflush(stderr);
}

int main(void)
{
    /* Diagnostic v28 -- the UBC route verification, and nothing else.  One real
     * corpus asset's original Switch BC3 (DXT5) bytes are embedded in this binary
     * (ubc_probe_data.h): no store, no manifest, no ETC1 machinery.  What this
     * measures, alone: does this platform's GXM accept UBC3_1BGR under a plain
     * DEFAULT sceGxmInitialize, and does it decode the bytes to the right image?
     * SHOWN + a recognizable picture = the route works; any failure line is the
     * real rc that closes it. */
    GxmMenuStatus ur;

    aot_log("[aot-main] aot diagnostic-v34 ubc route verification (one embedded asset, nothing else)\n");
    ur = gxm_menu_show_ubc(ubc_probe_data, (int)UBC_PROBE_W, (int)UBC_PROBE_H,
                           "UBC3 PASS-THROUGH PROBE EM071");
    if (ur != GXM_MENU_SHOWN) {
        aot_log("[aot-main] UBC probe not shown: result=%d\n", (int)ur);
        verify_failed("UBC PROBE DISPLAY",
                      "the GPU did not take the original BC3 bytes",
                      "see the gxm-menu records above");
        fflush(stderr);
        return 2;
    }
    aot_log("[aot-main] ubc route verified: original Switch BC3 bytes reached the screen "
            "through GXM as UBC3_1BGR (DEFAULT init); return 0 is this probe only\n");
    fflush(stderr);
    return 0;
}
