// Diagnostic v63 -- the same accepted binding, on the native integrated scene.
// v63 adds container-resolved uniform delivery for the original draws and a centre cyan
// control drawn through the ORIGINAL vertex program (not the uniform-free v62 VP).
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
#include <psp2/kernel/processmgr.h>  // sceKernelExitProcess for the diagnostic fatal hook
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>  // fflush(stderr) on the exit paths only

#include "gxm_scene.h"
#include "res_screen.h"
#include "scene_pack_data.h"

#define AOT_DIR_ROOT "ux0:/data"
#define AOT_DIR      "ux0:/data/mhxx"
#define AOT_DIR_MODE 0x1FF
#define AOT_LOG      "ux0:/data/mhxx/aot.log"
#define AOT_LOG_MODE 0666
#define AOT_IO_BUDGET 16u

static unsigned aot_io_seen;

static bool aot_io_allow(void)
{
    if (aot_io_seen >= AOT_IO_BUDGET) return false;
    aot_io_seen++;
    return true;
}

// One record goes to the real console first, then to the log file; the console copy cannot
// be silenced by any mkdir/open/write failure.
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

#if defined(MHGU_DIAGNOSTIC_SCENE_LINK) && MHGU_DIAGNOSTIC_SCENE_LINK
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

    aot_log("[aot-main] aot diagnostic-v63 scene probe (FROZEN accepted binding:\n");
    aot_log("[aot-main] CALIBRATION ONLY: green2D top-right 32x32 GPU transfer fill at x896 "
            "y0; cyan3D top-left 64px triangle (v62, no texture/matrix/uniform); cyan3D "
            "centre 64px triangle (v63, ORIGINAL vertex program + constant-cyan fragment)\n");
    aot_log("[aot-main] v63: original-draw uniforms bind by each parameter's REAL container "
            "index; containerIndex 0 keeps the default uniform buffer path unchanged, a "
            "nonzero container writes its own UB slot and is bound with Set*UniformBuffer. "
            "The centre triangle is the uniform-delivery discriminator.  NOT original "
            "UI/game acceptance.\n");
    aot_log("[aot-main] v62/v63: the original 55 Draws in the one full scene are kept, +2 = "
            "57 submitted per frame; the +2 are the calibration controls only, not original "
            "UI/game acceptance.  A control init/layout/uniform failure disables only that "
            "control.\n");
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
