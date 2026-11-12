/* UBC3 scene probe: real Switch MOD geometry + original BC block bytes through GXM.
 *
 * See gxm_scene.h for the question this answers and the pack layout.  The setup below is
 * the sequence src/platform/vita/gxm_menu.c already proved on hardware (provider start,
 * borrow, our own uncached blocks, patcher, the two precompiled debug-ui GXP programs,
 * 960x544 render target), plus the two things a 3D scene needs: a real depth surface and
 * a depth-tested draw of indexed meshes.
 *
 * v41 adds three things on top of the v40 skeleton probe:
 *   * the picture is no longer upside down: the whole 3D content goes through ONE
 *     projection whose row 1 is negated (proj[5] *= -1).  The window transform maps
 *     NDC +y to the panel's BOTTOM row (y_win = 272 + 272*y_ndc, row 0 = top), so the v40
 *     scene and the v40 map were mirrored about the horizontal axis.  The meshes, the map
 *     and the bone lines all multiply this same viewproj.
 *   * a sky: the pack's third texture is drawn as a full-panel quad before every other
 *     3D draw, with depth test and depth write off.
 *   * an axis gizmo: three lines (X red, Y green, Z blue) in the top-right corner, rotated
 *     by the camera's view rotation only, drawn with the same program pair and a tint
 *     uniform per axis.
 *
 * v45 (aot diagnostic-v44) -- four device reports, one cause each, all verifiable in aot.log:
 *   * sky: the pack was capped at 8 sheets and the sky geometry sampled kiri/enkei masks, so
 *     sky02..sky09 were never packed.  The renderer's array is now GXM_SCENE_TEXTURE_COUNT
 *     (16) slots, the packer fills all of them, and every packed sheet prints its own line
 *     ("tex%u %s %ux%u %s bytes=%u").
 *   * bones: the hierarchy multiplied a WORLD-space pivot, so each level added the raw offset
 *     again.  Parent-relative pivots now, plus a t=0 self-check that every pose is the
 *     identity AND the posed vertices are bit-identical to the source mesh.
 *   * ground colour: nothing here guesses a colour.  The packer proves each sheet's format /
 *     byte count / offset and refuses the ones it cannot (see texture_self_check), the
 *     renderer refuses a texture_index outside the pack, and both say so in the log.
 *   * gizmo: the per-axis index values were absolute, so the Z draw read past the gizmo
 *     vertices and drew two coincident points -- a missing blue axis.  They are per-stream
 *     now, the layout is printed with a computed overlap verdict, and a blended black
 *     backdrop quad (its own SceGxmBlendInfo fragment program) sits behind the three lines.
 *
 * v43 turns the three remaining device reports into one change each:
 *   * bones: v42's Rx180 is GONE (gs_rx180, bones_model and their log lines are deleted).
 *     It rotated about the raw coordinate origin, and mesh0's raw bbox starts at [0,0,0],
 *     so a 180-degree turn about x sent the whole skeleton to y<0/z<0 -- upside down and
 *     under the model.  The pivots are now the packer's weighted-vertex centroids (all
 *     inside the raw mesh bbox, see scene_pack_pivot_*), and the bone lines multiply
 *     mesh0's model matrix exactly like the mesh: one chain, nothing in between.
 * v46 (aot diagnostic-v46) -- the four device reports of v44 traced back to the packer, not
 * to GXM, and all four are fixed at the source:
 *   * the TEX header DOES state width and height (one set bit per dimension at +0x08); v44
 *     derived a square edge from the trailing byte count, so 11 non-square sheets were refused
 *     -- m24a01d-iseki05 1024x512, 33,794 triangles, a third of the stage among them -- and
 *     their geometry sampled another sheet.  Now decoded and cross-checked against the mip
 *     table and the container size: 41/41 sheets are in the pack, 0 truncated.
 *   * the pixel payload starts after the mip table (+0x14 + 4*N), not at +0x18: v44 cut level 0
 *     28..40 bytes early, a half-block shift for every 1024-square sheet, i.e. garbled BC
 *     blocks over the whole image.  That is the texture garbage.
 *   * the stage keeps its decoded per-prim UVs (62 of 74) instead of the model-planar rewrite
 *     that v43 added when one sheet covered everything and threw the asset UVs away.
 *   * the axis gizmo: the backdrop uploaded the IDENTITY matrix into the vertex default
 *     uniform buffer and nothing put the gizmo matrix back, so the three lines were drawn from
 *     the middle of the panel at identity.  Re-uploaded now.
 *   * the log itself lied about floats: sceClibVsnprintf walks the va_list linearly and a
 *     double that comes first in the list is 8-byte aligned in front of a 4-byte hole.  Every
 *     float now goes through gs_fx() (integer formatting, char* on the va_list).
 *   * bones: an edge is drawn only when BOTH ends are pivots the packer measured; the 32
 *     inherited rows are duplicates and drew lines across the body (scene_pack_pivot_measured).
 * v47 (aot diagnostic-v47, packer-side) -- the UV stream is now chosen per vertex FORMAT by how
 *   well |delta uv| tracks |delta position| (uv_coherence); the stage's stride-24/f32 group uses
 *   f16 at +16 at median coherence 0.957 over 44 prims, against 0.18-0.25 for the runner-up
 *   readings, and all 74 stage prims keep their own decoded UV.  BC3 sheets whose colour is white
 *   and whose alpha carries the image (kumo01/kumo03: white_block_share 1.00, colour_min 255)
 *   are drawn blended, and the sky gradient is no longer skipped when a sky sheet exists.
 * v48 (aot diagnostic-v48) -- the bone lines were completely deformed, and it was the v44
 *   hierarchy, not the pivots: v44 composed T(p_local)*Rz*T(-p_local) and then evaluated the
 *   accumulated matrix at the ABSOLUTE pivot, so every level's offset entered twice and the
 *   error grew with depth.  Nodes now carry their own frame (pose_i = pose_parent *
 *   T(p_local) * Rz, posed pivot = the accumulated translation) and the skinning consumes
 *   S_i = pose_i * T(-pivot_i).  The same chain drives the bone lines and the weighted
 *   vertices, which is also why the body and the skeleton no longer point different ways: the
 *   v44 skinning dragged the 1468 vertices the pre-v53 decoder recognized along the doubled
 *   offsets while the lines
 *   followed a different reading of the same matrices.  Both forms are exact at angle 0, so the
 *   t=0 check has been rewritten to the invariants that actually matter: pose == T(pivot),
 *   S == identity, posed pivot == rest pivot, vertices bit-identical.
 *
 *   * stage UV: model-planar, (x_model+1)*tiles / (z_model+1)*tiles, so the single sheet
 *     repeats instead of being stretched once over the chunk.
 *   * sky: the pack no longer carries a sheet.  kiri is a fog/cloud mask (v42 proved its
 *     bytes exact and the panel was still a mosaic), so the renderer fills an 8x64
 *     U8U8U8U8 gradient on the CPU and draws it on the same full-panel quad.
 *
 * v42 turned each of the four device reports into a check with its own log line:
 *   * bones: mvp_bones = proj*view*Rx180*model0 -- the (x, -y, -z) the device asked for,
 *     applied after mesh0's model, with the mesh matrices untouched (gs_draw_bones).
 *   * stage: meshes[1..mesh_count-1] are EVERY MOD member of the stage arc, one mesh per
 *     member, sharing one model matrix; gs_stage_report() prints the merged totals and one
 *     ``stage segments:`` line per MOD (bbox centre and extent in that shared space).
 *   * stage UV: gs_stage_report() prints the packer's derived-UV share, and whether the
 *     packer kept the asset UVs or re-mapped them world-planar (tiles).
 *   * sky: gs_draw_sky() prints the sheet's format, real bytes and the width*height*bpp it
 *     should be, plus the offset alignment and the quad's uv/CLAMP facts.
 *
 * v53 (aot diagnostic-v53) -- the skin weights are the original asset f32 weights decoded
 *   from the complete FVF, with direct node rows and no u8 round before skinning.  The
 *   nearest-bone derived table is kept below only as recorded history; it is not reachable
 *   from the pad.  A missing or partial f32 table refuses the scene instead of filling holes
 *   with nearest-bone weights.
 *
 * v54 (aot diagnostic-v54) -- freezes the configuration the user accepted on the device, so
 *   it is active at boot with no switching.  weights = asset f32 direct rows (10512/10512
 *   on the accepted pack); pivots = pack->pivots, the own-vertex dominant centroids -- NOT
 *   the box-fitted chain and NOT an axis-sign variant (the old variant/signs values were
 *   inert in own-vertices mode); edges = measured-only (55 segments on the accepted pack).
 *   R1/L1 (variant), SQUARE (source), TRIANGLE (edge filter) and SELECT (weights) are gone.
 *   CROSS still freezes/resumes the procedural motion for the still comparison, the right
 *   stick orbits, L/R triggers zoom and L+R+START exits.  The user accepted the DEFORMATION
 *   fit, not a proof that these are the original game joints.
 *
 * Native integration (same v54 stamp, v56 texture/UI fix): actor indices are five
 * per-material batches over one dynamic skin stream; stage is the fixed m24d/a01 five-MOD
 * arc with SDL placement.  Every TEX level 0 is de-block-linearized offline and then
 * block-swizzled into GXM's native UBC order (tools/mhxx/tex_gxm.py); the runtime binds
 * each sheet from the already-mapped staged pack base with InitSwizzled only.  A sheet
 * without layout flag bit 3 is refused: no InitLinear retry and no white-tile substitution.
 * Scene sheets use REPEAT; the CPU gradient and the optional white gizmo utility keep
 * CLAMP.  Opaque draws never blend; BC3 white-alpha masks and BC1 3-colour cutouts are the
 * only blended passes.  Grass, items, effects, fog/lightmap and full material-alpha rules
 * remain unimplemented.
 *
 * v58 (aot diagnostic-v58) -- the LCD picture path only, no renderer input changes:
 *   * two physically contiguous CDRAM colour blocks (front/back), each with its own
 *     SceGxmColorSurface.  Only the back buffer is cleared/rendered; the published front is
 *     never memset again -- v57 rewrote the one buffer the panel was scanning.
 *   * every present is a real handoff: sceGxmFinish, SetFrameBuf(back, NEXTFRAME),
 *     sceDisplayWaitSetFrameBuf, then GetFrameBuf(IMMEDIATE) must report the requested base
 *     before that buffer becomes the front and the other one becomes the back.  One extra
 *     vblank wait + re-query is the only retry; a second mismatch refuses the scene locally
 *     (no fabricated rc) instead of clearing a buffer that may still be scanned.
 *   * a bounded, read-only GPU probe on frames 0 and 60: a 32x32 RAW32 diagnostic block
 *     receives nine 8x8 windows of the drawn back buffer through sceGxmTransferCopy and the
 *     counts are read from that uncached block, never from the CDRAM alias.
 * Blackout at teardown is requested with SetFrameBuf(NULL, NEXTFRAME) and the returned rc is
 * logged; that is the SDK's documented "output is blacked out", not a proof that the panel
 * stopped reading the old varange.  Initialization requests no blackout.
 *
 * v59 (aot diagnostic-v59) -- explicit GPU input visibility and submission accounting:
 *   * the four context ring blocks (VDM, VERTEX, FRAGMENT, USSE) are requested as
 *     USER_RW_UNCACHE at their existing sizes, attributes and init flags; HOST remains
 *     USER_RW.  This states the cache visibility contract; it does not claim the SDK's old
 *     default was wrong, and it is not a claim that the SDK never flushes internally.
 *   * revert unproven state overrides from the paused previous revision: no stencil func/ref,
 *     viewport-enable or region-clip setter after BeginScene, no colour SetClip/post-set
 *     guard, no explicit opaque blend, and no startup display blackout.  This is a revert,
 *     not a claim that those overrides were proved harmful or the unique root.
 *   * the opaque fragment program passes NULL (the SDK/v57 default blend) and keeps the real
 *     creation rc check; s_fp_bg keeps its explicit alpha blend unchanged.
 *   * each colour surface's clip and enabled state are logged read-only at init; the default
 *     clip is not treated as a refusal (no SDK call here returns an rc).
 *   * the packaged VS/FS pass sceGxmProgramCheck before register; a nonzero rc is a refusal
 *     carrying the real code.  After program creation the patcher's USSE block CPU base, map
 *     offset and allocated byte counts are logged to close the address.
 *   * frames 0/60 print one bounded submission line from the same wrapper every actual
 *     sceGxmDraw call goes through: total/success/index count, sky call count and addresses,
 *     and the last real rc.  The pixel probe remains separate and optional.
 *
 * v60 (aot diagnostic-v60) -- calibration only, no renderer input change:
 *   * after EndScene succeeds and sceGxmFinish returns, every frame asks the GPU transfer
 *     engine to fill a fixed 32x32 0xFF00FF00 RAW32 block at x=896,y=0 of the current BACK
 *     colour block, before that buffer is first published.  This is a visible calibration
 *     marker, not original UI/game acceptance and not a claim that the black screen is fixed.
 *   * frames 0/60 copy that block into the existing 4 KiB probe block after a CPU sentinel and
 *     read the uncached mapping back; counts/hash are printed, never fed into the picture.
 *     A fill error disables only later fills; a transfer-finish error stops the frame before
 *     publication and leaves the existing pending/retain path to keep the blocks.
 *   * gs_draw_sky also snapshots the 16+4 uploaded default-uniform words and the raw program
 *     default-uniform-buffer sizes on frames 0/60; nothing about the upload changes.
 *
 * v61 (aot diagnostic-v61) -- calibration request typing only, no renderer input change:
 *   * v60 asked the transfer engine to fill with SCE_GXM_TRANSFER_FORMAT_RAW32 and the device
 *     returned 0x805b0009 (SCE_GXM_ERROR_UNSUPPORTED) for that request; no green was observed.
 *     That rc is kept as a failed RAW32 request, not retroactively reported as support.
 *   * the only behavioural change: gs_calibration_pre_present() now passes
 *     SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR (0x00060000) to sceGxmTransferFill, i.e. the typed
 *     layout of the BACK colour surface created with SCE_GXM_COLOR_FORMAT_A8B8G8R8.  The
 *     colour word stays 0xFF00FF00, which in A8B8G8R8 is opaque green.
 *   * every sceGxmTransferCopy stays RAW32 unchanged (a plain 32-bit word view of that
 *     surface), so the frames 0/60 readback, its compares and its counts are the same words.
 *     The fill/finish error handling, disable flags, pending state, pre-publication timing,
 *     ownership, pixel probe and uniform snapshots are unchanged.
 *   * the fill log prints the requested format, not a driver-read one: this revision is a
 *     correctly typed request, not a claim that the device accepts the fill.
 *
 * v62 (aot diagnostic-v62) -- Scene62 minimal 3D calibration control only, no renderer input
 * change:
 *   * one extra Draw in the SAME full scene, after the gizmo and before EndScene: a 64x64 px
 *     cyan triangle in the top-left panel corner, vertex program float4 POSITION passthrough
 *     (clip-space vertices, uv0 unused), fragment program constant cyan (0,1,1,1), no
 *     texture, no matrix, no uniform.  The pair is this project's own
 *     calibration_tri_{v,f}.cg, compiled offline into calibration_tri_gxp.h.
 *   * the 55 existing Draws (1 sky + 5 actor batches + 43 stage meshes + 2 bone passes + 4
 *     gizmo) are unchanged; frames 0/60 therefore report 56 submissions.  That +1 is the new
 *     control only and is not game/UI acceptance.
 *   * the triangle lives in bytes 512..598 of the existing 12 KiB overlay block (TRI_VERT=512,
 *     TRI_INDEX=592; no new kernel allocation or mapping).  gs_overlay_layout computes the
 *     disjointness of every range including these two.  A failed program init or a
 *     non-disjoint layout disables only this control: no original shader is replaced and the
 *     scene keeps drawing/publishing.  Teardown releases the new programs strictly: only a 0
 *     rc clears the pointer; a nonzero rc keeps the real pointer, the patcher and its
 *     host/UBUF/VUSSE/FUSSE blocks until process exit.
 *
 * v63 (aot diagnostic-v63) -- original-draw uniform delivery, resolved not assumed, plus one
 * discriminating control:
 *   * the 55 original Draws keep their order/count and their programs.  Every mvp/tint
 *     upload now goes through one helper that reads the parameter's REAL container with
 *     sceGxmProgramParameterGetContainerIndex() (arraySize/type/resourceIndex logged once on
 *     frames 0/60).  container 0 keeps the v62 default-uniform-buffer sequence unchanged
 *     (Reserve -> SetUniformDataF -> SetDefault); a nonzero container writes the same floats
 *     into this renderer's own UB slot (appended tail of GS_IDX_UBUF) and binds it with
 *     sceGxmSet{Vertex,Fragment}UniformBuffer at that container.  Both rcs are recorded and a
 *     nonzero rc returns to the original call site, which keeps its abort -- no Draw is
 *     silently issued without its uniforms.
 *   * GS_UBUF_BYTES grows from 0x4000 to 0x5000: the patcher keeps exactly its old 16 KiB
 *     pool at the head (pp.bufferMemSize = 0x4000) and the appended 4 KiB page holds 14
 *     vertex slots (64 B) + 14 fragment slots (16 B) = 1120 B from offset 0x4000.  The
 *     ranges cannot overlap: the tail starts where the patcher pool ends; the runtime log
 *     prints sceGxmShaderPatcherGetBufferMemAllocated() and a computed disjointness verdict.
 *   * one additional Draw: a 64px cyan triangle centred on panel (476,268) using the
 *     ORIGINAL s_vp (debug_ui_vs_gxp) linked to the existing constant-cyan
 *     calibration_tri_fs_gxp, with identity mvp through the same helper.  It shows whether
 *     the original vertex program + its uniform delivery works independently of the
 *     uniform-free v62 control.  Failure disables only this control.  Vertices/indices use
 *     the free overlay bytes 608..680 / 688..694; the computed layout check includes them.
 *   * frames 0/60 therefore report 57 submissions (55 original + 2 calibration controls).
 *     CALIBRATION ONLY, not original UI/game acceptance.
 */
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "calibration_tri_gxp.h"
#include "debug_ui_gxp.h"
#include "gxm_scene.h"
#include "native_gxm.h"
#include "render_config.h"

#define GS_W 960u
#define GS_H 544u
#define GS_FB_BYTES (GS_W * GS_H * 4u)
/* v57: LCD scanout needs one physically contiguous varange, so the colour block alone is
 * CDRAM (0x09408060) instead of USER_MAIN_NC_RW (0x0C208060).  The rendered payload stays
 * GS_FB_BYTES; CDRAM allocates at 256 KiB granularity, so only the block is rounded to
 * 0x200000 and GsBlk.bytes records that real allocation size for map/teardown. */
#define GS_COLOR_MEM_TYPE SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW
#define GS_COLOR_ALLOC_BYTES ((GS_FB_BYTES + 0x3FFFFu) & ~0x3FFFFu)
/* v58: two colour blocks (front and back), each one real CDRAM allocation of that size.  Only
 * the back buffer is cleared/rendered; the front is whatever the display was handed last. */
#define GS_COLOR_COUNT 2u
/* v58 probe: a separate 32x32 RAW32 linear block (4096 B) written only by the GPU transfer
 * engine and read back through its own uncached CPU mapping. */
#define GS_PROBE_BYTES 4096u
#define GS_PROBE_W 32u
#define GS_PROBE_H 32u
#define GS_PROBE_WINDOW 8u
#define GS_PROBE_DST_STRIDE (GS_PROBE_W * 4u)
/* v58: app-local stop code for a latch refusal where no SDK call returned nonzero.  Positive,
 * so it cannot be confused with a (negative) SceGxmErrorCode or with success (0). */
#define GS_FRAME_LOCAL_REFUSAL 1
#define GS_DEPTH_W ((GS_W + SCE_GXM_TILE_SIZEX - 1u) & ~(SCE_GXM_TILE_SIZEX - 1u))
#define GS_DEPTH_H ((GS_H + SCE_GXM_TILE_SIZEY - 1u) & ~(SCE_GXM_TILE_SIZEY - 1u))
#define GS_DEPTH_BYTES (GS_DEPTH_W * GS_DEPTH_H * 4u) /* S8D24: 4 bytes per pixel */
/* v63: the patcher keeps its old 0x4000 pool at the block head; the appended 4 KiB page
 * holds this renderer's own non-default uniform slots.  14 vertex containers x 64 B (the
 * real s_vp defaultUniformBufferSize) plus 14 fragment containers x 16 B (the real s_fp
 * defaultUniformBufferSize) = 1120 B used of the 4096 B page.  The slot region starts at
 * GS_UBUF_PATCHER_BYTES exactly where the patcher pool ends, so the two ranges cannot
 * overlap; pp.bufferMemSize stays 0x4000 and the runtime check repeats that boundary. */
#define GS_UBUF_PATCHER_BYTES 0x4000u
#define GS_UBUF_VERT_SLOT_BYTES 64u
#define GS_UBUF_FRAG_SLOT_BYTES 16u
#define GS_UBUF_UNIFORM_SLOTS \
    (SCE_GXM_MAX_UNIFORM_BUFFERS * (GS_UBUF_VERT_SLOT_BYTES + GS_UBUF_FRAG_SLOT_BYTES))
#define GS_UBUF_UNIFORM_BYTES 0x1000u
#define GS_UBUF_BYTES (GS_UBUF_PATCHER_BYTES + GS_UBUF_UNIFORM_BYTES)
#define GS_UBUF_VERT_SLOT_OFF GS_UBUF_PATCHER_BYTES
#define GS_UBUF_FRAG_SLOT_OFF \
    (GS_UBUF_PATCHER_BYTES + SCE_GXM_MAX_UNIFORM_BUFFERS * GS_UBUF_VERT_SLOT_BYTES)
#define GS_UNIFORM_NO_ID 0xFFFFFFFFu
#define GS_USSE_BYTES 0x10000u
#define GS_HOST_BYTES 0x10000u
/* The playable-core bbox (pack->stage_playable_bbox) sets the default orbit radius; L/R
 * triggers zoom inside this range so the dragon can be inspected up close. */
#define GS_ORBIT_RADIUS_MIN 0.08f
#define GS_ORBIT_RADIUS_MAX 4.00f
#define GS_ZOOM_STEP 0.88f
#define GS_VERTEX_BYTES 24u
#define GS_MAX_NODES 56u
/* v53: all 10,512 mesh0 vertices carry the original asset f32 weights (69 prims across 12
 * FVFs).  v54 fixes the asset path: it is the only runnable skinning source, and a missing or
 * partial f32 table refuses the scene.  The derived nearest-two-bone table is retained below
 * as recorded, non-selectable history; it is never mixed into an asset row and no pad edge
 * can choose it.  Every skin matrix is the identity at t=0, so skinning cannot distort the
 * rest pose. */
#define GS_MAX_SKIN_VERTICES 12288u
#define GS_WEIGHTS_ASSET 0u
#define GS_WEIGHTS_DERIVED 1u
#define GS_MAX_MESHES 64u                   /* v46: 1 monster + up to 63 (chunk, sheet) meshes
                                             * = the packer's STAGE_MOD_COUNT_MAX + 1 */
/* Two nodes whose pivots are the SAME point produce a zero-length segment: that is what an
 * inherited pivot is.  Below this squared length (raw mesh units) an edge is not drawn. */
#define GS_BONE_MIN_LEN2 1e-4f
#define GS_BONE_VERTICES (GS_MAX_NODES * 2u)  /* one segment per non-root node */
#define GS_BONE_BYTES (GS_BONE_VERTICES * GS_VERTEX_BYTES)
#define GS_NODES_PARENT 255u                  /* scene_pack_node_parent root marker */
#define GS_ANIM_RATE (1.0f / 60.0f)           /* t advances one frame per presented frame */
#define GS_PITCH_MIN 0.05f
#define GS_PITCH_MAX 1.45f
#define GS_BG 0x1Eu

/* v41 overlay: one CPU-written block holding the sky quad, the gizmo lines and an 8x8 white
 * RGBA8 utility tile.  Everything in it is static after init, so one small block serves all
 * three.  The tile sits on a 4096-byte offset like every pack texture, so its GXM alignment
 * cannot depend on a guess.  v56: the utility is RGBA8 linear (256 B, 4096..4352) and is
 * only for the optional gizmo; it is never an asset-texture substitute. */
#define GS_OVERLAY_BYTES 0x3000u
#define GS_SKY_VERTICES 6u                    /* the quad as two triangles (u16 indexed) */
#define GS_GIZMO_VERTICES 6u                  /* three lines, two vertices each */
#define GS_GIZMO_AXES 3u
#define GS_WHITE_TEX_EDGE 8u
#define GS_WHITE_TEX_BYTES 256u               /* 8x8 RGBA8: 64 texels x 4 B */
#define GS_OVL_SKY_VERT 0u
#define GS_OVL_SKY_INDEX (GS_OVL_SKY_VERT + GS_SKY_VERTICES * GS_VERTEX_BYTES)
#define GS_OVL_GIZMO_VERT 192u
#define GS_OVL_GIZMO_INDEX (GS_OVL_GIZMO_VERT + GS_GIZMO_VERTICES * GS_VERTEX_BYTES)
/* v45 gizmo backdrop: a four-vertex quad (two triangles) covering the gizmo box, drawn before
 * the three axis lines with a blended black fragment program.  It sits in the hole between the
 * gizmo index list (ends 348) and the white tile (4096), so nothing in the block moves and no
 * range can be read through another one.  See gs_overlay_layout_check(). */
#define GS_OVL_GIZMO_BG_VERT 384u
#define GS_OVL_GIZMO_BG_VERTS 4u
#define GS_OVL_GIZMO_BG_INDEX (GS_OVL_GIZMO_BG_VERT + GS_OVL_GIZMO_BG_VERTS * GS_VERTEX_BYTES)
#define GS_OVL_GIZMO_BG_INDICES 6u
#define GS_GIZMO_BG_ALPHA 0.55f
/* v62 Scene62 calibration triangle: three 24-byte vertices at 512..584 and three u16
 * indices at 592..598, in the free hole between the gizmo backdrop (ends 492) and the white
 * tile (4096).  It stays inside the existing 12 KiB overlay block, so there is no new kernel
 * allocation and no extra mapping. */
#define GS_OVL_TRI_VERT 512u
#define GS_OVL_TRI_VERTICES 3u
#define GS_OVL_TRI_INDEX 592u
#define GS_OVL_TRI_INDICES 3u
/* v63 centre control: three 24-byte vertices at 608..680 and three u16 indices at 688..694,
 * in the free hole between the v62 triangle (ends 598) and the white tile (4096). */
#define GS_OVL_TRI_MVP_VERT 608u
#define GS_OVL_TRI_MVP_VERTICES 3u
#define GS_OVL_TRI_MVP_INDEX 688u
#define GS_OVL_TRI_MVP_INDICES 3u
#define GS_OVL_WHITE_TEX 4096u                /* same 4096-byte alignment as the pack textures */
/* v43 sky: an 8x64 U8U8U8U8 gradient written by the CPU, 4096-aligned like every other
 * texture data pointer.  Two texels wide enough to be a real texture, 64 rows so the
 * gradient has no visible banding at 544 lines, and the sampler is CLAMP/linear. */
#define GS_SKY_GRAD_W 8u
#define GS_SKY_GRAD_H 64u
#define GS_SKY_GRAD_BYTES (GS_SKY_GRAD_W * GS_SKY_GRAD_H * 4u)
#define GS_OVL_SKY_GRAD 8192u
#define GS_SKY_TOP_R 30u
#define GS_SKY_TOP_G 50u
#define GS_SKY_TOP_B 90u
#define GS_SKY_HORIZON_R 150u
#define GS_SKY_HORIZON_G 190u
#define GS_SKY_HORIZON_B 230u
/* The gizmo box, in panel pixels: x to the right, y down from the panel's top edge.  These
 * are fixed panel coordinates, not scene coordinates: the camera position never moves it. */
#define GS_GIZMO_X0 880.0f
#define GS_GIZMO_X1 940.0f
#define GS_GIZMO_Y0 12.0f
#define GS_GIZMO_Y1 72.0f

extern void mhgu_aot_log_line(const char *line);

/* v56: one honest, read-only failure record for the on-screen diagnostic.  The screen has
 * room for a few rendered lines, so the SDK code comes FIRST and the texture name/stage
 * after it; the full record is always in aot.log.  Cleared at the start of every show and
 * filled only by a real refusal (colour CDRAM alloc/map rc, InitSwizzled/filter/address rc,
 * layout flag, bounds, SetFrameBuf) -- never by an asset substitute and never with a
 * fabricated code. */
#define GS_FAIL_DETAIL_MAX 128u
static char s_fail_detail[GS_FAIL_DETAIL_MAX];

static void gs_fail_clear(void) {
    s_fail_detail[0] = '\0';
}

static void gs_fail_setf(const char *fmt, ...) {
    va_list ap;

    va_start(ap, fmt);
    (void)sceClibVsnprintf(s_fail_detail, sizeof s_fail_detail, fmt, ap);
    va_end(ap);
    s_fail_detail[sizeof s_fail_detail - 1u] = '\0';
}

static void gs_fail_texture(unsigned int index, const char *name, const char *stage, int rc) {
    gs_fail_setf("rc=0x%08x tex%u %s %s", (unsigned)rc, index,
                 name != NULL ? name : "(unnamed)", stage);
}

const char *gxm_scene_last_failure(void) {
    return s_fail_detail[0] != '\0' ? s_fail_detail
                                   : "scene failed; see ux0:/data/mhxx/aot.log";
}

/* sceClibVsnprintf walks the va_list linearly, but AAPCS puts a double that comes FIRST in the
 * variadic list into an 8-byte-aligned slot and leaves a 4-byte hole in front of it.  From that
 * conversion on, every one reads the wrong word.  v44 has both cases on the device log:
 * `gizmo bg: alpha=%.2f rc=0x%x` printed alpha=-0.00 and rc=0x3fe19999 -- the HIGH WORD of the
 * double 0.55, while the very next line proves rc was 0 -- and `orbit target %.3f %.3f %.3f
 * radius=%s` printed three zeros and radius=(null) for a literal "1.10".  A leading non-double
 * keeps the walk aligned (the frame log's `%u` before its three `%f` is why those values came
 * out right), but a number we cannot trust is worse than no number, so every float in this
 * file now goes through gs_fx(): integer arithmetic, and a char* on the va_list.
 *
 * Three decimals, four live slots (a line carries at most three values), nan/inf named, and no
 * libc formatting anywhere in the path. */
