// Two compile-time entries in this one file.  The default build (MHGU_DIAGNOSTIC_SCENE_LINK
// unset/0) is the production Native AOT supervisor: one rt_boot_start call, then supervision of
// the original nn::init::Start thread; it never calls the scene, UI or a provider and never
// initializes/shuts down AppUtil itself.  MHGU_DIAGNOSTIC_SCENE_LINK=1 is the explicit diagnostic
// v64 scene probe below.
//
// Diagnostic v64 -- the same accepted binding, on the native integrated scene.
//
// Actor: all 10,512 mesh0 vertices keep their original f32 asset weights, direct node rows
// and own-vertex pivot table; bone edges are measured-only and the pose chain is unchanged.
// The visible indices are now five per-material batches (MRL sheets em071_01/05/02/07/04_BM,
// body = em071_01_BM), all sharing the same dynamically skinned vertex stream and model0.
// 17 bridge prims (1,527 zero-area triangles, no UV0) keep their vertices/skin but are not
// in the main-colour draw; no row is removed.
//
// Stage: fixed stage/m24d/a01.arc, all five MODs (main, a00, c00, c01, sky), c00/c01 placed
// from their SDL mPos records.  Scene_Material is recorded as excluded (no MRL sheet) and is
// not drawn.  Every TEX level 0 is de-block-linearized offline (Tegra block-linear -> tight
// row-major BC1/BC3), then block-swizzled into GXM's native UBC order (tools/mhxx/tex_gxm.py);
// the renderer binds it with sceGxmTextureInitSwizzled from the staged pack base, with
// REPEAT.  A sheet without layout flag bit 3 is refused; the white tile is only the optional
// gizmo utility, never an asset substitute.
// Passes: sky/distant first without depth writes, opaque with front/back depth writes,
// alpha masks/cutouts last without depth writes.  The playable-core bbox (main MOD, anchor
// iseki05) sets the camera's framing; L/R zoom, right stick orbits, CROSS freezes the
// procedural motion, L+R+START exits.
//
// Not implemented: grass PGRS, items/effects, fog/lightmap, full material alpha rules, the
// LMT motion.  The motion is procedural; the user accepted the DEFORMATION fit, not a proof
// of the original joints.  The packer still embeds the verification assets: a diagnostic
// exception to the "VPK carries only the program" rule.
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>  // fflush(stderr) on the exit paths only

#if defined(MHGU_DIAGNOSTIC_SCENE_LINK) && MHGU_DIAGNOSTIC_SCENE_LINK
#include <psp2/kernel/processmgr.h>  // sceKernelExitProcess for the diagnostic fatal hook

#include "gxm_scene.h"
#include "res_screen.h"
#include "scene_pack_data.h"
#else
#include <psp2/kernel/threadmgr.h>  // sceKernelDelayThread in the production supervisor

#include "boot.h"
#include "gxm_menu.h"
#include "native_cg.h"
#include "rt.h"     // rt_log_set_sink: route the guest runtime's LOG/FATAL into aot.log
#include "trace.h"  // current-session log reset before rt_boot_start launches guest threads
#endif

#define AOT_DIR_ROOT "ux0:/data"
#define AOT_DIR      "ux0:/data/mhxx"
#define AOT_DIR_MODE 0x1FF
#define AOT_LOG      "ux0:/data/mhxx/aot.log"
#define AOT_LOG_MODE 0666
#define AOT_IO_BUDGET 16u
// One-shot log session: 0 unprepared, 1 preparing, 2 ready, 3 failed (console-only).
#define AOT_LOG_UNPREPARED 0u
#define AOT_LOG_INIT 1u
#define AOT_LOG_READY 2u
#define AOT_LOG_FAILED 3u

static _Atomic unsigned aot_io_seen;
static _Atomic unsigned aot_log_state;
// BSS-initialized ownership record for the one-shot EXCL create: after a failed close the real fd and
// its real rc stay readable here, so the console line reports what is actually retained instead of a
// bare fd_retained text token.  owned==0 with fd==-1 means no startup-create descriptor is owned.
static struct {
    SceUID fd;
    int owned;
    int close_error;
} g_aot_log_owner;

