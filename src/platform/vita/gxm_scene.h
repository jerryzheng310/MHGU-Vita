/* On-device UBC3 scene validation: draws the packed monster + map meshes.
 *
 * The point of the probe is one question the offline tools cannot answer: does this
 * hardware sample original Switch BC block bytes through GXM, on real game geometry,
 * with depth?  Everything else here exists to make that answer readable in
 * ux0:/data/mhxx/aot.log: the texture init rc, the layout that was accepted (linear
 * first, swizzled as the fallback), the draw rc, and the presented-frame count.
 *
 * v41 adds the sky and the orientation fix; the pack layout only grows one texture slot,
 * by convention rather than by a new struct field (see GXM_SCENE_SKY_TEXTURE below), so a
 * two-texture v39/v40 pack still loads and simply has no sky.
 *
 * v43 answers the three remaining device reports, each in one place:
 *   * bones: no extra rotation at all.  v42's Rx180 turned the skeleton about the raw
 *     coordinate origin, and mesh0's raw bbox starts at [0,0,0], so it threw the whole
 *     skeleton under the model.  The pivots now come from the packer's weighted-vertex
 *     centroids (pivot_direct / pivot_from_ancestor / pivot_bbox_center say how many of
 *     each) and the bone lines multiply mesh0's OWN model matrix, exactly like the mesh.
 *   * stage UV: model-planar tiling over the 2-unit stage (stage_uv_tiles repeats per
 *     unit).  The stage is ONE packed sheet over every stage primitive and MHGU binds one
 *     texture per material, so the material->texture binding is unsolved and no UV claim is
 *     made.
 *   * sky: the pack no longer carries a sheet (kiri is a fog/cloud mask, v42 proved its
 *     bytes exact and the panel was still a mosaic).  The renderer fills an 8x64
 *     U8U8U8U8 gradient on the CPU and draws it on the same full-panel quad.
 *
 * Deliberately self-contained: it re-uses native_gxm's provider/borrow contract and the
 * precompiled debug-ui GXP pair (float4 position + float2 uv in, mvp transform, textured
 * fragment), and duplicates the small block/patcher setup the menu already proved on
 * hardware.  It does not touch the menu's pipeline.
 *
 * v53 (aot diagnostic-v53): the default skin weights are the original asset floats decoded
 * by the complete FVF (scene_pack_skin_f32, 4 x f32 per mesh0 vertex, with direct node
 * rows in scene_pack_skin).  The u8 weight bytes are a legacy bridge, not an input to
 * asset skinning.  SELECT switches to a separate derived mode (nearest bone segments),
 * which is logged as derived and never mixed with or called asset weights. */
#ifndef MHGU_GXM_SCENE_H
#define MHGU_GXM_SCENE_H

#include <stdbool.h>

/* v44 texture layout, produced by tools/mhxx/ubc_pack.py: index 0 is the monster sheet and
 * every other index is one MRL sheet, which the stage meshes name through
 * GxmSceneMesh.texture_index.  The material -> sheet index comes from the chunk's MRL
 * (tools/mhxx/mrl_bind.py), so the stage is drawn with the sheets it actually uses and the
 * sky prims sample the sky sheets.
 *
 * v45 (aot diagnostic-v44): the array is sized to the renderer's 16 GXM texture slots, not
 * 8.  v44 shipped 8 sheets and the sky geometry sampled kiri/enkei masks, so sky02..sky09
 * were never on the device at all.
 *
 * v46: 64 slots.  The TEX header turned out to carry width and height (see parse_tex in
 * tools/mhxx/ubc_pack.py): v44 derived a SQUARE edge from the trailing byte count, so the 11
 * non-square sheets in stage/m24d/a01.arc were refused outright -- among them
 * m24a01d-iseki05, 1024x512, 33,794 triangles, a third of the stage -- and their geometry
 * sampled another sheet.  With them decoded, the arc's 41 sheets fit in 14.9 MiB, so the slot
 * cap and the pack byte budget were both raised to "nothing is cut"; 64 leaves room for the
 * next chunk.  GXM_SCENE_TEXTURE_COUNT is still the ONE number both this header and the
 * packer's slot cap (STAGE_TEXTURE_MAX + 1) follow, and gxm_scene_show() still refuses a pack
 * that exceeds it instead of indexing past the array. */
#define GXM_SCENE_TEXTURE_COUNT 64u

/* The pack layout is produced by tools/mhxx/ubc_pack.py; keep the field order in sync. */
typedef struct GxmSceneMesh {
    unsigned int vertex_offset; /* bytes from scene_pack_blob, 64-byte aligned */
    unsigned int vertex_count;
    unsigned int index_offset;  /* bytes from scene_pack_blob, 64-byte aligned */
    unsigned int index_count;   /* u16 indices, triangle list */
    unsigned int texture_index;
    unsigned int reserved;
    float centre[3];            /* model-space bbox centre: the orbit target */
    float pad;
    float model[16];            /* row-major; clip = mvp * model * [x,y,z,1] */
} GxmSceneMesh;

typedef struct GxmSceneTexture {
    unsigned int data_offset;   /* bytes from scene_pack_blob, 4096-byte aligned */
    unsigned int byte_count;
    unsigned short width;
    unsigned short height;
    unsigned int format;        /* 0 = UBC3 (1.0 B/px), 1 = UBC1 (0.5 B/px) */
    /* v47 bit0 = ALPHA MASK: the sheet's colour is white and its alpha channel is the image
     * (measured by tex_is_alpha_mask in tools/mhxx/ubc_pack.py; stage/m24d kumo01 and kumo03
     * score white_block_share 1.00, colour_min 255, alpha 0..255).  Such a mesh is drawn with
     * the blended program after the opaque ones; see gs_draw_mesh's `blend`. */
    unsigned int flags;
} GxmSceneTexture;

