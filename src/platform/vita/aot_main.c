// Diagnostic v42 -- the v41 scene with the four device reports each turned into a check:
// (1) the bone lines get an Rx180 on top of mesh0's model ("bones need x-180 to match the
// mesh"); (2) the stage is EVERY MOD member of the stage arc, not its largest member ("only
// an arch-shaped model is visible" -- one member is one wall/bridge segment); (3) the
// packer's derived-UV share is logged and, at <= 30%, the ground sheet is re-mapped
// world-planar; (4) the sky sheet is checked as width*height*bpp before it is drawn.
//
// The same monster on the map ground, textured with the original Switch BC block bytes and
// drawn with depth through GXM, with 55 fitted bone segments over the body and 1,468
// weighted vertices posed on the CPU every frame.
//
// The offline converter (tools/mhxx/ubc_pack.py) decodes the MOD geometry and copies the
// original BC3 level-0 bytes out of the romfs arcs; this entry embeds that pack
// (scene_pack_data.h) and asks the only question the host tools cannot answer: does this
// hardware sample those bytes through GXM on real geometry?  Every SDK return code is
// logged to the console and to ux0:/data/mhxx/aot.log; a SHOWN return means at least one
// frame was really presented, nothing more.
//
// v42 over v41: the stage merge (meshes[1..]: m24d/a01.arc's five MOD members, 82,702
// vertices / 97,450 triangles, all sharing one union model matrix), the bone Rx180, the
// world-planar stage UVs (the derived share is 16.2%, below the 30% threshold) and the sky
// byte check.  The LMT curves are still undecoded and the motion on screen is PROCEDURAL
// (Rz(0.12*sin(1.7t + 0.6*depth)) per node); the pivots are still FITTED, x-mirrored per the
// v40 report.
//
// v41 over v40: the device reported the stage and the whole monster upside down while the
// bone lines sat right.  The fix is one sign in the one projection every 3D draw multiplies
// (proj[5] = -proj[5], logged as "projection y-flipped"), so the meshes, the stage and the
// bone lines cannot disagree.
//
// v40 over v39: the device reported the bone lines left-right mirrored against the body
// ("flip them back at the dragon's horizontal position"), so the packer now fits the pivots
// and then mirrors x about the raw mesh0 bbox X centre, x' = (min_x + max_x) - x.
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
    scene_pack_stage_mods,
    scene_pack_stage_truncated,
    scene_pack_stage_uv_derived,
    scene_pack_stage_uv_prims,
    scene_pack_stage_uv_tiles,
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

    aot_log("[aot-main] aot diagnostic-v42 scene probe (stage merge of every MOD member, "
            "bone Rx180, world-planar stage UV, sky byte check)\n");
    aot_log("[aot-main] pack: %u bytes, %u meshes, %u textures, skin %u rows / %u skinned / %u nodes\n",
            scene_pack_blob_bytes, scene_pack_mesh_count, scene_pack_texture_count,
            scene_pack_skin_vertices, scene_pack_skinned_vertices, scene_pack_node_count);
    aot_log("[aot-main] animation: procedural, NOT the asset motion (fitted pivots, x-mirrored)\n");
    aot_log("[aot-main] v42: stage %u MODs merged (%u truncated), stage uv derived %u/%u tiles=%u\n",
            scene_pack_stage_mods, scene_pack_stage_truncated, scene_pack_stage_uv_derived,
            scene_pack_stage_uv_prims, scene_pack_stage_uv_tiles);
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