static bool aot_io_allow(void)
{
    unsigned cur = atomic_load_explicit(&aot_io_seen, memory_order_relaxed);

    while (cur < AOT_IO_BUDGET) {
        if (atomic_compare_exchange_weak_explicit(&aot_io_seen, &cur, cur + 1u,
                                                  memory_order_relaxed, memory_order_relaxed))
            return true;
    }
    return false;  // saturating budget: concurrent callers cannot reopen the gate
}

// One-shot current-process log reset.  Only the CAS winner touches the directory/file, so a logger
// that arrives during init does not append to a file that is about to be removed; it stays console
// only.  The initial EXCL create is closed before READY: later records use normal APPEND, and only
// READY allows those appends.  A create/close failure is reported once with its real rc and leaves
// the logger console-only for the rest of the process, with no retry and no fake release.
static void aot_log_prepare(void)
{
    unsigned expected = AOT_LOG_UNPREPARED;
    SceUID fd;
    int mkdir_root_rc;
    int mkdir_dir_rc;
    int remove_rc;
    int close_rc;

    if (!atomic_compare_exchange_strong_explicit(&aot_log_state, &expected, AOT_LOG_INIT,
                                                 memory_order_acq_rel,
                                                 memory_order_acquire))
        return;  // another thread owns init, or the session is ready/failed: never wait, never retry

    mkdir_root_rc = sceIoMkdir(AOT_DIR_ROOT, AOT_DIR_MODE);
    mkdir_dir_rc = sceIoMkdir(AOT_DIR, AOT_DIR_MODE);
    remove_rc = sceIoRemove(AOT_LOG);
    fd = sceIoOpen(AOT_LOG, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_EXCL, AOT_LOG_MODE);
    if (fd < 0) {  // SceUID 0 is a valid descriptor: only a negative value is a failure
        (void)sceClibPrintf("[aot-main] log reset reset_on_start=1 delete_previous=1 "
                            "mkdir_root_rc=%d mkdir_dir_rc=%d remove_rc=%d create_rc=0x%08X "
                            "console_only=1 no_retry=1\n",
                            mkdir_root_rc, mkdir_dir_rc, remove_rc, (unsigned int)fd);
        atomic_store_explicit(&aot_log_state, AOT_LOG_FAILED, memory_order_release);
        return;
    }
    g_aot_log_owner.fd = fd;
    g_aot_log_owner.owned = 1;
    g_aot_log_owner.close_error = 0;
    close_rc = sceIoClose(fd);
    if (close_rc != 0) {
        g_aot_log_owner.close_error = close_rc;
        (void)sceClibPrintf("[aot-main] log reset reset_on_start=1 delete_previous=1 "
                            "mkdir_root_rc=%d mkdir_dir_rc=%d remove_rc=%d create_fd=%d "
                            "close_rc=%d owned=%d fd_retained=%d console_only=1 no_retry=1\n",
                            mkdir_root_rc, mkdir_dir_rc, remove_rc,
                            (int)g_aot_log_owner.fd, g_aot_log_owner.close_error,
                            g_aot_log_owner.owned, g_aot_log_owner.owned);
        atomic_store_explicit(&aot_log_state, AOT_LOG_FAILED, memory_order_release);
        return;
    }
    g_aot_log_owner.owned = 0;
    g_aot_log_owner.fd = -1;
    (void)sceClibPrintf("[aot-main] log reset reset_on_start=1 delete_previous=1 "
                        "mkdir_root_rc=%d mkdir_dir_rc=%d remove_rc=%d create_fd=%d close_rc=0\n",
                        mkdir_root_rc, mkdir_dir_rc, remove_rc, (int)fd);
    atomic_store_explicit(&aot_log_state, AOT_LOG_READY, memory_order_release);
}

// One record goes to the real console first, then to the log file; the console copy cannot
// be silenced by any mkdir/open/write failure.
static void aot_log_file(const char *buf, size_t len);

