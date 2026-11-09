// Production Native entry for the real AOT game: one rt_boot_start call, then
// supervision of the original nn::init::Start Native thread.  Records go to
// the real device console first (the SDK's sceClibPrintf) and then to
// ux0:/data/mhxx/aot.log.  A 0 return means only that the real Guest main finished and the
// boot-owned main hold/pending NPDM were processed; it is not a GameScene,
// menu, provider or device-readiness claim.  No AppUtil init/shutdown, no
// gamefn/UI call, no synthetic frame, no provider-root teardown.
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/threadmgr.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>  // fflush(stderr) on the existing exit paths only: no stdio formatting, no fputs

#include "boot.h"
#include "gxm_menu.h"
#include "res_screen.h"
#include "resource_check.h"

#define AOT_EXEFS   "ux0:/data/mhxx/data"
#define AOT_ROMFS   AOT_EXEFS "/romfs"
#define AOT_SAVE    "ux0:/data/mhxx/save"
#define AOT_SDCARD  "ux0:/data/mhxx/sdcard"
#define AOT_WAIT_US 10000u
#define AOT_DIR_ROOT "ux0:/data"
#define AOT_DIR      "ux0:/data/mhxx"
#define AOT_DIR_MODE 0x1FF
#define AOT_LOG      "ux0:/data/mhxx/aot.log"
#define AOT_LOG_MODE 0666
#define AOT_IO_BUDGET 8u  // console reports for the real mkdir/open/write/close results, in all

// The one budget for the raw I/O reports below: eight console lines in all, so a missing or dead card
// cannot flood the console.  The supervisor is a single thread, so a plain counter is enough here.
static unsigned aot_io_seen;

static bool aot_io_allow(void)
{
    if (aot_io_seen >= AOT_IO_BUDGET) return false;
    aot_io_seen++;
    return true;
}

// One record goes to the real console and then, optionally, to a real file.  The console copy is made
// first, so no mkdir, open, write or close failure can silence the record; each real return code is
// reported to the console once, within the budget, and never retried.  No stdio formatting, no fputs,
// no heap and no probe allocation: the SDK's own sceClib formatter and sceClibPrintf do all of it.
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
        return;  // the SDK formatter failed: there is nothing real to record
    // The emulated SDK returns 0 for a vsnprintf that did write, so the recorded length is the text up to
    // the NUL it wrote, never the return value; a buffer with no NUL counts as truncated at the end.
    len = 0u;
    while (len < sizeof buf && buf[len] != 0) len++;
    if (len >= sizeof buf) len = sizeof buf - 1u;
    (void)sceClibPrintf("%s", buf);  // the console copy, before any file is attempted
    if (!prepared) {
        prepared = true;  // one mkdir attempt per directory: canonical paths, ux0:/data first
        rc = sceIoMkdir(AOT_DIR_ROOT, AOT_DIR_MODE);
        if (aot_io_allow())
            (void)sceClibPrintf("[aot-main] io mkdir %s rc=%d\n", AOT_DIR_ROOT, rc);
        rc = sceIoMkdir(AOT_DIR, AOT_DIR_MODE);
        if (aot_io_allow())
            (void)sceClibPrintf("[aot-main] io mkdir %s rc=%d\n", AOT_DIR, rc);
    }

    fd = sceIoOpen(AOT_LOG, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, AOT_LOG_MODE);
    if (fd < 0) {  // SceUID 0 is a valid descriptor: only a negative value is a failure
        if (aot_io_allow())
            (void)sceClibPrintf("[aot-main] io open %s rc=%d\n", AOT_LOG, (int)fd);
        return;
    }
    rc = sceIoWrite(fd, buf, (SceSize)len);  // the clamped length, never the formatter's wish
    if (rc < 0) {
        if (aot_io_allow())
            (void)sceClibPrintf("[aot-main] io write rc=%d\n", rc);
    } else if ((size_t)rc != len) {
        if (aot_io_allow())  // a partial write is said once, never retried
            (void)sceClibPrintf("[aot-main] io short write rc=%d want=%u\n", rc, (unsigned)len);
    }
    rc = sceIoClose(fd);
    if (rc != 0 && aot_io_allow())  // a failed close is reported, not looped on
        (void)sceClibPrintf("[aot-main] io close rc=%d\n", rc);
}

static void record_result(const char *what, mhgu_aot_result r)
{
    aot_log("[aot-main] %s: status=%d platform_error=%d detail=%u\n",
            what, (int)r.status, r.platform_error, r.detail);
}

static void record_info(const char *what, const RtBootInfo *i)
{
    aot_log("[aot-main] %s: stage=%d main_started=%d main_finished=%d "
            "owner_held=%d npdm_fd_owned=%d npdm_close_error=%d apputil_attempted=%d "
            "apputil_succeeded=%d apputil_rc=%d last=(%d,%d,%u)\n",
            what, (int)i->stage, (int)i->main_started, (int)i->main_finished,
            (int)i->owner_held, (int)i->npdm_fd_owned, i->npdm_close_error,
            (int)i->apputil_init_attempted, (int)i->apputil_init_succeeded,
            i->apputil_init_rc, (int)i->last_result.status,
            i->last_result.platform_error, i->last_result.detail);
}

static int delay_checked(void)
{
    int rc = sceKernelDelayThread(AOT_WAIT_US);
    if (rc != 0) {
        aot_log("[aot-main] sceKernelDelayThread failed: rc=%d\n", rc);
        return -1;
    }
    return 0;
}

