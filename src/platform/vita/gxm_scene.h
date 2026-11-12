/* On-device UBC3 scene validation: draws the packed monster + map meshes.
 *
 * The point of the probe is one question the offline tools cannot answer: does this
 * hardware sample original Switch BC block bytes through GXM, on real game geometry,
 * with depth?  Everything else here exists to make that answer readable in
 * ux0:/data/mhxx/aot.log: the texture init rc, the native GXM swizzled block order (never
 * a linear retry), the draw rc, and the presented-frame count.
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
 * v53: the skin weights are the original asset floats decoded by the complete FVF
 * (scene_pack_skin_f32, 4 x f32 per mesh0 vertex, with direct node rows in
 * scene_pack_skin).  The u8 weight bytes are a legacy bridge, not an input to asset
 * skinning.
 *
 * v54 (aot diagnostic-v54) freezes the configuration the user accepted on device: asset f32
 * direct rows are the only weights, the pivots are the packer's own-vertex dominant
 * centroids, and bone edges are measured-only.  own-vertices does not use the old axis
 * variant/sign values and is not the chain fit; the user confirmed the deformation aligns
 * with the dragon, not that these are the original joints.
 *
 * Native scene integration (same v54 stamp, v56 texture/UI fix): the actor keeps its 10,512
 * vertices, asset f32 weights and own-vertex pivots, but its visible indices are split into
 * five per-material batches that sample five MRL sheets; UV0 comes from the FVF layout table
 * (tools/mhxx/vertex_layout.py), never a byte scan or a derived sphere.  The stage is the
 * fixed stage/m24d/a01.arc (five MODs, SDL-placed c00/c01), its TEX payload is
 * de-block-linearized offline and then block-swizzled into GXM's native UBC order
 * (tools/mhxx/tex_gxm.py); every scene sheet carries layout flag bit 3 and is uploaded with
 * sceGxmTextureInitSwizzled from the staged pack base only.  A sheet without that flag is
 * refused (legacy row-major is not retried as Linear and is not replaced by white).  Grass
 * PGRS, items/effects, fog/lightmap and the remaining material-alpha rules are not
 * implemented; the motion is still procedural. */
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

/* Every packed sheet is de-block-linearized (tools/mhxx/tex_blocklinear.py) and then
 * permuted block-for-block into GXM's native swizzled UBC order (tools/mhxx/tex_gxm.py).
 * The packer sets flags bit 3 only after proving the permutation invertible; the renderer
 * calls sceGxmTextureInitSwizzled only and refuses a sheet without that bit.  Legacy tight
 * row-major data is not retried as Linear and is never replaced by the white utility tile.
 * Scene sheets use REPEAT because stage/actor UVs tile (negative and >1 values are original
 * data); the CPU sky-gradient and white overlay tile keep CLAMP. */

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
    /* Six fields; v56 keeps this ABI unchanged and adds only flag bit 3.
     *
     * v47 bit0 = ALPHA MASK: the sheet's colour is white and its alpha channel is the image
     * (measured by tex_is_alpha_mask in tools/mhxx/ubc_pack.py; stage/m24d kumo01 and kumo03
     * score white_block_share 1.00, colour_min 255, alpha 0..255).  Such a mesh is drawn with
     * the blended program after the opaque ones; see gs_draw_mesh's `blend`.
     * bit1 = CUTOUT (BC1 three-colour; no sheet is proved yet), bit2 = SKY pass.
     * v56 bit3 = GXM SWIZZLED: the blob bytes are in the native UBC block order produced by
     * tools/mhxx/tex_gxm.py.  The renderer refuses a sheet without this bit; it never tries
     * InitLinear and never substitutes the white utility tile for a real asset sheet. */
    unsigned int flags;
} GxmSceneTexture;

/* One contiguous index range of meshes[0] that samples one sheet.  All batches use the
 * SAME dynamic skin vertex stream (the posed mesh0 vertices) and meshes[0].model; the
 * renderer only changes the texture and the index range.  index_offset is a byte offset
 * from meshes[0].index_offset and is u16-aligned; every index is < meshes[0].vertex_count,
 * so the 10,512-vertex / skin / pivot tables are untouched by the split. */
typedef struct GxmSceneActorBatch {
    unsigned int index_offset;
    unsigned int index_count;
    unsigned int texture_index;
    unsigned int reserved;
} GxmSceneActorBatch;