static void aot_log_va(const char *fmt, va_list ap)
{
    char buf[512];
    size_t len;
    int n;

    n = sceClibVsnprintf(buf, sizeof buf, fmt, ap);
    if (n < 0)
        return;
    len = 0u;
    while (len < sizeof buf && buf[len] != 0) len++;
    if (len >= sizeof buf) len = sizeof buf - 1u;
    (void)sceClibPrintf("%s", buf);
    aot_log_file(buf, len);
}

static void aot_log(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    aot_log_va(fmt, ap);
    va_end(ap);
}

/* Append one already-formatted record to the log file.  Split out of aot_log so the runtime's
 * LOG/FATAL sink can reuse it WITHOUT printing to the console a second time: rt_log_emit has
 * already written the record to stderr. */
static void aot_log_file(const char *buf, size_t len)
{
    SceUID fd;
    int rc;

    if (atomic_load_explicit(&aot_log_state, memory_order_acquire) != AOT_LOG_READY) {
        aot_log_prepare();  // safe fallback; the explicit main call normally did this first
        if (atomic_load_explicit(&aot_log_state, memory_order_acquire) != AOT_LOG_READY)
            return;  // init running or file-disabled: this record is console-only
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

#if !(defined(MHGU_DIAGNOSTIC_SCENE_LINK) && MHGU_DIAGNOSTIC_SCENE_LINK)
/* The runtime log sink: makes the guest boot's own records ("init sdk ...", an unimplemented
 * SVC FATAL, and rt_fatal_trace's guest sp/lr/pc/register dump) land in the SAME aot.log the
 * user copies.  Before this they only ever reached the system TTY, so a guest fault left the
 * delivered log silent at the exact moment it mattered.
 * Guarded out of the diagnostic scene link: that link deliberately does not pull dispatch.o
 * (where rt_log_set_sink lives) out of the archive, so referencing it there would either fail
 * to link or drag the whole guest runtime into a native-only image. */
static void aot_runtime_log_sink(const char *line)
{
    size_t len = 0u;
    while (line[len] != '\0') len++;
    aot_log_file(line, len);
}
#endif

#if defined(MHGU_DIAGNOSTIC_SCENE_LINK) && MHGU_DIAGNOSTIC_SCENE_LINK
/* native_gxm.o references the runtime's LOG sink.  Defining the real rt_log_emit here satisfies
 * that reference without extracting dispatch.o from the archive just for this one symbol; the
 * same extraction would also bring dispatch.o's rt_fatal_trace, which conflicts with the
 * non-returning native-only stub below.  Console formatting and the one-shot aot.log file/reset
 * are exactly aot_log's. */
__attribute__((format(printf, 1, 2)))
void rt_log_emit(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    aot_log_va(fmt, ap);
    va_end(ap);
}

/* This link carries native code only: no guest CPU runtime, so there is no guest context to
 * unwind for a trace.  A native fatal ends the process here instead of dragging dispatch, the
 * game tables and every generated TU into the diagnostic image just to report the failure. */
__attribute__((noreturn)) void rt_fatal_trace(void)
{
    aot_log("[aot-main] FATAL: native fatal in the diagnostic scene-only link; no guest CPU "
            "context exists to trace; terminating immediately with exit code 1\n");
    (void)sceKernelExitProcess(1);
    __builtin_trap();  // processmgr.h declares sceKernelExitProcess non-noreturn: unreachable
}
#endif

/* The diagnostic modules (gxm_scene, gxm_menu, res_screen) log to the console only; on
 * real hardware there is no console, so this hook routes one formatted line into aot.log. */
void mhgu_aot_log_line(const char *line)
{
    aot_log("%s", line);
}

/* etc1_store.c is still compiled into the archive and calls this progress hook; the scene
 * entry does not scan the store, so it only has to exist. */
void mhgu_etc1_progress(unsigned rows, unsigned ok)
{
    aot_log("[aot-main] store scan progress: rows=%u ok=%u\n", rows, ok);
}

#if defined(MHGU_DIAGNOSTIC_SCENE_LINK) && MHGU_DIAGNOSTIC_SCENE_LINK
static const GxmScenePack gs_pack = {
    scene_pack_blob,
    scene_pack_blob_bytes,
    scene_pack_meshes,
    scene_pack_mesh_count,
    scene_pack_textures,
    scene_pack_texture_count,
    (const unsigned char *)scene_pack_skin,
    &scene_pack_skin_f32[0][0],
    scene_pack_weight_asset_vertices,
    scene_pack_weight_derived_vertices,
    scene_pack_weight_unknown_vertices,
    &scene_pack_pivots[0][0],
    scene_pack_node_parent,
    scene_pack_node_count,
    &scene_pack_chain[0][0],
    scene_pack_mesh0_bbox,
    scene_pack_stage_mods,
    scene_pack_stage_truncated,
    scene_pack_stage_uv_derived,
    scene_pack_stage_uv_prims,
    scene_pack_stage_uv_tiles,
    scene_pack_pivot_direct,
    scene_pack_pivot_from_ancestor,
    scene_pack_pivot_bbox_center,
    scene_pack_sky_texture,
    scene_pack_sky_prims,
    scene_pack_texture_names,
    scene_pack_textures_truncated,
    scene_pack_pivot_measured,
    scene_pack_actor_batches,
    scene_pack_actor_batch_count,
    scene_pack_actor_prim_count,
    scene_pack_actor_bridge_prims,
    scene_pack_stage_scene_prims,
    scene_pack_stage_playable_bbox,
};

static void scene_failed(void)
{
    const char *detail = gxm_scene_last_failure();

    aot_log("[aot-main] ubc scene failed: %s\n", detail);
    if (res_screen_show("SCENE FAILED", detail) != RES_SCREEN_SHOWN)
        aot_log("[aot-main] on-screen message unavailable: see the records above\n");
    fflush(stderr);
}

int main(void)
{
    GxmSceneStatus st;

    aot_log_prepare();
    aot_log("[aot-main] aot diagnostic-v64 scene probe (FROZEN accepted binding:\n");
    aot_log("[aot-main] CALIBRATION ONLY: green2D top-right 32x32 GPU transfer fill at x896 "
            "y0; cyan3D top-left 64px triangle, float4 POSITION passthrough in clip space, "
            "no texture/matrix/uniform\n");
    aot_log("[aot-main] v62: the original 55 Draws in the one full scene are kept, +1 = 56 "
            "submitted per frame; the +1 is the new calibration control only, not original "
            "UI/game acceptance.  A triangle init/layout failure disables only the control.\n");
    aot_log("[aot-main] v64: each of the 55 original real Draws reserves+writes+draws its own "
            "default-uniform pair (mesh, actor batch, sky, both bone passes, gizmo backdrop "
            "and each axis); no explicit SetDefaultUniformBuffer rebind, no container remap, "
            "no new buffer/Draw; shader assets unchanged; not a proved root, not a fix.\n");
    aot_log("[aot-main] v61 typed ABGR8888 GPU fill; readback remains RAW32; v60 RAW32 "
            "request rejected; not original UI/game acceptance\n");
    aot_log("[aot-main] v60: fill is written to the current BACK before publication every "
            "frame; frames 0/60 GPU-read it back; v59 binding unchanged.\n");
    aot_log("[aot-main] v59: four GXM context rings USER_RW_UNCACHE, HOST USER_RW;\n");
    aot_log("[aot-main]   SDK default opaque blend (NULL); no startup display blackout;\n");
    aot_log("[aot-main]   actual sceGxmDraw count/rc on frames 0/60; colour clip read-only;\n");
    aot_log("[aot-main]   double CDRAM colour (front/back) synchronized handoff + bounded GPU "
            "pixel readback (frames 0/60, 32x32 RAW32);\n");
    aot_log("[aot-main]   texture/geometry remain mapped main memory\n");
#if defined(MHGU_DIAGNOSTIC_SCENE_LINK) && MHGU_DIAGNOSTIC_SCENE_LINK
    aot_log("[aot-main] diagnostic scene-only link; unused game AOT not linked; hardware boot unverified\n");
#else
    aot_log("[aot-main] full-archive link; scene entry only; hardware boot unverified\n");
#endif
    aot_log("[aot-main] weights=ASSET f32 direct node rows; pivots=own-vertex dominant centroids,\n");
    aot_log("[aot-main] NOT chain-fit and NO axis variant; bone edges measured-only.\n");
    aot_log("[aot-main] CROSS freezes/resumes the procedural motion; right stick orbits;\n");
    aot_log("[aot-main] L/R trigger zooms the orbit (L closer, R farther); SQUARE, TRIANGLE "
            "and SELECT are unbound; L+R+START exits.\n");
    aot_log("[aot-main] native UV0 from the FVF layout table; TEX de-block-linearized, then "
            "GXM-block-swizzled offline and uploaded with InitSwizzled from the staged pack "
            "(REPEAT for scene sheets; legacy row-major refused, no white substitute).\n");
    aot_log("[aot-main] pack: %u bytes, %u meshes, %u textures, skin %u rows / %u asset / %u derived / %u unknown / %u nodes\n",
            scene_pack_blob_bytes, scene_pack_mesh_count, scene_pack_texture_count,
            scene_pack_skin_vertices, scene_pack_weight_asset_vertices,
            scene_pack_weight_derived_vertices, scene_pack_weight_unknown_vertices,
            scene_pack_node_count);
    aot_log("[aot-main] animation: procedural, NOT the asset motion; derived weights are a "
            "historical non-selectable alternative\n");
    aot_log("[aot-main] v57: %u texture bindings (%u actor batches over MRL material "
            "sheets), sky texture %u over %u prims, %u sheets truncated, %u "
            "Scene_Material prims excluded; every sheet carries GXM layout flag bit 3\n",
            scene_pack_texture_bindings, scene_pack_actor_batch_count,
            scene_pack_sky_texture, scene_pack_sky_prims, scene_pack_textures_truncated,
            scene_pack_stage_scene_prims);
    aot_log("[aot-main] v57: pivots %u measured / %u inherited / %u bbox centre; stage %u "
            "MOD members (%u truncated, %u meshes); native UV0 on %u stage prims (0 derived, "
            "0 planar rewrites)\n",
            scene_pack_pivot_direct, scene_pack_pivot_from_ancestor,
            scene_pack_pivot_bbox_center, scene_pack_stage_mods,
            scene_pack_stage_truncated, scene_pack_mesh_count,
            scene_pack_stage_uv_prims);
    st = gxm_scene_show(&gs_pack);
    if (st != GXM_SCENE_SHOWN) {
        aot_log("[aot-main] scene not shown: result=%d\n", (int)st);
        scene_failed();
        fflush(stderr);
        return 2;
    }
    aot_log("[aot-main] scene submission loop completed (not visual acceptance): five MRL "
            "actor sheets over one skinned mesh, fixed m24d/a01 with five MODs, GXM-swizzled "
            "BC1/BC3 through InitSwizzled; procedural motion only (LMT, grass, items, "
            "fog/lightmap not implemented)\n");
    fflush(stderr);
    return 0;
}
#else
#define AOT_EXEFS   "ux0:/data/mhxx/data"
#define AOT_ASSET_ROOT "ux0:/data/mhxx/data/native/cpu"
#define AOT_SAVE    "ux0:/data/mhxx/save"
#define AOT_SDCARD  "ux0:/data/mhxx/sdcard"
// The offline native title-menu pack: a data file, never a boot dependency.  When it is not
// deployed the supervisor logs that and keeps running the original Guest main.
#define AOT_MENU_PACK "ux0:/data/mhxx/data/native/ui/title_menu.menupack"
// The opening CG store (clip.idx + video.h264 + audio.aac).  Like the menu pack it is a
// deployment data file, never a boot dependency.
#define AOT_OPENING_CG "ux0:/data/mhxx/data/native/media/movie00"
/* v238: the boot screens, ONE PACK PER ORIGINAL SCREEN.  title_flow.gui's forest has four
 * root nodes -- attention_bg, caution_bg, capcom_logo, caution2_bg -- each a Polygon backdrop
 * plus its own full-screen textured quad, and each root IS one screen of the original flow.
 * They are split offline by root (tools/vita/make_menu_pack.py --only-root) because a single
 * pack sorted by global priority interleaves them: capcom_logo's texture carries Priority 2
 * while every other quad carries 0, so the sort separates each screen's backdrop from its own
 * texture.  Each pack is shown through gxm_menu_show_ui_timed, the FULL show path that the
 * device accepted for the title menu (25/25 draws), instead of the stage-window variant whose
 * every draw was refused 0x805b001f.
 * ORDER: this is the GUI file order, which is all the static data establishes.  The original
 * code that opens these roots and times them was NOT resolved (the boot functions live below
 * 0x200000, outside the current AOT base), so the display order is NOT claimed as proven.
 * The prompts are baked into the four textures: main's 30521 strings contain no "Press" text
 * and title_flow.gui has no text node, so a correctly rendered screen carries its own prompt. */
#define AOT_FLOW_DIR "ux0:/data/mhxx/data/native/ui/"
static const char *const aot_flow_screens[] = {
    AOT_FLOW_DIR "attention_bg.menupack",
    AOT_FLOW_DIR "caution_bg.menupack",
    AOT_FLOW_DIR "capcom_logo.menupack",
    AOT_FLOW_DIR "caution2_bg.menupack",
};
#define AOT_FLOW_STAGES 4u
#define AOT_FLOW_STAGE_FRAMES 240u  /* ~4 s per screen at 60 vblanks, the screen's own clock */
#define AOT_WAIT_US 10000u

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

/* Every failure path returns 1: the process is ending as a fatal result, not as a proven normal
 * release.  Before that, one best-effort query records the real ownership state; if the boot still
 * owns the main hold or the pending NPDM descriptor, release is tried exactly once and its raw
 * result (including BUSY or a real close failure) is recorded.  There is no wait for an unknown
 * state and no claim that cleanup succeeded. */
static int fatal_exit(const char *what)
{
    RtBootInfo info;
    mhgu_aot_result q = rt_boot_query(&info);

    if (q.status == MHGU_AOT_OK) {
        record_info("failure state", &info);
        if (info.owner_held || info.npdm_fd_owned) {
            mhgu_aot_result rel = rt_boot_release();
            record_result("failure cleanup rt_boot_release", rel);
            aot_log("[aot-main] failure cleanup ownership before release: owner_held=%d "
                    "npdm_fd_owned=%d npdm_close_error=%d; the release result above is raw and "
                    "a BUSY/close failure is not cleanup\n",
                    (int)info.owner_held, (int)info.npdm_fd_owned, info.npdm_close_error);
        }
    } else {
        record_result("failure-record query failed", q);
    }
    aot_log("[aot-main] fatal: %s; returning 1 is a fatal OS process termination, not a normal "
            "release proof\n", what);
    fflush(stderr);
    return 1;
}

/* v225: the newlib heap's default (128 MiB) was the single largest consumer of the app's
 * 365 MiB MAIN quota -- measured on the real device: eboot segments (~119 MiB) + heap
 * (128 MiB) left only 110 MiB of user_rw, and the os-mem pools' short grants then put a
 * guest access into a never-mapped demand-backing span and faulted the CPU.  16 MiB is
 * more than every malloc this program does (thread TCBs, stdio buffers); the rest goes
 * to the game's pools. */
unsigned int _newlib_heap_size_user = 16u * 1024u * 1024u;

int main(void)
{
    const RtBootPaths paths = {AOT_EXEFS, AOT_ASSET_ROOT, AOT_SAVE, AOT_SDCARD};
    mhgu_aot_result r;
    RtBootInfo info;

    aot_log_prepare();
#if !(defined(MHGU_DIAGNOSTIC_SCENE_LINK) && MHGU_DIAGNOSTIC_SCENE_LINK)
    rt_log_set_sink(aot_runtime_log_sink);  // guest LOG/FATAL now reach aot.log, not just the TTY
#endif
    trace_begin_session();  // before rt_boot_start: no guest thread appends to a stale trace.log
    /* v226: the presentation sequence runs BEFORE the original guest boots.  The real-device
     * core dumps proved why the old order could never show anything: rt_boot_start launches the
     * guest main thread, that thread faults inside the SDK's static initialisation, and the fault
     * kills the whole process -- so the flow screens, the CG and the menu never got a single frame
     * even though every one of their own steps had succeeded (pack read, four textures validated).
     * Presenting first separates the two failure domains: the original assets reach the screen on
     * their own, and the guest boot afterwards can fail without taking the picture with it.  It is
     * also the better memory order -- the menu and the CG allocate, run and FREE everything before
     * the guest asks for its pools, so the guest sees the whole budget. */
    /* The original boot order, on the original data: the legal-warning / logo screens first,
     * each shown for its own clock, then the opening CG (the full v16-accepted video+audio
     * pipeline, to the clip end or until L+R+START), then the operable title menu.  Every step
     * is data-driven and deliberately NOT fatal: a missing pack or store, a refused stream and
     * any SDK failure log their own reason once and the sequence moves on.  The guest has not
     * been started yet, so nothing here can be taken down by a guest fault. */
    for (unsigned int stage = 0u; stage < AOT_FLOW_STAGES; stage++) {
        const char *screen = aot_flow_screens[stage];
        GxmMenuStatus st = gxm_menu_show_ui_timed(screen, AOT_FLOW_STAGE_FRAMES);
        if (st != GXM_MENU_SHOWN) {
            aot_log("[aot-main] flow screen %u unavailable (status=%d, %s): that screen was "
                    "not shown; continuing to the next screen (not fatal)\n", stage, (int)st,
                    screen);
            continue; /* one honest line per screen; a missing pack does not stop the others */
        }
        aot_log("[aot-main] flow screen %u shown on the full-show path: %s\n", stage, screen);
    }
    {
        NativeCgStatus cg = native_cg_play(AOT_OPENING_CG, "opening");

        if (cg == NATIVE_CG_OK) {
            aot_log("[aot-main] opening CG played to the clip end (video display order + audio "
                    "drain): %s; showing the title-menu frame next\n", AOT_OPENING_CG);
        } else if (cg == NATIVE_CG_CANCELLED) {
            aot_log("[aot-main] opening CG cancelled by L+R+START (normal user cancel, not an "
                    "error): %s; showing the title-menu frame next\n", AOT_OPENING_CG);
        } else {
            aot_log("[aot-main] opening CG unavailable (status=%d, %s): the opening did not "
                    "complete as video+audio; continuing to the title-menu frame "
                    "(this is not a fatal result)\n",
                    (int)cg, AOT_OPENING_CG);
        }
    }
    /* The operable title menu: the last step of the presentation sequence and the last thing
     * that runs before the original guest is started.  It borrows the GXM context, draws the
     * pack, takes real input and returns on L+R+START or its frame budget, releasing every
     * block it owns.  Deliberately NOT fatal: a missing pack, a pack this reader refuses and a
     * GXM failure all return GXM_MENU_UNAVAILABLE with the reason already logged. */
    {
        GxmMenuStatus menu = gxm_menu_show_ui(AOT_MENU_PACK);

        if (menu == GXM_MENU_SHOWN) {
            aot_log("[aot-main] native title-menu pack drawn and dismissed (L+R+START or frame "
                    "budget): %s; starting the original Guest boot next\n",
                    AOT_MENU_PACK);
        } else {
            aot_log("[aot-main] native title-menu pack not deployed or failed (status=%d, %s): "
                    "no menu frame was presented; starting the original Guest boot next "
                    "(this is not a fatal result)\n",
                    (int)menu, AOT_MENU_PACK);
        }
    }
    /* The presentation is over and every block it owned is released: now the original guest
     * boots, with the whole memory budget to itself, and the supervisor below waits on it. */
    aot_log("[aot-main] presentation sequence finished; starting the original Guest boot\n");
    /* v227: the guest NSO is a deployment file, and its absence is NOT a crash.  Measured on
     * the device: the menu exited, rt_boot_start could not load ux0:/data/mhxx/data/main, and
     * fatal_exit's trap turned a missing file into a system error dialog -- which is what the
     * user saw as "crashed after pressing the buttons".  The presentation has already done its
     * job by this point, so a missing NSO is reported once and the process ends cleanly. */
    /* v229: the guest boot is OPT-IN.  The presentation now works on the device end to end
     * (four flow screens, the CG, 3201 presented menu frames, dismissed on the original B
     * button), and the very next step -- the original SDK's static initialisation -- still
     * faults and takes the process down with a system error dialog.  Auto-booting turned a
     * finished, working presentation into a crash, so the guest is started only when the
     * deployment explicitly asks for it with this marker file.  Absent by default: the
     * sequence ends cleanly after the menu, and the log says the guest was NOT booted. */
    {
        SceIoStat gate_st;
        if (sceIoGetstat(AOT_EXEFS "/native/boot_guest.flag", &gate_st) < 0) {
            aot_log("[aot-main] guest boot not requested (no %s/native/boot_guest.flag): the "
                    "flow screens, the opening CG and the operable title menu ran on the "
                    "original data; the original Guest was NOT booted, because its SDK static "
                    "initialisation still faults on this device.  Ending cleanly\n",
                    AOT_EXEFS);
            fflush(stderr);
            return 0;
        }
    }
    {
        SceIoStat nso_st;
        if (sceIoGetstat(AOT_EXEFS "/main", &nso_st) < 0) {
            aot_log("[aot-main] original Guest NSO not deployed at %s/main: the CG and the "
                    "title menu ran on their own data, and the original game cannot be booted "
                    "without it.  Deploy main/sdk/main.npdm next to the data root to continue "
                    "past this point.  Ending cleanly (not a fatal result)\n", AOT_EXEFS);
            fflush(stderr);
            return 0; /* the CRT exit ends the process; no trap, no error dialog */
        }
    }
    r = rt_boot_start(&paths);
    if (r.status != MHGU_AOT_OK) {
        record_result("rt_boot_start failed", r);
        return fatal_exit("rt_boot_start failed");
    }
    r = rt_boot_query(&info);
    if (r.status != MHGU_AOT_OK) {
        record_result("initial rt_boot_query failed", r);
        return fatal_exit("initial rt_boot_query failed");
    }
    record_info("start record (not AppUtil/UI readiness)", &info);
    if (wait_main_finished(&info) != 0)
        return fatal_exit("wait for the original Guest main failed");

    for (;;) {
        r = rt_boot_release();
        if (r.status == MHGU_AOT_ERR_BUSY) {
            r = rt_boot_query(&info);
            if (r.status != MHGU_AOT_OK) {
                record_result("rt_boot_query after BUSY failed", r);
                return fatal_exit("rt_boot_query after BUSY failed");
            }
            if (wait_main_finished(&info) != 0)
                return fatal_exit("wait after BUSY failed");
            continue;
        }
        if (r.status != MHGU_AOT_OK) {
            record_result("rt_boot_release failed", r);
            return fatal_exit("rt_boot_release failed");
        }
        break;
    }

    r = rt_boot_query(&info);
    if (r.status != MHGU_AOT_OK) {
        record_result("post-release rt_boot_query failed", r);
        return fatal_exit("post-release rt_boot_query failed");
    }
    if (info.stage != RT_BOOT_RELEASED || !info.main_finished ||
        info.owner_held || info.npdm_fd_owned) {
        record_info("post-release state mismatch", &info);
        return fatal_exit("post-release state mismatch");
    }
    aot_log("[aot-main] original Guest main finished; boot-owned main hold/pending NPDM "
            "processed; return 0 is supervisor completion only, not GameScene/UI/provider "
            "teardown; other Guest workers may still live and the SDK CRT exit ends the OS "
            "process\n");
    fflush(stderr);
    return 0;
}
#endif
