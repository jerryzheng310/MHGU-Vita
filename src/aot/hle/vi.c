/* nn::vi (display / layer) and nn::nv (graphics driver init), the port of the baseline's
 * references/MHGURecomp/runtime/hle/vi.c: the same symbols with the same no-op and fake-object
 * semantics.
 *
 * Why the nv layer is replaced at symbol level: the real SDK path is
 * DriverImplByHipc -> sm:GetService("nvdrv") -> HIPC ioctls against the console's nvdrv service.
 * This runtime has no nvdrv service behind it (the Observe7 log names it: "[ipc] no HLE
 * implementation for service 'nvdrv'", then the game asserts result.IsSuccess() in
 * CreateNvDrvByHipc, nvos_drv_DriverImplByHipc.cpp:48).  The baseline solved the same gap by
 * replacing the whole nv graphics-driver bootstrap with no-ops and answering the vi surface with
 * fake objects, so the title's display path proceeds without any nvdrv connection.  The nvn layer
 * above it is already replaced in nvn.c; the GXM renderer is a different layer that owns its own
 * context, and nv::InitializeGraphics is where that context is asked for (see nv_prepare_gxm),
 * because the guest reaches it on its main thread before the render worker exists.  Recorded
 * honestly: no nv allocator callback runs, the display is one fixed "Default"
 * display, and the native-window token is an opaque HLE-owned object.
 */
#include <pthread.h>

#include "aot_memory.h"
#include "hle.h"
#include "kernel.h"
#include "platform.h"
#include "rt.h"
#include "title_movie_present.h"

/* HLE-owned guest data page for the fake Display/Layer/NativeWindow objects: movie.c maps the
 * first page of this region for the same purpose, so this file owns the next page. */
#define VI_PAGE_BASE 0x04001000u
#define VI_PAGE_SIZE 0x1000u
#define VI_PAGE_TYPE 4u

static pthread_mutex_t g_vi_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_vi_page; /* 0 unmapped, 1 mapped, 2 failed: mapped once, never retried */
static uint32_t g_vi_next;

/* Zeroed guest memory owned by this file (the baseline's hle_alloc over its HLE heap): one mapped
 * page, bump-allocated at 64-byte granularity, never freed. */
static uint32_t vi_guest_alloc(uint32_t size)
{
    uint32_t a;

    if (g_vi_page == 2) return 0;
    pthread_mutex_lock(&g_vi_lock);
    if (g_vi_page == 0) {
        mhgu_aot_result r = mhgu_aot_map(VI_PAGE_BASE, VI_PAGE_SIZE, VI_PAGE_TYPE,
                                         MHGU_AOT_PERM_R | MHGU_AOT_PERM_W);
        g_vi_page = r.status == MHGU_AOT_OK ? 1 : 2;
        if (g_vi_page == 2) {
            pthread_mutex_unlock(&g_vi_lock);
            LOG("[vi] HLE data page map at %08x failed: status %d platform %d\n",
                VI_PAGE_BASE, (int)r.status, (int)r.platform_error);
            return 0;
        }
        g_vi_next = VI_PAGE_BASE;
    }
    a = g_vi_next;
    g_vi_next += (size + 63u) & ~63u;
    pthread_mutex_unlock(&g_vi_lock);
    if (g_vi_next > VI_PAGE_BASE + VI_PAGE_SIZE) return 0;
    return a;
}

/* The display's vsync event: the game waits for it once per frame.  60 Hz is the Vita panel's
 * native refresh (the baseline paces it by its configurable frame-rate target; this port has no
 * settings layer, so the fixed native rate is the honest answer). */
static uint32_t g_vsync_r, g_vsync_w;
static KEvent *g_vsync_event;

static void *vi_vsync_thread(void *arg)
{
    const uint64_t period = 1000000000ull / 60u;
    uint64_t next = plat_now_ns();

    (void)arg;
    for (;;) {
        next += period;
        plat_sleep_until_ns(next);
        uint64_t now = plat_now_ns();
        if (now > next + period * 3) next = now; /* don't burst-signal to catch up */
        pthread_mutex_lock(&g_klock);
        kernel_signal(g_vsync_event);
        pthread_mutex_unlock(&g_klock);
    }
    return NULL;
}

/* The original graphics-driver bootstrap point.  The guest reaches
 * nv::InitializeGraphics (f_dbca50 -> f_a69738 -> here) on its main thread, inside the first
 * ctor, before it creates and starts the render worker that later issues the GUI draws.  Vita
 * GXM is a different layer, but it must exist before that worker's first issue, so this is
 * where the port asks the one existing title_frame/GXM owner for its single lazy start, through
 * title_movie_present's public prepare interface -- the same interface the GUI issue sink uses
 * as its frame prepare owner.  Reusing that owner is why no second GXM context, no second
 * scheduler hook and no dropped first GUI frame are needed: the first worker issue only reads
 * "already ready".  Nothing here touches the guest 8 MB NVN arena, binds a guest pointer as a
 * Vita UID, or replaces the NVN allocator behaviour.
 *
 * Bounded by construction: the owner's start is one-attempt and never retried, and this file
 * logs at most one line about it, through the same in-process LOG as everywhere above.  A
 * refused install is skipped rather than answered: without a configured CSC policy this unit
 * must not start a renderer at all.  Neither outcome writes a guest Result or changes a
 * register: the HLE answer stays the original no-op, so the CPU cannot observe this call. */
