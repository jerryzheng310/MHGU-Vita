// Production Native entry for the real AOT game: one rt_boot_start call, then
// supervision of the original nn::init::Start Native thread.  Records go to
// stderr only.  A 0 return means only that the real Guest main finished and the
// boot-owned main hold/pending NPDM were processed; it is not a GameScene,
// menu, provider or device-readiness claim.  No AppUtil init/shutdown, no
// gamefn/UI call, no synthetic frame, no provider-root teardown.
#include <psp2/kernel/threadmgr.h>
#include <stdio.h>

#include "boot.h"

#define AOT_EXEFS   "ux0:/data/mhxx/data"
#define AOT_ROMFS   AOT_EXEFS "/romfs"
#define AOT_SAVE    "ux0:/data/mhxx/save"
#define AOT_SDCARD  "ux0:/data/mhxx/sdcard"
#define AOT_WAIT_US 10000u

static void record_result(const char *what, mhgu_aot_result r)
{
    fprintf(stderr, "[aot-main] %s: status=%d platform_error=%d detail=%u\n",
            what, (int)r.status, r.platform_error, r.detail);
}

static void record_info(const char *what, const RtBootInfo *i)
{
    fprintf(stderr, "[aot-main] %s: stage=%d main_started=%d main_finished=%d "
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
        fprintf(stderr, "[aot-main] sceKernelDelayThread failed: rc=%d\n", rc);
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
    fprintf(stderr, "[aot-main] original Guest main finished; boot-owned main "
            "hold/pending NPDM processed; return 0 is supervisor completion "
            "only, not GameScene/UI/provider teardown; other Guest workers may "
            "still live and the SDK CRT exit ends the OS process\n");
    fflush(stderr);
    return 0;
}