#define GS_TEX_FLAG_ALPHA_MASK 0x1u /* BC3 white sheet: alpha is the image, draw blended */
#define GS_TEX_FLAG_CUTOUT 0x2u     /* BC1 3-colour blocks: alpha is a cutout, draw blended */
#define GS_TEX_FLAG_SKY 0x4u        /* sky/cloud/haze sheet: background pass, no depth write */
#define GS_TEX_FLAG_GXM_SWIZZLED 0x8u /* v56: bytes are in GXM native UBC block order */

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
       skin_f32 v53/v54: 4 x original f32 asset weight per meshes[0] vertex, blob order.
                NULL, or a non-full asset count, means the scene is refused rather than
                filled from another source.  This is the only runnable skinning path.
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
    /* v49: the raw rest chain (chain units) and the raw mesh0 bbox, kept in the pack for
     * provenance.  v54: the renderer no longer builds the bbox-fitted variant from these;
     * the accepted pivot table is pack->pivots (own-vertices, no axis variant). */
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
    /* Native actor draw: meshes[0] is still one 10,512-vertex skinned mesh, but its visible
       indices are grouped by MRL material sheet into actor_batches (five on the fixed pack:
       em071_01/05/02/07/04_BM).  actor_prim_count is every prim that keeps its vertices;
       actor_bridge_prims is the 17 no-UV0 bridge prims whose vertices/skin stay in the
       table but whose (zero-area) indices are not in the main-colour draw.  Stage scene
       exclusions (Scene_Material, no MRL sheet) are counted in stage_scene_prims.  The
       playable-core bbox is in model space and gives the camera its default target/scale;
       the sky and every map component still use the same model matrix. */
    const GxmSceneActorBatch *actor_batches;
    unsigned int actor_batch_count;
    unsigned int actor_prim_count;
    unsigned int actor_bridge_prims;
    unsigned int stage_scene_prims;
    const float *stage_playable_bbox;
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
 * v54: mesh0 uses the original asset f32 weights, with the node ids taken directly from the
 * scene_pack_skin rows, and the pivot table is fixed to the accepted own-vertex centroids
 * with measured-only bone edges.  There is no runtime binding switch: a missing/incomplete
 * asset table refuses the scene.  CROSS freezes/resumes the procedural motion for the still
 * comparison; the right stick orbits and L+R+Start exits.
 *
 * v41: the whole 3D content goes through one projection whose row 1 is negated (the device
 * showed the stage and the monster upside down), the pack's sky sheet is drawn first as a
 * full-panel quad with depth test and write off, and an X/Y/Z line gizmo in the top-right
 * corner follows the camera's rotation.  The bone lines upload the same viewproj as the
 * meshes -- one chain, not two.
 *
 * v56: a refusal keeps one read-only detail string (SDK code first, then tex index/name and
 * stage) for the on-screen diagnostic; see gxm_scene_last_failure().
 * v57: only the LCD colour blocks are CDRAM, rounded to 0x200000; texture/geometry blocks
 * stay USER_RW_UNCACHE.  A colour alloc/map or SetFrameBuf refusal records its real rc and
 * the block type/base/pitch/size.
 * v58: two CDRAM colour blocks (front/back), each with its own SceGxmColorSurface; only the
 * back buffer is cleared and rendered.  A present is a real handoff -- sceGxmFinish,
 * SetFrameBuf(NEXTFRAME), sceDisplayWaitSetFrameBuf, then GetFrameBuf(IMMEDIATE) must report
 * the requested base (one extra vblank + re-query, never a second SetFrameBuf) before the
 * published buffer becomes the front.  A second mismatch or a failed getter stops the scene
 * locally instead of guessing, and teardown keeps the colour blocks allocated/mapped when
 * the NULL blackout request cannot be confirmed.  Frames 0 and 60 also run a bounded,
 * read-only 32x32 RAW32 GPU pixel probe (nine 8x8 windows read back from an uncached block,
 * never from the CDRAM alias); the probe is optional and cannot change the scene's result.
 * v59: header comment only, no ABI change.  The four GXM context ring blocks (VDM, VERTEX,
 * FRAGMENT, USSE) are requested USER_RW_UNCACHE at their existing sizes, attributes and init
 * flags; HOST stays USER_RW.  Frames 0/60 log one bounded record for the actual sceGxmDraw
 * calls; colour clip/enabled is read-only.  Unproven state overrides from the paused revision
 * (stencil/viewport/region-clip setters, colour SetClip/guard, explicit opaque blend, startup
 * blackout) are reverted; that is a revert, not a claim those states were harmful or the
 * unique root.  The pack ABI above is unchanged.
 * v60: comment only, no ABI change.  The calibration build adds one GPU transfer fill of a
 * fixed 32x32 bright-green RAW32 block (x=896,y=0) into the current BACK colour block every
 * frame after EndScene+sceGxmFinish and before its first SetFrameBuf.  Frames 0/60 copy that
 * block into the existing probe block and report real readback counts; fill/copy failures
 * carry the real SDK rc and never fabricate a pixel.  This is a calibration marker, not
 * original UI/game acceptance.  The pack layout and all inputs above are unchanged.
 * v61: comment only, no ABI change.  The calibration fill now states the typed destination
 * layout of the BACK colour surface, SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR (0x00060000,
 * A8B8G8R8), instead of RAW32; v60's RAW32 request returned 0x805b0009 UNSUPPORTED on the
 * device and is not re-described as supported.  The colour word stays 0xFF00FF00 (opaque
 * green in that layout).  Every sceGxmTransferCopy stays RAW32 -- the 32-bit word view of the
 * same surface -- so the frames 0/60 readback words, the fill/copy rc handling, the
 * disable/pending state, the pre-publication timing, ownership, probe and uniform snapshots
 * are unchanged.  This is a correctly typed request, not proof that the device accepts it;
 * only the log and any readback can say.  The pack ABI above is unchanged.
 * v62: comment only, no ABI change.  The calibration build adds ONE Draw to the same full
 * scene: a 64x64 px cyan triangle in the top-left panel corner, drawn after the existing
 * gizmo and before EndScene through this project's own calibration_tri_{v,f}.cg (float4
 * POSITION passthrough in clip space, constant cyan fragment, no texture/matrix/uniform).
 * The original 55 Draws are all kept, so frames 0/60 report 56 submissions; that +1 is the
 * new control only, not original UI/game acceptance.  The triangle's vertices/indices live
 * at bytes 512..598 of the existing 12 KiB overlay block (no new allocation/mapping).  It is
 * additive: a failed program init or a non-disjoint computed overlay layout disables only
 * this control and never excludes the scene or its framebuffer store.  Teardown releases the
 * new FP/VP before the patcher and only clears a pointer on rc 0; a nonzero release rc keeps
 * the real pointer, the patcher and its host/UBUF/VUSSE/FUSSE blocks until process exit.
 * v63: comment only, no ABI change.  Every original-draw mvp/tint upload now resolves the
 * parameter's REAL container index through sceGxmProgramParameterGetContainerIndex()
 * (logged once on frames 0/60 with arraySize/type/resourceIndex).  container 0 keeps the
 * existing default-uniform-buffer sequence unchanged; a nonzero container writes the same
 * floats into this renderer's own slot in the appended tail of the UBUF block and binds it
 * with sceGxmSet{Vertex,Fragment}UniformBuffer, with both rcs logged and a nonzero rc
 * returning to the original call site's abort.  GS_UBUF_BYTES grows 0x4000 -> 0x5000: the
 * patcher keeps its old 16 KiB pool at the head and the appended 4 KiB page holds 14 vertex
 * (64 B) + 14 fragment (16 B) slots = 1120 B, so the ranges cannot overlap.  One extra
 * calibration Draw at panel centre (476,268) uses the ORIGINAL s_vp linked to the existing
 * constant-cyan calibration_tri_fs_gxp with identity mvp through the same helper; it
 * separates "original VP + uniform delivery works" from the uniform-free v62 control.
 * Frames 0/60 therefore report 57 submissions.  This is calibration only, not original
 * UI/game acceptance.  The pack layout and every ABI above are unchanged. */
GxmSceneStatus gxm_scene_show(const GxmScenePack *pack);

/* v56/v57: the last refusal recorded by gxm_scene_show(), cleared at its start.  The buffer
 * is static and read-only to the caller; it always returns a non-NULL honest fallback when
 * no colour CDRAM alloc/map, texture/layout/bounds/init or SetFrameBuf failure was recorded.
 * It survives teardown so res_screen_show() can render the real SDK rc.  It never reports
 * the ROMFS image state. */
const char *gxm_scene_last_failure(void);

#endif /* MHGU_GXM_SCENE_H */