static bool g_nv_gxm_logged;

static void nv_prepare_gxm(void)
{
    if (!title_movie_present_installed()) {
        if (!g_nv_gxm_logged) {
            g_nv_gxm_logged = true;
            LOG("[vi] nv::InitializeGraphics: title_movie_present is not installed, so no "
                "title_frame/GXM start was attempted here (no CSC policy configured)\n");
        }
        return;
    }
    if (title_movie_present_prepare_frame()) {
        if (!g_nv_gxm_logged) {
            g_nv_gxm_logged = true;
            LOG("[vi] nv::InitializeGraphics prepared the single Vita GXM renderer on the "
                "guest main thread, before the render worker exists\n");
        }
        return;
    }
    if (!g_nv_gxm_logged) {
        g_nv_gxm_logged = true;
        LOG("[vi] nv::InitializeGraphics: title_movie_present_prepare_frame refused; the real "
            "title_frame status/native rc is in that unit's own log, and nothing retries\n");
    }
}

HLE_FUNC("_ZN2nv18InitializeGraphicsEPvj", nv_initialize_graphics) {
    (void)c; /* no Result, no register write: the original no-op answer stands */
    nv_prepare_gxm();
}
HLE_FUNC("_ZN2nv16FinalizeGraphicsEv", nv_finalize_graphics) { (void)c; }
HLE_FUNC("_ZN2nv20SetGraphicsAllocatorEPFPvjjS0_EPFvS0_S0_EPFS0_S0_jS0_ES0_", nv_set_allocator) { (void)c; }
HLE_FUNC("_ZN2nv28SetGraphicsDevtoolsAllocatorEPFPvjjS0_EPFvS0_S0_EPFS0_S0_jS0_ES0_",
         nv_set_dt_allocator) { (void)c; }

HLE_FUNC("_ZN2nn2vi10InitializeEv", vi_initialize) { (void)c; }
HLE_FUNC("_ZN2nn2vi8FinalizeEv", vi_finalize) { (void)c; }

HLE_FUNC("_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", vi_open_default_display) {
    ST32(ARG(0), vi_guest_alloc(0x100));
    RET(0);
}

/* DisplayInfo: name[64], ... -- one display, named "Default", everything else zero (the baseline's
 * answer shape).  Written as checked words: a raw G2H needs a borrow this thread opened (nvn.c
 * documents the same rule; mhgu_aot_g2h walks tls_borrows only), and a flat memset is not this
 * bridge's memory model. */
HLE_FUNC("_ZN2nn2vi12ListDisplaysEPNS0_11DisplayInfoEi", vi_list_displays) {
    if (ARG(0) && (int32_t)ARG(1) > 0) {
        uint32_t o = ARG(0), i;
        for (i = 0u; i < 0x60u; i += 4u) ST32(o + i, 0u);
        ST32(o, 0x61666544u);      /* "Defa" */
        ST32(o + 4u, 0x00746c75u); /* "ult\0" */
        RET(1);
    } else {
        RET(0);
    }
}

HLE_FUNC("_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE", vi_close_display) { (void)c; }

HLE_FUNC("_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", vi_create_layer) {
    ST32(ARG(0), vi_guest_alloc(0x100));
    RET(0);
}

HLE_FUNC("_ZN2nn2vi12DestroyLayerEPNS0_5LayerE", vi_destroy_layer) { (void)c; }
HLE_FUNC("_ZN2nn2vi12SetLayerCropEPNS0_5LayerEiiii", vi_set_layer_crop) { RET(0); }
HLE_FUNC("_ZN2nn2vi19SetLayerScalingModeEPNS0_5LayerENS0_11ScalingModeE", vi_set_layer_scaling) { RET(0); }

static uint32_t g_native_window;

HLE_FUNC("_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", vi_get_native_window) {
    if (!g_native_window) g_native_window = vi_guest_alloc(0x100);
    ST32(ARG(0), g_native_window);
    RET(0);
}

HLE_FUNC("_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE", vi_get_vsync_event) {
    if (!g_vsync_event) {
        g_vsync_event = kernel_create_event_pair(&g_vsync_w, &g_vsync_r);
        if (g_vsync_event) {
            pthread_t t;
            pthread_create(&t, NULL, vi_vsync_thread, NULL);
        }
    }
    /* nn::os::AttachReadableHandleToSystemEvent(event, handle, managed=false, clear_mode=AutoClear) */
    c->r[1] = g_vsync_r;
    c->r[2] = 0;
    c->r[3] = 1;
    guest_call(c, guest_sym("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE"));
    RET(0);
}
