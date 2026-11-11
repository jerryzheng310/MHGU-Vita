// Diagnostic v43 -- three device symptoms, three already-diagnosed root causes, one fix each:
// (1) the bone lines: v42's Rx180 rotated the skeleton about the RAW coordinate origin, and
// mesh0's raw bbox starts at [0,0,0], so it sent the whole skeleton to y<0/z<0 ("four legs
// up, far from the dragon, under it").  The Rx180 path is DELETED; the packer now derives
// each pivot from its weighted vertices (24 direct / 32 from ancestor, all inside the raw
// mesh bbox) and the bones multiply mesh0's own model matrix.  (2) the stage UV is
// model-planar ((x_model+1)*n, (z_model+1)*n, n=8) and the log says the material->texture
// binding is unsolved -- no UV claim.  (3) the sky is a CPU-written 8x64 U8U8U8U8 gradient:
// kiri is a fog/cloud mask, which is why v42's byte checks all passed and the panel was
// still a mosaic.  The pack is down to two textures (monster + ground).
//
// The same monster on the map ground, textured with the original Switch BC block bytes and
// drawn with depth through GXM, with 55 weight-derived bone segments over the body and 1,468
// weighted vertices posed on the CPU every frame.
//
// The offline converter (tools/mhxx/ubc_pack.py) decodes the MOD geometry and copies the
// original BC3 level-0 bytes out of the romfs arcs; this entry embeds that pack
// (scene_pack_data.h) and asks the only question the host tools cannot answer: does this
// hardware sample those bytes through GXM on real geometry?  Every SDK return code is
// logged to the console and to ux0:/data/mhxx/aot.log; a SHOWN return means at least one
// frame was really presented, nothing more.
//
// v43 over v42: the bone Rx180 (and its gs_rx180/bones_model path) is gone and the pivots
// are weight-derived, so the skeleton sits in the body with no extra rotation; the stage UV
// is a model-planar tiling with one packed sheet over every stage prim (binding unsolved,
// said out loud); the sky is generated and no longer packed.  The LMT curves are still
// undecoded and the motion on screen is PROCEDURAL (Rz(0.12*sin(1.7t + 0.6*depth)) per
// node).
//
// v42 kept from v41: the stage is EVERY MOD member of the stage arc (82,702 vertices /
// 97,450 triangles sharing one union model matrix) and the one projection whose row 1 is
// negated (proj[5] = -proj[5], "projection y-flipped") still orients meshes, stage and bones
// alike.
//
// Note: this build deliberately carries the verification assets inside the executable, so
// the VPK holds game data.  That is a diagnostic exception to the "VPK carries only the
// program" rule; a shipping build keeps assets in the separate resource package.
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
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
};

static void scene_failed(const char *reason)
{
    aot_log("[aot-main] ubc3 scene failed: %s\n", reason);
    if (res_screen_show("UBC3 SCENE", reason) != RES_SCREEN_SHOWN)
        aot_log("[aot-main] on-screen message unavailable: see the records above\n");
    fflush(stderr);
}

int main(void)
{
    GxmSceneStatus st;

    aot_log("[aot-main] aot diagnostic-v51 scene probe (chain-fit variant 7 is the default:\n");
    aot_log("[aot-main] the skeleton that overlapped the dragon on hardware; the model is bound\n");
    aot_log("[aot-main] to it through the weighted vertices, and 'skin bound' reports every 60\n");
    aot_log("[aot-main] frames how many moved and how far.  CROSS freezes the motion, R1/L1\n");
    aot_log("[aot-main] variant, SQUARE source, TRIANGLE measured-only edges)\n");
    aot_log("[aot-main] pack: %u bytes, %u meshes, %u textures, skin %u rows / %u skinned / %u nodes\n",
            scene_pack_blob_bytes, scene_pack_mesh_count, scene_pack_texture_count,
            scene_pack_skin_vertices, scene_pack_skinned_vertices, scene_pack_node_count);
    aot_log("[aot-main] animation: procedural, NOT the asset motion (pivots from weighted "
            "vertices)\n");
    aot_log("[aot-main] v46: %u texture bindings from the MRL (sky texture %u over %u "
            "prims), %u sheets truncated by the plan (0 = every referenced sheet is in the "
            "pack)\n", scene_pack_texture_bindings, scene_pack_sky_texture,
            scene_pack_sky_prims, scene_pack_textures_truncated);
    aot_log("[aot-main] v46: pivots %u measured / %u inherited / %u bbox centre; stage %u "
            "MODs merged (%u truncated); stage uv rule: %s over %u prims (%u derived)\n",
            scene_pack_pivot_direct, scene_pack_pivot_from_ancestor,
            scene_pack_pivot_bbox_center, scene_pack_stage_mods,
            scene_pack_stage_truncated,
            scene_pack_stage_uv_tiles == 0u ? "asset UVs kept" : "model-planar rewrite",
            scene_pack_stage_uv_prims, scene_pack_stage_uv_derived);
    st = gxm_scene_show(&gs_pack);
    if (st != GXM_SCENE_SHOWN) {
        aot_log("[aot-main] scene not shown: result=%d\n", (int)st);
        scene_failed("GXM did not present the packed meshes; see the gxm-scene records");
        fflush(stderr);
        return 2;
    }
    aot_log("[aot-main] ubc3 scene shown: original Switch BC bytes sampled by GXM on real "
            "MOD geometry; the moving skeleton and surface are procedural, not asset motion\n");
    fflush(stderr);
    return 0;
}