static char *gs_put_ull(char *p, unsigned long long v)
{
    char tmp[24];
    unsigned int n = 0u;

    do {
        tmp[n++] = (char)('0' + (int)(v % 10ull));
        v /= 10ull;
    } while (v != 0ull);
    while (n != 0u) {
        *p++ = tmp[--n];
    }
    return p;
}

static const char *gs_fx(double v)
{
    /* 8 slots: a log line that formats more than the ring size aliases its own arguments
     * (the pivot bbox line formats six, and with four slots x printed z's value).
     * gs_fx() is the float formatter for every scene log line -- see the note above. */
    static char slot[8][24];
    static unsigned int next;
    char *out = slot[next];
    char *p = out;
    unsigned long long scaled;
    int neg = 0;

    next = (next + 1u) & 7u;
    if (!(v == v)) {
        out[0] = 'n'; out[1] = 'a'; out[2] = 'n'; out[3] = '\0';
        return out;
    }
    if (v > 9.0e8) {
        out[0] = '>'; out[1] = '9'; out[2] = 'e'; out[3] = '8'; out[4] = '\0';
        return out;
    }
    if (v < -9.0e8) {
        out[0] = '<'; out[1] = '-'; out[2] = '9'; out[3] = 'e'; out[4] = '\0';
        return out;
    }
    if (v < 0.0) {
        neg = 1;
        v = -v;
    }
    scaled = (unsigned long long)(v * 1000.0 + 0.5);
    if (neg) {
        *p++ = '-';
    }
    p = gs_put_ull(p, scaled / 1000ull);
    *p++ = '.';
    scaled %= 1000ull;
    *p++ = (char)('0' + (int)(scaled / 100ull));
    *p++ = (char)('0' + (int)((scaled / 10ull) % 10ull));
    *p++ = (char)('0' + (int)(scaled % 10ull));
    *p = '\0';
    return out;
}

static void gs_log(const char *fmt, ...) {
    char line[192];
    va_list ap;
    size_t n;

    va_start(ap, fmt);
    (void)sceClibVsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    line[sizeof line - 1] = '\0';
    for (n = 0; n < sizeof line && line[n] != '\0'; n++) {
    }
    sceClibPrintf("%.*s\n", (int)n, line);
    if (n + 1u < sizeof line && line[n] != '\n') {
        line[n] = '\n';
        line[n + 1u] = '\0';
    }
    mhgu_aot_log_line(line);
}

typedef enum {
    GS_BLK_NONE = 0,
    GS_BLK_PLAIN,
    GS_BLK_GXM,
    GS_BLK_VUSSE,
    GS_BLK_FUSSE
} GsBlkKind;

typedef struct GsBlk {
    SceUID uid;
    void *base;
    SceSize bytes;
    GsBlkKind kind;
    bool acquired;
    unsigned int usse_offset;
} GsBlk;

enum {
    GS_IDX_COLOR0 = 0,   /* v58: front/back CDRAM colour, one surface each */
    GS_IDX_COLOR1,
    GS_IDX_DEPTH,
    GS_IDX_PACK,
    GS_IDX_SKIN,   /* dynamic mesh0 vertices posed on the CPU every frame */
    GS_IDX_BONES,  /* dynamic bone-line vertices + their u16 index list */
    GS_IDX_OVERLAY, /* v41 sky quad + gizmo lines + 8x8 RGBA8 utility tile (written once) */
    GS_IDX_UBUF,
    GS_IDX_VUSSE,
    GS_IDX_FUSSE,
    GS_IDX_HOST,
    GS_IDX_PROBE,   /* v58: 32x32 RAW32 GPU-written diagnostic block; optional */
    GS_IDX_COUNT
};

static GsBlk s_blks[GS_IDX_COUNT];
static bool s_borrowed;
static SceGxmContext *s_ctx;
static SceGxmShaderPatcher *s_patcher;
static SceGxmVertexProgram *s_vp;
static SceGxmFragmentProgram *s_fp;
/* v45: the same fragment program patched a second time WITH blend state (SRC_ALPHA /
 * ONE_MINUS_SRC_ALPHA), used only by the gizmo backdrop quad.  GXM takes blending from the
 * patched fragment program, so a translucent draw needs its own program object; the scene
 * keeps the unblended s_fp. */
static SceGxmFragmentProgram *s_fp_bg;
/* v62: the Scene62 calibration control's own programs.  s_tri_ready is true only after both
 * creations returned 0; s_tri_overlay_ok is the computed overlay-layout verdict.  Neither is
 * a substitute for the scene programs above. */
static SceGxmVertexProgram *s_tri_vp;
static SceGxmFragmentProgram *s_tri_fp;
static bool s_tri_ready;
static bool s_tri_overlay_ok;
/* v63: the discriminating control's fragment program is the existing constant-cyan
 * calibration_tri_fs_gxp linked to the ORIGINAL s_vp program; it never replaces s_vp/s_fp.
 * s_tri_mvp_ready is true only after that creation returned 0 and the computed overlay
 * layout is clean, so a failure disables only this one control. */
static SceGxmFragmentProgram *s_tri_mvp_fp;
static bool s_tri_mvp_ready;
static SceGxmRenderTarget *s_rt;
/* v58: one surface per colour block.  s_back_idx is the ONLY buffer that is cleared and
 * rendered into; s_front_idx is the buffer the last confirmed handoff published. */
static SceGxmColorSurface s_color[GS_COLOR_COUNT];
static unsigned int s_back_idx;
static unsigned int s_front_idx;
static bool s_front_valid;
static bool s_display_published;   /* a SetFrameBuf(NEXTFRAME) with our base returned 0 */
static bool s_probe_ready;         /* diagnostic block allocated/mapped: optional */
static bool s_probe_transfer_pending; /* v58: copies submitted, TransferFinish has not returned 0 */
/* v60: calibration marker state.  A nonzero fill disables later fills (the world continues);
 * a failed copy readback disables only that readback.  Neither flag ever fabricates pixels. */
static bool s_calib_fill_enabled;
static bool s_calib_copy_enabled;
/* v59: bounded per-frame submission counters.  Only gs_draw_submit() updates them, and it
 * wraps every real sceGxmDraw call; these are not mesh/buffer-print counts. */
static unsigned int s_draw_attempted;
static unsigned int s_draw_succeeded;
static unsigned int s_draw_indices;
static int s_draw_last_rc;
static unsigned int s_sky_draw_calls;
static unsigned int s_sky_vert_addr;
static unsigned int s_sky_index_addr;
static unsigned int s_sky_index_count;
static unsigned int s_frame_index;
static SceGxmDepthStencilSurface s_depth;
static const SceGxmProgramParameter *s_mvp_param;
static const SceGxmProgramParameter *s_tint_param;
static unsigned int s_mvp_comp;
static unsigned int s_tint_comp;
static const float gs_white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
/* Bright tint for the skeleton lines: the same textured program samples the monster sheet at
 * uv (0.5, 0.5), and a 3x tint keeps the line readable whatever colour that texel is. */
static const float gs_bone_tint[4] = {3.0f, 3.0f, 3.0f, 1.0f};
static float s_node_pose[GS_MAX_NODES][16];
/* v48: the skinning matrix S_i = pose_i * T(-pivot_i).  pose_i maps the node's own frame to
 * mesh space, but the pack's vertices are already in mesh space, so skinning has to undo the
 * rest position first; without that every node drags its whole pivot into the vertex. */
static float s_node_skin[GS_MAX_NODES][16];
static float s_node_pos[GS_MAX_NODES][3];
static unsigned char s_node_depth[GS_MAX_NODES];
static bool s_skin_ready;
static bool s_skin_bad_node_logged;
static unsigned int s_skin_nodes;
static unsigned int s_bone_segments;
static unsigned int s_bone_skipped;
static float s_bone_sway_max;        /* raw-space distance a measured pivot moved this frame */
static unsigned int s_anim_frames;
static bool s_ctrl_fail_logged;
static bool s_stick_first;
static bool s_proj_y_flipped;      /* v41: proj row 1 negated before anything is drawn */
static bool s_bones_share_logged;
static bool s_sky_logged;
/* v45: one "mesh%u tex=%u (name)" line per mesh, printed the first frame only, so the
 * readout says which sheet every mesh samples without flooding aot.log. */
static bool s_mesh_tex_logged[GS_MAX_MESHES];
static bool s_gizmo_logged;
static bool s_overlay_layout_logged;
/* v63: the parameter's real container index is read on every draw; the real values and
 * their arraySize/type/resourceIndex are printed once on frame 0 and once on frame 60. */
static bool s_uniform_container_f0_logged;
static bool s_uniform_container_f60_logged;
/* v43: there is no bone-only rotation.  v42's Rx180 turned the skeleton about the raw
 * origin instead of about anything on the model, and mesh0's raw bbox starts at [0,0,0], so
 * it moved the whole skeleton to y<0/z<0.  The bone lines now multiply mesh0's model matrix
 * (see gs_draw_bones): the fixed pivots are what puts them in the body. */
static bool s_stage_logged;
static SceGxmTexture s_white_tex;  /* 8x8 RGBA8 utility: lets the tint be the colour */
static bool s_white_tex_ready;     /* false only if GXM refused the tile: gizmo is skipped */
static SceGxmTexture s_sky_tex;    /* v43: 8x64 U8U8U8U8, filled by the CPU */
static bool s_sky_tex_ready;       /* false only if GXM refused the gradient */
static const float gs_identity[16] = {1.0f, 0.0f, 0.0f, 0.0f,
                                      0.0f, 1.0f, 0.0f, 0.0f,
                                      0.0f, 0.0f, 1.0f, 0.0f,
                                      0.0f, 0.0f, 0.0f, 1.0f};

/* The provider requires a real callback; this one only marks the queue as drained. */
static void gs_display_queue_cb(const void *cb_data) {
    (void)cb_data;
}

typedef struct GsHostAlloc {
    unsigned char *base;
    size_t size;
    size_t used;
} GsHostAlloc;

static GsHostAlloc s_host_alloc;

static void *gs_host_alloc(void *user, SceSize size) {
    GsHostAlloc *a = (GsHostAlloc *)user;
    size_t aligned = (a->used + 15u) & ~(size_t)15u;

    if (a->base == NULL || aligned + size > a->size) {
        return NULL;
    }
    a->used = aligned + size;
    return a->base + aligned;
}

static void gs_host_free(void *user, void *mem) {
    (void)user;
    (void)mem;
}

static bool gs_blk_alloc(GsBlk *b, const char *name, SceSize bytes, GsBlkKind kind) {
    SceUID uid;

    uid = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, bytes, NULL);
    if (uid < 0) {
        gs_log("[gxm-scene] alloc %s failed rc=0x%x", name, (unsigned)uid);
        return false;
    }
    if (sceKernelGetMemBlockBase(uid, &b->base) != 0 || b->base == NULL) {
        gs_log("[gxm-scene] getbase %s failed", name);
        (void)sceKernelFreeMemBlock(uid);
        return false;
    }
    b->uid = uid;
    b->bytes = bytes;
    b->kind = kind;
    b->acquired = true;
    return true;
}

/* v57/v58: one CDRAM colour block (v58 calls this twice, front and back).  LCD scanout
 * rejects a main-memory varange that is not physically continuous (device rc=0x80024003), so
 * this allocation has no USER_RW_UNCACHE fallback: it rounds the payload to CDRAM's 256 KiB
 * granularity and records the real allocation size in GsBlk.bytes (every map/unmap/free). */
static bool gs_blk_alloc_color(GsBlk *b, const char *name) {
    SceKernelAllocMemBlockOpt opt;
    const SceSize want = (SceSize)GS_COLOR_ALLOC_BYTES;
    SceUID uid;
    int rc;

    memset(&opt, 0, sizeof opt);
    opt.size = (SceSize)sizeof opt;
    uid = sceKernelAllocMemBlock(name, GS_COLOR_MEM_TYPE, want, &opt);
    if (uid < 0) {
        gs_log("[gxm-scene] colour alloc failed type=0x%08x request=%u payload=%u rc=0x%x",
               (unsigned)GS_COLOR_MEM_TYPE, (unsigned)want, (unsigned)GS_FB_BYTES,
               (unsigned)uid);
        gs_fail_setf("rc=0x%08x colour CDRAM alloc type=0x%08x bytes=%u", (unsigned)uid,
                     (unsigned)GS_COLOR_MEM_TYPE, (unsigned)want);
        return false;
    }
    rc = sceKernelGetMemBlockBase(uid, &b->base);
    if (rc != 0 || b->base == NULL) {
        if (rc != 0) {
            gs_log("[gxm-scene] colour getbase failed type=0x%08x rc=0x%x",
                   (unsigned)GS_COLOR_MEM_TYPE, (unsigned)rc);
            gs_fail_setf("rc=0x%08x colour getbase type=0x%08x", (unsigned)rc,
                         (unsigned)GS_COLOR_MEM_TYPE);
        } else {
            gs_log("[gxm-scene] colour getbase returned base=NULL with rc=0");
            gs_fail_setf("colour base=NULL; local guard after getbase rc=0 (no SDK code)");
        }
        (void)sceKernelFreeMemBlock(uid);
        return false;
    }
    b->uid = uid;
    b->bytes = want;
    b->kind = GS_BLK_NONE;
    b->acquired = true;
    gs_log("[gxm-scene] colour: payload=%u alloc=%u type=0x%08x base=%08x pitch=%u %ux%u",
           (unsigned)GS_FB_BYTES, (unsigned)b->bytes, (unsigned)GS_COLOR_MEM_TYPE,
           (unsigned)(uintptr_t)b->base, (unsigned)GS_W, (unsigned)GS_W, (unsigned)GS_H);
    return true;
}

static bool gs_blk_map_color(GsBlk *b) {
    int rc = sceGxmMapMemory(b->base, b->bytes,
                             (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                                       SCE_GXM_MEMORY_ATTRIB_WRITE));

    if (rc != 0) {
        gs_log("[gxm-scene] map colour failed type=0x%08x bytes=%u base=%08x rc=0x%x",
               (unsigned)GS_COLOR_MEM_TYPE, (unsigned)b->bytes,
               (unsigned)(uintptr_t)b->base, (unsigned)rc);
        gs_fail_setf("rc=0x%08x map colour type=0x%08x bytes=%u", (unsigned)rc,
                     (unsigned)GS_COLOR_MEM_TYPE, (unsigned)b->bytes);
        return false;
    }
    b->kind = GS_BLK_GXM;
    return true;
}

static bool gs_blk_map(GsBlk *b, const char *label, SceGxmMemoryAttribFlags attrib) {
    int rc = sceGxmMapMemory(b->base, b->bytes, attrib);

    if (rc != 0) {
        gs_log("[gxm-scene] %s failed rc=0x%x", label, (unsigned)rc);
        return false;
    }
    b->kind = GS_BLK_GXM;
    return true;
}

static bool gs_blk_map_usse(GsBlk *b, bool vertex_stage, const char *label) {
    int rc = vertex_stage ? sceGxmMapVertexUsseMemory(b->base, b->bytes, &b->usse_offset)
                          : sceGxmMapFragmentUsseMemory(b->base, b->bytes, &b->usse_offset);

    if (rc != 0) {
        gs_log("[gxm-scene] %s failed rc=0x%x", label, (unsigned)rc);
        return false;
    }
    b->kind = vertex_stage ? GS_BLK_VUSSE : GS_BLK_FUSSE;
    return true;
}

/* ---- 4x4 row-major matrix math (clip = M * [x y z 1]) -------------------------------- */

static void gs_mat_mul(float out[16], const float a[16], const float b[16]) {
    float r[16];
    unsigned int i;
    unsigned int j;

    for (i = 0u; i < 4u; i++) {
        for (j = 0u; j < 4u; j++) {
            r[i * 4u + j] = a[i * 4u + 0u] * b[0u * 4u + j] + a[i * 4u + 1u] * b[1u * 4u + j] +
                            a[i * 4u + 2u] * b[2u * 4u + j] + a[i * 4u + 3u] * b[3u * 4u + j];
        }
    }
    for (i = 0u; i < 16u; i++) {
        out[i] = r[i];
    }
}

static void gs_mat_perspective(float m[16], float fovy_rad, float aspect, float zn, float zf) {
    float f = 1.0f / tanf(fovy_rad * 0.5f);
    unsigned int i;

    for (i = 0u; i < 16u; i++) {
        m[i] = 0.0f;
    }
    m[0] = f / aspect;
    m[5] = f;
    m[10] = (zf + zn) / (zn - zf);
    m[11] = (2.0f * zf * zn) / (zn - zf);
    m[14] = -1.0f;
}

static void gs_vec3_cross(float out[3], const float a[3], const float b[3]) {
    float r[3];
    r[0] = a[1] * b[2] - a[2] * b[1];
    r[1] = a[2] * b[0] - a[0] * b[2];
    r[2] = a[0] * b[1] - a[1] * b[0];
    out[0] = r[0];
    out[1] = r[1];
    out[2] = r[2];
}

