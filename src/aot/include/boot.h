// One-shot Native boot lifecycle for the real nn::init::Start path.  start/query/release are
// serial single-supervisor calls (no internal mutex); the four paths are copied into boot state.
#pragma once

#include <stdbool.h>

#include "aot_memory.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RT_BOOT_IDLE = 0,
    RT_BOOT_STARTING,
    RT_BOOT_RUNNING,
    RT_BOOT_FAILED,
    RT_BOOT_RELEASED
} RtBootStage;

typedef struct RtBootPaths {
    const char *exefs;   // directory holding main, sdk and main.npdm
    const char *romfs;   // legacy name: prepared direct-file root; no image/scan
    const char *save;
    const char *sdcard;
} RtBootPaths;

typedef struct RtBootInfo {
    RtBootStage stage;
    mhgu_aot_result last_result;
    bool main_started;
    bool main_finished;
    bool owner_held;
    bool npdm_fd_owned;
    int npdm_close_error;  // real sceIoClose rc when a pending NPDM close failed
    bool apputil_init_attempted;  // true once this boot called the real sceAppUtilInit
    bool apputil_init_succeeded;  // true only when that call returned exactly 0; process-lifetime
    int apputil_init_rc;          // raw sceAppUtilInit rc; check attempted first
} RtBootInfo;

/* Start copies the paths, makes one real sceAppUtilInit attempt (zeroed OUT params; only rc 0
 * succeeds), loads the real main/sdk and launches the original nn::init::Start on its Native
 * thread.  Before that attempt the three AppUtil fields are false/false/0; rc is this call's raw
 * result, not exclusive process-wide ownership (an external caller may already have initialized
 * AppUtil), and callers must not Shutdown/reinit it concurrently while Guest workers may use it.
 * A successful AppUtil attempt means only rc 0; other AppUtil calls (including SystemParamGetInt)
 * may still fail.  rt_boot_start success still means the original Native thread was launched, not
 * NintendoSDK initialization, AM/focus/LibraryApplet/UI readiness, CG/menu or device acceptance.
 * Release consumes only the boot-owned Native main hold and pending NPDM descriptor; it never
 * calls sceAppUtilShutdown and never clears the recorded AppUtil state (process-lifetime). */
mhgu_aot_result rt_boot_start(const RtBootPaths *paths);
mhgu_aot_result rt_boot_query(RtBootInfo *out);
mhgu_aot_result rt_boot_release(void);

#ifdef __cplusplus
}
#endif
