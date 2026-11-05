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
    const char *romfs;   // base directory scanned by the real RomFS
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
} RtBootInfo;

/* Start copies the paths, loads the real main/sdk and launches the original nn::init::Start on
 * its Native thread.  Success only means that thread was launched: no NintendoSDK initialization,
 * CG or menu result is claimed.  Release consumes only the boot-owned Native main hold and pending
 * NPDM descriptor; it is not a memory/FS/provider shutdown. */
mhgu_aot_result rt_boot_start(const RtBootPaths *paths);
mhgu_aot_result rt_boot_query(RtBootInfo *out);
mhgu_aot_result rt_boot_release(void);

#ifdef __cplusplus
}
#endif