#define GS_TEX_FLAG_ALPHA_MASK 0x1u

typedef struct GxmScenePack {
    const unsigned char *blob;
    unsigned int blob_bytes;
    const GxmSceneMesh *meshes;
    unsigned int mesh_count;
    const GxmSceneTexture *textures;
    unsigned int texture_count;
    /* v39 skin tables for meshes[0] (see scene_pack_data.h):
       skin     one 8-byte row per meshes[0] vertex, in blob order: 4 x u8 DIRECT node row
                + 4 x u8 legacy bridge weight (0 weight = slot unused).  v53 asset
                skinning does not consume the bridge weight.
       skin_f32 v53: 4 x original f32 asset weight per meshes[0] vertex, blob order.
                NULL, or a non-full asset count, means asset mode must be refused rather
                than filled from another source.
       pivots   node_count xyz in raw mesh0 space -- v43: the centroid of the vertices
                whose dominant weight names that node, never a fitted cloud
       parents  node_count parent indices, 255 = root (parents come before children)
       The motion this drives is procedural, never the asset animation. */
    const unsigned char *skin;
    const float *skin_f32;
    unsigned int weight_asset_vertices;
    unsigned int weight_derived_vertices;
    unsigned int weight_unknown_vertices;
    const float *pivots;
    const unsigned char *parents;
    unsigned int node_count;
    /* v49: the raw rest chain (chain units) and the raw mesh0 bbox.  The node->mesh mapping
     * is not solved, so the renderer builds the bbox-fitted pivot variant from these at
     * runtime; see gs_pivots_build. */
    const float *chain;
    const float *mesh0_bbox;
    /* v42 stage merge + UV diagnosis, all written by the packer into scene_pack_data.h and
       logged once by the renderer, so each device symptom has one line:
         stage_mods        MOD members merged into meshes[1..mesh_count-1] (one mesh each)
         stage_truncated   members the merge cap dropped (smallest first)
         stage_uv_derived  stage primitives whose UV fell back to the derived mapping
         stage_uv_prims    stage primitives the ONE packed sheet has to cover
         stage_uv_tiles    v43: model-planar repeats per model unit (u=(x_model+1)*n,
                           v=(z_model+1)*n); 0 would mean no rewrite, never a match claim */
    unsigned int stage_mods;
    unsigned int stage_truncated;
    unsigned int stage_uv_derived;
    unsigned int stage_uv_prims;
    unsigned int stage_uv_tiles;
    /* v43 pivot provenance, written by the packer; the renderer logs them so the device
       readout says where each node's pivot came from.  They add up to node_count. */
    unsigned int pivot_direct;        /* centroid of the node's dominant-weight vertices */
    unsigned int pivot_from_ancestor; /* nearest ancestor that has one */
    unsigned int pivot_bbox_center;   /* nothing above: mesh raw bbox centre */
    /* v44 MRL binding: every stage mesh names the sheet its material uses (the packer reads
       it out of the chunk's MRL, tools/mhxx/mrl_bind.py).  sky_texture is the pack texture
       index of the sheet the sky geometry samples, sky_prims how many primitives it covers;
       sky_texture == 0 means no sky sheet was packed and the CPU gradient is used instead. */
    unsigned int sky_texture;
    unsigned int sky_prims;
    /* v45: the leaf name of each packed sheet, in pack slot order, so the device log can
       print the same table the packer does.  textures_truncated is how many sheets the MRL
       names that the pack's slot or byte budget cut (0 = every referenced sheet is here). */
    const char *const *texture_names;
    unsigned int textures_truncated;
    /* v46: one byte per node, 1 where the node has its OWN weighted-vertex centroid and 0
       where the pivot row was inherited from an ancestor (a duplicate position) or taken from
       the bbox centre.  A bone edge is drawn only when both of its ends are 1 -- an edge to an
       inherited pivot is a line to a place the joint is not, and v44 drew 32 of those. */
    const unsigned char *pivot_measured;
} GxmScenePack;

typedef enum GxmSceneStatus {
    GXM_SCENE_SHOWN = 0,
    GXM_SCENE_UNAVAILABLE = 1
} GxmSceneStatus;

/* Draws the pack until L+R+Start (or the frame budget) and returns SHOWN only when at
 * least one frame was really presented.  Logs every SDK rc it met.
 *
 * The pack carries a node tree / weight table, so the build also draws bone lines and poses
 * meshes[0] with a procedural rotation.  Since v43 the pivots are the weighted vertices'
 * centroids (all inside the raw mesh bbox) and the bone lines multiply mesh0's own model
 * matrix -- the skeleton and the surface are one chain with nothing inserted.  The motion
 * is generated at runtime; none of it is the asset's own animation.
 *
 * v53: mesh0 uses the original asset f32 weights by default, with the node ids taken
 * directly from the scene_pack_skin rows.  SELECT switches to the explicitly separate
 * derived mode; the log names the active source every time it changes.
 *
 * v41: the whole 3D content goes through one projection whose row 1 is negated (the device
 * showed the stage and the monster upside down), the pack's sky sheet is drawn first as a
 * full-panel quad with depth test and write off, and an X/Y/Z line gizmo in the top-right
 * corner follows the camera's rotation.  The bone lines upload the same viewproj as the
 * meshes -- one chain, not two. */
GxmSceneStatus gxm_scene_show(const GxmScenePack *pack);

#endif /* MHGU_GXM_SCENE_H */
