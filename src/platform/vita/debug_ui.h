/* Real-GXM debug menu for the experimental VPK.
 *
 * dbg_ui_run owns a real frame loop on top of the native GXM provider: it starts the
 * provider (ngx_start with real SceGxmInitializeParams and the real display-queue
 * callback), borrows the owned context (ngx_borrow_begin), builds a render target, two
 * U8U8U8U8 color surfaces with two SceGxmSyncObject, a disabled depth/stencil surface, a
 * SceGxmShaderPatcher over the precompiled GXP in debug_ui_gxp.h, and a U8 font atlas that
 * the SAME program draws.  Every call is a real SDK call; every rc that the SDK returns is
 * recorded and shown on screen, and sceGxmFinish (void in the SDK) is never given a fake rc.
 *
 * Presentation is the display queue: sceGxmDisplayQueueAddEntry(oldSync,newSync,data) and
 * the display callback does exactly one thing, sceDisplaySetFrameBuf.  Input is
 * sceCtrlPeekBufferPositive with edge detection; the loop sleeps in sceDisplayWaitVblankStart
 * (never a busy wait).
 *
 * START ENGINE calls the config's boot_start exactly once (aot_main.c wraps the real
 * rt_boot_start with its own path macros and its own records); the menu only records the
 * returned mhgu_aot_result and displays status/platform_error.  No thread is started here
 * and no later screen is faked.  The BOOT RESULT item toggles a details block that queries
 * live state (rt_boot_query, ngx_query) - real calls, real numbers.
 *
 * EXIT or START runs the real teardown order (sceGxmFinish, display queue drained, shader
 * patcher released, render target destroyed, sync objects destroyed, memory unmapped and
 * freed, ngx_borrow_end, ngx_release) and returns; the caller ends the process.  OK means
 * the user left the menu with the GPU work released: it is not a GameScene, boot or
 * device-acceptance claim.  Everything runs on the caller's thread - the boot lifecycle is
 * a serial single-supervisor API and this file never calls it from another thread.
 */
#ifndef MHGU_DEBUG_UI_H
#define MHGU_DEBUG_UI_H

#include "aot_memory.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The START ENGINE action: called at most once, on the menu thread.  The implementation
 * makes the real boot call and returns its result verbatim; the menu records it. */
typedef mhgu_aot_result (*DbgUiBootStart)(void *user);

/* Optional record sink (aot_main.c writes ux0:data/mhxx/aot.log).  The line has no
 * trailing newline.  Never called from the display-queue callback. */
typedef void (*DbgUiLogFn)(void *user, const char *line);

typedef struct DbgUiConfig {
    DbgUiBootStart boot_start; /* required */
    DbgUiLogFn log;            /* NULL records nothing (the screen still shows the state) */
    void *user;                /* passed back to both callbacks */
} DbgUiConfig;

/* Runs the menu until the user exits.  MHGU_AOT_OK means the user left and teardown ran;
 * any other status is a real setup failure with platform_error holding the raw SDK rc (or
 * the provider result verbatim when the provider itself refused). */
mhgu_aot_result dbg_ui_run(const DbgUiConfig *cfg);

#ifdef __cplusplus
}
#endif

#endif /* MHGU_DEBUG_UI_H */
