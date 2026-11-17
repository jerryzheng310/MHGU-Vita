// One-shot Native boot lifecycle: real bridge, static tables, NSO main+sdk, kernel/dispatch,
// fs roots, Native providers, the original nn::init::Start and its two rtld callbacks.
#include "boot.h"

#include <psp2/apputil.h>
#include <psp2/io/fcntl.h>
#include <psp2/types.h>
#include <stdio.h>
#include <string.h>

#include "gamelib.h"
#include "kernel.h"
#include "native_resources.h"
#include "rt.h"

#define RT_BOOT_PATH_MAX 1024u
#define RT_BOOT_NPDM_BYTES 0x40u

typedef struct BootState {
    RtBootStage stage;
    mhgu_aot_result last_result;
    bool main_started;
    bool main_finished;
    bool owner_held;
    bool npdm_fd_owned;
    int npdm_close_error;
    KThread *main_owner;
    SceUID npdm_fd;
    char exefs[RT_BOOT_PATH_MAX];
    char romfs[RT_BOOT_PATH_MAX];
    char save[RT_BOOT_PATH_MAX];
    char sdcard[RT_BOOT_PATH_MAX];
    char npdm[RT_BOOT_PATH_MAX + 16u];
    SceAppUtilInitParam apputil_init_param;
    SceAppUtilBootParam apputil_boot_param;
    bool apputil_init_attempted;
    bool apputil_init_succeeded;
    int apputil_init_rc;
} BootState;

static BootState g_boot = {
    .stage = RT_BOOT_IDLE,
    .last_result = {MHGU_AOT_NOT_STARTED, 0, 0u, 0u},
    .main_started = false,
    .main_finished = false,
    .owner_held = false,
    .npdm_fd_owned = false,
    .npdm_close_error = 0,
    .main_owner = NULL,
    .npdm_fd = -1,
};

static mhgu_aot_result boot_result(mhgu_aot_status status, int platform_error, uint32_t detail) {
    mhgu_aot_result r = {0};
    r.status = status;
    r.platform_error = platform_error;
    r.detail = detail;
    return r;
}

static mhgu_aot_result boot_fail_result(mhgu_aot_result r) {
    g_boot.stage = RT_BOOT_FAILED;
    g_boot.last_result = r;
    return r;
}

static mhgu_aot_result boot_config_error(void) {
    mhgu_aot_result r = boot_result(MHGU_AOT_ERR_PRECONDITION, 0, 0u);
    g_boot.last_result = r;
    return r;
}

static bool copy_path(char *dst, size_t cap, const char *src) {
    size_t len;
    if (dst == NULL || src == NULL || src[0] == '\0' || cap == 0u) return false;
    len = strnlen(src, cap);
    if (len >= cap) return false;
    memcpy(dst, src, len + 1u);
    return true;
}

static bool build_npdm_path(void) {
    int n = snprintf(g_boot.npdm, sizeof g_boot.npdm, "%s/main.npdm", g_boot.exefs);
    return n > 0 && (size_t)n < sizeof g_boot.npdm;
}

static mhgu_aot_result boot_npdm_close(void) {
    int rc;
    if (!g_boot.npdm_fd_owned) return boot_result(MHGU_AOT_OK, 0, 0u);
    rc = sceIoClose(g_boot.npdm_fd);
    if (rc < 0) {
        g_boot.npdm_close_error = rc;
        return boot_result(MHGU_AOT_ERR_KERNEL, rc, 0u);
    }
    g_boot.npdm_fd_owned = false;
    g_boot.npdm_fd = -1;
    g_boot.npdm_close_error = 0;
    return boot_result(MHGU_AOT_OK, 0, 0u);
}

static mhgu_aot_result boot_npdm_read(uint32_t *out_stack, int *out_prio) {
    uint8_t meta[RT_BOOT_NPDM_BYTES];
    SceUID fd;
    SceSSize n;
    uint32_t stack;
    mhgu_aot_result primary;

    fd = sceIoOpen(g_boot.npdm, SCE_O_RDONLY, 0);
    if (fd < 0) return boot_result(MHGU_AOT_ERR_KERNEL, (int)fd, 0u);
    g_boot.npdm_fd = fd;
    g_boot.npdm_fd_owned = true;
    g_boot.npdm_close_error = 0;

    n = sceIoRead(fd, meta, sizeof meta);
    if (n < 0) {
        primary = boot_result(MHGU_AOT_ERR_KERNEL, (int)n, 0u);
        (void)boot_npdm_close();
        return primary;
    }
    if (n != (SceSSize)RT_BOOT_NPDM_BYTES) {
        primary = boot_result(MHGU_AOT_ERR_SIZE, 0, (uint32_t)n);
        (void)boot_npdm_close();
        return primary;
    }
    if (memcmp(meta, "META", 4) != 0) {
        primary = boot_result(MHGU_AOT_ERR_PRECONDITION, 0, 0u);
        (void)boot_npdm_close();
        return primary;
    }
    memcpy(&stack, meta + 0x1Cu, sizeof stack);
    if (stack == 0u || stack > STACK_SIZE) {
        primary = boot_result(MHGU_AOT_ERR_SIZE, 0, stack);
        (void)boot_npdm_close();
        return primary;
    }
    *out_stack = stack;
    *out_prio = (int)meta[0x0Eu];
    return boot_npdm_close();
}