static int wait_main_finished(RtBootInfo *info)
{
    for (;;) {
        if (info->stage == RT_BOOT_FAILED) {
            record_info("failed stage", info);
            return -1;
        }
        if (info->stage != RT_BOOT_RUNNING || !info->main_started ||
            !info->owner_held) {
            record_info("unexpected live boot state", info);
            return -1;
        }
        if (info->main_finished)
            return 0;
        if (delay_checked() != 0)
            return -1;
        mhgu_aot_result r = rt_boot_query(info);
        if (r.status != MHGU_AOT_OK) {
            record_result("rt_boot_query failed", r);
            return -1;
        }
    }
}

int main(void)
{
    const RtBootPaths paths = {AOT_EXEFS, AOT_ROMFS, AOT_SAVE, AOT_SDCARD};
    mhgu_aot_result r;
    RtBootInfo info;

    // The one line that separates "main was reached" from "nothing was seen at all": it is written
    // before rt_boot_start, so a boot that never enters main cannot be mistaken for a boot that failed.
    aot_log("[aot-main] aot diagnostic-v13 before rt_boot_start\n");
    {
        // The game's inputs are the five exefs blobs and the romfs tree, and the VPK carries none of them.
        // A missing or wrong resource is answered here with the exact reason and a clean exit, instead of
        // letting it surface as a crash deep inside the loader or the guest.
        char why[192];
        ResStatus rs = res_validate(AOT_EXEFS, why, sizeof why);
        if (rs != RES_OK) {
            aot_log("[aot-main] resource check failed: %s (%s)\n", res_status_name(rs), why);
            aot_log("[aot-main] expected under %s: main sdk main.npdm rtld subsdk0 and a non-empty romfs/\n",
                    AOT_EXEFS);
            {
                // The screen is what the user sees on the device; the records above stay as the fallback
                // when even the GPU setup cannot run.  Two real paths exist on purpose: the plain frame
                // buffer write (no GXM, cannot fail past its own logs) is the default, and holding
                // L+R+Start at this instant asks for the real GXM menu instead, which is the only way to
                // see the GXM setup results on a device before the game itself reaches a frame.
                const char *reason = (rs == RES_EMPTY)    ? "ROMFS IS EMPTY"
                                     : (rs == RES_MISMATCH) ? "GAME IMAGE SIZE MISMATCH"
                                     : (rs == RES_MISSING)  ? "REQUIRED FILES ARE MISSING"
                                                            : "RESOURCE CHECK FAILED";
                bool shown = false;
                if (gxm_menu_combo_held()) {
                    const char *const lines[4] = {"MHGU VITA - STARTUP STOPPED", reason,
                                                  "SEE CONSOLE FOR THE REASON",
                                                  "HOLD L+R+START TO LEAVE THE MENU"};
                    aot_log("[aot-main] L+R+Start held: asking the GXM menu to draw the failure\n");
                    shown = (gxm_menu_show(lines, 4u) == GXM_MENU_SHOWN);
                }
                if (!shown && res_screen_show("RESOURCE CHECK FAILED", reason) != RES_SCREEN_SHOWN)
                    aot_log("[aot-main] on-screen message unavailable: see the records above\n");
            }
            fflush(stderr);
            return 2;
        }
        aot_log("[aot-main] resource check ok: five exefs blobs match and romfs is not empty\n");
    }
    r = rt_boot_start(&paths);
    if (r.status != MHGU_AOT_OK) {
        mhgu_aot_result r2 = rt_boot_query(&info);
        record_result("rt_boot_start failed", r);
        if (r2.status == MHGU_AOT_OK)
            record_info("failure record", &info);
        else
            record_result("failure-record query failed", r2);
        fflush(stderr);
        return 1;
    }
    r = rt_boot_query(&info);
    if (r.status != MHGU_AOT_OK) {
        record_result("initial rt_boot_query failed", r);
        fflush(stderr);
        return 1;
    }
    record_info("start record (not AppUtil/UI readiness)", &info);
    if (wait_main_finished(&info) != 0) {
        fflush(stderr);
        return 1;
    }

    for (;;) {
        r = rt_boot_release();
        if (r.status == MHGU_AOT_ERR_BUSY) {
            r = rt_boot_query(&info);
            if (r.status != MHGU_AOT_OK) {
                record_result("rt_boot_query after BUSY failed", r);
                fflush(stderr);
                return 1;
            }
            if (wait_main_finished(&info) != 0) {
                fflush(stderr);
                return 1;
            }
            continue;
        }
        if (r.status != MHGU_AOT_OK) {
            record_result("rt_boot_release failed", r);
            fflush(stderr);
            return 1;
        }
        break;
    }

    r = rt_boot_query(&info);
    if (r.status != MHGU_AOT_OK) {
        record_result("post-release rt_boot_query failed", r);
        fflush(stderr);
        return 1;
    }
    if (info.stage != RT_BOOT_RELEASED || !info.main_finished ||
        info.owner_held || info.npdm_fd_owned) {
        record_info("post-release state mismatch", &info);
        fflush(stderr);
        return 1;
    }
    aot_log("[aot-main] original Guest main finished; boot-owned main "
            "hold/pending NPDM processed; return 0 is supervisor completion "
            "only, not GameScene/UI/provider teardown; other Guest workers may "
            "still live and the SDK CRT exit ends the OS process\n");
    fflush(stderr);
    return 0;
}