static float gs_vec3_dot(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void gs_vec3_norm(float v[3]) {
    float len = sqrtf(gs_vec3_dot(v, v));
    if (len > 0.0f) {
        v[0] /= len;
        v[1] /= len;
        v[2] /= len;
    }
}

static void gs_mat_lookat(float m[16], const float eye[3], const float at[3], const float up[3]) {
    float f[3];
    float s[3];
    float u[3];
    unsigned int i;

    for (i = 0u; i < 3u; i++) {
        f[i] = at[i] - eye[i];
    }
    gs_vec3_norm(f);
    gs_vec3_cross(s, f, up);
    gs_vec3_norm(s);
    gs_vec3_cross(u, s, f);

    m[0] = s[0];  m[1] = s[1];  m[2] = s[2];  m[3] = -gs_vec3_dot(s, eye);
    m[4] = u[0];  m[5] = u[1];  m[6] = u[2];  m[7] = -gs_vec3_dot(u, eye);
    m[8] = -f[0]; m[9] = -f[1]; m[10] = -f[2]; m[11] = gs_vec3_dot(f, eye);
    m[12] = 0.0f; m[13] = 0.0f; m[14] = 0.0f; m[15] = 1.0f;
}

/* ---- camera ------------------------------------------------------------------------- */

/* Frames the actor: eye orbits the target at `radius`, yaw around +Y, pitch above the
   horizon.  The stick only changes yaw/pitch, so the view never drifts off the actor. */
static void gs_camera_orbit(float view[16], const float target[3], float yaw, float pitch,
                            float radius, const float up[3]) {
    const float eye[3] = {
        target[0] + radius * cosf(pitch) * sinf(yaw),
        target[1] + radius * sinf(pitch),
        target[2] + radius * cosf(pitch) * cosf(yaw),
    };
    gs_mat_lookat(view, eye, target, up);
}

/* Right stick -> (yaw delta, pitch delta) in radians.  Deadzone first, then a fixed
   angular rate scaled by deflection; left stick is untouched. */
static void gs_stick_delta(float *yaw_delta, float *pitch_delta) {
    SceCtrlData data;
    float rx;
    float ry;
    static bool signalled;

    *yaw_delta = 0.0f;
    *pitch_delta = 0.0f;
    memset(&data, 0, sizeof data);
    if (sceCtrlPeekBufferPositive(0, &data, 1) < 0) {
        if (!s_ctrl_fail_logged) {
            s_ctrl_fail_logged = true;
            gs_log("[gxm-scene] ctrl peek failed (camera stays put)");
        }
        return;
    }
    if (!s_stick_first) {
        s_stick_first = true;
        gs_log("[gxm-scene] stick sample lx=%u ly=%u rx=%u ry=%u",
               (unsigned)data.lx, (unsigned)data.ly, (unsigned)data.rx, (unsigned)data.ry);
    }
    rx = ((float)data.rx - 128.0f) / 127.0f;
    ry = ((float)data.ry - 128.0f) / 127.0f;
    /* One line the first time the right stick actually leaves centre: without it a silent
     * "no rotation" cannot be told apart from "input never arrived". */
    if (!signalled && (fabsf(rx) > 0.15f || fabsf(ry) > 0.15f)) {
        signalled = true;
        gs_log("[gxm-scene] right stick live: rx=%u ry=%u", (unsigned)data.rx,
               (unsigned)data.ry);
    }
    if (fabsf(rx) > 0.15f) {
        *yaw_delta += rx * 0.035f; /* ~1.2 deg per frame at full deflection */
    }
    if (fabsf(ry) > 0.15f) {
        *pitch_delta += ry * 0.025f;
    }
}

/* Model-space bbox of one mesh: centre AND extent, measured from its own vertices through
   its model matrix.  The pack carries the centre but not the extent, and the v42 stage
   segment lines need both, so one scan serves both (the centre fallback and the report). */
static void gs_mesh_bounds(const GxmScenePack *pack, unsigned int index, float centre[3],
                          float extent[3]) {
    const GxmSceneMesh *m = &pack->meshes[index];
    const float *v = (const float *)(const void *)(pack->blob + m->vertex_offset);
    float lo[3] = {1e30f, 1e30f, 1e30f};
    float hi[3] = {-1e30f, -1e30f, -1e30f};
    unsigned int i;
    unsigned int k;

    /* Row-major: row k is model[4k .. 4k+3], so x = m0*x + m1*y + m2*z + m3, and the
       translation lives at indices 3 / 7 / 11. */
    for (i = 0u; i < m->vertex_count; i++) {
        for (k = 0u; k < 3u; k++) {
            float model_x = m->model[4u * k + 0u] * v[i * 6u + 0u] +
                            m->model[4u * k + 1u] * v[i * 6u + 1u] +
                            m->model[4u * k + 2u] * v[i * 6u + 2u] +
                            m->model[4u * k + 3u];
            if (model_x < lo[k]) {
                lo[k] = model_x;
            }
            if (model_x > hi[k]) {
                hi[k] = model_x;
            }
        }
    }
    for (k = 0u; k < 3u; k++) {
        centre[k] = (lo[k] + hi[k]) * 0.5f;
        extent[k] = hi[k] - lo[k];
    }
}

static void gs_mesh_centre(const GxmScenePack *pack, unsigned int index, float centre[3]) {
    float extent[3];

    gs_mesh_bounds(pack, index, centre, extent);
}
/* v42 stage report: one line per device symptom, printed once the pack is staged and before
 * the first frame.
 *
 * Symptom 2 ("only an arch-shaped model is visible") was never a scene that failed to change:
 * v41 drew ONE MOD member, and one MOD of an MHGU stage arc is a wall/bridge/arch segment.
 * The packer now merges EVERY MOD member of the arc into meshes[1..], one GXM mesh per
 * member (82,702 merged vertices do not fit u16 indices in one mesh), all sharing ONE model
 * matrix so the chunks keep their own coordinates.  The per-segment lines carry each MOD's
 * bbox in that shared model space, so the readout says whether they really sit apart.
 *
 * Symptom 3 (UV mismatch): the packer counts, per stage primitive, whether it accepted an
 * asset UV reading or fell back to the SPHERICAL derived one, and this line carries that
 * share.  Above 30% the derivation is the mismatch and nothing is rewritten; at or below it
 * the packer re-mapped every stage vertex world-planar and `tiles` is non-zero. */
static void gs_stage_report(const GxmScenePack *pack) {
    unsigned int mods = 0u;
    unsigned int verts = 0u;
    unsigned int tris = 0u;
    unsigned int meshes = 0u;
    unsigned int i;

    if (s_stage_logged) {
        return;
    }
    s_stage_logged = true;
    if (pack->mesh_count <= 1u) {
        gs_log("[gxm-scene] stage: no stage mesh in the pack (%u meshes)", pack->mesh_count);
        return;
    }
    for (i = 1u; i < pack->mesh_count; i++) {
        verts += pack->meshes[i].vertex_count;
        tris += pack->meshes[i].index_count / 3u;
    }
    mods = pack->stage_mods;
    meshes = pack->mesh_count - 1u;
    gs_log("[gxm-scene] stage: %u MOD members -> %u sheet meshes, %u verts, %u tris",
           mods, meshes, verts, tris);
    for (i = 1u; i < pack->mesh_count; i++) {
        float centre[3];
        float extent[3];

        gs_mesh_bounds(pack, i, centre, extent);
        gs_log("[gxm-scene] stage segment: mesh%u tex=%u centre=%s %s %s extent=%s %s %s "
               "verts=%u tris=%u", i, pack->meshes[i].texture_index,
               gs_fx((double)centre[0]), gs_fx((double)centre[1]),
               gs_fx((double)centre[2]), gs_fx((double)extent[0]),
               gs_fx((double)extent[1]), gs_fx((double)extent[2]),
               pack->meshes[i].vertex_count, pack->meshes[i].index_count / 3u);
    }
    if (pack->stage_truncated != 0u) {
        gs_log("[gxm-scene] stage: %u MOD members were truncated", pack->stage_truncated);
    }
    gs_log("[gxm-scene] stage: %u meshes over %u sheets, %u visible prims, %u "
           "Scene_Material prims excluded (no MRL sheet; recorded, not asset loss)",
           meshes, pack->texture_count, pack->stage_uv_prims, pack->stage_scene_prims);
    gs_log("[gxm-scene] stage uv: native UV0 from the FVF layout (%u prims, %u derived, "
           "%u planar rewrites); one sheet per MRL material", pack->stage_uv_prims,
           pack->stage_uv_derived, pack->stage_uv_tiles);
}

/* ---- skeleton / procedural skin ------------------------------------------------------ */

/* T(pivot) * Rz(angle): the node's own frame at rest sits at `pivot` with mesh-aligned axes,
 * and the procedural motion rotates about that frame's origin.
 *
 * v48 replaces the v44 form, T(pivot) * Rz * T(-pivot) (a rotation of the whole space about a
 * point).  Composing that down a hierarchy and then reading the accumulated matrix at the
 * ABSOLUTE pivot adds every level's offset twice: the error grows with depth, so the deeper a
 * bone sits the further its line flies from the body -- the device report 'the bone lines are
 * completely deformed', while the previous rounds, which rotated the space about each node's
 * own absolute pivot, looked structurally fine.  Both forms agree at angle 0, which is why the
 * t=0 self-check could report 56/56 identity and 10512/10512 bit-identical vertices and still
 * ship a broken skeleton: the bug only exists once the hierarchy is posed. */
static void gs_mat_rigid_local(float m[16], const float pivot[3], float angle) {
    float c = cosf(angle);
    float s = sinf(angle);

    m[0] = c;    m[1] = -s;   m[2] = 0.0f;  m[3] = pivot[0];
    m[4] = s;    m[5] = c;    m[6] = 0.0f;  m[7] = pivot[1];
    m[8] = 0.0f; m[9] = 0.0f; m[10] = 1.0f; m[11] = pivot[2];
    m[12] = 0.0f; m[13] = 0.0f; m[14] = 0.0f; m[15] = 1.0f;
}

/* The one transform every 3D draw in this file uploads: clip = viewproj * model * position.
 * Meshes, the map and the bone lines all call this with the same viewproj, and the bone
 * lines with mesh0's model, so there is one chain, not two. */
static void gs_mvp(float out[16], const float viewproj[16], const float model[16]) {
    gs_mat_mul(out, viewproj, model);
}

/* One bone edge is drawn only when BOTH ends are pivots the packer MEASURED (the centroid of
 * the vertices that node actually dominates) and they are not the same point.  v44 drew an
 * edge for every non-root node, so the 32 nodes whose pivot was inherited from an ancestor
 * drew a line to wherever that ancestor happened to sit -- long crossings through the body
 * that looked like a broken skeleton rather than a bone.  With pivot_measured the probe shows
 * only the edges the data supports; the count of what it skipped is logged. */
/* v54 -- the pivot table is FIXED to the configuration the user accepted on device.
 *
 * The accepted source is PIVOT own-vertices: per node, the mean raw position of the vertices
 * that node dominates.  That is what the user confirmed fits the dragon's body as a
 * DEFORMATION.  It says nothing about the original game joints: the remaining nodes are
 * region centres, not joints, and this is not the asset's rest chain.  The chain fit and its
 * eight axis-sign variants are deliberately not built any more; even when the old log printed
 * "variant=7 signs=(---)" for own-vertices, those values did not enter the table.  The
 * measured-only edge filter is always on.
 */

static float s_pivots[GS_MAX_NODES * 3u];
/* v51 binding evidence: how many of mesh0's vertices the pose actually moved this frame, and
 * by how much.  A skeleton that is drawn on the body but drives nothing looks identical on
 * screen to a bound one until something moves, so the numbers go in the log. */
static unsigned char s_geo_node[GS_MAX_SKIN_VERTICES][2];
static unsigned char s_geo_wgt[GS_MAX_SKIN_VERTICES][2];
static bool s_geo_ready;
/* v54: the weight source is fixed to asset f32; s_asset_ready is false only when the pack's
 * f32 table is absent/incomplete, and then the whole scene is refused (never derived). */
static unsigned int s_weight_src = GS_WEIGHTS_ASSET;
static bool s_asset_ready;
static unsigned int s_asset_vertices;
static unsigned int s_bound_moved;
static float s_bound_max_delta;
static bool s_anim_on = true;
/* v54 fixed accepted config: own-vertex pivots and the measured-only edge filter.  There is
 * no pad path that changes either one. */
static bool s_bone_measured_only = true;

static void gs_pivots_build(const GxmScenePack *pack) {
    unsigned int i;

    if (pack->pivots == NULL) {
        return;
    }
    /* v54: own-vertices is the fixed accepted source.  A straight copy, no box fit and no
     * axis-sign variant -- the chain vector is kept in the pack for provenance only. */
    for (i = 0u; i < pack->node_count * 3u; i++) {
        s_pivots[i] = pack->pivots[i];
    }
}

/* Squared distance from p to the segment a-b, and the parameter along it. */
static float gs_point_segment_d2(const float p[3], const float a[3], const float b[3],
                                 float *t_out) {
    float ab[3];
    float ap[3];
    float len2;
    float t;
    float d2;
    unsigned int k;

    for (k = 0u; k < 3u; k++) {
        ab[k] = b[k] - a[k];
        ap[k] = p[k] - a[k];
    }
    len2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
    if (len2 <= 1e-12f) {
        *t_out = 0.0f;
        return ap[0] * ap[0] + ap[1] * ap[1] + ap[2] * ap[2];
    }
    t = (ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / len2;
    if (t < 0.0f) {
        t = 0.0f;
    } else if (t > 1.0f) {
        t = 1.0f;
    }
    *t_out = t;
    d2 = 0.0f;
    for (k = 0u; k < 3u; k++) {
        float d = ap[k] - t * ab[k];

        d2 += d * d;
    }
    return d2;
}

/* Nearest two bone segments per vertex, weights 1/distance normalised to 255.  O(vertices *
 * nodes) once per pivot-table change (10512 * 55 segment tests), which is a few milliseconds
 * -- far cheaper than the failure it removes: a body that does not follow its skeleton. */
static void gs_geo_weights_build(const GxmScenePack *pack) {
    const float *verts = (const float *)(const void *)(pack->blob + pack->meshes[0].vertex_offset);
    unsigned int count = pack->meshes[0].vertex_count;
    unsigned int i;
    unsigned int n;

    s_geo_ready = false;
    if (count > GS_MAX_SKIN_VERTICES) {
        gs_log("[gxm-scene] geo weights: %u vertices exceed %u, skipped", count,
               (unsigned)GS_MAX_SKIN_VERTICES);
        return;
    }
    for (i = 0u; i < count; i++) {
        const float *p = &verts[i * 6u];
        float best = 1e30f;
        float second = 1e30f;
        unsigned int best_node = 0u;
        unsigned int second_node = 0u;
        unsigned int w_one;
        float d_one;
        float d_two;

        for (n = 0u; n < pack->node_count; n++) {
            unsigned int parent = pack->parents[n];
            float t;
            float d2;

            if (parent == GS_NODES_PARENT) {
                continue;
            }
            d2 = gs_point_segment_d2(p, &s_pivots[parent * 3u], &s_pivots[n * 3u], &t);
            if (d2 < best) {
                second = best;
                second_node = best_node;
                best = d2;
                best_node = n;
            } else if (d2 < second) {
                second = d2;
                second_node = n;
            }
        }
        d_one = sqrtf(best);
        d_two = sqrtf(second);
        /* 1/d weighting: a vertex sitting on a joint gets both bones, one in the middle of a
         * limb gets almost all of the nearer one. */
        if (d_one <= 1e-4f) {
            w_one = 255u;
        } else if (d_two <= 1e-4f || second_node == best_node) {
            w_one = 255u;
        } else {
            float share = (1.0f / d_one) / ((1.0f / d_one) + (1.0f / d_two));

            w_one = (unsigned int)(share * 255.0f + 0.5f);
        }
        s_geo_node[i][0] = (unsigned char)best_node;
        s_geo_node[i][1] = (unsigned char)second_node;
        s_geo_wgt[i][0] = (unsigned char)w_one;
        s_geo_wgt[i][1] = (unsigned char)(255u - w_one);
    }
    s_geo_ready = true;
    gs_log("[gxm-scene] derived weights: %u vertices prepared from the ACTIVE pivots as the "
           "recorded non-selectable alternative (nearest two bone segments, 1/d) -- these are "
           "NOT asset weights and cannot be selected", count);
}

static bool gs_bone_edge_drawn(const GxmScenePack *pack, unsigned int i);

static void gs_pivots_log(const GxmScenePack *pack) {
    float lo[3] = {1e30f, 1e30f, 1e30f};
    float hi[3] = {-1e30f, -1e30f, -1e30f};
    unsigned int drawn = 0u;
    unsigned int i;
    unsigned int k;

    for (i = 0u; i < pack->node_count; i++) {
        for (k = 0u; k < 3u; k++) {
            float v = s_pivots[i * 3u + k];

            if (v < lo[k]) {
                lo[k] = v;
            }
            if (v > hi[k]) {
                hi[k] = v;
            }
        }
    }
    for (i = 0u; i < pack->node_count; i++) {
        if (gs_bone_edge_drawn(pack, i)) {
            drawn++;
        }
    }
    gs_log("[gxm-scene] pivots: source=own-vertices (fixed accepted config, no axis variant) "
           "bbox x=[%s,%s] y=[%s,%s] z=[%s,%s] edges drawn=%u measured_only=%s",
           gs_fx((double)lo[0]), gs_fx((double)hi[0]), gs_fx((double)lo[1]),
           gs_fx((double)hi[1]), gs_fx((double)lo[2]), gs_fx((double)hi[2]), drawn,
           s_bone_measured_only ? "yes" : "no");
}

static bool gs_bone_edge_drawn(const GxmScenePack *pack, unsigned int i) {
    unsigned int parent = pack->parents[i];
    const float *a;
    const float *b;
    float dx;
    float dy;
    float dz;

    if (parent == GS_NODES_PARENT) {
        return false;
    }
    if (s_bone_measured_only && pack->pivot_measured != NULL &&
        (pack->pivot_measured[i] == 0u || pack->pivot_measured[parent] == 0u)) {
        return false;
    }
    a = &s_pivots[i * 3u];
    b = &s_pivots[parent * 3u];
    dx = a[0] - b[0];
    dy = a[1] - b[1];
    dz = a[2] - b[2];
    return (dx * dx + dy * dy + dz * dz) > GS_BONE_MIN_LEN2;
}

/* v53: asset mode is usable only when the pack carries the full original f32 table.
 * Missing, partial, or unknown rows are refused -- derived weights are never substituted
 * into an asset row. */
static bool gs_asset_validate(const GxmScenePack *pack) {
    const GxmSceneMesh *m = &pack->meshes[0];
    unsigned int i;
    unsigned int j;
    unsigned int asset = 0u;
    unsigned int bad = 0u;

    if (pack->skin == NULL || pack->skin_f32 == NULL) {
        gs_log("[gxm-scene] asset weights: f32 table absent -> accepted asset binding "
               "REFUSED (scene will not start)");
        return false;
    }
    if (pack->weight_asset_vertices != m->vertex_count ||
        pack->weight_derived_vertices != 0u || pack->weight_unknown_vertices != 0u) {
        gs_log("[gxm-scene] asset weights: pack coverage asset=%u derived=%u unknown=%u "
               "for %u vertices -> scene REFUSED (no nearest fill)",
               pack->weight_asset_vertices, pack->weight_derived_vertices,
               pack->weight_unknown_vertices, m->vertex_count);
        return false;
    }
    for (i = 0u; i < m->vertex_count; i++) {
        const float *fw = &pack->skin_f32[i * 4u];
        const unsigned char *row = &pack->skin[i * 8u];
        unsigned int nonzero = 0u;

        for (j = 0u; j < 4u; j++) {
            float w = fw[j];

            if (!(w == w) || w > 1.000001f || w < -1e-6f) {
                bad++;
                continue;
            }
            if (w != 0.0f) {
                nonzero = 1u;
                if (row[j] >= s_skin_nodes) {
                    bad++;
                }
            }
        }
        if (nonzero != 0u) {
            asset++;
        }
    }
    if (bad != 0u) {
        gs_log("[gxm-scene] asset weights: %u invalid float slots/node rows -> scene "
               "REFUSED (no nearest fill)", bad);
        return false;
    }
    if (asset != m->vertex_count) {
        gs_log("[gxm-scene] asset weights: %u of %u vertices carry non-zero weights -> "
               "scene REFUSED (no nearest fill)", asset, m->vertex_count);
        return false;
    }
    return true;
}

/* The one place the fixed weight source is named.  v54 has no interactive source switch. */
static void gs_weights_log(const GxmScenePack *pack) {
    const GxmSceneMesh *m = &pack->meshes[0];

    if (!s_asset_ready) {
        gs_log("[gxm-scene] weights: asset f32 REFUSED (scene refused; no derived "
               "substitution)");
        return;
    }
    gs_log("[gxm-scene] weights: source=ASSET f32 (fixed accepted config, direct node rows), "
           "effective coverage %u/%u; derived table is recorded history and not selectable",
           s_asset_vertices, m->vertex_count);
}

/* Validates the pack's skin tables and turns the parent list into depths.  The pivots are
 * the packer's FIT into the raw mesh bbox; nothing here claims they are the solved node
 * positions.  Returns false (and leaves mesh0 static) when a table is missing or broken. */
static bool gs_skin_init(const GxmScenePack *pack) {
    const GxmSceneMesh *m = &pack->meshes[0];
    unsigned int i;
    unsigned int max_depth = 0u;

    s_skin_ready = false;
    s_skin_nodes = 0u;
    s_bone_segments = 0u;
    s_bone_skipped = 0u;
    s_bone_sway_max = 0.0f;
    s_anim_frames = 0u;
    s_skin_bad_node_logged = false;
    if (pack->skin == NULL || pack->pivots == NULL || pack->parents == NULL ||
        pack->pivot_measured == NULL || pack->node_count == 0u) {
        gs_log("[gxm-scene] skin: skin/pivot/parent/measured tables absent -> scene refused "
               "(fixed asset binding)");
        return false;
    }
    if (pack->node_count > GS_MAX_NODES) {
        gs_log("[gxm-scene] skin: %u nodes exceed the %u-node limit -> scene refused",
               pack->node_count, (unsigned)GS_MAX_NODES);
        return false;
    }
    s_skin_nodes = pack->node_count;
    for (i = 0u; i < s_skin_nodes; i++) {
        unsigned int parent = pack->parents[i];

        if (parent != GS_NODES_PARENT && parent >= i) {
            gs_log("[gxm-scene] skin: node %u parent %u is not an earlier index -> scene "
                   "refused", i, parent);
            return false;
        }
        if (parent == GS_NODES_PARENT) {
            s_node_depth[i] = 0u;
        } else {
            s_node_depth[i] = (unsigned char)(s_node_depth[parent] + 1u);
        }
        if (s_node_depth[i] > max_depth) {
            max_depth = s_node_depth[i];
        }
        if (gs_bone_edge_drawn(pack, i)) {
            s_bone_segments++;
        } else if (pack->parents[i] != GS_NODES_PARENT) {
            s_bone_skipped++;
        }
    }
    s_asset_ready = gs_asset_validate(pack);
    if (!s_asset_ready) {
        s_asset_vertices = 0u;
        gs_log("[gxm-scene] skin: accepted asset f32 binding refused -> scene refused "
               "(no derived substitution)");
        return false;
    }
    s_asset_vertices = pack->weight_asset_vertices;
    s_weight_src = GS_WEIGHTS_ASSET;
    {
        unsigned char *idx = (unsigned char *)s_blks[GS_IDX_BONES].base + GS_BONE_BYTES;
        unsigned int n;

        /* One u16 index per bone vertex; the draw only uses the first segments*2. */
        for (n = 0u; n < GS_BONE_VERTICES; n++) {
            idx[n * 2u] = (unsigned char)(n & 0xFFu);
            idx[n * 2u + 1u] = (unsigned char)(n >> 8);
        }
    }
    s_skin_ready = true;
    gs_log("[gxm-scene] skin: %u vertices, %u asset-weighted, %u nodes (asset f32 fixed "
           "accepted config)", m->vertex_count, s_asset_vertices, s_skin_nodes);
    gs_log("[gxm-scene] pivots: own-vertex dominant centroids, fixed accepted deformation "
           "fit; not the original joint solution");
    gs_log("[gxm-scene] animation: procedural, NOT the asset motion");
    gs_log("[gxm-scene] bones: %u segments between MEASURED pivots, %u skipped "
           "(pivot inherited or zero length), max depth %u, two passes (LESS depth-tested, "
           "ALWAYS overlay)", s_bone_segments, s_bone_skipped, max_depth);
    gs_weights_log(pack);
    return true;
}

/* Poses the node tree and writes both dynamic blocks.  The same node matrices drive the
 * bone lines and the weighted vertices, so the moving surface and the moving skeleton are
 * one procedural transform, not two unrelated animations.
 *
 * v45 (aot diagnostic-v44) -- the bone distortion had one root cause: the hierarchy
 * multiplied a WORLD-space pivot.  v44 built
 *
 *     pose_i = pose_parent * Rz(pivot_i)          pivot_i = raw centroid of node i
 *
 * where Rz(p) is T(p)*Rz*T(-p) in RAW mesh space.  A child's pivot already contains the
 * parent's offset, so every level of the chain added that offset again: rotations stacked
 * and translations doubled, which is what "bone lines badly distorted" looked like.  It is
 * now the standard parent-relative form
 *
 *     p_local_i = pivot_i - pivot_parent            (raw space, same units)
 *     pose_i    = pose_parent * T(p_local_i) * Rz(a_i) * T(-p_local_i)
 *
 * so a node rotates about its OWN offset from its parent and nothing is counted twice.  The
 * pivot table is untouched: the packer still ships raw-space centroids.
 *
 * The angle is a DELTA that is exactly 0 at t=0 (0.12*(sin(1.7t+phase) - sin(phase))), so
 * t=0 must reproduce the source mesh bit for bit -- gs_skin_self_check() asserts that on the
 * device and the skinning below is written to make it true: the blend accumulates the
 * residual (M*v - v) around the source vertex and a zero residual writes the source back.
 * Without that, weights summing to 255 but not summing to exactly 1.0f in binary would put
 * a one-ulp static distortion into every posed vertex. */
static void gs_skin_pose(const GxmScenePack *pack, float t) {
    const GxmSceneMesh *m = &pack->meshes[0];
    unsigned char *skin_base = (unsigned char *)s_blks[GS_IDX_SKIN].base;
    unsigned char *bone_base = (unsigned char *)s_blks[GS_IDX_BONES].base;
    const unsigned char *src_verts = pack->blob + m->vertex_offset;
    unsigned int i;
    unsigned int j;
    unsigned int segment = 0u;

    if (!s_skin_ready) {
        return;
    }
    s_bound_moved = 0u;
    s_bound_max_delta = 0.0f;
    for (i = 0u; i < s_skin_nodes; i++) {
        unsigned int parent = pack->parents[i];

        if (parent == GS_NODES_PARENT) {
            /* The root's frame is its pivot with mesh-aligned axes: pose_rest(i) == T(pivot_i)
             * for every node, which is the invariant gs_skin_self_check() checks at t=0. */
            gs_mat_rigid_local(s_node_pose[i], &s_pivots[i * 3u], 0.0f);
        } else {
            float local[16];
            float p_local[3];
            float phase = 0.6f * (float)s_node_depth[i] + 0.25f * (float)(i & 7u);
            float angle = 0.12f * (sinf(t * 1.7f + phase) - sinf(phase));

            p_local[0] = s_pivots[i * 3u + 0u] - s_pivots[parent * 3u + 0u];
            p_local[1] = s_pivots[i * 3u + 1u] - s_pivots[parent * 3u + 1u];
            p_local[2] = s_pivots[i * 3u + 2u] - s_pivots[parent * 3u + 2u];
            gs_mat_rigid_local(local, p_local, angle);
            gs_mat_mul(s_node_pose[i], s_node_pose[parent], local);
        }
        /* A node's own origin is its pivot: pose_i maps (0,0,0) there, so the accumulated
         * translation IS the posed pivot.  v44 evaluated pose_i at the ABSOLUTE pivot while
         * pose_i was a chain of relative offsets -- the same double-count that twisted the
         * lines, invisible at t=0 because both forms agree when every angle is zero. */
        s_node_pos[i][0] = s_node_pose[i][3];
        s_node_pos[i][1] = s_node_pose[i][7];
        s_node_pos[i][2] = s_node_pose[i][11];
        /* S_i = pose_i * T(-pivot_i): the vertex stream is in mesh space, so the node's rest
         * position is removed before the pose is applied.  At t=0 this is exactly the identity
         * matrix (rotation part 1/0, translation pivot - pivot), which is what keeps the rest
         * mesh bit-identical. */
        for (j = 0u; j < 3u; j++) {
            const float *row = &s_node_pose[i][j * 4u];
            const float *pv = &s_pivots[i * 3u];

            s_node_skin[i][j * 4u + 0u] = row[0];
            s_node_skin[i][j * 4u + 1u] = row[1];
            s_node_skin[i][j * 4u + 2u] = row[2];
            s_node_skin[i][j * 4u + 3u] =
                row[3] - (row[0] * pv[0] + row[1] * pv[1] + row[2] * pv[2]);
        }
        s_node_skin[i][12] = 0.0f;
        s_node_skin[i][13] = 0.0f;
        s_node_skin[i][14] = 0.0f;
        s_node_skin[i][15] = 1.0f;
    }

    for (i = 0u; i < m->vertex_count; i++) {
        const float *src = (const float *)(const void *)(src_verts + i * GS_VERTEX_BYTES);
        float *dst = (float *)(void *)(skin_base + i * GS_VERTEX_BYTES);
        const unsigned char *row = pack->skin + i * 8u;

        if (s_weight_src == GS_WEIGHTS_DERIVED) {
            /* Recorded history only: no pad path sets GS_WEIGHTS_DERIVED in v54.  Kept
             * compiled so the old alternative is auditable; it can never touch an asset row. */
            float dx = 0.0f;
            float dy = 0.0f;
            float dz = 0.0f;

            if (!s_geo_ready || i >= GS_MAX_SKIN_VERTICES) {
                dst[0] = src[0];
                dst[1] = src[1];
                dst[2] = src[2];
                dst[3] = 1.0f;
                dst[4] = src[4];
                dst[5] = src[5];
                continue;
            }
            for (j = 0u; j < 2u; j++) {
                unsigned int w = s_geo_wgt[i][j];
                unsigned int node = s_geo_node[i][j];
                const float *mat;
                float weight;
                float px;
                float py;
                float pz;

                if (w == 0u || node >= s_skin_nodes) {
                    continue;
                }
                mat = s_node_skin[node];
                weight = (float)w * (1.0f / 255.0f);
                px = mat[0] * src[0] + mat[1] * src[1] + mat[2] * src[2] + mat[3];
                py = mat[4] * src[0] + mat[5] * src[1] + mat[6] * src[2] + mat[7];
                pz = mat[8] * src[0] + mat[9] * src[1] + mat[10] * src[2] + mat[11];
                dx += weight * (px - src[0]);
                dy += weight * (py - src[1]);
                dz += weight * (pz - src[2]);
            }
            dst[0] = src[0] + dx;
            dst[1] = src[1] + dy;
            dst[2] = src[2] + dz;
            dst[3] = 1.0f;
            dst[4] = src[4];
            dst[5] = src[5];
            if (dx != 0.0f || dy != 0.0f || dz != 0.0f) {
                float d2 = dx * dx + dy * dy + dz * dz;

                s_bound_moved++;
                if (d2 > s_bound_max_delta * s_bound_max_delta) {
                    s_bound_max_delta = sqrtf(d2);
                }
            }
            continue;
        }
        if (!s_asset_ready || pack->skin_f32 == NULL) {
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
            dst[3] = 1.0f;
            dst[4] = src[4];
            dst[5] = src[5];
            continue;
        }
        {
            /* Asset mode: the original float weights and the direct node row.  Do not use
             * row[4..7] (the legacy u8 bridge) and do not normalize or refill a slot. */
            float dx = 0.0f;
            float dy = 0.0f;
            float dz = 0.0f;

            for (j = 0u; j < 4u; j++) {
                float weight = pack->skin_f32[i * 4u + j];
                unsigned int node = row[j];
                const float *mat;
                float px;
                float py;
                float pz;

                if (weight == 0.0f) {
                    continue;
                }
                if (node >= s_skin_nodes) {
                    if (!s_skin_bad_node_logged) {
                        s_skin_bad_node_logged = true;
                        gs_log("[gxm-scene] skin: vertex %u names node %u; skipped", i, node);
                    }
                    continue;
                }
                mat = s_node_skin[node];
                px = mat[0] * src[0] + mat[1] * src[1] + mat[2] * src[2] + mat[3];
                py = mat[4] * src[0] + mat[5] * src[1] + mat[6] * src[2] + mat[7];
                pz = mat[8] * src[0] + mat[9] * src[1] + mat[10] * src[2] + mat[11];
                dx += weight * (px - src[0]);
                dy += weight * (py - src[1]);
                dz += weight * (pz - src[2]);
            }
            if (dx == 0.0f && dy == 0.0f && dz == 0.0f) {
                dst[0] = src[0];
                dst[1] = src[1];
                dst[2] = src[2];
            } else {
                float d2 = dx * dx + dy * dy + dz * dz;

                dst[0] = src[0] + dx;
                dst[1] = src[1] + dy;
                dst[2] = src[2] + dz;
                s_bound_moved++;
                if (d2 > s_bound_max_delta * s_bound_max_delta) {
                    s_bound_max_delta = sqrtf(d2);
                }
            }
            dst[3] = 1.0f;
            dst[4] = src[4];
            dst[5] = src[5];
        }
    }

    /* How far the procedural pose throws the skeleton away from its rest pivots, in raw mesh
     * units.  Printed with the frame log: "the lines are wrong" and "the motion moves them
     * too far" look the same on screen and are not the same bug. */
    {
        float worst = 0.0f;

        for (i = 0u; i < s_skin_nodes; i++) {
            float dx = s_node_pos[i][0] - s_pivots[i * 3u];
            float dy = s_node_pos[i][1] - s_pivots[i * 3u + 1u];
            float dz = s_node_pos[i][2] - s_pivots[i * 3u + 2u];
            float d2 = dx * dx + dy * dy + dz * dz;

            if (d2 > worst) {
                worst = d2;
            }
        }
        s_bone_sway_max = (worst > 0.0f) ? sqrtf(worst) : 0.0f;
    }

    for (i = 0u; i < s_skin_nodes; i++) {
        unsigned int parent = pack->parents[i];
        float *vertex;

        if (!gs_bone_edge_drawn(pack, i)) {
            continue;
        }
        vertex = (float *)(void *)(bone_base + (segment * 2u) * GS_VERTEX_BYTES);
        vertex[0] = s_node_pos[parent][0];
        vertex[1] = s_node_pos[parent][1];
        vertex[2] = s_node_pos[parent][2];
        vertex[3] = 1.0f;
        vertex[4] = 0.5f;
        vertex[5] = 0.5f;
        vertex = (float *)(void *)(bone_base + (segment * 2u + 1u) * GS_VERTEX_BYTES);
        vertex[0] = s_node_pos[i][0];
        vertex[1] = s_node_pos[i][1];
        vertex[2] = s_node_pos[i][2];
        vertex[3] = 1.0f;
        vertex[4] = 0.5f;
        vertex[5] = 0.5f;
        segment++;
    }
    /* v49: the drawn segment count is a property of the ACTIVE table, so it is refreshed from
     * the same filter the write loop just used.  Without this a switch changed the geometry in
     * the block but left gs_draw_bones drawing the old count (or zero). */
    if (s_bone_segments != segment) {
        s_bone_segments = segment;
        gs_log("[gxm-scene] bone segments now %u (%u skipped by the active pivot table)",
               s_bone_segments, s_bone_skipped);
    }
}

/* Bit-exact float compare: two values are "the same" only when their raw bits are, so a
 * -0.0 / +0.0 or one-ulp difference is caught instead of passing silently. */
static bool gs_bits_same(float a, float b) {
    uint32_t xa;
    uint32_t xb;

    memcpy(&xa, &a, sizeof xa);
    memcpy(&xb, &b, sizeof xb);
    return xa == xb;
}

/* v45 hard self-check, run once at t=0 before the first frame is drawn.
 *
 * Two claims, both checked rather than asserted in a comment:
 *   1. every node pose is the identity matrix at t=0 (nothing hidden in the hierarchy),
 *   2. the posed vertices are BIT-IDENTICAL to the pack's original vertices, i.e. the
 *      skinning introduces no static distortion at the rest pose.  (2) is what makes the
 *      "bones distorted" report readable: a pose chain that is wrong would still be the
 *      identity at t=0, but a skinning blend that is wrong would not be.
 * Reported, never fatal: a mismatch is a finding, not a reason to hide the scene. */
static void gs_skin_self_check(const GxmScenePack *pack) {
    const GxmSceneMesh *m = &pack->meshes[0];
    const unsigned char *src_verts = pack->blob + m->vertex_offset;
    const float *dst_verts = (const float *)(const void *)s_blks[GS_IDX_SKIN].base;
    float worst = 0.0f;
    float worst_skin = 0.0f;
    unsigned int pose_nodes = 0u;
    unsigned int identity_nodes = 0u;
    unsigned int pos_nodes = 0u;
    unsigned int identical = 0u;
    float worst_vert = 0.0f;
    unsigned int i;
    unsigned int j;

    if (!s_skin_ready) {
        return;
    }
    /* v48 rest invariants, both bit-exact and both required:
     *   pose_i == T(pivot_i)      (a node's own frame sits at its pivot, axes mesh-aligned)
     *   S_i    == identity         (S_i = pose_i * T(-pivot_i), so the rest mesh is untouched)
     * The second is the one the skinning consumes; the first is what makes the bone lines and
     * the weighted vertices come from the same hierarchy. */
    for (i = 0u; i < s_skin_nodes; i++) {
        bool pose_ok = true;
        bool skin_ok = true;

        for (j = 0u; j < 16u; j++) {
            const unsigned int r = j / 4u;
            const unsigned int c = j % 4u;
            /* v51: c == 3 && r < 3 is the translation column (the pivot); c == 3 && r == 3 is
             * the homogeneous 1.  Reading s_pivots[i*3 + r] for r == 3 went one row past this
             * node and reported 'pose==T(pivot) 0/56, max |d| = 123.285' on a pose that was in
             * fact exact -- the vertices were bit-identical 10512/10512 in the same line. */
            float want_pose = (c == 3u && r < 3u) ? s_pivots[i * 3u + r]
                                                 : ((r == c) ? 1.0f : 0.0f);
            float want_skin = (j % 5u) == 0u ? 1.0f : 0.0f;
            float dp = fabsf(s_node_pose[i][j] - want_pose);
            float ds = fabsf(s_node_skin[i][j] - want_skin);

            if (dp > worst) {
                worst = dp;
            }
            if (ds > worst_skin) {
                worst_skin = ds;
            }
            if (s_node_pose[i][j] != want_pose) {
                pose_ok = false;
            }
            if (s_node_skin[i][j] != want_skin) {
                skin_ok = false;
            }
        }
        if (pose_ok) {
            pose_nodes++;
        }
        if (skin_ok) {
            identity_nodes++;
        }
        if (s_node_pos[i][0] != s_pivots[i * 3u + 0u] ||
            s_node_pos[i][1] != s_pivots[i * 3u + 1u] ||
            s_node_pos[i][2] != s_pivots[i * 3u + 2u]) {
            pos_nodes++;
        }
    }
    for (i = 0u; i < m->vertex_count; i++) {
        const float *src = (const float *)(const void *)(src_verts + i * GS_VERTEX_BYTES);
        const float *dst = dst_verts + i * 6u;

        if (gs_bits_same(src[0], dst[0]) && gs_bits_same(src[1], dst[1]) &&
            gs_bits_same(src[2], dst[2])) {
            identical++;
        }
        /* Counted AND measured: a hierarchy that composes relative offsets accumulates one
         * rounding step per level (pivot_parent + (pivot_i - pivot_parent) is not pivot_i in
         * binary floating point), so 'not bit-identical' is only a finding when the size says
         * something.  1e-5 mesh units on a 124-unit body is the rounding; anything at or above
         * 0.001 is a pose that really moves the rest mesh. */
        for (j = 0u; j < 3u; j++) {
            float d = fabsf(dst[j] - src[j]);

            if (d > worst_vert) {
                worst_vert = d;
            }
        }
    }
    gs_log("[gxm-scene] skin self-check t=0: pose==T(pivot) %u/%u (max |d|=%s), skin matrix "
           "identity %u/%u (max |S-I|=%s), posed pivot != rest pivot on %u nodes, vertices "
           "bit-identical %u/%u (max |delta|=%s)", pose_nodes, s_skin_nodes, gs_fx((double)worst),
           identity_nodes, s_skin_nodes, gs_fx((double)worst_skin), pos_nodes,
           identical, m->vertex_count, gs_fx((double)worst_vert));
}

/* ---- textures ----------------------------------------------------------------------- */

static SceGxmTextureFormat gs_tex_format(unsigned int format) {
    return format == 1u ? SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR : SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR;
}

static bool gs_tex_init(SceGxmTexture *tex, const GxmSceneTexture *t, unsigned int index,
                        const unsigned char *staged_base, unsigned int staged_blob_bytes,
                        const char *name) {
    const unsigned char *data;
    SceGxmTextureFormat fmt = gs_tex_format(t->format);
    unsigned int offset = t->data_offset;
    unsigned int count = t->byte_count;
    int rc;

    memset(tex, 0, sizeof *tex);
    /* v56: only a sheet the packer proved and marked (flags bit 3) reaches InitSwizzled.
     * A legacy tight row-major sheet is refused HERE: no InitLinear retry, no white
     * substitute, and the failure detail keeps the stage and the texture name. */
    if ((t->flags & GS_TEX_FLAG_GXM_SWIZZLED) == 0u) {
        gs_fail_setf("local tex%u %s: layout flag absent; SDK not called", index,
                     name != NULL ? name : "(unnamed)");
        gs_log("[gxm-scene] tex%u %s flags=%u: layout flag absent (legacy row-major); "
               "refused, no linear retry", index, name != NULL ? name : "(unnamed)",
               t->flags);
        return false;
    }
    if (staged_base == NULL) {
        gs_fail_setf("local tex%u %s: staged base NULL; SDK not called", index,
                     name != NULL ? name : "(unnamed)");
        gs_log("[gxm-scene] tex%u %s: staged base is NULL", index,
               name != NULL ? name : "(unnamed)");
        return false;
    }
    /* Subtraction, not offset+count: a wrapped 32-bit sum must not pass. */
    if (offset > staged_blob_bytes || count > staged_blob_bytes - offset) {
        gs_fail_setf("local tex%u %s: data outside staged pack; SDK not called", index,
                     name != NULL ? name : "(unnamed)");
        gs_log("[gxm-scene] tex%u %s: bounds offset=%u count=%u staged=%u (refused)",
               index, name != NULL ? name : "(unnamed)", offset, count, staged_blob_bytes);
        return false;
    }
    data = staged_base + offset;
    gs_log("[gxm-scene] tex%u %s %ux%u %s bytes=%u flags=%u", index,
           name != NULL ? name : "(unnamed)", (unsigned)t->width, (unsigned)t->height,
           t->format == 1u ? "UBC1_ABGR (BC1)" : "UBC3_ABGR (BC3)", count, t->flags);
    gs_log("[gxm-scene] tex%u staged base=%08x blob=%u offset=%u count=%u data=%08x "
           "end=%08x", index, (unsigned)(uintptr_t)staged_base, staged_blob_bytes, offset,
           count, (unsigned)(uintptr_t)data, (unsigned)(uintptr_t)(data + count));

    rc = sceGxmTextureInitSwizzled(tex, data, fmt, t->width, t->height, 1u);
    gs_log("[gxm-scene] tex%u init swizzled rc=0x%x (native GXM UBC block order; no "
           "linear retry)", index, (unsigned)rc);
    if (rc != 0) {
        gs_fail_texture(index, name, "InitSwizzled", rc);
        return false;
    }
    rc = sceGxmTextureSetMinFilter(tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    if (rc != 0) {
        gs_fail_texture(index, name, "SetMinFilter", rc);
        gs_log("[gxm-scene] tex%u min filter rc=0x%x", index, (unsigned)rc);
        return false;
    }
    rc = sceGxmTextureSetMagFilter(tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    if (rc != 0) {
        gs_fail_texture(index, name, "SetMagFilter", rc);
        gs_log("[gxm-scene] tex%u mag filter rc=0x%x", index, (unsigned)rc);
        return false;
    }
    /* Scene UVs are original tiled data (negative / >1), so sampling must repeat. */
    rc = sceGxmTextureSetUAddrMode(tex, SCE_GXM_TEXTURE_ADDR_REPEAT);
    if (rc != 0) {
        gs_fail_texture(index, name, "SetUAddrMode REPEAT", rc);
        gs_log("[gxm-scene] tex%u u addr rc=0x%x", index, (unsigned)rc);
        return false;
    }
    rc = sceGxmTextureSetVAddrMode(tex, SCE_GXM_TEXTURE_ADDR_REPEAT);
    if (rc != 0) {
        gs_fail_texture(index, name, "SetVAddrMode REPEAT", rc);
        gs_log("[gxm-scene] tex%u v addr rc=0x%x", index, (unsigned)rc);
        return false;
    }
    gs_log("[gxm-scene] tex%u sampler: linear min/mag, REPEAT/REPEAT", index);
    return true;
}

/* ---- v41 overlay: sky quad, axis gizmo, white tint tile ----------------------------- */

/* One 24-byte vertex of the debug-ui GXP pair: float4 position + float2 uv. */
static void gs_vertex_write(float *dst, float x, float y, float z, float u, float v) {
    dst[0] = x;
    dst[1] = y;
    dst[2] = z;
    dst[3] = 1.0f;
    dst[4] = u;
    dst[5] = v;
}

/* Fills the overlay block once: the full-panel sky quad in clip space (so its mvp is the
 * identity), the three world-space unit axes of the gizmo, and an 8x8 RGBA8 utility tile
 * that is white in every texel -- the fragment program multiplies the sampled texel by
 * `tint`, so a white tile is what makes the tint the colour of the line. */
static bool gs_overlay_layout(void);

static void gs_overlay_init(void) {
    unsigned char *base = (unsigned char *)s_blks[GS_IDX_OVERLAY].base;
    float *sky = (float *)(void *)(base + GS_OVL_SKY_VERT);
    unsigned short *sky_index = (unsigned short *)(void *)(base + GS_OVL_SKY_INDEX);
    float *gizmo = (float *)(void *)(base + GS_OVL_GIZMO_VERT);
    unsigned short *gizmo_index = (unsigned short *)(void *)(base + GS_OVL_GIZMO_INDEX);
    unsigned char *white = (unsigned char *)(void *)(base + GS_OVL_WHITE_TEX);
    unsigned int i;

    /* uv (0,0) sits on the panel's top-left corner: clip y = -1 is window row 0. */
    gs_vertex_write(&sky[0], -1.0f, -1.0f, 0.0f, 0.0f, 0.0f);
    gs_vertex_write(&sky[6], 1.0f, -1.0f, 0.0f, 1.0f, 0.0f);
    gs_vertex_write(&sky[12], 1.0f, 1.0f, 0.0f, 1.0f, 1.0f);
    gs_vertex_write(&sky[18], -1.0f, 1.0f, 0.0f, 0.0f, 1.0f);
    sky_index[0] = 0u;
    sky_index[1] = 1u;
    sky_index[2] = 2u;
    sky_index[3] = 0u;
    sky_index[4] = 2u;
    sky_index[5] = 3u;

    /* Three lines in world space: +X, +Y, +Z, each from the origin.  The camera rotation
     * is applied by the per-frame matrix, so the vertices never change. */
    gs_vertex_write(&gizmo[0], 0.0f, 0.0f, 0.0f, 0.5f, 0.5f);
    gs_vertex_write(&gizmo[6], 1.0f, 0.0f, 0.0f, 0.5f, 0.5f);
    gs_vertex_write(&gizmo[12], 0.0f, 0.0f, 0.0f, 0.5f, 0.5f);
    gs_vertex_write(&gizmo[18], 0.0f, 1.0f, 0.0f, 0.5f, 0.5f);
    gs_vertex_write(&gizmo[24], 0.0f, 0.0f, 0.0f, 0.5f, 0.5f);
    gs_vertex_write(&gizmo[30], 0.0f, 0.0f, 1.0f, 0.5f, 0.5f);
    /* v45: the index list is PER DRAW.  Each axis is its own two-vertex stream at
     * GS_OVL_GIZMO_VERT + axis*2*24, so the index values inside that stream are 0 and 1 --
     * v44 wrote the absolute vertex numbers 0..5, and the third draw (Z, blue) then read
     * stream[4] and stream[5], i.e. 288+96 and 288+120 bytes, past the 144-byte gizmo block
     * into untouched memory: two coincident vertices, a degenerate line, no blue axis. */
    for (i = 0u; i < GS_GIZMO_VERTICES; i++) {
        gizmo_index[i] = (unsigned short)(i & 1u);
    }

    /* v56: 8x8 RGBA8 utility tile, 256 opaque white bytes.  The old 8x8 BC1 block is gone:
     * a real asset sheet is never initialised from this tile. */
    memset(white, 0xFF, GS_WHITE_TEX_BYTES);

    /* v45 gizmo backdrop: the gizmo box as two triangles in CLIP space (its mvp is the
     * identity, exactly like the sky quad), one pixel of slack on every side.  Panel y grows
     * downward from the top row, and clip y = -1 is that top row (the same mapping the sky
     * quad uses), so the box corners convert with x/2 - 1 and y/2 - 1 and need no y flip. */
    {
        float *bg = (float *)(void *)(base + GS_OVL_GIZMO_BG_VERT);
        unsigned short *bg_index =
            (unsigned short *)(void *)(base + GS_OVL_GIZMO_BG_INDEX);
        float x0 = (GS_GIZMO_X0 - 1.0f) / (GS_W * 0.5f) - 1.0f;
        float x1 = (GS_GIZMO_X1 + 1.0f) / (GS_W * 0.5f) - 1.0f;
        float y0 = (GS_GIZMO_Y0 - 1.0f) / (GS_H * 0.5f) - 1.0f;
        float y1 = (GS_GIZMO_Y1 + 1.0f) / (GS_H * 0.5f) - 1.0f;

        gs_vertex_write(&bg[0], x0, y0, 0.0f, 0.5f, 0.5f);
        gs_vertex_write(&bg[6], x1, y0, 0.0f, 0.5f, 0.5f);
        gs_vertex_write(&bg[12], x1, y1, 0.0f, 0.5f, 0.5f);
        gs_vertex_write(&bg[18], x0, y1, 0.0f, 0.5f, 0.5f);
        bg_index[0] = 0u;
        bg_index[1] = 1u;
        bg_index[2] = 2u;
        bg_index[3] = 0u;
        bg_index[4] = 2u;
        bg_index[5] = 3u;
    }

    /* v43 sky: 8x64 U8U8U8U8, top of the panel deep blue and the bottom row light blue,
     * linearly interpolated per row.  Row 0 is v=0 and the quad puts v=0 on the panel's top
     * edge, so row 0 is the zenith.  No pack bytes are involved: kiri is a fog/cloud mask,
     * which is why every v42 byte check passed and the panel was still a mosaic. */
    {
        unsigned char *grad = (unsigned char *)(void *)(base + GS_OVL_SKY_GRAD);
        unsigned int y;

        for (y = 0u; y < GS_SKY_GRAD_H; y++) {
            unsigned int t = (unsigned int)((y * 256u) / (GS_SKY_GRAD_H - 1u));
            unsigned int r = GS_SKY_TOP_R + ((GS_SKY_HORIZON_R - GS_SKY_TOP_R) * t) / 256u;
            unsigned int g =
                GS_SKY_TOP_G + ((GS_SKY_HORIZON_G - GS_SKY_TOP_G) * t) / 256u;
            unsigned int b =
                GS_SKY_TOP_B + ((GS_SKY_HORIZON_B - GS_SKY_TOP_B) * t) / 256u;
            unsigned int x;

            for (x = 0u; x < GS_SKY_GRAD_W; x++) {
                unsigned char *texel = grad + (y * GS_SKY_GRAD_W + x) * 4u;

                texel[0] = (unsigned char)r;
                texel[1] = (unsigned char)g;
                texel[2] = (unsigned char)b;
                texel[3] = 0xFFu;
            }
        }
    }
    gs_log("[gxm-scene] overlay block: sky quad %u verts in clip space, gizmo %u verts "
           "(%u lines), white tile %ux%u RGBA8, sky gradient %ux%u RGBA",
           GS_SKY_VERTICES, GS_GIZMO_VERTICES, GS_GIZMO_AXES,
           (unsigned)GS_WHITE_TEX_EDGE, (unsigned)GS_WHITE_TEX_EDGE,
           (unsigned)GS_SKY_GRAD_W, (unsigned)GS_SKY_GRAD_H);
    /* v62: the calibration triangle is written only after the SAME macro-level disjointness
     * check the other ranges are judged by.  If the computed condition ever failed, these
     * bytes are not written and the control is disabled locally (no SDK rc): no pointer into
     * a colliding range is used. */
    s_tri_overlay_ok = gs_overlay_layout();
    if (s_tri_overlay_ok) {
        float *tri = (float *)(void *)(base + GS_OVL_TRI_VERT);
        unsigned short *tri_index =
            (unsigned short *)(void *)(base + GS_OVL_TRI_INDEX);
        float *tri_mvp = (float *)(void *)(base + GS_OVL_TRI_MVP_VERT);
        unsigned short *tri_mvp_index =
            (unsigned short *)(void *)(base + GS_OVL_TRI_MVP_INDEX);

        /* 64x64 px at the top-left panel corner: clip y = -1 is window row 0 (the same
         * mapping as the sky quad), so 128/GS_W and 128/GS_H of clip span 64 px each. */
        gs_vertex_write(&tri[0], -1.0f, -1.0f, 0.0f, 0.0f, 0.0f);
        gs_vertex_write(&tri[6], -1.0f + 128.0f / (float)GS_W, -1.0f, 0.0f, 0.0f, 0.0f);
        gs_vertex_write(&tri[12], -1.0f, -1.0f + 128.0f / (float)GS_H, 0.0f, 0.0f, 0.0f);
        tri_index[0] = 0u;
        tri_index[1] = 1u;
        tri_index[2] = 2u;
        gs_log("[gxm-scene] tri calibration: verts=%u..%u indices=%u..%u, enabled",
               (unsigned)GS_OVL_TRI_VERT,
               (unsigned)(GS_OVL_TRI_VERT + GS_OVL_TRI_VERTICES * GS_VERTEX_BYTES),
               (unsigned)GS_OVL_TRI_INDEX,
               (unsigned)(GS_OVL_TRI_INDEX + GS_OVL_TRI_INDICES * 2u));
        /* v63: centre control, a 64px wide/tall triangle whose bbox centre is panel
         * (476,268).  clip x = 2*px/GS_W - 1 and clip y = 2*py/GS_H - 1 (clip y=-1 is row
         * 0), the same mapping as the sky/gizmo backdrop; x 444..508, y 236..300.  The
         * vertex program is the original s_vp, so identity mvp leaves these clip values. */
        gs_vertex_write(&tri_mvp[0], 2.0f * 476.0f / (float)GS_W - 1.0f,
                        2.0f * 236.0f / (float)GS_H - 1.0f, 0.0f, 0.0f, 0.0f);
        gs_vertex_write(&tri_mvp[6], 2.0f * 444.0f / (float)GS_W - 1.0f,
                        2.0f * 300.0f / (float)GS_H - 1.0f, 0.0f, 0.0f, 0.0f);
        gs_vertex_write(&tri_mvp[12], 2.0f * 508.0f / (float)GS_W - 1.0f,
                        2.0f * 300.0f / (float)GS_H - 1.0f, 0.0f, 0.0f, 0.0f);
        tri_mvp_index[0] = 0u;
        tri_mvp_index[1] = 1u;
        tri_mvp_index[2] = 2u;
        gs_log("[gxm-scene] tri mvp control: verts=%u..%u indices=%u..%u, enabled",
               (unsigned)GS_OVL_TRI_MVP_VERT,
               (unsigned)(GS_OVL_TRI_MVP_VERT +
                          GS_OVL_TRI_MVP_VERTICES * GS_VERTEX_BYTES),
               (unsigned)GS_OVL_TRI_MVP_INDEX,
               (unsigned)(GS_OVL_TRI_MVP_INDEX + GS_OVL_TRI_MVP_INDICES * 2u));
    } else {
        gs_log("[gxm-scene] tri calibration: DISABLED local layout refusal (no SDK rc); the "
               "tri range overlaps another overlay range, no pointer is used");
    }
}

/* v45: print the overlay block's ranges and prove they do not overlap.
 *
 * The v44 symptom was "the Z axis line is missing", and the third draw is the one that reads
 * furthest: with the absolute indices v44 wrote, axis 2 fetched vertex 4/5 out of a stream that
 * starts at 288 B, i.e. bytes 384..408 of the block -- past the gizmo vertices.  The ranges
 * below are printed from the same macros the draws use, and the verdict is computed, not
 * claimed: every pair is compared and a collision would be logged as OVERLAP. */
static bool gs_overlay_layout(void) {
    const unsigned int sky_lo = GS_OVL_SKY_VERT;
    const unsigned int sky_hi = GS_OVL_SKY_INDEX + GS_SKY_VERTICES * 2u;
    const unsigned int giz_lo = GS_OVL_GIZMO_VERT;
    const unsigned int giz_hi = GS_OVL_GIZMO_INDEX + GS_GIZMO_VERTICES * 2u;
    const unsigned int bg_lo = GS_OVL_GIZMO_BG_VERT;
    const unsigned int bg_hi = GS_OVL_GIZMO_BG_INDEX + GS_OVL_GIZMO_BG_INDICES * 2u;
    const unsigned int tri_v_lo = GS_OVL_TRI_VERT;
    const unsigned int tri_v_hi = GS_OVL_TRI_VERT + GS_OVL_TRI_VERTICES * GS_VERTEX_BYTES;
    const unsigned int tri_i_lo = GS_OVL_TRI_INDEX;
    const unsigned int tri_i_hi = GS_OVL_TRI_INDEX + GS_OVL_TRI_INDICES * 2u;
    const unsigned int tri_mvp_v_lo = GS_OVL_TRI_MVP_VERT;
    const unsigned int tri_mvp_v_hi =
        GS_OVL_TRI_MVP_VERT + GS_OVL_TRI_MVP_VERTICES * GS_VERTEX_BYTES;
    const unsigned int tri_mvp_i_lo = GS_OVL_TRI_MVP_INDEX;
    const unsigned int tri_mvp_i_hi = GS_OVL_TRI_MVP_INDEX + GS_OVL_TRI_MVP_INDICES * 2u;
    const unsigned int tile_lo = GS_OVL_WHITE_TEX;
    const unsigned int tile_hi = GS_OVL_WHITE_TEX + GS_WHITE_TEX_BYTES;
    const unsigned int grad_lo = GS_OVL_SKY_GRAD;
    const unsigned int grad_hi = GS_OVL_SKY_GRAD + GS_SKY_GRAD_BYTES;
    const bool clean = (sky_hi <= giz_lo) && (giz_hi <= bg_lo) && (bg_hi <= tri_v_lo) &&
                       (tri_v_hi <= tri_i_lo) && (tri_i_hi <= tri_mvp_v_lo) &&
                       (tri_mvp_v_hi <= tri_mvp_i_lo) && (tri_mvp_i_hi <= tile_lo) &&
                       (tile_hi <= grad_lo) && (grad_hi <= GS_OVERLAY_BYTES);

    if (!s_overlay_layout_logged) {
        s_overlay_layout_logged = true;
        gs_log("[gxm-scene] overlay layout: sky=%u..%u gizmo=%u..%u tile=%u..%u (bg quad "
               "%u..%u, gradient %u..%u, block %u bytes)", sky_lo, sky_hi, giz_lo, giz_hi,
               tile_lo, tile_hi, bg_lo, bg_hi, grad_lo, grad_hi, (unsigned)GS_OVERLAY_BYTES);
        gs_log("[gxm-scene] overlay layout: tri verts=%u..%u indices=%u..%u",
               tri_v_lo, tri_v_hi, tri_i_lo, tri_i_hi);
        gs_log("[gxm-scene] overlay layout: tri mvp verts=%u..%u indices=%u..%u",
               tri_mvp_v_lo, tri_mvp_v_hi, tri_mvp_i_lo, tri_mvp_i_hi);
        gs_log("[gxm-scene] overlay layout: %s",
               clean ? "ranges disjoint, every draw reads its own data"
                     : "OVERLAP between ranges -- a draw can read another range's bytes");
    }
    return clean;
}

/* v56: the gizmo utility is an 8x8 RGBA8 linear texture (256 B, all white).  Real RGBA8
 * linear already returned 0x0 on the PSV (the sky gradient), so this no longer depends on a
 * small UBC probe.  It is optional decoration: if GXM refuses it the gizmo is skipped and
 * the scene continues; it is NEVER used in place of an asset sheet. */
static bool gs_white_tex_init(void) {
    const unsigned char *data =
        (const unsigned char *)s_blks[GS_IDX_OVERLAY].base + GS_OVL_WHITE_TEX;
    int rc;

    memset(&s_white_tex, 0, sizeof s_white_tex);
    rc = sceGxmTextureInitLinear(&s_white_tex, data, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_RGBA,
                                 GS_WHITE_TEX_EDGE, GS_WHITE_TEX_EDGE, 1u);
    gs_log("[gxm-scene] white utility %ux%u RGBA8 init linear rc=0x%x",
           (unsigned)GS_WHITE_TEX_EDGE, (unsigned)GS_WHITE_TEX_EDGE, (unsigned)rc);
    if (rc != 0) {
        return false;
    }
    rc = sceGxmTextureSetMinFilter(&s_white_tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    if (rc != 0) {
        gs_log("[gxm-scene] white tile min filter rc=0x%x", (unsigned)rc);
        return false;
    }
    rc = sceGxmTextureSetMagFilter(&s_white_tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    if (rc != 0) {
        gs_log("[gxm-scene] white tile mag filter rc=0x%x", (unsigned)rc);
        return false;
    }
    rc = sceGxmTextureSetUAddrMode(&s_white_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    if (rc != 0) {
        gs_log("[gxm-scene] white tile u addr rc=0x%x", (unsigned)rc);
        return false;
    }
    rc = sceGxmTextureSetVAddrMode(&s_white_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    if (rc != 0) {
        gs_log("[gxm-scene] white tile v addr rc=0x%x", (unsigned)rc);
        return false;
    }
    return true;
}

/* ---- per-draw state ----------------------------------------------------------------- */

/* v59: every real sceGxmDraw call goes through this one wrapper.  attempted increments
 * before the call; succeeded/indexCount only when it returns 0.  The call sites keep their
 * existing rc handling unchanged. */
static int gs_draw_submit(SceGxmPrimitiveType primitive, SceGxmIndexFormat format,
                          const void *indices, unsigned int count) {
    int rc;

    s_draw_attempted++;
    rc = sceGxmDraw(s_ctx, primitive, format, indices, count);
    s_draw_last_rc = rc;
    if (rc == 0) {
        s_draw_succeeded++;
        s_draw_indices += count;
    }
    return rc;
}

/* v59: bounded submission record on frames 0 and 60 only.  It runs after EndScene and
 * before the optional pixel probe, so a probe refusal cannot suppress it. */
static void gs_draw_report(unsigned int frame) {
    if (frame != 0u && frame != 60u) {
        return;
    }
    gs_log("[gxm-scene] draw f%u: totalCalls=%u successCalls=%u indexCount=%u skyCalls=%u "
           "skyIndexCount=%u lastRc=0x%x skyVert=%08x skyIndex=%08x", frame,
           s_draw_attempted, s_draw_succeeded, s_draw_indices, s_sky_draw_calls,
           s_sky_index_count, (unsigned)s_draw_last_rc, s_sky_vert_addr, s_sky_index_addr);
}

static int gs_scene_abort(int rc) {
    int rc2;

    gs_draw_report(s_frame_index);
    rc2 = sceGxmEndScene(s_ctx, NULL, NULL);

    if (rc2 != 0) {
        gs_log("[gxm-scene] abort end scene rc=0x%x (after rc=0x%x)", (unsigned)rc2, (unsigned)rc);
    }
    return rc;
}

/* v63: one uniform delivery path for every original-VP/FP draw point.  The helper asks the
 * SDK for the parameter's REAL container index instead of assuming the default uniform
 * buffer; the value plus arraySize/type/resourceIndex is printed exactly once on frames 0
 * and 60.  container 0 keeps the v62 default path identical (Reserve -> SetUniformDataF ->
 * SetDefault).  A nonzero container writes the same components into this renderer's own slot
 * in the appended UBUF tail and calls Set{Vertex,Fragment}UniformBuffer with that container;
 * both rcs are recorded (success on frames 0/60, failures always) and returned, so the call
 * site keeps its existing gs_scene_abort and no Draw runs with silently missing uniforms.
 * The slot region starts at GS_UBUF_VERT_SLOT_OFF, i.e. where the patcher's 16 KiB pool
 * ends; the runtime check compares sceGxmShaderPatcherGetBufferMemAllocated() with it. */
static void gs_uniform_container_log(void) {
    bool at0 = (s_frame_index == 0u && !s_uniform_container_f0_logged);
    bool at60 = (s_frame_index == 60u && !s_uniform_container_f60_logged);
    unsigned int frame;

    if (!at0 && !at60) {
        return;
    }
    if (at0) {
        s_uniform_container_f0_logged = true;
    } else {
        s_uniform_container_f60_logged = true;
    }
    frame = at0 ? 0u : 60u;
    if (s_mvp_param != NULL) {
        gs_log("[gxm-scene] uniform container f%u mvp: containerIndex=%u arraySize=%u "
               "type=0x%x resourceIndex=%u (real SDK values; not a semantic guess)",
               frame, sceGxmProgramParameterGetContainerIndex(s_mvp_param),
               sceGxmProgramParameterGetArraySize(s_mvp_param),
               (unsigned)sceGxmProgramParameterGetType(s_mvp_param),
               sceGxmProgramParameterGetResourceIndex(s_mvp_param));
    } else {
        gs_log("[gxm-scene] uniform container f%u mvp: parameter NULL (no value claimed)",
               frame);
    }
    if (s_tint_param != NULL) {
        gs_log("[gxm-scene] uniform container f%u tint: containerIndex=%u arraySize=%u "
               "type=0x%x resourceIndex=%u (real SDK values; not a semantic guess)",
               frame, sceGxmProgramParameterGetContainerIndex(s_tint_param),
               sceGxmProgramParameterGetArraySize(s_tint_param),
               (unsigned)sceGxmProgramParameterGetType(s_tint_param),
               sceGxmProgramParameterGetResourceIndex(s_tint_param));
    } else {
        gs_log("[gxm-scene] uniform container f%u tint: parameter NULL (no value claimed)",
               frame);
    }
}

static void gs_uniform_fail_log(const char *who, unsigned int id, const char *step, int rc) {
    if (id == GS_UNIFORM_NO_ID) {
        gs_log("[gxm-scene] %s %s rc=0x%x", who, step, (unsigned)rc);
    } else {
        gs_log("[gxm-scene] %s%u %s rc=0x%x", who, id, step, (unsigned)rc);
    }
}

static int gs_uniform_bind(bool vertex_stage, const char *who, unsigned int id,
                           const SceGxmProgramParameter *param, const float *data,
                           unsigned int components, void **out_buffer) {
    const SceGxmProgram *prog;
    unsigned char *slot;
    unsigned int container;
    unsigned int slot_bytes;
    unsigned int slot_off;
    unsigned int need_bytes;
    unsigned int patcher_used;
    void *vbuf = NULL;
    void *fbuf = NULL;
    int rc;

    if (out_buffer != NULL) {
        *out_buffer = NULL;
    }
    gs_uniform_container_log();
    if (param == NULL) {
        gs_log("[gxm-scene] %s uniform parameter is NULL; no upload and no Draw state "
               "changed", who);
        return GS_FRAME_LOCAL_REFUSAL;
    }
    container = sceGxmProgramParameterGetContainerIndex(param);
    if (container == 0u) {
        if (vertex_stage) {
            rc = sceGxmReserveVertexDefaultUniformBuffer(s_ctx, &vbuf);
            if (rc != 0 || vbuf == NULL) {
                rc = rc != 0 ? rc : (int)SCE_GXM_ERROR_DRIVER;
                gs_uniform_fail_log(who, id, "reserve vertex default uniform", rc);
                return rc;
            }
            rc = sceGxmSetUniformDataF(vbuf, param, 0u, components, data);
            if (rc != 0) {
                gs_uniform_fail_log(who, id, "set mvp into default UB", rc);
                return rc;
            }
            rc = sceGxmSetVertexDefaultUniformBuffer(s_ctx, vbuf);
            if (rc != 0) {
                gs_uniform_fail_log(who, id, "bind vertex default UB", rc);
                return rc;
            }
            if (out_buffer != NULL) {
                *out_buffer = vbuf;
            }
        } else {
            rc = sceGxmReserveFragmentDefaultUniformBuffer(s_ctx, &fbuf);
            if (rc != 0 || fbuf == NULL) {
                rc = rc != 0 ? rc : (int)SCE_GXM_ERROR_DRIVER;
                gs_uniform_fail_log(who, id, "reserve fragment default uniform", rc);
                return rc;
            }
            rc = sceGxmSetUniformDataF(fbuf, param, 0u, components, data);
            if (rc != 0) {
                gs_uniform_fail_log(who, id, "set tint into default UB", rc);
                return rc;
            }
            rc = sceGxmSetFragmentDefaultUniformBuffer(s_ctx, fbuf);
            if (rc != 0) {
                gs_uniform_fail_log(who, id, "bind fragment default UB", rc);
                return rc;
            }
            if (out_buffer != NULL) {
                *out_buffer = fbuf;
            }
        }
        return 0;
    }
    /* Nonzero container: the default UB is not where this parameter is read from. */
    if (container >= SCE_GXM_MAX_UNIFORM_BUFFERS) {
        gs_log("[gxm-scene] %s containerIndex=%u outside SCE_GXM_MAX_UNIFORM_BUFFERS=%u; "
               "no upload", who, container, (unsigned)SCE_GXM_MAX_UNIFORM_BUFFERS);
        return GS_FRAME_LOCAL_REFUSAL;
    }
    slot_bytes = vertex_stage ? GS_UBUF_VERT_SLOT_BYTES : GS_UBUF_FRAG_SLOT_BYTES;
    slot_off = vertex_stage ? GS_UBUF_VERT_SLOT_OFF : GS_UBUF_FRAG_SLOT_OFF;
    need_bytes = components * 4u;
    prog = vertex_stage ? sceGxmVertexProgramGetProgram(s_vp)
                        : sceGxmFragmentProgramGetProgram(s_fp);
    if (prog == NULL || need_bytes > slot_bytes ||
        sceGxmProgramGetDefaultUniformBufferSize(prog) > slot_bytes) {
        gs_log("[gxm-scene] %s own UB refusal: need=%u B slot=%u B defaultUB=%u B prog=%s",
               who, need_bytes, slot_bytes,
               prog != NULL ? sceGxmProgramGetDefaultUniformBufferSize(prog) : 0u,
               prog != NULL ? "present" : "NULL");
        return GS_FRAME_LOCAL_REFUSAL;
    }
    patcher_used = (s_patcher != NULL)
                       ? sceGxmShaderPatcherGetBufferMemAllocated(s_patcher) : GS_UBUF_BYTES;
    if (patcher_used > slot_off) {
        gs_log("[gxm-scene] %s own UB refusal: patcher bufferMem used=%u B crosses slot "
               "start=%u B; no overlapping write", who, patcher_used, slot_off);
        return GS_FRAME_LOCAL_REFUSAL;
    }
    slot = (unsigned char *)s_blks[GS_IDX_UBUF].base + slot_off + container * slot_bytes;
    rc = sceGxmSetUniformDataF(slot, param, 0u, components, data);
    if (rc != 0) {
        gs_uniform_fail_log(who, id, vertex_stage ? "set mvp into own UB"
                                                  : "set tint into own UB", rc);
        return rc;
    }
    if (vertex_stage) {
        rc = sceGxmSetVertexUniformBuffer(s_ctx, container, slot);
        if (rc != 0) {
            gs_uniform_fail_log(who, id, "bind vertex uniform buffer", rc);
            return rc;
        }
    } else {
        rc = sceGxmSetFragmentUniformBuffer(s_ctx, container, slot);
        if (rc != 0) {
            gs_uniform_fail_log(who, id, "bind fragment uniform buffer", rc);
            return rc;
        }
    }
    if (s_frame_index == 0u || s_frame_index == 60u) {
        gs_log("[gxm-scene] %s own UB %s container=%u addr=%08x setRc=0x0 bindRc=0x0",
               who, vertex_stage ? "vertex" : "fragment", container,
               (unsigned)(uintptr_t)slot);
    }
    if (out_buffer != NULL) {
        *out_buffer = slot;
    }
    return 0;
}

static int gs_uniform_bind_mvp(const char *who, unsigned int id, const float *mvp,
                               void **out_buffer) {
    return gs_uniform_bind(true, who, id, s_mvp_param, mvp, s_mvp_comp, out_buffer);
}

static int gs_uniform_bind_tint(const char *who, unsigned int id, const float *tint,
                                void **out_buffer) {
    return gs_uniform_bind(false, who, id, s_tint_param, tint, s_tint_comp, out_buffer);
}

/* v47 `blend`: draw through the patched fragment program that carries the alpha-blend state
 * (the same one the gizmo backdrop uses; GXM takes blending from the fragment program, so a
 * mesh is blended by choosing that program, exactly as the backdrop is).  Used for the meshes
 * whose sheet is an ALPHA MASK -- tex_is_alpha_mask in the packer measured kumo01/kumo03 as
 * white_block_share 1.00 with colour_min 255 and alpha spanning 0..255: the alpha IS the
 * cloud, so drawn opaque the quad is flat white and the sky behind it disappears, which is
 * the device report 'the sky still has no texture'.  Falls back to the opaque program when no
 * blended program exists, so the worst case is today's behaviour. */
static unsigned int gs_mesh_tex_flags(const GxmScenePack *pack, unsigned int index) {
    if (pack == NULL || pack->textures == NULL || index >= pack->mesh_count) {
        return 0u;
    }
    if (pack->meshes[index].texture_index >= pack->texture_count) {
        return 0u;
    }
    return pack->textures[pack->meshes[index].texture_index].flags;
}

static bool gs_mesh_alpha_mask(const GxmScenePack *pack, unsigned int index) {
    return (gs_mesh_tex_flags(pack, index) &
            (GS_TEX_FLAG_ALPHA_MASK | GS_TEX_FLAG_CUTOUT)) != 0u;
}

/* 0 = sky/distant background, 1 = opaque, 2 = alpha mask/cutout. */
static unsigned int gs_mesh_pass(const GxmScenePack *pack, unsigned int index) {
    unsigned int flags = gs_mesh_tex_flags(pack, index);

    if ((flags & GS_TEX_FLAG_SKY) != 0u) {
        return 0u;
    }
    if ((flags & (GS_TEX_FLAG_ALPHA_MASK | GS_TEX_FLAG_CUTOUT)) != 0u) {
        return 2u;
    }
    return 1u;
}

static int gs_draw_mesh(const GxmScenePack *pack, unsigned int index, const float viewproj[16],
                        const SceGxmTexture *textures, const void *vertex_data, bool blend) {
    const GxmSceneMesh *m = &pack->meshes[index];
    const unsigned char *base = (const unsigned char *)s_blks[GS_IDX_PACK].base;
    const void *stream = vertex_data != NULL ? vertex_data
                                             : (const void *)(base + m->vertex_offset);
    float mvp[16];
    void *vbuf = NULL;
    void *fbuf = NULL;
    int rc;

    /* v45: never index the texture array with an unchecked pack field.  A mesh whose
     * texture_index is past the pack's texture count (or past this renderer's array) is
     * skipped and named -- that is a pack/renderer disagreement, not something to draw with
     * slot 0 and hope.  The guard runs BEFORE the blend program is bound: returning here must
     * not leave s_fp_bg installed for the meshes that follow. */
    if (m->texture_index >= pack->texture_count ||
        m->texture_index >= GXM_SCENE_TEXTURE_COUNT) {
        gs_log("[gxm-scene] mesh%u tex=%u is outside the pack (%u textures) / this renderer "
               "(%u slots): mesh skipped", index, m->texture_index, pack->texture_count,
               (unsigned)GXM_SCENE_TEXTURE_COUNT);
        return 0;
    }

    if (blend && s_fp_bg != NULL) {
        sceGxmSetFragmentProgram(s_ctx, s_fp_bg); /* returns void; checked after the draw */
    }
    /* v46: GS_MAX_MESHES is not a power of two, and v44 masked the index with
     * `index & (GS_MAX_MESHES - 1u)` -- which folded meshes 8..15 onto slots 0..7, so eight
     * of the twenty meshes never printed their texture and the device log looked as if they
     * had not been drawn at all.  A modulo cannot collide below the array size. */
    if (!s_mesh_tex_logged[index % GS_MAX_MESHES]) {
        s_mesh_tex_logged[index % GS_MAX_MESHES] = true;
        gs_log("[gxm-scene] mesh%u tex=%u (%s)", index, m->texture_index,
               (pack->texture_names != NULL && pack->texture_names[m->texture_index] != NULL)
                   ? pack->texture_names[m->texture_index] : "(unnamed)");
    }
    gs_mvp(mvp, viewproj, m->model);

    /* v63: the helper resolves the parameter's REAL container; container 0 keeps the exact
     * default-UB path, a nonzero container uses the renderer's own UB slot.  A nonzero rc
     * is logged by the helper and aborts exactly like the three calls did. */
    rc = gs_uniform_bind_mvp("mesh", index, mvp, &vbuf);
    if (rc != 0) {
        gs_log("[gxm-scene] mesh%u bind uniform mvp rc=0x%x", index, (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = gs_uniform_bind_tint("mesh", index, gs_white, &fbuf);
    if (rc != 0) {
        gs_log("[gxm-scene] mesh%u bind uniform tint rc=0x%x", index, (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = sceGxmSetVertexStream(s_ctx, 0u, stream);
    if (rc != 0) {
        gs_log("[gxm-scene] mesh%u set vertex stream rc=0x%x", index, (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = sceGxmSetFragmentTexture(s_ctx, 0u, &textures[m->texture_index]);
    if (rc != 0) {
        gs_log("[gxm-scene] mesh%u set texture rc=0x%x", index, (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = gs_draw_submit(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
                        (const unsigned short *)(const void *)(base + m->index_offset),
                        m->index_count);
    if (rc != 0) {
        gs_log("[gxm-scene] mesh%u draw rc=0x%x (%u indices)", index, (unsigned)rc,
               m->index_count);
        return gs_scene_abort(rc);
    }
    if (blend && s_fp_bg != NULL) {
        /* Leave the state exactly as found: the bone lines, gizmo and sky gradient all run
         * after the meshes and expect the unblended program. */
        sceGxmSetFragmentProgram(s_ctx, s_fp);
    }
    return 0;
}

/* Five per-material index ranges of meshes[0], all drawn from the SAME posed skin stream and
 * model0.  pass: 0 = sky/distant background, 1 = opaque, 2 = alpha/cutout. */
static int gs_draw_actor_pass(const GxmScenePack *pack, const float viewproj[16],
                              const SceGxmTexture *textures, unsigned int pass) {
    const GxmSceneMesh *m = &pack->meshes[0];
    const unsigned char *base = (const unsigned char *)s_blks[GS_IDX_PACK].base;
    const void *stream = (const void *)s_blks[GS_IDX_SKIN].base;
    float mvp[16];
    void *vbuf = NULL;
    void *fbuf = NULL;
    unsigned int b;
    int rc;

    if (!s_skin_ready || pack->actor_batches == NULL || pack->actor_batch_count == 0u) {
        return 0;
    }
    gs_mvp(mvp, viewproj, m->model);
    for (b = 0u; b < pack->actor_batch_count; b++) {
        const GxmSceneActorBatch *batch = &pack->actor_batches[b];
        unsigned int flags;
        unsigned int want;
        bool blend;
        const char *name;

        if (batch->texture_index >= pack->texture_count) {
            gs_log("[gxm-scene] actor batch %u tex=%u is outside the pack (%u textures): "
                   "batch skipped", b, batch->texture_index, pack->texture_count);
            continue;
        }
        flags = pack->textures[batch->texture_index].flags;
        blend = (flags & (GS_TEX_FLAG_ALPHA_MASK | GS_TEX_FLAG_CUTOUT)) != 0u;
        want = (flags & GS_TEX_FLAG_SKY) != 0u ? 0u : (blend ? 2u : 1u);
        if (want != pass) {
            continue;
        }
        if ((batch->index_offset & 1u) != 0u || batch->index_count == 0u ||
            batch->index_offset + batch->index_count * 2u > m->index_count * 2u) {
            gs_log("[gxm-scene] actor batch %u range %u+%u is outside mesh0 (%u indices)",
                   b, batch->index_offset, batch->index_count, m->index_count);
            continue;
        }
        if (blend && s_fp_bg != NULL) {
            sceGxmSetFragmentProgram(s_ctx, s_fp_bg);
        }
        rc = gs_uniform_bind_mvp("actor batch ", b, mvp, &vbuf);
        if (rc != 0) {
            gs_log("[gxm-scene] actor batch %u bind uniform mvp rc=0x%x", b,
                   (unsigned)rc);
            return gs_scene_abort(rc);
        }
        rc = gs_uniform_bind_tint("actor batch ", b, gs_white, &fbuf);
        if (rc != 0) {
            gs_log("[gxm-scene] actor batch %u bind uniform tint rc=0x%x", b,
                   (unsigned)rc);
            return gs_scene_abort(rc);
        }
        rc = sceGxmSetVertexStream(s_ctx, 0u, stream);
        if (rc != 0) {
            gs_log("[gxm-scene] actor batch %u set vertex stream rc=0x%x", b,
                   (unsigned)rc);
            return gs_scene_abort(rc);
        }
        rc = sceGxmSetFragmentTexture(s_ctx, 0u, &textures[batch->texture_index]);
        if (rc != 0) {
            gs_log("[gxm-scene] actor batch %u set texture rc=0x%x", b, (unsigned)rc);
            return gs_scene_abort(rc);
        }
        name = (pack->texture_names != NULL) ? pack->texture_names[batch->texture_index]
                                             : "(unnamed)";
        if (!s_mesh_tex_logged[0]) {
            s_mesh_tex_logged[0] = true;
            gs_log("[gxm-scene] actor batch sheet: tex=%u (%s)",
                   batch->texture_index, name != NULL ? name : "(unnamed)");
        }
        rc = gs_draw_submit(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
                            (const unsigned short *)(const void *)(
                                base + m->index_offset + batch->index_offset),
                            batch->index_count);
        if (rc != 0) {
            gs_log("[gxm-scene] actor batch %u draw rc=0x%x (%u indices)", b,
                   (unsigned)rc, batch->index_count);
            return gs_scene_abort(rc);
        }
        if (blend && s_fp_bg != NULL) {
            sceGxmSetFragmentProgram(s_ctx, s_fp);
        }
    }
    return 0;
}

static int gs_draw_bones(const GxmScenePack *pack, const float viewproj[16],
                         const SceGxmTexture *textures) {
    const GxmSceneMesh *m = &pack->meshes[0];
    const unsigned char *base = (const unsigned char *)s_blks[GS_IDX_BONES].base;
    const unsigned short *indices = (const unsigned short *)(const void *)(base + GS_BONE_BYTES);
    float mvp[16];
    void *vbuf = NULL;
    void *fbuf = NULL;
    unsigned int index_count;
    int rc;

    if (!s_skin_ready || s_bone_segments == 0u) {
        return 0;
    }
    index_count = s_bone_segments * 2u;
    /* v45: the same bounds guard as gs_draw_mesh, before textures[] is touched; an invalid
     * pack slot skips the skeleton instead of sampling outside the renderer's array. */
    if (m->texture_index >= pack->texture_count ||
        m->texture_index >= GXM_SCENE_TEXTURE_COUNT) {
        gs_log("[gxm-scene] bones tex=%u is outside the pack (%u textures) / this renderer "
               "(%u slots): bones skipped", m->texture_index, pack->texture_count,
               (unsigned)GXM_SCENE_TEXTURE_COUNT);
        return 0;
    }
    /* v43: the bone vertices are in raw mesh0 space and the pivots are the weighted
     * vertices' centroids, so the bone lines take mesh0's model matrix unchanged --
     * mvp_bones == mvp_mesh0, one chain with no rotation inserted.  v42's Rx180 is gone;
     * it turned the skeleton about the raw origin and threw it under the model. */
    gs_mvp(mvp, viewproj, m->model);
    if (!s_bones_share_logged) {
        s_bones_share_logged = true;
        gs_log("[gxm-scene] bones: pivots from weighted vertices (%u direct, %u from "
               "ancestor)", pack->pivot_direct, pack->pivot_from_ancestor);
        /* Printed from the matrix actually uploaded: the bones multiply the same
         * proj*view*model0 as mesh0, and the numbers below are that shared matrix. */
        gs_log("[gxm-scene] bones mvp = proj*view*model0 == mesh0 mvp (mvp[5]=%s, "
               "mvp[15]=%s, %u bbox-centre pivots)",
               gs_fx((double)mvp[5]), gs_fx((double)mvp[15]), pack->pivot_bbox_center);
    }

    rc = gs_uniform_bind_mvp("bones", GS_UNIFORM_NO_ID, mvp, &vbuf);
    if (rc != 0) {
        gs_log("[gxm-scene] bones bind uniform mvp rc=0x%x", (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = gs_uniform_bind_tint("bones", GS_UNIFORM_NO_ID, gs_bone_tint, &fbuf);
    if (rc != 0) {
        gs_log("[gxm-scene] bones bind uniform tint rc=0x%x", (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = sceGxmSetVertexStream(s_ctx, 0u, base);
    if (rc != 0) {
        gs_log("[gxm-scene] bones set vertex stream rc=0x%x", (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = sceGxmSetFragmentTexture(s_ctx, 0u, &textures[m->texture_index]);
    if (rc != 0) {
        gs_log("[gxm-scene] bones set texture rc=0x%x", (unsigned)rc);
        return gs_scene_abort(rc);
    }
    /* The lines lie inside the body, so a plain LESS test against the already-drawn monster
       would hide every one of them.  Pass 1 is the required LESS draw (it also proves the
       state path); pass 2 repeats the same stream with ALWAYS so the skeleton stays visible
       through the surface -- that second pass is what the screenshot can actually show. */
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    rc = gs_draw_submit(SCE_GXM_PRIMITIVE_LINES, SCE_GXM_INDEX_FORMAT_U16, indices,
                        index_count);
    if (rc != 0) {
        gs_log("[gxm-scene] bones draw (LESS) rc=0x%x (%u indices)", (unsigned)rc, index_count);
        return gs_scene_abort(rc);
    }
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    rc = gs_draw_submit(SCE_GXM_PRIMITIVE_LINES, SCE_GXM_INDEX_FORMAT_U16, indices,
                        index_count);
    if (rc != 0) {
        gs_log("[gxm-scene] bones draw (ALWAYS) rc=0x%x (%u indices)", (unsigned)rc,
               index_count);
        return gs_scene_abort(rc);
    }
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    return 0;
}

/* The gizmo's matrix: the camera's rotation with no translation, orthographic, scaled and
 * shifted into the fixed top-right box.  Rows 0 and 1 of the view matrix are its right and
 * up axes, so applying them to the world axes is exactly "turn with the camera".  The y
 * term carries `ysign`, the same sign the scene projection was given, so an axis pointing
 * at the sky points at the panel's top edge on screen. */
static void gs_gizmo_matrix(float m[16], const float view[16], float ysign) {
    const float cx = (GS_GIZMO_X0 + GS_GIZMO_X1) * 0.5f / (GS_W * 0.5f) - 1.0f;
    const float cy = (GS_GIZMO_Y0 + GS_GIZMO_Y1) * 0.5f / (GS_H * 0.5f) - 1.0f;
    const float sx = (GS_GIZMO_X1 - GS_GIZMO_X0) * 0.5f / (GS_W * 0.5f);
    const float sy = (GS_GIZMO_Y1 - GS_GIZMO_Y0) * 0.5f / (GS_H * 0.5f);

    m[0] = sx * view[0];
    m[1] = sx * view[1];
    m[2] = sx * view[2];
    m[3] = cx;
    m[4] = ysign * sy * view[4];
    m[5] = ysign * sy * view[5];
    m[6] = ysign * sy * view[6];
    m[7] = cy;
    m[8] = 0.0f;
    m[9] = 0.0f;
    m[10] = 0.0f;
    m[11] = 0.5f; /* mid depth: the gizmo is never depth-tested */
    m[12] = 0.0f;
    m[13] = 0.0f;
    m[14] = 0.0f;
    m[15] = 1.0f;
}

/* v43 sky: the CPU-written 8x64 gradient, initialised once.  Linear layout, mips=1, CLAMP on
 * both axes -- the only sampler state a full-panel 0..1 quad needs. */
static bool gs_sky_tex_init(void) {
    const unsigned char *data =
        (const unsigned char *)s_blks[GS_IDX_OVERLAY].base + GS_OVL_SKY_GRAD;
    int rc;

    memset(&s_sky_tex, 0, sizeof s_sky_tex);
    rc = sceGxmTextureInitLinear(&s_sky_tex, data, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_RGBA,
                                 GS_SKY_GRAD_W, GS_SKY_GRAD_H, 1u);
    gs_log("[gxm-scene] sky gradient %ux%u U8U8U8U8 init linear rc=0x%x",
           (unsigned)GS_SKY_GRAD_W, (unsigned)GS_SKY_GRAD_H, (unsigned)rc);
    if (rc != 0) {
        return false;
    }
    rc = sceGxmTextureSetMinFilter(&s_sky_tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    if (rc != 0) {
        gs_log("[gxm-scene] sky gradient min filter rc=0x%x", (unsigned)rc);
        return false;
    }
    rc = sceGxmTextureSetMagFilter(&s_sky_tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    if (rc != 0) {
        gs_log("[gxm-scene] sky gradient mag filter rc=0x%x", (unsigned)rc);
        return false;
    }
    rc = sceGxmTextureSetUAddrMode(&s_sky_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    if (rc != 0) {
        gs_log("[gxm-scene] sky gradient u addr rc=0x%x", (unsigned)rc);
        return false;
    }
    rc = sceGxmTextureSetVAddrMode(&s_sky_tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    if (rc != 0) {
        gs_log("[gxm-scene] sky gradient v addr rc=0x%x", (unsigned)rc);
        return false;
    }
    return true;
}

/* The sky: the CPU gradient on the full-panel quad, drawn before any 3D content with both
 * depth test and depth write off, so nothing can be behind it and it writes nothing.  v43
 * removed the old single-sheet sky quad; v56 keeps this U8U8U8U8 linear gradient unchanged
 * as the layer behind the packed sky/cloud/haze sheets. */
static int gs_draw_sky(const GxmScenePack *pack, const SceGxmTexture *textures) {
    const unsigned char *base = (const unsigned char *)s_blks[GS_IDX_OVERLAY].base;
    const unsigned short *indices =
        (const unsigned short *)(const void *)(base + GS_OVL_SKY_INDEX);
    void *vbuf = NULL;
    void *fbuf = NULL;
    int rc;

    /* v44: the sky prims are real stage geometry now -- each one is drawn by gs_draw_mesh
       with the sheet its MRL material names.  The CPU gradient is only the fallback for a
       pack that could not carry a sky sheet (sky_texture == 0). */
    if (pack != NULL && pack->sky_texture != 0u && !s_sky_logged) {
        gs_log("[gxm-scene] sky: original geometry via texture %u (%u prims), gradient kept "
               "as the layer behind it", pack->sky_texture, pack->sky_prims);
    }
    /* v47: the gradient is drawn even when the pack carries sky sheets.  The clouds and fog
       (kumo01/kumo03/kiri00) are alpha masks whose colour is pure white, so what the eye reads
       as 'the sky' is gradient + those quads; skipping the gradient because one sky sheet
       exists left the region on the clear colour and the atmosphere quads on flat white -- the
       device report 'sky still has no texture'.  Depth test is forced always and depth write is
       off below, so this stays a background layer." */
    (void)pack;
    (void)textures;
    if (!s_sky_tex_ready) {
        if (!s_sky_logged) {
            s_sky_logged = true;
            gs_log("[gxm-scene] sky: gradient texture unavailable, panel keeps the clear "
                   "colour");
        }
        return 0;
    }
    if (!s_sky_logged) {
        s_sky_logged = true;
        gs_log("[gxm-scene] sky: procedural gradient 8x64 drawn first; packed sky/cloud/haze "
               "sheets blend over it");
        gs_log("[gxm-scene] sky: U8U8U8U8 linear, mips=1, CLAMP sampler, quad uv 0..1, "
               "top (%u,%u,%u) -> horizon (%u,%u,%u)", (unsigned)GS_SKY_TOP_R,
               (unsigned)GS_SKY_TOP_G, (unsigned)GS_SKY_TOP_B,
               (unsigned)GS_SKY_HORIZON_R, (unsigned)GS_SKY_HORIZON_G,
               (unsigned)GS_SKY_HORIZON_B);
    }
    /* v63: same helper as every original draw; vbuf/fbuf keep pointing at the buffer the
     * floats were written to (default UB for container 0, own slot otherwise), so the v60
     * snapshot below still copies the words that were actually uploaded. */
    rc = gs_uniform_bind_mvp("sky", GS_UNIFORM_NO_ID, gs_identity, &vbuf);
    if (rc != 0) {
        gs_log("[gxm-scene] sky bind uniform mvp rc=0x%x", (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = gs_uniform_bind_tint("sky", GS_UNIFORM_NO_ID, gs_white, &fbuf);
    if (rc != 0) {
        gs_log("[gxm-scene] sky bind uniform tint rc=0x%x", (unsigned)rc);
        return gs_scene_abort(rc);
    }
    /* v60: CPU snapshot only, after both uniform uploads/binds succeeded and before the sky
     * draw.  The words are copied as u32 so no float vararg or strict-aliasing rule is bent;
     * this says what the CPU wrote, not that the GPU consumed it.  The upload stays 16/4. */
    if (s_frame_index == 0u || s_frame_index == 60u) {
        const SceGxmProgram *vprog = sceGxmVertexProgramGetProgram(s_vp);
        const SceGxmProgram *fprog = sceGxmFragmentProgramGetProgram(s_fp);
        unsigned int vbuf_size =
            vprog != NULL ? sceGxmProgramGetDefaultUniformBufferSize(vprog) : 0u;
        unsigned int fbuf_size =
            fprog != NULL ? sceGxmProgramGetDefaultUniformBufferSize(fprog) : 0u;
        uint32_t vb_words[16];
        uint32_t fb_words[4];
        unsigned int wi;

        memcpy(vb_words, vbuf, sizeof vb_words);
        memcpy(fb_words, fbuf, sizeof fb_words);
        gs_log("[gxm-scene] sky uniform f%u: vbuf=%08x fbuf=%08x upload=%u/%u "
               "defaultUniformBufferSize vprog=%u fprog=%u (raw, no unit assumed)",
               s_frame_index, (unsigned)(uintptr_t)vbuf, (unsigned)(uintptr_t)fbuf,
               s_mvp_comp, s_tint_comp, vbuf_size, fbuf_size);
        for (wi = 0u; wi < 16u; wi += 4u) {
            gs_log("[gxm-scene] sky vbuf f%u w[%u..%u]=%08x %08x %08x %08x", s_frame_index,
                   wi, wi + 3u, (unsigned)vb_words[wi], (unsigned)vb_words[wi + 1u],
                   (unsigned)vb_words[wi + 2u], (unsigned)vb_words[wi + 3u]);
        }
        gs_log("[gxm-scene] sky fbuf f%u w[0..3]=%08x %08x %08x %08x", s_frame_index,
               (unsigned)fb_words[0], (unsigned)fb_words[1], (unsigned)fb_words[2],
               (unsigned)fb_words[3]);
        gs_log("[gxm-scene] sky params: mvp type=0x%x res=%u; tint type=0x%x res=%u "
               "(read-only)", (unsigned)sceGxmProgramParameterGetType(s_mvp_param),
               sceGxmProgramParameterGetResourceIndex(s_mvp_param),
               (unsigned)sceGxmProgramParameterGetType(s_tint_param),
               sceGxmProgramParameterGetResourceIndex(s_tint_param));
    }
    rc = sceGxmSetVertexStream(s_ctx, 0u, base + GS_OVL_SKY_VERT);
    if (rc != 0) {
        gs_log("[gxm-scene] sky set vertex stream rc=0x%x", (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = sceGxmSetFragmentTexture(s_ctx, 0u, &s_sky_tex);
    if (rc != 0) {
        gs_log("[gxm-scene] sky set texture rc=0x%x", (unsigned)rc);
        return gs_scene_abort(rc);
    }
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    /* GXM has no "depth test off" switch: the always-passing compare is that state. */
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    s_sky_draw_calls++;
    s_sky_vert_addr = (unsigned)(uintptr_t)(base + GS_OVL_SKY_VERT);
    s_sky_index_addr = (unsigned)(uintptr_t)indices;
    s_sky_index_count = GS_SKY_VERTICES;
    rc = gs_draw_submit(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices,
                        GS_SKY_VERTICES);
    if (rc != 0) {
        gs_log("[gxm-scene] sky draw rc=0x%x", (unsigned)rc);
        return gs_scene_abort(rc);
    }
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    return 0;
}

/* The axis gizmo: three SCE_GXM_PRIMITIVE_LINES draws through the same program pair, one
 * tint per axis, in the fixed top-right box.  It is drawn last with the compare forced to
 * always-pass and no depth write, so it is never hidden by the scene and never occludes it.
 *
 * v45 adds the backdrop FIRST: a black quad over the same box at alpha 0.55, drawn through a
 * second patched fragment program that carries the blend state (GXM takes blending from the
 * fragment program, there is no runtime blend switch).  Depth is ALWAYS and depth write stays
 * off, so the panel behind the gizmo is darkened and nothing else in the scene is touched.
 * The program is switched back to the unblended one before the three axis lines.
 *
 * v45 also fixes why the Z axis was invisible: see the index list in gs_overlay_init -- the
 * per-axis index values are now 0/1 relative to that axis's own two-vertex stream. */
static int gs_draw_gizmo(const float view[16]) {
    static const float tints[GS_GIZMO_AXES][4] = {
        {1.0f, 0.0f, 0.0f, 1.0f}, /* +X red */
        {0.0f, 1.0f, 0.0f, 1.0f}, /* +Y green */
        {0.0f, 0.0f, 1.0f, 1.0f}, /* +Z blue */
    };
    static const float bg_tint[4] = {0.0f, 0.0f, 0.0f, GS_GIZMO_BG_ALPHA};
    const unsigned char *base = (const unsigned char *)s_blks[GS_IDX_OVERLAY].base;
    const unsigned short *indices =
        (const unsigned short *)(const void *)(base + GS_OVL_GIZMO_INDEX);
    const unsigned short *bg_indices =
        (const unsigned short *)(const void *)(base + GS_OVL_GIZMO_BG_INDEX);
    const float ysign = s_proj_y_flipped ? -1.0f : 1.0f;
    float gizmo[16];
    void *vbuf = NULL;
    void *fbuf = NULL;
    unsigned int axis;
    unsigned int drew = 0u;
    int rc;

    if (!s_white_tex_ready) {
        return 0;
    }
    gs_gizmo_matrix(gizmo, view, ysign);
    rc = gs_uniform_bind_mvp("gizmo", GS_UNIFORM_NO_ID, gizmo, &vbuf);
    if (rc != 0) {
        gs_log("[gxm-scene] gizmo bind uniform mvp rc=0x%x", (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = sceGxmSetFragmentTexture(s_ctx, 0u, &s_white_tex);
    if (rc != 0) {
        gs_log("[gxm-scene] gizmo set texture rc=0x%x", (unsigned)rc);
        return gs_scene_abort(rc);
    }
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);

    /* v45 backdrop first, so the three lines land on top of it.  It uploads the identity mvp
     * (the quad is already in clip space) and its own fragment program, then gs_draw_gizmo
     * switches the plain program back for the axes. */
    if (s_fp_bg != NULL) {
        sceGxmSetFragmentProgram(s_ctx, s_fp_bg);
        rc = gs_uniform_bind_mvp("gizmo bg", GS_UNIFORM_NO_ID, gs_identity, &vbuf);
        if (rc != 0) {
            gs_log("[gxm-scene] gizmo bg bind uniform mvp rc=0x%x", (unsigned)rc);
            return gs_scene_abort(rc);
        }
        rc = gs_uniform_bind_tint("gizmo bg", GS_UNIFORM_NO_ID, bg_tint, &fbuf);
        if (rc != 0) {
            gs_log("[gxm-scene] gizmo bg bind uniform tint rc=0x%x", (unsigned)rc);
            return gs_scene_abort(rc);
        }
        rc = sceGxmSetVertexStream(s_ctx, 0u, base + GS_OVL_GIZMO_BG_VERT);
        if (rc != 0) {
            gs_log("[gxm-scene] gizmo bg set vertex stream rc=0x%x", (unsigned)rc);
            return gs_scene_abort(rc);
        }
        rc = gs_draw_submit(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
                            bg_indices, GS_OVL_GIZMO_BG_INDICES);
        if (rc != 0) {
            gs_log("[gxm-scene] gizmo bg draw rc=0x%x", (unsigned)rc);
            return gs_scene_abort(rc);
        }
        sceGxmSetFragmentProgram(s_ctx, s_fp);

        /* v46 -- the reason the whole gizmo went wrong the moment the backdrop appeared.
         * The backdrop uploads the IDENTITY matrix into the vertex default uniform buffer
         * (its quad is already in clip space), and that buffer is per draw state, not per
         * program: switching the fragment program back does NOT restore the gizmo matrix.
         * Without this re-upload all three axes were drawn with mvp = identity, i.e. three
         * unit lines out of the middle of the panel instead of the box in the corner -- and
         * because each line starts at the same origin, one of them (Z, foreshortened to a
         * point at this camera angle) simply vanished from view. */
        rc = gs_uniform_bind_mvp("gizmo axes", GS_UNIFORM_NO_ID, gizmo, &vbuf);
        if (rc != 0) {
            gs_log("[gxm-scene] gizmo axes bind uniform mvp rc=0x%x", (unsigned)rc);
            return gs_scene_abort(rc);
        }
        rc = sceGxmSetVertexStream(s_ctx, 0u, base + GS_OVL_GIZMO_VERT);
        if (rc != 0) {
            gs_log("[gxm-scene] gizmo axes set vertex stream rc=0x%x", (unsigned)rc);
            return gs_scene_abort(rc);
        }
    }

    for (axis = 0u; axis < GS_GIZMO_AXES; axis++) {
        rc = gs_uniform_bind_tint("gizmo axis ", axis, tints[axis], &fbuf);
        if (rc != 0) {
            gs_log("[gxm-scene] gizmo axis %u bind uniform tint rc=0x%x", axis,
                   (unsigned)rc);
            return gs_scene_abort(rc);
        }
        rc = sceGxmSetVertexStream(s_ctx, 0u,
                                   base + GS_OVL_GIZMO_VERT + axis * 2u * GS_VERTEX_BYTES);
        if (rc != 0) {
            gs_log("[gxm-scene] gizmo%u set vertex stream rc=0x%x", axis, (unsigned)rc);
            return gs_scene_abort(rc);
        }
        rc = gs_draw_submit(SCE_GXM_PRIMITIVE_LINES, SCE_GXM_INDEX_FORMAT_U16,
                            indices + axis * 2u, 2u);
        if (rc != 0) {
            gs_log("[gxm-scene] gizmo%u draw rc=0x%x", axis, (unsigned)rc);
            return gs_scene_abort(rc);
        }
        drew++;
    }
    if (!s_gizmo_logged) {
        s_gizmo_logged = true;
        gs_log("[gxm-scene] gizmo drew %u lines (X red, Y green, Z blue) + backdrop %s, "
               "matrix rebound after the backdrop: %s",
               drew, s_fp_bg != NULL ? "alpha=0.55 black" : "skipped (no blend program)",
               s_fp_bg != NULL ? "yes" : "not needed");
    }
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    return 0;
}

/* v62: the Scene62 calibration control's own GXP pair.  calibration_tri_vs.cg has only a
 * `float4 in_pos` input and calibration_tri_fs.cg returns the constant cyan (0,1,1,1); both
 * were compiled offline by SceShaccCg3.0 and embedded as calibration_tri_{v,f}_gxp by
 * calibration_tri_gxp.h.  There is no uniform and no texture, so no mvp/tint parameter is
 * looked up and no default uniform buffer is reserved for these programs.
 *
 * Every step logs its REAL rc (and the real in_pos resourceIndex); any pointer already
 * produced is kept for gs_teardown().  A failure only leaves s_tri_ready false: it never
 * replaces s_vp/s_fp/s_fp_bg and never fails the scene. */
static void gs_tri_programs_init(void) {
    SceGxmShaderPatcherId vs_id;
    SceGxmShaderPatcherId fs_id;
    SceGxmVertexAttribute attr;
    SceGxmVertexStream stream;
    const SceGxmProgram *vs_prog = (const SceGxmProgram *)(const void *)calibration_tri_vs_gxp;
    const SceGxmProgram *fs_prog = (const SceGxmProgram *)(const void *)calibration_tri_fs_gxp;
    const SceGxmProgramParameter *p_pos;
    unsigned int reg = 0u;
    int rc;

    s_tri_ready = false;
    rc = sceGxmProgramCheck(vs_prog);
    gs_log("[gxm-scene] tri calibration: program check vs rc=0x%x", (unsigned)rc);
    if (rc != 0) {
        return;
    }
    rc = sceGxmShaderPatcherRegisterProgram(s_patcher, vs_prog, &vs_id);
    gs_log("[gxm-scene] tri calibration: register vs rc=0x%x", (unsigned)rc);
    if (rc != 0) {
        return;
    }
    rc = sceGxmProgramCheck(fs_prog);
    gs_log("[gxm-scene] tri calibration: program check fs rc=0x%x", (unsigned)rc);
    if (rc != 0) {
        return;
    }
    rc = sceGxmShaderPatcherRegisterProgram(s_patcher, fs_prog, &fs_id);
    gs_log("[gxm-scene] tri calibration: register fs rc=0x%x", (unsigned)rc);
    if (rc != 0) {
        return;
    }
    /* Raw default-uniform-buffer sizes, printed exactly as the getters return them.  They
     * are expected to be 0 for this pair, but 0 is NOT a refusal condition. */
    gs_log("[gxm-scene] tri calibration: defaultUB raw vs=%u fs=%u bytes (expected 0, not a "
           "refusal)", sceGxmProgramGetDefaultUniformBufferSize(vs_prog),
           sceGxmProgramGetDefaultUniformBufferSize(fs_prog));
    p_pos = sceGxmProgramFindParameterByName(vs_prog, "in_pos");
    if (p_pos == NULL) {
        gs_log("[gxm-scene] tri calibration: in_pos missing from the GXP; control disabled");
        return;
    }
    reg = sceGxmProgramParameterGetResourceIndex(p_pos);
    gs_log("[gxm-scene] tri calibration: in_pos resourceIndex=%u", reg);
    memset(&attr, 0, sizeof attr);
    attr.streamIndex = 0u;
    attr.offset = 0u;
    attr.format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    attr.componentCount = 4u;
    attr.regIndex = (uint16_t)reg;
    stream.stride = (uint16_t)GS_VERTEX_BYTES;
    stream.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    rc = sceGxmShaderPatcherCreateVertexProgram(s_patcher, vs_id, &attr, 1u, &stream, 1u,
                                                &s_tri_vp);
    gs_log("[gxm-scene] tri calibration: create vertex program rc=0x%x vp=%08x",
           (unsigned)rc, (unsigned)(uintptr_t)s_tri_vp);
    if (rc != 0 || s_tri_vp == NULL) {
        return;
    }
    rc = sceGxmShaderPatcherCreateFragmentProgram(
        s_patcher, fs_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, MHGU_RENDER_MSAA, NULL,
        sceGxmVertexProgramGetProgram(s_tri_vp), &s_tri_fp);
    gs_log("[gxm-scene] tri calibration: create fragment program rc=0x%x fp=%08x",
           (unsigned)rc, (unsigned)(uintptr_t)s_tri_fp);
    if (rc != 0 || s_tri_fp == NULL) {
        return;
    }
    /* v63: the discriminating control is a SECOND fragment program made from the same
     * registered constant-cyan calibration_tri_fs_gxp, but linked to the ORIGINAL s_vp
     * program.  It therefore depends on the original vertex program and its mvp delivery,
     * not on calibration_tri_vs.cg.  A failure disables only this control; a pointer already
     * produced is kept for gs_teardown(). */
    rc = sceGxmShaderPatcherCreateFragmentProgram(
        s_patcher, fs_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, MHGU_RENDER_MSAA, NULL,
        sceGxmVertexProgramGetProgram(s_vp), &s_tri_mvp_fp);
    gs_log("[gxm-scene] tri mvp control: create fragment program rc=0x%x fp=%08x "
           "(original s_vp linked, constant-cyan fs)", (unsigned)rc,
           (unsigned)(uintptr_t)s_tri_mvp_fp);
    s_tri_mvp_ready = (rc == 0 && s_tri_mvp_fp != NULL && s_tri_overlay_ok);
    gs_log("[gxm-scene] tri mvp control: ready=%u (overlay layout %s)",
           s_tri_mvp_ready ? 1u : 0u, s_tri_overlay_ok ? "clean" : "refused");
    s_tri_ready = s_tri_overlay_ok;
    gs_log("[gxm-scene] tri calibration: ready=%u (overlay layout %s)",
           s_tri_ready ? 1u : 0u, s_tri_overlay_ok ? "clean" : "refused");
}

/* v62: the ONE new Draw in the full scene.  It runs inside the same pass, after the gizmo and
 * before EndScene: no separate phase, no original draw skipped, no interaction switch.  It
 * touches only the vertex/fragment program, stream 0 and the depth test (ALWAYS, no write):
 * no stencil/region-clip/viewport-enable/colour-clip/cull state is changed.  The original
 * s_vp/s_fp and the normal LESS / front-write-on / back-write-off state are restored before
 * returning.  The stream is NOT claimed to be readable back: every later original draw sets
 * its own stream 0 next frame.
 *
 * Boundary: the calibration control is additive.  When s_tri_ready is false this returns 0
 * without a Draw, so the scene still runs every original draw and still publishes/stores its
 * framebuffer; only a real SetVertexStream/Draw error goes through gs_scene_abort. */
static int gs_draw_tri_control(unsigned int frame) {
    const unsigned char *base = (const unsigned char *)s_blks[GS_IDX_OVERLAY].base;
    const unsigned short *indices =
        (const unsigned short *)(const void *)(base + GS_OVL_TRI_INDEX);
    int rc;

    if (!s_tri_ready) {
        if (frame == 0u || frame == 60u) {
            gs_log("[gxm-scene] tri calibration f%u: skipped (program init or layout "
                   "disabled); no Draw issued, no SDK 0 claimed", frame);
        }
        return 0;
    }
    sceGxmSetVertexProgram(s_ctx, s_tri_vp);
    sceGxmSetFragmentProgram(s_ctx, s_tri_fp);
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    rc = sceGxmSetVertexStream(s_ctx, 0u, base + GS_OVL_TRI_VERT);
    if (rc != 0) {
        gs_log("[gxm-scene] tri calibration f%u: set vertex stream rc=0x%x; no Draw issued",
               frame, (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = gs_draw_submit(SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices,
                        GS_OVL_TRI_INDICES);
    if (rc != 0) {
        gs_log("[gxm-scene] tri calibration f%u: draw rc=0x%x", frame, (unsigned)rc);
        return gs_scene_abort(rc);
    }
    if (frame == 0u || frame == 60u) {
        gs_log("[gxm-scene] tri calibration f%u: ready=1 streamRc=0x0 drawRc=0x0 vs=%08x "
               "idx=%08x count=%u 64x64px clip tri top-left; CALIBRATION ONLY", frame,
               (unsigned)((uintptr_t)base + GS_OVL_TRI_VERT),
               (unsigned)((uintptr_t)indices), (unsigned)GS_OVL_TRI_INDICES);
    }
    /* v63: the discriminating control.  It runs in the same pass, after the v62 triangle,
     * through the ORIGINAL s_vp linked to the constant-cyan FS, with identity mvp delivered
     * by the SAME helper the original draws use (gs_identity is the correct payload because
     * these vertices are already in clip space).  If it is visible, the original vertex
     * program plus its uniform delivery is working; if not, the container/defaultUB log
     * lines are the evidence.  Any failure disables ONLY this control: the 55 original
     * Draws and the v62 triangle keep running, and no succeeded rc is claimed for a failed
     * call. */
    if (s_tri_mvp_ready) {
        sceGxmSetVertexProgram(s_ctx, s_vp);
        sceGxmSetFragmentProgram(s_ctx, s_tri_mvp_fp);
        sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
        sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
        sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
        rc = gs_uniform_bind_mvp("tri mvp", GS_UNIFORM_NO_ID, gs_identity, NULL);
        if (rc != 0) {
            gs_log("[gxm-scene] tri mvp control f%u: uniform bind rc=0x%x; control "
                   "disabled, original Draws continue", frame, (unsigned)rc);
            s_tri_mvp_ready = false;
        } else {
            rc = sceGxmSetVertexStream(s_ctx, 0u, base + GS_OVL_TRI_MVP_VERT);
            if (rc != 0) {
                gs_log("[gxm-scene] tri mvp control f%u: set vertex stream rc=0x%x; no "
                       "Draw issued, control disabled", frame, (unsigned)rc);
                s_tri_mvp_ready = false;
            } else {
                rc = gs_draw_submit(
                    SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
                    (const unsigned short *)(const void *)(base + GS_OVL_TRI_MVP_INDEX),
                    GS_OVL_TRI_MVP_INDICES);
                if (rc != 0) {
                    gs_log("[gxm-scene] tri mvp control f%u: draw rc=0x%x; control "
                           "disabled, original Draws continue", frame, (unsigned)rc);
                    s_tri_mvp_ready = false;
                } else if (frame == 0u || frame == 60u) {
                    gs_log("[gxm-scene] tri mvp control f%u: ready=1 streamRc=0x0 "
                           "drawRc=0x0 vs=%08x idx=%08x count=%u 64px centre (476,268); "
                           "ORIGINAL VP + constant-cyan FS, CALIBRATION ONLY", frame,
                           (unsigned)((uintptr_t)base + GS_OVL_TRI_MVP_VERT),
                           (unsigned)((uintptr_t)(base + GS_OVL_TRI_MVP_INDEX)),
                           (unsigned)GS_OVL_TRI_MVP_INDICES);
                }
            }
        }
    } else if (frame == 0u || frame == 60u) {
        gs_log("[gxm-scene] tri mvp control f%u: skipped (program/layout disabled); no "
               "Draw issued, no SDK 0 claimed", frame);
    }
    sceGxmSetVertexProgram(s_ctx, s_vp);
    sceGxmSetFragmentProgram(s_ctx, s_fp);
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    return 0;
}

/* v58: bounded, read-only GPU observation of the buffer that was just drawn.  Nine 8x8
 * windows are copied by sceGxmTransferCopy into a separate 32x32 RAW32 block, and the counts
 * are read back from THAT block, i.e. through the uncached CPU mapping the GPU wrote -- not
 * from the CDRAM colour alias.  This is a probe, not a picture: it never feeds a pixel back
 * into the render, and a failure here only disables later probes. */
static void gs_probe_pixels(unsigned int frame, unsigned int draw_idx,
                            const SceDisplayFrameBuf *req, const SceDisplayFrameBuf *cur,
                            int get_rc) {
    static const unsigned int src_x[3] = {0u, (GS_W - GS_PROBE_WINDOW) / 2u,
                                          GS_W - GS_PROBE_WINDOW};
    static const unsigned int src_y[3] = {0u, (GS_H - GS_PROBE_WINDOW) / 2u,
                                          GS_H - GS_PROBE_WINDOW};
    SceGxmColorSurface *src_surface = &s_color[draw_idx];
    const void *src = NULL;
    unsigned int src_stride_px;
    unsigned int *dst;
    int copy_rc[9];
    int finish_rc;
    unsigned int fail_count = 0u;
    unsigned int i;
    unsigned int j;
    unsigned int bg_exact = 0u;
    unsigned int black_rgb = 0u;
    unsigned int other = 0u;
    unsigned int hash = 2166136261u;

    if (!s_probe_ready || s_probe_transfer_pending) {
        return;
    }
    dst = (unsigned int *)s_blks[GS_IDX_PROBE].base;
    src = sceGxmColorSurfaceGetData(src_surface);
    src_stride_px = sceGxmColorSurfaceGetStrideInPixels(src_surface);
    gs_log("[gxm-scene] probe f%u: src colour data=%08x stride=%u px (%u B) sky=%u draw=%u",
           frame, (unsigned)(uintptr_t)src, src_stride_px, src_stride_px * 4u,
           s_sky_tex_ready ? 1u : 0u, draw_idx);
    gs_log("[gxm-scene] probe f%u: FB request=%08x/%u current=%08x/%u getrc=0x%x", frame,
           (unsigned)(uintptr_t)(req != NULL ? req->base : NULL),
           (unsigned)(req != NULL ? req->pitch : 0u),
           (unsigned)(uintptr_t)(cur != NULL ? cur->base : NULL),
           (unsigned)(cur != NULL ? cur->pitch : 0u), (unsigned)get_rc);
    if (src == NULL || src_stride_px == 0u) {
        s_probe_ready = false;
        gs_log("[gxm-scene] probe f%u unavailable: src colour data=%08x stride=%u (local "
               "guard, no SDK rc); later probes disabled", frame, (unsigned)(uintptr_t)src,
               src_stride_px);
        return;
    }
    s_probe_transfer_pending = true;
    for (i = 0u; i < 3u; i++) {
        for (j = 0u; j < 3u; j++) {
            unsigned int n = i * 3u + j;

            copy_rc[n] = sceGxmTransferCopy(
                GS_PROBE_WINDOW, GS_PROBE_WINDOW, 0u, 0u, SCE_GXM_TRANSFER_COLORKEY_NONE,
                SCE_GXM_TRANSFER_FORMAT_RAW32, SCE_GXM_TRANSFER_LINEAR, src, src_x[j],
                src_y[i], (int32_t)(src_stride_px * 4u), SCE_GXM_TRANSFER_FORMAT_RAW32,
                SCE_GXM_TRANSFER_LINEAR, dst, j * GS_PROBE_WINDOW, i * GS_PROBE_WINDOW,
                (int32_t)GS_PROBE_DST_STRIDE, NULL, 0u, NULL);
        }
    }
    finish_rc = sceGxmTransferFinish();
    if (finish_rc == 0) {
        s_probe_transfer_pending = false;
    }
    gs_log("[gxm-scene] probe f%u: copy rc %x %x %x %x %x", frame, (unsigned)copy_rc[0],
           (unsigned)copy_rc[1], (unsigned)copy_rc[2], (unsigned)copy_rc[3],
           (unsigned)copy_rc[4]);
    gs_log("[gxm-scene] probe f%u: copy rc %x %x %x %x finish=0x%x", frame,
           (unsigned)copy_rc[5], (unsigned)copy_rc[6], (unsigned)copy_rc[7],
           (unsigned)copy_rc[8], (unsigned)finish_rc);
    for (i = 0u; i < 9u; i++) {
        if (copy_rc[i] != 0) {
            fail_count++;
        }
    }
    if (fail_count != 0u || finish_rc != 0) {
        s_probe_ready = false;
        gs_log("[gxm-scene] probe f%u unavailable: %u of 9 copies failed, finish rc=0x%x, "
               "transfer pending=%u; later probes disabled and no sample is read (scene "
               "state unchanged)", frame, fail_count, (unsigned)finish_rc,
               s_probe_transfer_pending ? 1u : 0u);
        return;
    }
    {
        const unsigned int sample_w = 3u * GS_PROBE_WINDOW;
        const unsigned int sample_h = 3u * GS_PROBE_WINDOW;
        unsigned int sample_count = 0u;
        /* The 3x3 window block occupies dst columns 0..23 and rows 0..23 of the 32-px
         * stride.  Rows/columns 24..31 were never written by the nine copies, so they are
         * not samples: reading them through the uncached mapping would count stale bytes
         * and report a byte count the transfers never produced. */
        volatile const unsigned int *read = (volatile const unsigned int *)dst;

        for (i = 0u; i < sample_h; i++) {
            for (j = 0u; j < sample_w; j++) {
                unsigned int v = read[i * GS_PROBE_W + j];

                sample_count++;
                hash = (hash ^ v) * 16777619u;
                if (v == 0x1E1E1E1Eu) {
                    bg_exact++;
                } else if ((v & 0x00FFFFFFu) == 0u) {
                    black_rgb++;
                } else {
                    other++;
                }
            }
        }
        gs_log("[gxm-scene] probe f%u: %u px bg=0x1E1E1E1E:%u blackRGB:%u other:%u",
               frame, sample_count, bg_exact, black_rgb, other);
        /* The centre window starts at dst (8,8); its middle pixel is (8+4,8+4) in the
         * 32-px stride = source (480,272), not dst[16*32+16] (the first pixel of the
         * bottom-right window). */
        gs_log("[gxm-scene] probe f%u: hash=%08x corner=%08x centre=%08x", frame, hash,
               read[0], read[(GS_PROBE_WINDOW + GS_PROBE_WINDOW / 2u) * GS_PROBE_W +
                             (GS_PROBE_WINDOW + GS_PROBE_WINDOW / 2u)]);
    }
}

/* v60/v61: calibration only.  The GPU transfer engine fills a fixed 32x32 bright-green block
 * in the current BACK colour block after EndScene+sceGxmFinish and before that buffer is
 * published.  It is a visible marker for the user, not game/UI acceptance.  v61 requests the
 * fill with the typed destination layout of that surface -- the BACK colour block is created
 * as SCE_GXM_COLOR_FORMAT_A8B8G8R8, so the request is
 * SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR (0x00060000) instead of v60's RAW32, whose device
 * request returned 0x805b0009 UNSUPPORTED.  The colour word stays 0xFF00FF00 (A=FF,R=00,
 * G=FF,B=00 in that layout: opaque green).  The frames 0/60 readback keeps
 * sceGxmTransferCopy in RAW32 -- a plain 32-bit word view of the same surface -- so the
 * compared words and their counts do not change.  A failed fill disables only later fills; a
 * failed finish stops the frame before publication and leaves the transfer pending for the
 * existing teardown quiesce/retain path; a failed copy disables only this readback.  No pixel
 * is fabricated and no CPU colour write is used. */
static int gs_calibration_pre_present(unsigned int frame, unsigned int draw_idx,
                                      void *back_base) {
    const uint32_t green = 0xFF00FF00u;
    const uint32_t sentinel = 0xA55AA55Au;
    const unsigned int x = 896u;
    const unsigned int y = 0u;
    const unsigned int w = 32u;
    const unsigned int h = 32u;
    const bool log_now = (frame == 0u || frame == 60u);
    const unsigned int words = GS_PROBE_W * GS_PROBE_H;
    bool fill_ok = false;
    int fill_rc;
    int finish_rc;

    if (s_calib_fill_enabled) {
        s_probe_transfer_pending = true;
        /* v61: the destination is an A8B8G8R8 colour surface, so the fill request states that
         * typed format.  The word 0xFF00FF00 is A=FF,R=00,G=FF,B=00 there, i.e. opaque green;
         * the fill request itself is the only change, nothing is read back from the driver's
         * interpretation of it. */
        fill_rc = sceGxmTransferFill(green, SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR,
                                     back_base, x, y, w, h, (int32_t)(GS_W * 4u), NULL, 0u,
                                     NULL);
        finish_rc = sceGxmTransferFinish();
        if (finish_rc == 0) {
            s_probe_transfer_pending = false;
        }
        if (log_now || fill_rc != 0 || finish_rc != 0) {
            gs_log("[gxm-scene] calib f%u: GPU fill rc=0x%x finish=0x%x color=FF00FF00 "
                   "format=U8U8U8U8_ABGR/0x%08x (requested) base=%08x draw=%u x=%u y=%u "
                   "%ux%u stride=%u (back only)", frame, (unsigned)fill_rc,
                   (unsigned)finish_rc, (unsigned)SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR,
                   (unsigned)(uintptr_t)back_base, draw_idx, x, y, w, h,
                   (unsigned)(GS_W * 4u));
        }
        if (finish_rc != 0) {
            gs_fail_setf("rc=0x%08x TransferFinish phase=calibration-fill fill=0x%08x "
                         "base=%08x x=%u y=%u (frame not published)",
                         (unsigned)finish_rc, (unsigned)fill_rc,
                         (unsigned)(uintptr_t)back_base, x, y);
            gs_log("[gxm-scene] calib f%u: finish failed, frame not published; transfer stays "
                   "pending for the existing teardown quiesce/retain path", frame);
            return finish_rc;
        }
        if (fill_rc != 0) {
            s_calib_fill_enabled = false;
            gs_log("[gxm-scene] calib f%u unavailable: fill rc=0x%x finish=0; no marker is "
                   "claimed and later fills are disabled, the world continues", frame,
                   (unsigned)fill_rc);
            return 0;
        }
        fill_ok = true;
    } else if (log_now) {
        gs_log("[gxm-scene] calib f%u: fills disabled after an earlier fill error; no green "
               "marker is claimed", frame);
    }
    if (!fill_ok || !log_now || !s_calib_copy_enabled) {
        return 0;
    }
    if (!s_probe_ready || s_probe_transfer_pending) {
        s_calib_copy_enabled = false;
        gs_log("[gxm-scene] calib f%u readback unavailable: probe_ready=%u pending=%u; fill "
               "marker remains for visual observation, no sample read", frame,
               s_probe_ready ? 1u : 0u, s_probe_transfer_pending ? 1u : 0u);
        return 0;
    }
    {
        unsigned int *dst = (unsigned int *)s_blks[GS_IDX_PROBE].base;
        volatile const unsigned int *read;
        unsigned int green_count = 0u;
        unsigned int sentinel_count = 0u;
        unsigned int other_count = 0u;
        unsigned int hash = 2166136261u;
        unsigned int i;
        int copy_rc;
        int copy_finish_rc;

        if (dst == NULL) {
            s_calib_copy_enabled = false;
            gs_log("[gxm-scene] calib f%u readback unavailable: probe base=NULL (local guard, "
                   "no SDK rc); no sample read", frame);
            return 0;
        }
        read = (volatile const unsigned int *)dst;
        for (i = 0u; i < words; i++) {
            dst[i] = sentinel;
        }
        s_probe_transfer_pending = true;
        copy_rc = sceGxmTransferCopy(w, h, 0u, 0u, SCE_GXM_TRANSFER_COLORKEY_NONE,
                                     SCE_GXM_TRANSFER_FORMAT_RAW32, SCE_GXM_TRANSFER_LINEAR,
                                     back_base, x, y, (int32_t)(GS_W * 4u),
                                     SCE_GXM_TRANSFER_FORMAT_RAW32, SCE_GXM_TRANSFER_LINEAR,
                                     dst, 0u, 0u, (int32_t)GS_PROBE_DST_STRIDE, NULL, 0u, NULL);
        copy_finish_rc = sceGxmTransferFinish();
        if (copy_finish_rc == 0) {
            s_probe_transfer_pending = false;
        }
        if (copy_rc != 0 || copy_finish_rc != 0) {
            s_calib_copy_enabled = false;
            gs_log("[gxm-scene] calib f%u readback unavailable: copy rc=0x%x finish=0x%x "
                   "pending=%u; no sample read (fill marker unchanged)",
                   frame, (unsigned)copy_rc, (unsigned)copy_finish_rc,
                   s_probe_transfer_pending ? 1u : 0u);
            if (copy_finish_rc != 0) {
                gs_fail_setf("rc=0x%08x TransferFinish phase=calibration-copy copy=0x%08x "
                             "base=%08x (frame not published)", (unsigned)copy_finish_rc,
                             (unsigned)copy_rc, (unsigned)(uintptr_t)back_base);
                gs_log("[gxm-scene] calib f%u: finish failed, frame not published; transfer "
                       "stays pending for the existing teardown quiesce/retain path", frame);
                return copy_finish_rc;
            }
            return 0;
        }
        for (i = 0u; i < words; i++) {
            unsigned int v = read[i];

            hash = (hash ^ v) * 16777619u;
            if (v == green) {
                green_count++;
            } else if (v == sentinel) {
                sentinel_count++;
            } else {
                other_count++;
            }
        }
        gs_log("[gxm-scene] calib f%u readback: %u px green=%u sentinel=%u other=%u "
               "hash=%08x (plain 32-bit mix, not CRC) first=%08x centre=%08x", frame,
               words, green_count, sentinel_count, other_count, hash, read[0],
               read[16u * GS_PROBE_W + 16u]);
        gs_log("[gxm-scene] calib f%u: calibrated=%s", frame,
               green_count == words ? "all1024green" : "not-all-green");
    }
    return 0;
}

static int gs_render_frame(const GxmScenePack *pack, const float viewproj[16],
                           const float view[16], const SceGxmTexture *textures,
                           float anim_time, unsigned int frame) {
    unsigned int i;
    int rc;

    s_frame_index = frame;
    s_draw_attempted = 0u;
    s_draw_succeeded = 0u;
    s_draw_indices = 0u;
    s_draw_last_rc = 0;
    s_sky_draw_calls = 0u;
    s_sky_vert_addr = 0u;
    s_sky_index_addr = 0u;
    s_sky_index_count = 0u;

    gs_skin_pose(pack, anim_time);
    /* v58: draw into the back buffer only.  The front buffer belongs to the display from the
     * moment SetFrameBuf accepted it and is not written until it comes back as the back after
     * a confirmed handoff. */
    memset(s_blks[GS_IDX_COLOR0 + s_back_idx].base, (int)GS_BG, GS_FB_BYTES);
    rc = sceGxmBeginScene(s_ctx, 0u, s_rt, NULL, NULL, NULL, &s_color[s_back_idx], &s_depth);
    if (rc != 0) {
        gs_log("[gxm-scene] begin scene rc=0x%x", (unsigned)rc);
        gs_draw_report(frame);
        return rc;
    }
    /* v59: revert unproven state overrides.  No stencil func/ref, viewport-enable or
     * region-clip setter is issued here; the pass-specific depth states below are unchanged.
     * This is a revert, not a claim that those states were harmful or the unique root. */
    sceGxmSetVertexProgram(s_ctx, s_vp);
    sceGxmSetFragmentProgram(s_ctx, s_fp);
    sceGxmSetCullMode(s_ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    /* window = offset + scale * clip; a full 960x544 panel with ndc in [-1,1] and z in
       [-1,1] mapped to [0,1] (the biko3-vita / libvita2d shape). */
    sceGxmSetViewport(s_ctx, 480.0f, 480.0f, 272.0f, 272.0f, 0.5f, 0.5f);

    rc = gs_draw_sky(pack, textures);
    if (rc != 0) {
        return rc; /* gs_draw_sky already ended the scene */
    }
    /* Background pass: sky/distant geometry first, no depth writes, no depth occlusion. */
    sceGxmSetFragmentProgram(s_ctx, s_fp);
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    rc = gs_draw_actor_pass(pack, viewproj, textures, 0u);
    if (rc != 0) {
        return rc;
    }
    for (i = 1u; i < pack->mesh_count; i++) {
        if (gs_mesh_pass(pack, i) != 0u) {
            continue;
        }
        rc = gs_draw_mesh(pack, i, viewproj, textures, NULL, gs_mesh_alpha_mask(pack, i));
        if (rc != 0) {
            return rc;
        }
    }
    /* Opaque pass: front and back depth writes are on, normal LESS test. */
    sceGxmSetFragmentProgram(s_ctx, s_fp);
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    rc = gs_draw_actor_pass(pack, viewproj, textures, 1u);
    if (rc != 0) {
        return rc;
    }
    for (i = 1u; i < pack->mesh_count; i++) {
        if (gs_mesh_pass(pack, i) != 1u) {
            continue;
        }
        rc = gs_draw_mesh(pack, i, viewproj, textures, NULL, false);
        if (rc != 0) {
            return rc;
        }
    }
    /* Alpha pass: masks/cutouts after opaque, blended, no depth writes. */
    sceGxmSetFragmentProgram(s_ctx, s_fp);
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    rc = gs_draw_actor_pass(pack, viewproj, textures, 2u);
    if (rc != 0) {
        return rc;
    }
    for (i = 1u; i < pack->mesh_count; i++) {
        if (gs_mesh_pass(pack, i) != 2u) {
            continue;
        }
        rc = gs_draw_mesh(pack, i, viewproj, textures, NULL, (s_fp_bg != NULL));
        if (rc != 0) {
            return rc;
        }
    }
    /* Restore the exact state the bone lines and gizmo expect. */
    sceGxmSetFragmentProgram(s_ctx, s_fp);
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    rc = gs_draw_bones(pack, viewproj, textures);
    if (rc != 0) {
        return rc; /* gs_draw_bones already ended the scene */
    }
    rc = gs_draw_gizmo(view);
    if (rc != 0) {
        return rc; /* gs_draw_gizmo already ended the scene */
    }
    /* v62: Scene62 calibration control -- exactly one extra Draw in this same full scene
     * (the original 55 draws are all kept; frames 0/60 report 56).  It is not a separate
     * phase and has no interaction switch.  If the triangle is absent/disabled, this call
     * returns 0: the scene and its framebuffer/PB store are not conditional on it. */
    rc = gs_draw_tri_control(frame);
    if (rc != 0) {
        return rc; /* gs_draw_tri_control already ended the scene */
    }
    rc = sceGxmEndScene(s_ctx, NULL, NULL);
    if (rc != 0) {
        gs_log("[gxm-scene] end scene rc=0x%x", (unsigned)rc);
        gs_draw_report(frame);
        return rc;
    }
    gs_draw_report(frame);
    sceGxmFinish(s_ctx);
    {
        SceDisplayFrameBuf fb;
        SceDisplayFrameBuf cur;
        unsigned int draw_idx = s_back_idx;
        void *back_base = s_blks[GS_IDX_COLOR0 + draw_idx].base;
        int wait_rc;
        int get_rc;
        int calib_rc;

        /* v60: EndScene and sceGxmFinish above already succeeded.  Fill/readback the BACK
         * block now, before this frame's first SetFrameBuf; a failed finish returns its real
         * rc and this frame publishes nothing. */
        calib_rc = gs_calibration_pre_present(frame, draw_idx, back_base);
        if (calib_rc != 0) {
            return calib_rc;
        }
        memset(&fb, 0, sizeof fb);
        fb.size = sizeof fb;
        fb.base = back_base;
        fb.pitch = GS_W;
        fb.width = GS_W;
        fb.height = GS_H;
        fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
        rc = sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
        if (rc != 0) {
            gs_log("[gxm-scene] set frame buffer rc=0x%x phase=display type=0x%08x "
                   "base=%08x pitch=%u %ux%u bytes=%u", (unsigned)rc,
                   (unsigned)GS_COLOR_MEM_TYPE, (unsigned)(uintptr_t)back_base,
                   (unsigned)GS_W, (unsigned)GS_W, (unsigned)GS_H,
                   (unsigned)s_blks[GS_IDX_COLOR0 + draw_idx].bytes);
            gs_fail_setf("rc=0x%08x SetFrameBuf phase=display type=0x%08x base=%08x "
                         "pitch=%u %ux%u bytes=%u", (unsigned)rc,
                         (unsigned)GS_COLOR_MEM_TYPE, (unsigned)(uintptr_t)back_base,
                         (unsigned)GS_W, (unsigned)GS_W, (unsigned)GS_H,
                         (unsigned)s_blks[GS_IDX_COLOR0 + draw_idx].bytes);
            return rc;
        }
        s_display_published = true;
        /* v58 handoff: wait for the NEXTFRAME latch instead of the old extra vblank wait,
         * then ask the display which base it actually holds.  A mismatch is retried once,
         * after one more vblank, WITHOUT calling SetFrameBuf again; the requested buffer is
         * not promoted, not swapped and never cleared in that state. */
        wait_rc = sceDisplayWaitSetFrameBuf();
        if (wait_rc != 0) {
            gs_log("[gxm-scene] wait set frame buffer rc=0x%x phase=display requested=%08x: "
                   "scene stopped, no get and no front/back swap", (unsigned)wait_rc,
                   (unsigned)(uintptr_t)back_base);
            gs_fail_setf("rc=0x%08x WaitSetFrameBuf phase=display requested=%08x",
                         (unsigned)wait_rc, (unsigned)(uintptr_t)back_base);
            return wait_rc;
        }
        memset(&cur, 0, sizeof cur);
        cur.size = sizeof cur;
        get_rc = sceDisplayGetFrameBuf(&cur, SCE_DISPLAY_SETBUF_IMMEDIATE);
        if (get_rc != 0) {
            gs_log("[gxm-scene] get frame buffer rc=0x%x (IMMEDIATE) requested=%08x "
                   "wait_rc=0x%x: scene stopped, no fabricated current base",
                   (unsigned)get_rc, (unsigned)(uintptr_t)back_base, (unsigned)wait_rc);
            gs_fail_setf("rc=0x%08x GetFrameBuf IMMEDIATE requested=%08x", (unsigned)get_rc,
                         (unsigned)(uintptr_t)back_base);
            return get_rc;
        }
        if (cur.base != back_base) {
            SceDisplayFrameBuf cur2;
            int wait2_rc = sceDisplayWaitVblankStartMulti(1u);

            if (wait2_rc != 0) {
                gs_log("[gxm-scene] retry wait vblank rc=0x%x phase=display-latch "
                       "requested=%08x: scene stopped, no requery and no front/back swap",
                       (unsigned)wait2_rc, (unsigned)(uintptr_t)back_base);
                gs_fail_setf("rc=0x%08x WaitVblankStartMulti phase=display-latch "
                             "requested=%08x", (unsigned)wait2_rc,
                             (unsigned)(uintptr_t)back_base);
                return wait2_rc;
            }
            memset(&cur2, 0, sizeof cur2);
            cur2.size = sizeof cur2;
            get_rc = sceDisplayGetFrameBuf(&cur2, SCE_DISPLAY_SETBUF_IMMEDIATE);
            gs_log("[gxm-scene] display latch: requested=%08x current=%08x wait=0x%x "
                   "requery rc=0x%x current=%08x", (unsigned)(uintptr_t)back_base,
                   (unsigned)(uintptr_t)cur.base, (unsigned)wait_rc, (unsigned)get_rc,
                   (unsigned)(uintptr_t)cur2.base);
            if (get_rc != 0) {
                gs_fail_setf("rc=0x%08x GetFrameBuf IMMEDIATE after retry requested=%08x",
                             (unsigned)get_rc, (unsigned)(uintptr_t)back_base);
                return get_rc;
            }
            if (cur2.base != back_base) {
                /* Local refusal: no SDK call failed here, so no SDK rc is claimed.  The
                 * requested buffer may still be scanned; the next clear is never reached. */
                gs_log("[gxm-scene] display latch: local refusal (no SDK rc) requested=%08x "
                       "current=%08x after one retry; scene stops, buffer not cleared",
                       (unsigned)(uintptr_t)back_base, (unsigned)(uintptr_t)cur2.base);
                gs_fail_setf("display latch mismatch requested=%08x current=%08x after "
                             "retry (local refusal)", (unsigned)(uintptr_t)back_base,
                             (unsigned)(uintptr_t)cur2.base);
                /* App-local stop code: no SDK call returned nonzero here. */
                return GS_FRAME_LOCAL_REFUSAL;
            }
            cur = cur2;
            wait_rc = wait2_rc;
        }
        s_front_idx = draw_idx;
        s_front_valid = true;
        s_back_idx = draw_idx ^ 1u;
        if (frame < 2u || (frame % 60u) == 0u) {
            gs_log("[gxm-scene] fb f%u draw=%u back=%u front=%u fv=%u req=%08x cur=%08x "
                   "base=%08x pitch=%u wait=0x%x", frame, draw_idx, s_back_idx, s_front_idx,
                   s_front_valid ? 1u : 0u, (unsigned)(uintptr_t)back_base,
                   (unsigned)(uintptr_t)cur.base, (unsigned)(uintptr_t)cur.base,
                   (unsigned)cur.pitch, (unsigned)wait_rc);
        }
        if (frame == 0u || frame == 60u) {
            gs_probe_pixels(frame, draw_idx, &fb, &cur, get_rc);
        }
    }
    return 0;
}

static bool gs_combo_held(void) {
    SceCtrlData data;
    int rc;

    memset(&data, 0, sizeof data);
    rc = sceCtrlPeekBufferPositive(0, &data, 1);
    if (rc < 0) {
        if (!s_ctrl_fail_logged) {
            s_ctrl_fail_logged = true;
            gs_log("[gxm-scene] ctrl peek failed rc=0x%x", (unsigned)rc);
        }
        return false;
    }
    return (data.buttons & (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_START)) ==
           (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_START);
}

/* One-shot button edges for the CROSS freeze/resume toggle.  Returns the bits that went
 * 0 -> 1 since the last call; the same peek the combo check uses, so no extra input path
 * opens. */
static unsigned int gs_pad_edges(void) {
    static unsigned int previous;
    SceCtrlData data;
    unsigned int now;
    unsigned int edges;

    memset(&data, 0, sizeof data);
    if (sceCtrlPeekBufferPositive(0, &data, 1) < 0) {
        return 0u;
    }
    now = data.buttons;
    edges = now & ~previous;
    previous = now;
    return edges;
}

static GxmSceneStatus gs_teardown(bool any_presented) {
    unsigned int i;
    int rc;
    mhgu_aot_result r;
    bool retain_color = false;
    bool retain_probe = false;
    bool retain_patcher = false;

    /* v58: quiesce the GPU first, then ask the display for a black output before any colour
     * block is unmapped.  A successful NULL request is the SDK's documented black output; it
     * is NOT documented as releasing the varange, so the log claims only the rc.  If it fails,
     * the colour blocks stay allocated and mapped: freeing memory the panel may still scan is
     * worse than keeping it until process exit, and no uid is reported released. */
    if (s_ctx != NULL) {
        sceGxmFinish(s_ctx);
    }
    /* v58: sceGxmFinish(context) does not prove the independent transfer queue drained.
     * If a probe copy was submitted and its finish never returned 0, try exactly one
     * TransferFinish here as the resource quiesce; only a 0 rc clears the pending flag. */
    if (s_probe_transfer_pending) {
        int probe_finish_rc = sceGxmTransferFinish();

        gs_log("[gxm-scene] teardown: probe transfer finish rc=0x%x (single quiesce attempt)",
               (unsigned)probe_finish_rc);
        if (probe_finish_rc == 0) {
            s_probe_transfer_pending = false;
        } else {
            retain_probe = true;
            retain_color = true;
            gs_log("[gxm-scene] teardown: probe transfer still pending rc=0x%x; probe block "
                   "uid=%d purpose=colour-source probe stays mapped/allocated until process "
                   "exit, and colour blocks uid=%d/%d stay mapped/allocated until process exit "
                   "too (transfer may still source them; nothing released)",
                   (unsigned)probe_finish_rc, (int)s_blks[GS_IDX_PROBE].uid,
                   (int)s_blks[GS_IDX_COLOR0].uid, (int)s_blks[GS_IDX_COLOR1].uid);
        }
    }
    if (s_display_published) {
        int black_rc = sceDisplaySetFrameBuf(NULL, SCE_DISPLAY_SETBUF_NEXTFRAME);

        gs_log("[gxm-scene] teardown blackout: SetFrameBuf(NULL,NEXTFRAME) rc=0x%x",
               (unsigned)black_rc);
        if (black_rc != 0) {
            retain_color = true;
            gs_log("[gxm-scene] teardown: blackout request failed rc=0x%x; colour blocks "
                   "uid=%d/%d stay allocated/mapped until process exit", (unsigned)black_rc,
                   (int)s_blks[GS_IDX_COLOR0].uid, (int)s_blks[GS_IDX_COLOR1].uid);
        } else {
            int black_wait_rc = sceDisplayWaitSetFrameBuf();

            gs_log("[gxm-scene] teardown blackout: WaitSetFrameBuf rc=0x%x",
                   (unsigned)black_wait_rc);
            if (black_wait_rc != 0) {
                retain_color = true;
                gs_log("[gxm-scene] teardown: blackout wait failed rc=0x%x; colour blocks "
                       "uid=%d/%d stay allocated/mapped until process exit",
                       (unsigned)black_wait_rc, (int)s_blks[GS_IDX_COLOR0].uid,
                       (int)s_blks[GS_IDX_COLOR1].uid);
            }
        }
    }
    /* v62: the calibration control's programs are released FIRST, and only a 0 rc clears its
     * pointer.  A nonzero rc keeps the real pointer for tracing, keeps the patcher alive and
     * retains host/UBUF/VUSSE/FUSSE below: releasing memory a live program still references
     * would be a UAF.  This does not touch the original programs' failure handling. */
    if (s_tri_mvp_fp != NULL) {
        rc = sceGxmShaderPatcherReleaseFragmentProgram(s_patcher, s_tri_mvp_fp);
        gs_log("[gxm-scene] tri mvp control: release fragment program rc=0x%x ptr=%08x %s",
               (unsigned)rc, (unsigned)(uintptr_t)s_tri_mvp_fp,
               rc == 0 ? "(released, pointer cleared)" : "(NOT released, pointer kept)");
        if (rc == 0) {
            s_tri_mvp_fp = NULL;
        } else {
            retain_patcher = true;
        }
    }
    if (s_tri_fp != NULL) {
        rc = sceGxmShaderPatcherReleaseFragmentProgram(s_patcher, s_tri_fp);
        gs_log("[gxm-scene] tri calibration: release fragment program rc=0x%x ptr=%08x %s",
               (unsigned)rc, (unsigned)(uintptr_t)s_tri_fp,
               rc == 0 ? "(released, pointer cleared)" : "(NOT released, pointer kept)");
        if (rc == 0) {
            s_tri_fp = NULL;
        } else {
            retain_patcher = true;
        }
    }
    if (s_tri_vp != NULL) {
        rc = sceGxmShaderPatcherReleaseVertexProgram(s_patcher, s_tri_vp);
        gs_log("[gxm-scene] tri calibration: release vertex program rc=0x%x ptr=%08x %s",
               (unsigned)rc, (unsigned)(uintptr_t)s_tri_vp,
               rc == 0 ? "(released, pointer cleared)" : "(NOT released, pointer kept)");
        if (rc == 0) {
            s_tri_vp = NULL;
        } else {
            retain_patcher = true;
        }
    }
    if (s_fp_bg != NULL) {
        rc = sceGxmShaderPatcherReleaseFragmentProgram(s_patcher, s_fp_bg);
        if (rc != 0) {
            gs_log("[gxm-scene] release blend fragment program rc=0x%x", (unsigned)rc);
        }
        s_fp_bg = NULL;
    }
    if (s_fp != NULL) {
        rc = sceGxmShaderPatcherReleaseFragmentProgram(s_patcher, s_fp);
        if (rc != 0) {
            gs_log("[gxm-scene] release fragment program rc=0x%x", (unsigned)rc);
        }
        s_fp = NULL;
    }
    if (s_vp != NULL) {
        rc = sceGxmShaderPatcherReleaseVertexProgram(s_patcher, s_vp);
        if (rc != 0) {
            gs_log("[gxm-scene] release vertex program rc=0x%x", (unsigned)rc);
        }
        s_vp = NULL;
    }
    if (s_rt != NULL) {
        rc = sceGxmDestroyRenderTarget(s_rt);
        if (rc != 0) {
            gs_log("[gxm-scene] destroy render target rc=0x%x", (unsigned)rc);
        }
        s_rt = NULL;
    }
    if (s_patcher != NULL) {
        if (retain_patcher) {
            gs_log("[gxm-scene] teardown: patcher NOT destroyed (a new calibration program "
                   "release failed); patcher + host/UBUF/VUSSE/FUSSE blocks stay until "
                   "process exit, no release is claimed");
        } else {
            rc = sceGxmShaderPatcherDestroy(s_patcher);
            if (rc != 0) {
                gs_log("[gxm-scene] destroy patcher rc=0x%x", (unsigned)rc);
            }
            s_patcher = NULL;
        }
    }
    for (i = GS_IDX_COUNT; i > 0u; i--) {
        GsBlk *b = &s_blks[i - 1u];
        if (!b->acquired) {
            continue;
        }
        if (retain_color && (i - 1u == GS_IDX_COLOR0 || i - 1u == GS_IDX_COLOR1)) {
            gs_log("[gxm-scene] teardown: retain colour block %u uid=%d bytes=%u (display/transfer "
                   "may still reference it; not unmapped, not freed)", i - 1u, (int)b->uid,
                   (unsigned)b->bytes);
            continue;
        }
        if (retain_probe && i - 1u == GS_IDX_PROBE) {
            gs_log("[gxm-scene] teardown: retain probe block uid=%d bytes=%u (transfer "
                   "queue not quiesced; not unmapped, not freed)", (int)b->uid,
                   (unsigned)b->bytes);
            continue;
        }
        if (retain_patcher && (i - 1u == GS_IDX_HOST || i - 1u == GS_IDX_UBUF ||
                               i - 1u == GS_IDX_VUSSE || i - 1u == GS_IDX_FUSSE)) {
            gs_log("[gxm-scene] teardown: retain patcher block %u uid=%d bytes=%u "
                   "(calibration program release failed; patcher still live; not unmapped, "
                   "not freed)", i - 1u, (int)b->uid, (unsigned)b->bytes);
            continue;
        }
        if (b->kind == GS_BLK_GXM) {
            rc = sceGxmUnmapMemory(b->base);
        } else if (b->kind == GS_BLK_VUSSE) {
            rc = sceGxmUnmapVertexUsseMemory(b->base);
        } else if (b->kind == GS_BLK_FUSSE) {
            rc = sceGxmUnmapFragmentUsseMemory(b->base);
        } else {
            rc = 0;
        }
        if (rc != 0) {
            gs_log("[gxm-scene] unmap block %u uid=%d rc=0x%x; retained unknown map state, "
                   "not freed (acquired/uid/kind kept)", i - 1u, (int)b->uid, (unsigned)rc);
            continue;
        }
        b->kind = GS_BLK_NONE;
        rc = sceKernelFreeMemBlock(b->uid);
        if (rc != 0) {
            gs_log("[gxm-scene] free block %u uid=%d rc=0x%x; retained (uid/base kept for "
                   "tracing, acquired stays true)", i - 1u, (int)b->uid, (unsigned)rc);
            continue;
        }
        b->acquired = false;
    }
    if (s_borrowed) {
        r = ngx_borrow_end();
        if (r.status != MHGU_AOT_OK) {
            gs_log("[gxm-scene] borrow_end status=%d rc=0x%x; lease retained (s_borrowed "
                   "stays true, no release claimed)", (int)r.status,
                   (unsigned)r.platform_error);
        } else {
            s_borrowed = false;
        }
    }
    return any_presented ? GXM_SCENE_SHOWN : GXM_SCENE_UNAVAILABLE;
}

GxmSceneStatus gxm_scene_show(const GxmScenePack *pack) {
    NgxConfig cfg;
    NgxInfo info;
    mhgu_aot_result r;
    SceGxmShaderPatcherParams pp;
    SceGxmShaderPatcherId vs_id;
    SceGxmShaderPatcherId fs_id;
    SceGxmVertexAttribute attrs[2];
    SceGxmVertexStream streams[1];
    SceGxmRenderTargetParams rt;
    SceGxmTexture textures[GXM_SCENE_TEXTURE_COUNT];
    float proj[16];
    float view[16];
    float viewproj[16];
    float target[3] = {0.0f, 0.0f, 0.0f};
    float yaw = 0.0f;
    float pitch = 0.35f;
    float radius = 1.10f;
    float playable_diag = 0.0f;
    const float up[3] = {0.0f, 1.0f, 0.0f};
    unsigned int presented = 0u;
    unsigned int i;
    bool combo_was;
    bool combo_now;
    int rc;

    gs_fail_clear();
    if (pack == NULL || pack->blob == NULL || pack->meshes == NULL || pack->mesh_count == 0u ||
        pack->textures == NULL || pack->texture_count == 0u ||
        pack->mesh_count > GS_MAX_MESHES ||
        pack->texture_count > GXM_SCENE_TEXTURE_COUNT) {
        gs_log("[gxm-scene] invalid pack (meshes=%u textures=%u)", pack != NULL ? pack->mesh_count : 0u,
               pack != NULL ? pack->texture_count : 0u);
        gs_fail_setf("pack invalid: meshes=%u textures=%u",
                     pack != NULL ? pack->mesh_count : 0u,
                     pack != NULL ? pack->texture_count : 0u);
        return GXM_SCENE_UNAVAILABLE;
    }

    if (pack->actor_batches == NULL || pack->actor_batch_count == 0u) {
        gs_log("[gxm-scene] pack carries no actor material batches -> scene refused");
        gs_fail_setf("pack carries no actor material batches");
        return GXM_SCENE_UNAVAILABLE;
    }

    memset(s_blks, 0, sizeof s_blks);
    s_back_idx = 0u;
    s_front_idx = 0u;
    s_front_valid = false;
    s_display_published = false;
    s_probe_ready = false;
    /* v58: the transfer-pending flag is per show.  main() enters this show once per process
     * (the existing single-probe pattern), so resetting the flag here neither reclaims nor
     * re-owns a retained probe block; retention is only ever decided by gs_teardown(). */
    s_probe_transfer_pending = false;
    s_calib_fill_enabled = true;
    s_calib_copy_enabled = true;
    s_borrowed = false;
    s_ctx = NULL;
    s_patcher = NULL;
    s_vp = NULL;
    s_fp = NULL;
    s_fp_bg = NULL;
    s_tri_vp = NULL;
    s_tri_fp = NULL;
    s_tri_ready = false;
    s_tri_overlay_ok = false;
    s_tri_mvp_fp = NULL;
    s_tri_mvp_ready = false;
    s_rt = NULL;
    s_ctrl_fail_logged = false;
    s_skin_ready = false;
    s_skin_nodes = 0u;
    s_weight_src = GS_WEIGHTS_ASSET;
    s_asset_ready = false;
    s_asset_vertices = 0u;
    s_bone_segments = 0u;
    s_anim_frames = 0u;
    s_skin_bad_node_logged = false;
    /* v45: the once-per-run readouts are per scene-show, not per process. */
    memset(s_mesh_tex_logged, 0, sizeof s_mesh_tex_logged);
    s_gizmo_logged = false;
    s_overlay_layout_logged = false;
    s_uniform_container_f0_logged = false;
    s_uniform_container_f60_logged = false;
    memset(&s_host_alloc, 0, sizeof s_host_alloc);

    /* 1. Provider: DEFAULT context (UBC needs no extended format), 1 MiB parameter buffer
       (0x40000 drew SCE_GXM_ERROR_DRIVER on hardware).  v59 cache visibility contract
       explicit: HOST remains USER_RW; the four context rings (VDM, VERTEX, FRAGMENT, USSE)
       are requested USER_RW_UNCACHE at the same sizes, attributes and init flags.  This
       states the contract; it does not claim the SDK's old default was wrong. */
    memset(&cfg, 0, sizeof cfg);
    cfg.init.flags = (unsigned int)SCE_GXM_INITIALIZE_FLAG_DEFAULT;
    cfg.init.displayQueueMaxPendingCount = 2u;
    cfg.init.displayQueueCallback = gs_display_queue_cb;
    cfg.init.displayQueueCallbackDataSize = sizeof(void *);
    cfg.init.parameterBufferSize = 0x100000;
    cfg.blocks[NGX_BLOCK_HOST].bytes = 0x1000u;
    cfg.blocks[NGX_BLOCK_HOST].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg.blocks[NGX_BLOCK_VDM].bytes = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_VDM].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    cfg.blocks[NGX_BLOCK_VERTEX].bytes = SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_VERTEX].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    cfg.blocks[NGX_BLOCK_FRAGMENT].bytes = SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_FRAGMENT].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    cfg.blocks[NGX_BLOCK_USSE].bytes = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_USSE].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE;
    cfg.attrs[0] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    cfg.attrs[1] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    cfg.attrs[2] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    /* NgxInfo exposes ownership/mapping masks and byte totals only; it has no per-block
     * uid/type fields, so no uid/type is invented here.  These lines are the requested
     * contract; the context pointer is logged from the real borrow below. */
    gs_log("[gxm-scene] cache visibility contract explicit: HOST %u B type=0x%08x (USER_RW)",
           (unsigned)cfg.blocks[NGX_BLOCK_HOST].bytes,
           (unsigned)cfg.blocks[NGX_BLOCK_HOST].type);
    gs_log("[gxm-scene] cache visibility contract explicit: VDM %u B type=0x%08x "
           "(USER_RW_UNCACHE)", (unsigned)cfg.blocks[NGX_BLOCK_VDM].bytes,
           (unsigned)cfg.blocks[NGX_BLOCK_VDM].type);
    gs_log("[gxm-scene] cache visibility contract explicit: VERTEX %u B type=0x%08x "
           "(USER_RW_UNCACHE)", (unsigned)cfg.blocks[NGX_BLOCK_VERTEX].bytes,
           (unsigned)cfg.blocks[NGX_BLOCK_VERTEX].type);
    gs_log("[gxm-scene] cache visibility contract explicit: FRAGMENT %u B type=0x%08x "
           "(USER_RW_UNCACHE)", (unsigned)cfg.blocks[NGX_BLOCK_FRAGMENT].bytes,
           (unsigned)cfg.blocks[NGX_BLOCK_FRAGMENT].type);
    gs_log("[gxm-scene] cache visibility contract explicit: USSE %u B type=0x%08x "
           "(USER_RW_UNCACHE)", (unsigned)cfg.blocks[NGX_BLOCK_USSE].bytes,
           (unsigned)cfg.blocks[NGX_BLOCK_USSE].type);
    r = ngx_start(&cfg);
    if (r.status != MHGU_AOT_OK && r.status != MHGU_AOT_ERR_ALREADY) {
        if (ngx_query(&info).status == MHGU_AOT_OK && info.snapshot_valid) {
            gs_log("[gxm-scene] ngx_start failed rc=0x%x step=%d block=%d",
                   (unsigned)r.platform_error, (int)info.last_step, (unsigned)info.last_block);
        } else {
            gs_log("[gxm-scene] ngx_start failed rc=0x%x", (unsigned)r.platform_error);
        }
        gs_fail_setf("GXM init (ngx_start) rc=0x%08x", (unsigned)r.platform_error);
        return GXM_SCENE_UNAVAILABLE;
    }
    r = ngx_borrow_begin(&s_ctx);
    if (r.status != MHGU_AOT_OK) {
        gs_log("[gxm-scene] borrow_begin failed rc=0x%x", (unsigned)r.platform_error);
        gs_fail_setf("GXM init (borrow_begin) rc=0x%08x", (unsigned)r.platform_error);
        return GXM_SCENE_UNAVAILABLE;
    }
    s_borrowed = true;
    gs_log("[gxm-scene] cache visibility contract explicit: context ptr=%08x",
           (unsigned)(uintptr_t)s_ctx);

    /* 2. Our blocks.  Colours and depth are written by the GPU, the pack is read by it. */
    if (!gs_blk_alloc_color(&s_blks[GS_IDX_COLOR0], "gs_color0") ||
        !gs_blk_map_color(&s_blks[GS_IDX_COLOR0]) ||
        !gs_blk_alloc_color(&s_blks[GS_IDX_COLOR1], "gs_color1") ||
        !gs_blk_map_color(&s_blks[GS_IDX_COLOR1])) {
        return gs_teardown(false);
    }
    gs_log("[gxm-scene] colour double buffer: each %u B (payload %u) base0=%08x base1=%08x; "
           "only the back is ever cleared", (unsigned)s_blks[GS_IDX_COLOR0].bytes,
           (unsigned)GS_FB_BYTES, (unsigned)(uintptr_t)s_blks[GS_IDX_COLOR0].base,
           (unsigned)(uintptr_t)s_blks[GS_IDX_COLOR1].base);
    /* v59: revert the unproven startup blackout.  This back buffer has never been published,
     * so no SetFrameBuf(NULL)/Wait is issued before the first clear; teardown keeps its own
     * NULL blackout before any colour block is unmapped. */
    if (!gs_blk_alloc(&s_blks[GS_IDX_DEPTH], "gs_depth", GS_DEPTH_BYTES, GS_BLK_NONE) ||
        !gs_blk_map(&s_blks[GS_IDX_DEPTH], "map depth",
                    (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                              SCE_GXM_MEMORY_ATTRIB_WRITE))) {
        return gs_teardown(false);
    }
    if (!gs_blk_alloc(&s_blks[GS_IDX_PACK], "gs_pack", (SceSize)((pack->blob_bytes + 0xFFFu) & ~0xFFFu),
                      GS_BLK_NONE) ||
        !gs_blk_map(&s_blks[GS_IDX_PACK], "map pack", SCE_GXM_MEMORY_ATTRIB_READ)) {
        return gs_teardown(false);
    }
    sceClibMemcpy(s_blks[GS_IDX_PACK].base, pack->blob, pack->blob_bytes);
    gs_log("[gxm-scene] pack staged base=%08x bytes=%u (meshes=%u textures=%u)",
           (unsigned)(uintptr_t)s_blks[GS_IDX_PACK].base, pack->blob_bytes, pack->mesh_count,
           pack->texture_count);
    /* v42: the stage merge / UV / truncation readout, once, from the staged pack. */
    gs_stage_report(pack);
    /* v44: which sheet each mesh samples.  Printed from the staged pack, so the device
       readout proves the renderer is using the MRL binding and not a fixed slot. */
    {
        unsigned int k;
        unsigned int sky_meshes = 0u;
        for (k = 0u; k < pack->mesh_count; k++) {
            if (pack->sky_texture != 0u && pack->meshes[k].texture_index == pack->sky_texture)
                sky_meshes++;
        }
        gs_log("[gxm-scene] texture_bindings: %u textures, %u meshes, %u sky mesh(es) via "
               "texture %u (%u prims); every mesh samples pack->meshes[i].texture_index",
               pack->texture_count, pack->mesh_count, sky_meshes, pack->sky_texture,
               pack->sky_prims);
    }

    /* v39: CPU-written, GPU-read vertex blocks (UNCACHED, GXM-mapped READ).  The skin block
       holds one posed 24-byte vertex per mesh0 vertex; the bone block holds 2 vertices per
       segment followed by their u16 index list. */
    if (!gs_blk_alloc(&s_blks[GS_IDX_SKIN], "gs_skin",
                      (SceSize)((pack->meshes[0].vertex_count * GS_VERTEX_BYTES + 0xFFFu) &
                                ~0xFFFu), GS_BLK_NONE) ||
        !gs_blk_map(&s_blks[GS_IDX_SKIN], "map skin", SCE_GXM_MEMORY_ATTRIB_READ) ||
        !gs_blk_alloc(&s_blks[GS_IDX_BONES], "gs_bones", 0x1000u, GS_BLK_NONE) ||
        !gs_blk_map(&s_blks[GS_IDX_BONES], "map bones", SCE_GXM_MEMORY_ATTRIB_READ)) {
        return gs_teardown(false);
    }
    gs_log("[gxm-scene] dynamic blocks: skin=%u B bones=0x1000 B (UNCACHED, CPU writes)",
           pack->meshes[0].vertex_count * GS_VERTEX_BYTES);
    /* v54: build the fixed own-vertex table first (gs_skin_init counts its edges), then
     * validate the fixed asset binding.  A refused table is a scene refusal, not a silent
     * fallback: there is no derived or chain-fit path left to run. */
    gs_pivots_build(pack);
    if (!gs_skin_init(pack)) {
        gs_log("[gxm-scene] scene refused: fixed accepted asset/pivot binding is not present");
        return gs_teardown(false);
    }
    /* Historical alternative, built so the recorded derived table stays compiled and
     * inspectable; the asset path below never reads it and no pad edge can select it. */
    gs_geo_weights_build(pack);
    /* v45: pose the tree once at t=0 and prove it is a no-op before any frame is drawn. */
    gs_log("[gxm-scene] skin pose: v48 node frames (p_local = pivot - pivot_parent, "
           "pose = pose_parent * T(p_local) * Rz, skin = pose * T(-pivot))");
    gs_pivots_log(pack);
    gs_weights_log(pack);
    gs_skin_pose(pack, 0.0f);
    gs_skin_self_check(pack);

    /* v41 overlay block: written once here, read by the sky quad and the gizmo every frame. */
    if (!gs_blk_alloc(&s_blks[GS_IDX_OVERLAY], "gs_overlay", GS_OVERLAY_BYTES, GS_BLK_NONE) ||
        !gs_blk_map(&s_blks[GS_IDX_OVERLAY], "map overlay", SCE_GXM_MEMORY_ATTRIB_READ)) {
        return gs_teardown(false);
    }
    gs_overlay_init();
    /* A refused tint tile must cost the gizmo, never the scene: the mesh/sky/bone path does
     * not depend on this texture, so the failure is logged and the axis gizmo is skipped. */
    s_white_tex_ready = gs_white_tex_init();
    if (!s_white_tex_ready) {
        gs_log("[gxm-scene] white tile unavailable: axis gizmo disabled, scene unchanged");
    }
    /* v43: the sky is a CPU gradient in the same overlay block, so it cannot be refused by
     * the pack's texture count -- only by GXM itself, which is logged above. */
    s_sky_tex_ready = gs_sky_tex_init();
    if (!s_sky_tex_ready) {
        gs_log("[gxm-scene] sky gradient unavailable: the sky is skipped, scene unchanged");
    }
    gs_log("[gxm-scene] axis gizmo: box x=[%u,%u] y=[%u,%u] px (fixed panel corner), view "
           "rotation only, ortho, %u lines, tints red/green/blue",
           (unsigned)GS_GIZMO_X0, (unsigned)GS_GIZMO_X1, (unsigned)GS_GIZMO_Y0,
           (unsigned)GS_GIZMO_Y1, GS_GIZMO_AXES);

    if (!gs_blk_alloc(&s_blks[GS_IDX_UBUF], "gs_ubuf", GS_UBUF_BYTES, GS_BLK_NONE) ||
        !gs_blk_map(&s_blks[GS_IDX_UBUF], "map uniform", SCE_GXM_MEMORY_ATTRIB_READ) ||
        !gs_blk_alloc(&s_blks[GS_IDX_VUSSE], "gs_vus", GS_USSE_BYTES, GS_BLK_NONE) ||
        !gs_blk_map_usse(&s_blks[GS_IDX_VUSSE], true, "map vertex usse") ||
        !gs_blk_alloc(&s_blks[GS_IDX_FUSSE], "gs_fus", GS_USSE_BYTES, GS_BLK_NONE) ||
        !gs_blk_map_usse(&s_blks[GS_IDX_FUSSE], false, "map fragment usse") ||
        !gs_blk_alloc(&s_blks[GS_IDX_HOST], "gs_host", GS_HOST_BYTES, GS_BLK_PLAIN)) {
        return gs_teardown(false);
    }
    /* v58 optional GPU pixel probe block: 32x32 RAW32 linear in USER_RW_UNCACHE, mapped
     * READ|WRITE for the transfer engine.  Diagnostic only: an alloc/map failure disables the
     * probe and never changes the scene's result. */
    if (gs_blk_alloc(&s_blks[GS_IDX_PROBE], "gs_probe", GS_PROBE_BYTES, GS_BLK_NONE) &&
        gs_blk_map(&s_blks[GS_IDX_PROBE], "map probe",
                   (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                             SCE_GXM_MEMORY_ATTRIB_WRITE))) {
        s_probe_ready = true;
        gs_log("[gxm-scene] probe block: base=%08x bytes=%u 32x32 RAW32 linear (optional)",
               (unsigned)(uintptr_t)s_blks[GS_IDX_PROBE].base,
               (unsigned)s_blks[GS_IDX_PROBE].bytes);
    } else {
        s_probe_ready = false;
        gs_log("[gxm-scene] probe unavailable: alloc/map of the 4096 B block failed (rc "
               "above); pixel readback disabled, scene unchanged");
    }
    s_host_alloc.base = (unsigned char *)s_blks[GS_IDX_HOST].base;
    s_host_alloc.size = s_blks[GS_IDX_HOST].bytes;
    s_host_alloc.used = 0u;

    /* 3. Patcher and the two precompiled programs (the debug-ui GXP pair: mvp * float4
       position, uv passthrough, tex2D * tint). */
    memset(&pp, 0, sizeof pp);
    pp.userData = &s_host_alloc;
    pp.hostAllocCallback = gs_host_alloc;
    pp.hostFreeCallback = gs_host_free;
    /* v63: the patcher keeps exactly its previous 16 KiB pool at the block head; the
     * appended 4 KiB page holds this renderer's own non-default uniform slots.  Two
     * disjoint ranges in one mapping, no other allocation strategy changed. */
    pp.bufferMem = s_blks[GS_IDX_UBUF].base;
    pp.bufferMemSize = GS_UBUF_PATCHER_BYTES;
    pp.vertexUsseMem = s_blks[GS_IDX_VUSSE].base;
    pp.vertexUsseMemSize = s_blks[GS_IDX_VUSSE].bytes;
    pp.vertexUsseOffset = s_blks[GS_IDX_VUSSE].usse_offset;
    pp.fragmentUsseMem = s_blks[GS_IDX_FUSSE].base;
    pp.fragmentUsseMemSize = s_blks[GS_IDX_FUSSE].bytes;
    pp.fragmentUsseOffset = s_blks[GS_IDX_FUSSE].usse_offset;
    rc = sceGxmShaderPatcherCreate(&pp, &s_patcher);
    if (rc != 0) {
        gs_log("[gxm-scene] patcher create rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    /* v59: validate the packaged program bytes before register.  A zero rc means the SDK
     * accepted the program; it is not evidence that the GPU executed it. */
    rc = sceGxmProgramCheck((const SceGxmProgram *)(const void *)debug_ui_vs_gxp);
    gs_log("[gxm-scene] program check vs name=debug_ui_vs_gxp rc=0x%x", (unsigned)rc);
    if (rc != 0) {
        gs_fail_setf("rc=0x%08x program check stage=vs name=debug_ui_vs_gxp", (unsigned)rc);
        return gs_teardown(false);
    }
    rc = sceGxmShaderPatcherRegisterProgram(s_patcher,
                                            (const SceGxmProgram *)(const void *)debug_ui_vs_gxp,
                                            &vs_id);
    if (rc != 0) {
        gs_log("[gxm-scene] register vs rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    rc = sceGxmProgramCheck((const SceGxmProgram *)(const void *)debug_ui_fs_gxp);
    gs_log("[gxm-scene] program check fs name=debug_ui_fs_gxp rc=0x%x", (unsigned)rc);
    if (rc != 0) {
        gs_fail_setf("rc=0x%08x program check stage=fs name=debug_ui_fs_gxp", (unsigned)rc);
        return gs_teardown(false);
    }
    rc = sceGxmShaderPatcherRegisterProgram(s_patcher,
                                            (const SceGxmProgram *)(const void *)debug_ui_fs_gxp,
                                            &fs_id);
    if (rc != 0) {
        gs_log("[gxm-scene] register fs rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    {
        const SceGxmProgramParameter *p_pos = sceGxmProgramFindParameterByName(
            (const SceGxmProgram *)(const void *)debug_ui_vs_gxp, "in_pos");
        const SceGxmProgramParameter *p_uv = sceGxmProgramFindParameterByName(
            (const SceGxmProgram *)(const void *)debug_ui_vs_gxp, "in_uv");
        if (p_pos == NULL || p_uv == NULL) {
            gs_log("[gxm-scene] vertex inputs missing from the GXP");
            return gs_teardown(false);
        }
        memset(attrs, 0, sizeof attrs);
        attrs[0].streamIndex = 0u;
        attrs[0].offset = 0u;
        attrs[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
        attrs[0].componentCount = 4u;
        attrs[0].regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(p_pos);
        attrs[1].streamIndex = 0u;
        attrs[1].offset = 16u;
        attrs[1].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
        attrs[1].componentCount = 2u;
        attrs[1].regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(p_uv);
        gs_log("[gxm-scene] vertex regs: in_pos=%u in_uv=%u", (unsigned)attrs[0].regIndex,
               (unsigned)attrs[1].regIndex);
    }
    streams[0].stride = 24u;
    streams[0].indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    rc = sceGxmShaderPatcherCreateVertexProgram(s_patcher, vs_id, attrs, 2u, streams, 1u, &s_vp);
    if (rc != 0) {
        gs_log("[gxm-scene] create vertex program rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    /* v59: revert unproven state overrides -- pass NULL (the SDK default blend) as v57 did.
     * The real creation rc is still checked; a failure stays an SDK failure, not a guess. */
    rc = sceGxmShaderPatcherCreateFragmentProgram(
        s_patcher, fs_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, MHGU_RENDER_MSAA, NULL,
        sceGxmVertexProgramGetProgram(s_vp), &s_fp);
    if (rc != 0) {
        gs_log("[gxm-scene] create fragment program rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    /* v45: the same GXP patched again WITH the blend state the gizmo backdrop needs.
     * SceGxmBlendInfo is the only place GXM takes blending from, so this second program is
     * required -- colour and alpha both SRC_ALPHA / ONE_MINUS_SRC_ALPHA and ADD, every
     * channel written.  A refusal costs the backdrop, never the scene: the three axis lines
     * keep the unblended program and the log says so. */
    {
        SceGxmBlendInfo blend;

        memset(&blend, 0, sizeof blend);
        blend.colorMask = SCE_GXM_COLOR_MASK_ALL;
        blend.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
        blend.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
        blend.colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
        blend.colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.alphaSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
        blend.alphaDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        rc = sceGxmShaderPatcherCreateFragmentProgram(
            s_patcher, fs_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, MHGU_RENDER_MSAA,
            &blend, sceGxmVertexProgramGetProgram(s_vp), &s_fp_bg);
        /* v46: this is the line that exposed the vararg bug -- with the double first it
         * printed alpha=-0.00 and rc=0x3fe19999, the high word of the double 0.55. */
        gs_log("[gxm-scene] gizmo bg: blend program rc=0x%x alpha=%s",
               (unsigned)rc, gs_fx((double)GS_GIZMO_BG_ALPHA));
        if (rc != 0) {
            s_fp_bg = NULL;
            gs_log("[gxm-scene] gizmo bg: no blended program -- the backdrop is skipped, "
                   "the three axis lines are unchanged");
        } else {
            gs_log("[gxm-scene] gizmo bg: color/alpha SRC_ALPHA -> ONE_MINUS_SRC_ALPHA "
                   "(ADD), depth ALWAYS, depth write off, quad covers x=[%u,%u] y=[%u,%u] px",
                   (unsigned)GS_GIZMO_X0, (unsigned)GS_GIZMO_X1,
                   (unsigned)GS_GIZMO_Y0, (unsigned)GS_GIZMO_Y1);
        }
    }
    /* v62: create the calibration control's own GXP pair after the original VP/FP and the
     * gizmo blend FP.  Any failure inside disables only the new control (s_tri_ready stays
     * false); it never replaces s_vp/s_fp/s_fp_bg and never fails the scene. */
    gs_tri_programs_init();
    /* v63: prove the own-uniform-slot range and the patcher's bufferMem pool are disjoint
     * from the SDK's real allocation count, not from an assumption.  The slots start at
     * GS_UBUF_VERT_SLOT_OFF, exactly where the patcher's GS_UBUF_PATCHER_BYTES pool ends. */
    {
        unsigned int used = sceGxmShaderPatcherGetBufferMemAllocated(s_patcher);
        unsigned int slot_end = GS_UBUF_FRAG_SLOT_OFF +
                                SCE_GXM_MAX_UNIFORM_BUFFERS * GS_UBUF_FRAG_SLOT_BYTES;
        bool disjoint = (used <= GS_UBUF_VERT_SLOT_OFF) && (slot_end <= GS_UBUF_BYTES);

        gs_log("[gxm-scene] ubuf layout: base=%08x bytes=%u patcher pool=[0..%u) used=%u B "
               "(SDK getter); v63 slots vert=[%u..%u) frag=[%u..%u) end=%u need=%u B of %u B "
               "tail; disjoint=%s", (unsigned)(uintptr_t)s_blks[GS_IDX_UBUF].base,
               (unsigned)s_blks[GS_IDX_UBUF].bytes, (unsigned)GS_UBUF_PATCHER_BYTES, used,
               (unsigned)GS_UBUF_VERT_SLOT_OFF,
               (unsigned)(GS_UBUF_VERT_SLOT_OFF +
                          SCE_GXM_MAX_UNIFORM_BUFFERS * GS_UBUF_VERT_SLOT_BYTES),
               (unsigned)GS_UBUF_FRAG_SLOT_OFF, slot_end, slot_end,
               (unsigned)GS_UBUF_UNIFORM_SLOTS, (unsigned)GS_UBUF_UNIFORM_BYTES,
               disjoint ? "yes" : "NO (slots would overlap the patcher pool)");
    }
    /* v59: close the USSE address chain after the patcher has created its programs.  The
     * two getters return unsigned BYTE COUNTS, not rcs; map_offset is the value
     * sceGxmMapVertex/FragmentUsseMemory returned.  The offset algorithm and the compiled
     * program bytes are unchanged. */
    gs_log("[gxm-scene] vertex usse: block base=%08x map_offset=%u block_bytes=%u "
           "allocated=%u B (byte count, not rc)",
           (unsigned)(uintptr_t)s_blks[GS_IDX_VUSSE].base,
           s_blks[GS_IDX_VUSSE].usse_offset, (unsigned)s_blks[GS_IDX_VUSSE].bytes,
           sceGxmShaderPatcherGetVertexUsseMemAllocated(s_patcher));
    gs_log("[gxm-scene] fragment usse: block base=%08x map_offset=%u block_bytes=%u "
           "allocated=%u B (byte count, not rc)",
           (unsigned)(uintptr_t)s_blks[GS_IDX_FUSSE].base,
           s_blks[GS_IDX_FUSSE].usse_offset, (unsigned)s_blks[GS_IDX_FUSSE].bytes,
           sceGxmShaderPatcherGetFragmentUsseMemAllocated(s_patcher));
    {
        const SceGxmProgram *vprog = sceGxmVertexProgramGetProgram(s_vp);
        const SceGxmProgram *fprog = sceGxmFragmentProgramGetProgram(s_fp);
        s_mvp_param = vprog != NULL ? sceGxmProgramFindParameterByName(vprog, "mvp") : NULL;
        s_tint_param = fprog != NULL ? sceGxmProgramFindParameterByName(fprog, "tint") : NULL;
        if (s_mvp_param == NULL || s_tint_param == NULL) {
            gs_log("[gxm-scene] uniforms missing (mvp=%d tint=%d)", s_mvp_param != NULL,
                   s_tint_param != NULL);
            return gs_teardown(false);
        }
        s_mvp_comp = sceGxmProgramParameterGetComponentCount(s_mvp_param);
        s_tint_comp = sceGxmProgramParameterGetComponentCount(s_tint_param);
        /* A matrix parameter reports 4 components (one row); the upload still writes all 16
         * floats, which is what the SDK expects.  Anything else is forced to the sizes this
         * shader pair was compiled with and named in the log. */
        gs_log("[gxm-scene] uniform sizes mvp=%u (matrix rows) tint=%u", s_mvp_comp, s_tint_comp);
        if (s_mvp_comp != 4u || s_tint_comp != 4u) {
            gs_log("[gxm-scene] WARNING uniform sizes differ from the compiled shader; "
                   "uploading 16/4 floats anyway");
        }
        s_mvp_comp = 16u;
        s_tint_comp = 4u;
    }

    /* 4. Textures: the packed level 0 is already in GXM's native UBC block order.
     *
     * v56: the data pointer is the already-mapped staging block plus the pack offset, not
     * pack->blob (.rodata).  v46's white-tile substitution is GONE: a refused sheet keeps
     * its real SDK rc/name/stage in gxm_scene_last_failure() and the scene returns failure.
     * There is no InitLinear attempt and no layout retry. */
    for (i = 0u; i < pack->texture_count; i++) {
        const char *tn = pack->texture_names != NULL ? pack->texture_names[i] : NULL;

        if (gs_tex_init(&textures[i], &pack->textures[i], i,
                        (const unsigned char *)s_blks[GS_IDX_PACK].base,
                        pack->blob_bytes, tn)) {
            continue;
        }
        gs_log("[gxm-scene] tex%u %s refused: scene aborts (InitSwizzled only; no linear "
               "retry, no white substitute)", i, tn != NULL ? tn : "(unnamed)");
        return gs_teardown(false);
    }
    if (pack->textures_truncated != 0u) {
        gs_log("[gxm-scene] textures truncated: %u (the pack's slot/byte budget cut them; "
               "see the packer's sheet table)", pack->textures_truncated);
    } else {
        gs_log("[gxm-scene] textures truncated: 0 (every sheet the MRL names is packed)");
    }
    {
        unsigned int sky = 0u;
        unsigned int mask = 0u;
        unsigned int cutout = 0u;

        for (i = 0u; i < pack->texture_count; i++) {
            if ((pack->textures[i].flags & GS_TEX_FLAG_SKY) != 0u) {
                sky++;
            }
            if ((pack->textures[i].flags & GS_TEX_FLAG_ALPHA_MASK) != 0u) {
                mask++;
            }
            if ((pack->textures[i].flags & GS_TEX_FLAG_CUTOUT) != 0u) {
                cutout++;
            }
        }
        gs_log("[gxm-scene] actor: %u prims kept, %u bridge prims outside the main-colour "
               "draw, %u dynamic batch(es)", pack->actor_prim_count,
               pack->actor_bridge_prims, pack->actor_batch_count);
        for (i = 0u; i < pack->actor_batch_count && pack->actor_batches != NULL; i++) {
            const GxmSceneActorBatch *b = &pack->actor_batches[i];
            const char *nm = (pack->texture_names != NULL &&
                              b->texture_index < pack->texture_count)
                                 ? pack->texture_names[b->texture_index] : "(unnamed)";
            gs_log("[gxm-scene] actor batch %u: index=%u+%u tex=%u (%s) flags=%u", i,
                   b->index_offset, b->index_count, b->texture_index,
                   nm != NULL ? nm : "(unnamed)",
                   b->texture_index < pack->texture_count
                       ? pack->textures[b->texture_index].flags : 0u);
        }
        gs_log("[gxm-scene] texture passes: %u sky, %u alpha-mask, %u cutout, %u opaque",
               sky, mask, cutout,
               pack->texture_count - sky - mask - cutout);
    }

    /* 5. Render target, colour surface and a real tiled depth surface. */
    memset(&rt, 0, sizeof rt);
    rt.width = (uint16_t)GS_W;
    rt.height = (uint16_t)GS_H;
    rt.scenesPerFrame = 1u;
    rt.multisampleMode = MHGU_RENDER_MSAA;
    rt.driverMemBlock = (SceUID)-1;
    rc = sceGxmCreateRenderTarget(&rt, &s_rt);
    if (rc != 0) {
        gs_log("[gxm-scene] create render target rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    for (i = 0u; i < GS_COLOR_COUNT; i++) {
        void *data = NULL;
        unsigned int stride_px = 0u;

        rc = sceGxmColorSurfaceInit(&s_color[i], SCE_GXM_COLOR_FORMAT_A8B8G8R8,
                                    SCE_GXM_COLOR_SURFACE_LINEAR,
                                    SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                    SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, GS_W, GS_H, GS_W,
                                    s_blks[GS_IDX_COLOR0 + i].base);
        if (rc != 0) {
            gs_log("[gxm-scene] color surface %u rc=0x%x", i, (unsigned)rc);
            return gs_teardown(false);
        }
        /* v59: read the initial clip and enabled state only.  The default clip is not
         * compared against a wanted extent and is not a refusal; no SDK call here returns an
         * rc.  SetClip is deliberately not called (revert of an unproven override). */
        {
            unsigned int clip_x0 = 0u;
            unsigned int clip_y0 = 0u;
            unsigned int clip_x1 = 0u;
            unsigned int clip_y1 = 0u;
            SceBool clip_enabled;

            sceGxmColorSurfaceGetClip(&s_color[i], &clip_x0, &clip_y0, &clip_x1, &clip_y1);
            clip_enabled = sceGxmColorSurfaceIsEnabled(&s_color[i]);
            gs_log("[gxm-scene] colour surface %u clip init=(%u,%u)-(%u,%u) enabled=%u "
                   "(read-only)", i, clip_x0, clip_y0, clip_x1, clip_y1,
                   (unsigned)clip_enabled);
        }
        /* v58: read each surface's own data/stride back, so the buffer the handoff publishes
         * is the same address the GPU rendered into.  A mismatch is a local guard, not an SDK
         * rc; the real values are logged either way. */
        data = sceGxmColorSurfaceGetData(&s_color[i]);
        stride_px = sceGxmColorSurfaceGetStrideInPixels(&s_color[i]);
        gs_log("[gxm-scene] colour surface %u: data=%08x stride=%u px block=%08x bytes=%u", i,
               (unsigned)(uintptr_t)data, stride_px,
               (unsigned)(uintptr_t)s_blks[GS_IDX_COLOR0 + i].base,
               (unsigned)s_blks[GS_IDX_COLOR0 + i].bytes);
        if (data != s_blks[GS_IDX_COLOR0 + i].base || stride_px != GS_W) {
            gs_log("[gxm-scene] colour surface %u mismatch (local guard): data=%08x "
                   "block=%08x stride=%u want %u", i, (unsigned)(uintptr_t)data,
                   (unsigned)(uintptr_t)s_blks[GS_IDX_COLOR0 + i].base, stride_px,
                   (unsigned)GS_W);
            gs_fail_setf("colour surface %u data/stride mismatch (local guard)", i);
            return gs_teardown(false);
        }
    }
    rc = sceGxmDepthStencilSurfaceInit(&s_depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24,
                                       SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, GS_DEPTH_W,
                                       s_blks[GS_IDX_DEPTH].base, NULL);
    if (rc != 0) {
        gs_log("[gxm-scene] depth surface rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    sceGxmDepthStencilSurfaceSetBackgroundDepth(&s_depth, 1.0f);
    /* v39 moves the monster, so each scene must start from the background depth instead of
       the previous frame's tiles; DISABLED is the mode that discards them, and the value
       above (1.0) is what fills the discarded tiles.  v38's static scene could not tell the
       two modes apart, this one can. */
    sceGxmDepthStencilSurfaceSetForceLoadMode(&s_depth,
                                              SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
    gs_log("[gxm-scene] depth: force-load=DISABLED background=1.0 (fresh depth every scene)");
    gs_log("[gxm-scene] rt %ux%u depth %ux%u S8D24 tiled", (unsigned)GS_W, (unsigned)GS_H,
           (unsigned)GS_DEPTH_W, (unsigned)GS_DEPTH_H);

    /* 6. Camera: the default framing is the playable-core bbox (main MOD, non-sky, anchor
     * iseki05).  Every map component, the sky included, still uses the same model matrix;
     * only the orbit target/radius come from the core, not from the sky-sized union bbox. */
    radius = 1.10f;
    if (pack->stage_playable_bbox != NULL) {
        const float *bb = pack->stage_playable_bbox;

        target[0] = (bb[0] + bb[3]) * 0.5f;
        target[1] = (bb[1] + bb[4]) * 0.5f;
        target[2] = (bb[2] + bb[5]) * 0.5f;
        playable_diag = sqrtf((bb[3] - bb[0]) * (bb[3] - bb[0]) +
                              (bb[4] - bb[1]) * (bb[4] - bb[1]) +
                              (bb[5] - bb[2]) * (bb[5] - bb[2]));
        radius = playable_diag * 0.70f;
        if (!(radius >= GS_ORBIT_RADIUS_MIN)) {
            radius = 1.10f;
        }
        if (radius > GS_ORBIT_RADIUS_MAX) {
            radius = GS_ORBIT_RADIUS_MAX;
        }
        gs_log("[gxm-scene] playable core bbox min=%s %s %s max=%s %s %s",
               gs_fx((double)bb[0]), gs_fx((double)bb[1]), gs_fx((double)bb[2]),
               gs_fx((double)bb[3]), gs_fx((double)bb[4]), gs_fx((double)bb[5]));
        gs_log("[gxm-scene] playable core diagonal=%s -> orbit radius=%s (L/R zoom)",
               gs_fx((double)playable_diag), gs_fx((double)radius));
    } else {
        target[0] = pack->meshes[0].centre[0];
        target[1] = pack->meshes[0].centre[1];
        target[2] = pack->meshes[0].centre[2];
    }
    if (target[0] == 0.0f && target[1] == 0.0f && target[2] == 0.0f) {
        gs_mesh_centre(pack, 0u, target);
        gs_log("[gxm-scene] pack has no playable centre; measured mesh0 from the vertices");
    }
    gs_log("[gxm-scene] orbit target %s %s %s radius=%s",
           gs_fx((double)target[0]), gs_fx((double)target[1]), gs_fx((double)target[2]),
           gs_fx((double)radius));
    gs_mat_perspective(proj, 45.0f * 3.14159265f / 180.0f, (float)GS_W / (float)GS_H,
                       0.02f, 120.0f);
    gs_log("[gxm-scene] projection near=0.02 far=120 (covers the whole raw-coordinate "
           "background at the one stage scale)");
    /* v41, the one transform change: negate row 1 of the projection before anything is drawn.
     *
     * The device reported the stage and the whole monster upside down while the bone lines sat
     * right, i.e. the 3D picture is mirrored about the panel's horizontal axis, not something
     * per-mesh.  GXM's window transform is y_win = 272 + 272*clip_y/w and window row 0 is the
     * panel's TOP row, so NDC +y lands on the bottom edge -- world-up drawn as screen-down.  The
     * fix therefore belongs in the projection every 3D draw multiplies (meshes, the stage and
     * the bone lines through gs_mvp()), not in any model matrix: a model-side flip would have
     * moved one mesh and left the other two.  The gizmo takes the same sign, see gs_gizmo_matrix. */
    proj[5] = -proj[5];
    s_proj_y_flipped = true;
    gs_log("[gxm-scene] projection y-flipped (scene and meshes were upside down on device): "
           "proj[5]=%s, one viewproj for meshes, stage and bones",
           gs_fx((double)proj[5]));
    gs_camera_orbit(view, target, yaw, pitch, radius, up);
    gs_mat_mul(viewproj, proj, view);

    /* 7. Draw until L+R+Start.  No frame budget and no automatic exit: the scene is the
       thing being looked at, so it keeps running; the combo is the only way out. */
    /* The input HLE is not running in this entry, so nothing has put the pad into analog
     * mode yet.  Without it the stick bytes stay neutral and the camera never moves.
     * sceCtrlSetSamplingMode returns the PREVIOUS mode, so >= 0 is success. */
    rc = sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    gs_log("[gxm-scene] pad sampling mode analog rc=%d", rc);
    combo_was = gs_combo_held();
    for (unsigned int frame = 0u;; frame++) {
        float dy = 0.0f;
        float dp = 0.0f;
        unsigned int edges = gs_pad_edges();
        bool view_dirty = false;

        gs_stick_delta(&dy, &dp);
        if (dy != 0.0f || dp != 0.0f) {
            yaw += dy;
            pitch += dp;
            if (pitch > GS_PITCH_MAX) {
                pitch = GS_PITCH_MAX;
            }
            if (pitch < GS_PITCH_MIN) {
                pitch = GS_PITCH_MIN;
            }
            view_dirty = true;
        }
        if ((edges & SCE_CTRL_LTRIGGER) != 0u) {
            radius *= GS_ZOOM_STEP;
            if (radius < GS_ORBIT_RADIUS_MIN) {
                radius = GS_ORBIT_RADIUS_MIN;
            }
            view_dirty = true;
            gs_log("[gxm-scene] L1 zoom in: radius=%s", gs_fx((double)radius));
        }
        if ((edges & SCE_CTRL_RTRIGGER) != 0u) {
            radius /= GS_ZOOM_STEP;
            if (radius > GS_ORBIT_RADIUS_MAX) {
                radius = GS_ORBIT_RADIUS_MAX;
            }
            view_dirty = true;
            gs_log("[gxm-scene] R1 zoom out: radius=%s", gs_fx((double)radius));
        }
        if (view_dirty) {
            gs_camera_orbit(view, target, yaw, pitch, radius, up);
            gs_mat_mul(viewproj, proj, view);
        }
        rc = gs_render_frame(pack, viewproj, view, textures,
                             s_anim_on ? (float)s_anim_frames * GS_ANIM_RATE : 0.0f, frame);
        s_anim_frames++;
        if (rc == 0) {
            presented++;
        } else {
            if (rc == GS_FRAME_LOCAL_REFUSAL) {
                gs_log("[gxm-scene] frame %u local refusal; see detail", frame);
            } else {
                gs_log("[gxm-scene] frame %u rc=0x%x", frame, (unsigned)rc);
            }
            break;
        }
        /* v58: gs_render_frame() already waited for the NEXTFRAME latch
         * (sceDisplayWaitSetFrameBuf); the old extra sceDisplayWaitVblankStart() here would
         * add a second full vblank per frame and halve the rate, so it is gone. */
        if ((frame % 60u) == 0u) {
            gs_log("[gxm-scene] frame %u yaw=%s pitch=%s radius=%s t=%s "
                   "bone_sway_max=%s raw (animation: procedural)",
                   frame, gs_fx((double)yaw), gs_fx((double)pitch),
                   gs_fx((double)radius),
                   gs_fx((double)((float)s_anim_frames * GS_ANIM_RATE)),
                   gs_fx((double)s_bone_sway_max));
            gs_log("[gxm-scene] axis gizmo: lines=%u yaw=%s pitch=%s", GS_GIZMO_AXES,
                   gs_fx((double)yaw), gs_fx((double)pitch));
            gs_log("[gxm-scene] skin bound: %u of %u vertices moved, max |delta|=%s raw, "
                   "weights=%s, animation=%s", s_bound_moved, pack->meshes[0].vertex_count,
                   gs_fx((double)s_bound_max_delta),
                   "asset f32 (fixed accepted config)",
                   s_anim_on ? "on (procedural)" : "off");
        }
        if ((edges & SCE_CTRL_CROSS) != 0u) {
            s_anim_on = !s_anim_on;
            s_anim_frames = 0u;
            gs_log("[gxm-scene] CROSS: animation %s (procedural motion; fixed binding "
                   "unchanged)", s_anim_on ? "resumed" : "frozen");
        }
        combo_now = gs_combo_held();
        if (combo_now && !combo_was) {
            break;
        }
        combo_was = combo_now;
    }
    gs_log("[gxm-scene] SDK framebuffer submissions %u; not visual acceptance, exit yaw=%s "
           "pitch=%s", presented, gs_fx((double)yaw), gs_fx((double)pitch));
    return gs_teardown(presented > 0u);
}