static mhgu_aot_result boot_int_result(int rc) {
    if (rc < 0) return boot_result(MHGU_AOT_ERR_KERNEL, rc, 0u);
    if (rc > 0) return boot_result((mhgu_aot_status)rc, 0, 0u);
    return boot_result(MHGU_AOT_OK, 0, 0u);
}

static void module_init(Cpu *c, Module *m) {
    LOG("init %s (DT_INIT %x, %u init_array entries)\n", m->name, m->init, m->init_array_sz / 4);
    if (m->init) guest_call(c, m->init);
    else
        for (uint32_t i = 0; i < m->init_array_sz / 4; i++) {
            uint32_t fn = LD32(m->init_array + 4 * i);
            if (fn) guest_call(c, fn);
        }
}
static void rtld_init_sdk(Cpu *c) { module_init(c, &g_modules[1]); }
static void rtld_init_main(Cpu *c) { module_init(c, &g_modules[0]); }

mhgu_aot_result rt_boot_start(const RtBootPaths *paths) {
    mhgu_aot_result r;
    mhgu_aot_budget budget;
    RtFsRoots roots;
    char why[256];
    uint32_t stack = 0u;
    int prio = 0;
    uint32_t start;
    uint32_t init_fn;
    uint32_t main_init_fn;
    KThread *owner;

    if (g_boot.stage != RT_BOOT_IDLE)
        return boot_result(MHGU_AOT_ERR_ALREADY, 0, 0u);
    if (paths == NULL) return boot_config_error();
    if (!copy_path(g_boot.exefs, sizeof g_boot.exefs, paths->exefs) ||
        !copy_path(g_boot.romfs, sizeof g_boot.romfs, paths->romfs) ||
        !copy_path(g_boot.save, sizeof g_boot.save, paths->save) ||
        !copy_path(g_boot.sdcard, sizeof g_boot.sdcard, paths->sdcard) ||
        !build_npdm_path())
        return boot_config_error();

    g_boot.stage = RT_BOOT_STARTING;
    g_boot.last_result = boot_result(MHGU_AOT_OK, 0, 0u);

    /* One-shot real AppUtil init: both OUT structs start zeroed; only rc 0 succeeds.  This records
     * this boot's own call, not prior global state, external initialization, or UI/event readiness. */
    memset(&g_boot.apputil_init_param, 0, sizeof g_boot.apputil_init_param);
    memset(&g_boot.apputil_boot_param, 0, sizeof g_boot.apputil_boot_param);
    g_boot.apputil_init_attempted = true;
    g_boot.apputil_init_rc =
        sceAppUtilInit(&g_boot.apputil_init_param, &g_boot.apputil_boot_param);
    if (g_boot.apputil_init_rc != 0)
        return boot_fail_result(boot_result(MHGU_AOT_ERR_KERNEL, g_boot.apputil_init_rc, 0u));
    g_boot.apputil_init_succeeded = true;

    r = mhgu_aot_init();
    if (r.status != MHGU_AOT_OK) return boot_fail_result(r);

    r = mhgu_aot_query_budget(&budget);
    if (r.status != MHGU_AOT_OK) return boot_fail_result(r);
    LOG("[boot] budget user_rw=%llu backing=%llu views=%u\n",
        (unsigned long long)budget.user_rw, (unsigned long long)budget.backing_bytes,
        budget.live_views);

    if (!gamelib_load(why, sizeof why)) {
        LOG("[boot] gamelib_load: %s\n", why);
        return boot_fail_result(boot_result(MHGU_AOT_ERR_PRECONDITION, 0, 0u));
    }
    loader_load(g_boot.exefs);
    kernel_init();
    dispatch_init();
    /* One-shot installation on the boot thread, before any game main thread: the original factory
     * entry hook is either fully preflighted and installed, or boot fails closed. */
    if (!native_resources_install())
        return boot_fail_result(boot_result(MHGU_AOT_ERR_PRECONDITION, 0, 0u));
    // Targeted trace of the constructor this title reaches with a null `this` (device log: guest 0xa87810, entered
    // after 0x9bc00c).  It logs the caller's return address and the first argument for the first 200 calls, then
    // stops itself.  Declared here rather than in rt.h so the generator's header hash stays untouched; the profiler
    // hook it drives already exists in FN_ENTER.
    // TEMP (v207, load-time measurement): the function-entry profiler (runtime/dispatch.c, the mode
    // MHGU_FNPROF selects) counts calls per guest function and prints the top ones every 5 s.  The
    // wall-clock timeline rebuilt from the last log's per-fragment timestamps puts 166 of the 240
    // seconds in three stretches that print nothing at all (50.8 s, 69.8 s, 45.8 s), and only a call
    // profile names what runs there.  This is the measurement build: the profile comes out again as
    // soon as the hot spots are known.
    //
    // The fntrace window that ran in v204-v206 is removed, with its question closed rather than
    // answered: the fatal line's "in guest function" field prints g_dispatch_pc, which only updates on
    // DISPATCHED (indirect) calls, so "0x24a3694" never identified the caller of the faulting store --
    // 400 traced lock calls could not have named it.  fntrace_set also forces dispatch out of the
    // profiling mode, so the two cannot both run.
    {
        extern volatile int g_fnprof;
        g_fnprof = 1;
    }

    roots.romfs_base = g_boot.romfs;
    roots.save_root = g_boot.save;
    roots.sdcard_root = g_boot.sdcard;
    if (!rt_fs_set_roots(&roots))
        return boot_fail_result(boot_result(MHGU_AOT_ERR_STORAGE, 0, 0u));

    r = boot_int_result(rt_time_init());
    if (r.status != MHGU_AOT_OK) return boot_fail_result(r);
    r = boot_int_result(rt_input_init());
    if (r.status != MHGU_AOT_OK) return boot_fail_result(r);

    r = boot_npdm_read(&stack, &prio);
    if (r.status != MHGU_AOT_OK) return boot_fail_result(r);

    start = loader_find_symbol("_ZN2nn4init5StartEjjPFvvES2_");
    if (start == 0u)
        return boot_fail_result(boot_result(MHGU_AOT_ERR_PRECONDITION, 0, 0u));

    init_fn = hle_register("<rtld_init_sdk>", rtld_init_sdk);
    main_init_fn = hle_register("<rtld_init_main>", rtld_init_main);
    owner = kernel_create_main_thread(start, stack, prio);
    g_boot.main_owner = owner;
    g_boot.owner_held = true;
    kernel_run_main(owner, owner->handle, 0u, init_fn, main_init_fn);
    g_boot.main_started = true;
    g_boot.stage = RT_BOOT_RUNNING;
    g_boot.last_result = boot_result(MHGU_AOT_OK, 0, 0u);
    return boot_result(MHGU_AOT_OK, 0, 0u);
}

mhgu_aot_result rt_boot_query(RtBootInfo *out) {
    bool finished = false;
    if (out == NULL) return boot_result(MHGU_AOT_ERR_PRECONDITION, 0, 0u);
    memset(out, 0, sizeof *out);
    out->stage = g_boot.stage;
    out->last_result = g_boot.last_result;
    out->main_started = g_boot.main_started;
    out->main_finished = g_boot.main_finished;
    out->owner_held = g_boot.owner_held;
    out->npdm_fd_owned = g_boot.npdm_fd_owned;
    out->npdm_close_error = g_boot.npdm_close_error;
    out->apputil_init_attempted = g_boot.apputil_init_attempted;
    out->apputil_init_succeeded = g_boot.apputil_init_succeeded;
    out->apputil_init_rc = g_boot.apputil_init_rc;
    if (g_boot.owner_held && g_boot.main_owner != NULL) {
        mhgu_aot_result r = kernel_main_owner_finished(g_boot.main_owner, &finished);
        if (r.status != MHGU_AOT_OK) return r;
        g_boot.main_finished = finished;
        out->main_finished = finished;
    }
    return boot_result(MHGU_AOT_OK, 0, 0u);
}

mhgu_aot_result rt_boot_release(void) {
    bool owned = g_boot.owner_held || g_boot.npdm_fd_owned;
    if (!owned) {
        g_boot.last_result = boot_result(MHGU_AOT_ERR_PRECONDITION, 0, 0u);
        return g_boot.last_result;
    }
    if (g_boot.owner_held) {
        mhgu_aot_result r;
        if (g_boot.main_owner == NULL) {
            g_boot.last_result = boot_result(MHGU_AOT_ERR_PRECONDITION, 0, 0u);
            return g_boot.last_result;
        }
        r = kernel_main_owner_release(&g_boot.main_owner);
        if (g_boot.main_owner == NULL) {
            g_boot.owner_held = false;
            g_boot.main_finished = true;
            if (g_boot.stage == RT_BOOT_RUNNING) g_boot.stage = RT_BOOT_RELEASED;
        } else {
            g_boot.owner_held = true;
        }
        if (r.status != MHGU_AOT_OK) {
            g_boot.last_result = r;
            return r;
        }
    }
    if (g_boot.npdm_fd_owned) {
        mhgu_aot_result r = boot_npdm_close();
        if (r.status != MHGU_AOT_OK) {
            g_boot.last_result = r;
            return r;
        }
    }
    g_boot.last_result = boot_result(MHGU_AOT_OK, 0, 0u);
    return g_boot.last_result;
}


