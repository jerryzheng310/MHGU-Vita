/* title_frame -- the native GXM frame boundary for already-decoded original
 * title / menu / CG input.  This unit does not decode, does not parse game
 * images or ROMFS, installs no hooks, and owns no textures.
 *
 * WHAT THE CALLER SUPPLIES
 *   - Three real SceGxmProgram pointers produced offline by SceShaccCg 3.0 from
 *     shaders/title_frame_v.cg, title_frame_f.cg and title_frame_yuv_f.cg.  No
 *     generated GXP header is included here; the caller keeps the bytes alive
 *     for the whole lifecycle.
 *   - Each draw: exactly four vertices already transformed by the original
 *     caller.  clip[4] is the final clip-space float4 (the vertex shader is a
 *     passthrough, no matrix is applied here); uv[2] is the original texture
 *     coordinate; color[4] is the original per-vertex straight-alpha colour
 *     in RGBA order (x,y,z,w for clip[4]).
 *     Vertex order is the caller's quad order; the backend emits the fixed
 *     triangle-list indices 0,1,2, 0,2,3 and uses CULL_NONE, so winding is not
 *     interpreted.
 *   - Each draw: a real SceGxmTexture for the RGBA path, or two real
 *     SceGxmTexture objects for NV12.  The descriptors and their mapped data
 *     are borrowed and must stay valid and unchanged until title_frame_end()
 *     returns (it issues sceGxmFinish on success) or the frame is aborted and
 *     title_frame_shutdown() has quiesced the GPU.  This unit never modifies,
 *     unmaps or frees a caller texture.
 *
 * NV12 CONTRACT
 *   title_frame_yuv_f.cg samples the Y texture's .x and the UV texture's .xy.
 *   The caller's descriptors must therefore present Y in .x and U,V in .x,.y.
 *   Y must be a U8 format that puts the byte in .x (canonical: U8_R).  This is
 *   a GXM texture-format/swizzle decision, not a shader channel swap:
 *   GXM's default U8U8_GR texture format presents its first memory byte in .x
 *   and its second in .y.  For the usual NV12 byte order U,V the caller can
 *   therefore use SCE_GXM_TEXTURE_FORMAT_U8U8_GR; for V,U it must supply the
 *   format/swizzle that maps that order (or swap the bytes before upload).
 *   The backend refuses a Y descriptor that does not put a U8 byte in .x and a
 *   UV descriptor whose U8U8 swizzle does not put the two bytes in .x/.y; it
 *   never rewrites or guesses the caller's swizzle.
 *   The three conversion rows are caller data: out.rgb = dot(row0,[Y,U,V,1]),
 *   dot(row1,[Y,U,V,1]), dot(row2,[Y,U,V,1]).  The backend uploads the twelve
 *   floats unchanged.  out.a is the per-vertex colour alpha.
 *
 * BLEND, CLIP, DEPTH
 *   Only two blend states exist.  OPAQUE is BLEND_FUNC_NONE with ZERO factors
 *   and a full colour mask.  SRC_ALPHA is source-over: colour
 *   SRC_ALPHA/ONE_MINUS_SRC_ALPHA, alpha ONE/ONE_MINUS_SRC_ALPHA, both ADD.
 *   Each draw carries the original clip/scissor in panel pixels.  x1/y1 are
 *   exclusive caller edges; the backend converts them to GXM's inclusive
 *   xMax/yMax (x1-1, y1-1) and calls
 *   sceGxmSetRegionClip(SCE_GXM_REGION_CLIP_INSIDE,...).  NULL means the full
 *   960x544 panel.  The context is configured with CULL_NONE, front and
 *   back depth func ALWAYS, depth write disabled, and the exact viewport
 *   (480,480,272,272,0.5,0.5).  A real tiled S8D24 depth surface is still
 *   created and bound.
 *
 * SCANOUT
 *   Two real 960x544 A8B8G8R8 colour blocks are allocated as one physically
 *   contiguous 256 KiB-granular CDRAM block each (0x1FE000 payload rounded to
 *   0x200000) and mapped for GXM.  Only the back block is ever cleared or
 *   rendered (the clear word is zero, i.e. transparent black in A8B8G8R8;
 *   neither blend mode below reads destination alpha).  The display is touched
 *   only at the end of a valid frame:
 *   sceGxmEndScene -> sceGxmFinish -> SetFrameBuf(back,NEXTFRAME) ->
 *   WaitSetFrameBuf -> GetFrameBuf(IMMEDIATE), with one vblank/requery retry
 *   allowed.  A mismatch is a local refusal, never a promoted present.
 *
 *   The first present is allowed to replace a foreign front only when
 *   config.claim_scanout is true; otherwise a foreign current base returns
 *   TITLE_FRAME_SCANOUT_FOREIGN without calling SetFrameBuf.  Once a frame was
 *   latched, every later Begin requires the current base to be this backend's
 *   front; any other writer makes the backend stop.  No display queue, sync
 *   object, async present or second writer is used.
 *
 * OWNERSHIP AND FAILURE
 *   The lifecycle is single-process and single-render-thread serial.  The
 *   native_gxm provider owns the process GXM context; this unit borrows that
 *   one context and never creates a second initialize/context.  Calls must not
 *   be made concurrently.  init either reaches READY or leaves every
 *   acquired block/program in the static owner for title_frame_shutdown();
 *   it never frees a half-owned object and never reports success on a failed
 *   SDK rc.  A failed frame stops further drawing; a failed present leaves the
 *   old front/back indices unchanged.  shutdown finishes the GPU, requests a
 *   NULL NEXTFRAME blackout before freeing a colour block, and retains any
 *   owner whose unmap/free/release rc did not return 0.  A displayed surface
 *   is never freed early.  title_frame_shutdown returns TITLE_FRAME_RETAINED
 *   when something is still owned; the process may exit in that state.
 *
 * OPTIONAL GUI TEXTURE 2D EXTENSION
 *   title_frame_enable_gui_2d registers a caller-supplied pair of offline
 *   SceShaccCg 3.0 programs on the same owner thread, context and shader
 *   patcher.  It is legal only in READY; title_frame_init never registers
 *   them, so Boot/CG are not changed by including this unit.  The extension
 *   owns one new vertex program and two fragment programs (OPAQUE and
 *   SRC_ALPHA) and retains every object it acquired if an SDK call fails.
 *   title_frame_shutdown releases the GUI fragment/vertex programs, then
 *   unregisters their program ids, then destroys the shared patcher.
 *
 *   title_frame_draw_gui_2d takes four caller-decoded vertices in the
 *   original xyz[3], rgba[4], uv[2] order with no Y flip.  The caller states
 *   whether its own evidence is a strip or a fan; only those two primitive
 *   types exist here.  The backend uploads the caller's matrix/world/proj/
 *   inv_size, uv rect/mode, colour scale/ambient and vertex data unchanged;
 *   it never computes a colour or a transformed position on the CPU.  NaN
 *   and infinity are refused, while valid negative coordinates are allowed.
 *   Blend must be exactly OPAQUE or SRC_ALPHA; there is no default.  A null
 *   clip means the full 960x544 panel.  GXM's region clip is tile-granular,
 *   so a non-null clip must be inside the panel and aligned on all four
 *   edges to the SDK tile size (32x32); any other rectangle is refused
 *   rather than widened.  Vertex position still comes only from the GXP.
 *   The texture is borrowed until title_frame_end()/shutdown() finishes the
 *   GPU, exactly like the RGBA/YUV path.  GUI draws use the same per-draw
 *   160-byte geometry slot, the immutable GUI index base {0,1,2,3}, the same
 *   draw_count, the same one frame target and the same single present; after
 *   a GUI draw the next RGBA/YUV draw finds the base vertex program rebound.
 *   A frame with zero draws is aborted before publication.
 *
 * UNSUPPORTED BY DESIGN
 *   - a single combined YUV420P2/YUV422 texture (only two-plane Y + UV);
 *   - blend modes other than OPAQUE/SRC_ALPHA, premultiplied alpha, custom
 *     colour masks or separate alpha functions;
 *   - more than TITLE_FRAME_MAX_DRAWS draws in one frame;
 *   - clip rectangles outside the 960x544 panel or with x0==x1 / y0==y1;
 *   - a glyph IB segment that is not exactly four indices, more than
 *     TITLE_FRAME_GLYPH_MAX_VERTICES expanded glyph vertices in one frame, or a glyph index
 *     plus baseVertex outside the supplied vertex span;
 *   - GUI primitives other than triangle strip/fan, GUI clips that are not
 *     tile-aligned (region clip cannot express an arbitrary pixel scissor),
 *     or a second copy of the GUI program pair;
 *   - texture creation/upload, decoding, ROMFS/ARC parsing, guest hooks,
 *     display-queue/sync-object presentation, or a second GXM context.
 *
 *   This source is compiled offline with the project's ARM flags but is not
 *   run on a Vita here and makes no device, visual or original-flow
 *   acceptance claim.  In particular no PSV result is asserted for the
 *   optional GUI extension.
 */
#ifndef MHGU_VITA_TITLE_FRAME_H
#define MHGU_VITA_TITLE_FRAME_H

#include <psp2/gxm.h>

#include <stdbool.h>

#define TITLE_FRAME_WIDTH 960u
#define TITLE_FRAME_HEIGHT 544u
/* The long title notice needs 318 text quads plus 118 panel quads.
 * Leave capacity for the other draws in the same original frame. */
#define TITLE_FRAME_MAX_DRAWS 512u
#define TITLE_FRAME_VERTEX_STRIDE 40u
#define TITLE_FRAME_GUI_VERTEX_STRIDE 36u
/* Glyph (TGPUParticle) staging: the original vertex stride is copied verbatim, and the three
 * constant blocks are copied verbatim into one reserved vertex default uniform buffer at the
 * original bank offsets (CBGPUParticleTex at 0, CBViewProjection at 48).  The expanded
 * triangle-list vertex budget is per FRAME, across every glyph draw of that frame. */
#define TITLE_FRAME_GLYPH_VERTEX_STRIDE 32u
#define TITLE_FRAME_GLYPH_PARTICLE_BYTES 48u
#define TITLE_FRAME_GLYPH_VIEW_PROJ_BYTES 432u
#define TITLE_FRAME_GLYPH_HDR_BYTES 16u
#define TITLE_FRAME_GLYPH_MAX_VERTICES 4096u
#define TITLE_FRAME_GLYPH_MAX_INDICES TITLE_FRAME_GLYPH_MAX_VERTICES

typedef enum TitleFrameStatus {
    TITLE_FRAME_OK = 0,
    TITLE_FRAME_INVALID = 1,   /* caller argument/config refused */
    TITLE_FRAME_STATE = 2,     /* call outside the lifecycle this API allows */
    TITLE_FRAME_ALLOC = 3,     /* sceKernelAllocMemBlock/GetMemBlockBase */
    TITLE_FRAME_GXM = 4,       /* a real sceGxm* rc; see native_error */
    TITLE_FRAME_UNSUPPORTED = 5, /* program layout/texture base format outside this unit */
    TITLE_FRAME_FULL = 6,      /* TITLE_FRAME_MAX_DRAWS exceeded */
    TITLE_FRAME_SCANOUT_FOREIGN = 7, /* another owner holds the current front */
    TITLE_FRAME_LATCH = 8,     /* post-present GetFrameBuf still names another base */
    TITLE_FRAME_RETAINED = 9,  /* shutdown could not release every owner */
    TITLE_FRAME_LOCAL = 10     /* local refusal with no failed SDK call (native_error 0) */
} TitleFrameStatus;

typedef enum TitleFrameBlend {
    TITLE_FRAME_BLEND_OPAQUE = 0,
    TITLE_FRAME_BLEND_SRC_ALPHA = 1
} TitleFrameBlend;

typedef struct TitleFrameClip {
    unsigned int x0;
    unsigned int y0;
    unsigned int x1; /* exclusive */
    unsigned int y1; /* exclusive */
} TitleFrameClip;

typedef struct TitleFrameVertex {
    float clip[4];  /* final clip-space float4; no matrix is applied */
    float uv[2];    /* original texture coordinate */
    float color[4]; /* original per-vertex straight-alpha colour */
} TitleFrameVertex;

/* Optional GUI Texture 2D values.  The four vertices are the caller's already
 * decoded original values in this exact order and are never Y-flipped here. */
typedef struct TitleFrameGui2DVertex {
    float xyz[3];  /* original caller position; negative values are valid */
    float rgba[4]; /* original straight-alpha RGBA order */
    float uv[2];   /* original, unflipped texture coordinate */
} TitleFrameGui2DVertex;

/* The caller supplies the primitive its own title evidence used.  No other
 * primitive is accepted by title_frame_draw_gui_2d. */
typedef enum TitleFrameGui2DPrimitive {
    TITLE_FRAME_GUI_STRIP = 0,
    TITLE_FRAME_GUI_FAN = 1
} TitleFrameGui2DPrimitive;

/* 0 basic, 1 wrap, 2 clamp, matching the fragment GXP's source checks. */
typedef enum TitleFrameGui2DUvMode {
    TITLE_FRAME_GUI_UV_BASIC = 0,
    TITLE_FRAME_GUI_UV_WRAP = 1,
    TITLE_FRAME_GUI_UV_CLAMP = 2
} TitleFrameGui2DUvMode;

/* Platform-side mirror of the compiled GXP register layout, not a guest
 * structure and not uploaded as one block.  The vertex uploads are
 * matrix[16] to register 0 (four vec4 array elements), world[4] to 16,
 * proj[4] to 20 and inv_size[2] to 24.  The fragment uploads are rect[4] to
 * 0, uv_mode to 4, scale[4] to 6 and ambient[4] to 10.  Every float is
 * passed through unchanged.  uv_mode must be exactly a TitleFrameGui2DUvMode
 * value; the enum has 0..2 only and no default is substituted. */
typedef struct TitleFrameGui2DUniforms {
    float matrix[16];
    float world[4];
    float proj[4];
    float inv_size[2];
    TitleFrameGui2DUvMode uv_mode;
    float rect[4];
    float scale[4];
    float ambient[4];
} TitleFrameGui2DUniforms;

/* One glyph draw, in the original's own data.  `vertices` is the consumed vertex span (stride
 * TITLE_FRAME_GLYPH_VERTEX_STRIDE, `vertex_count` entries) and `indices` the consumed u16 index
 * span with 0xffff segment separators; both are caller-owned host copies and are read only
 * during the call: the backend expands them into its own GPU-visible staging, so the caller may
 * free them once title_frame_end()/shutdown() has finished the GPU, exactly like the GUI slot.
 * `base_vertex` is added to every index before the vertex is read, as the original GPU does.
 * The three constant blocks are the original CB bytes, copied unchanged: 48 + 432 into the
 * vertex default block, 16 into the fragment default block.  The texture is borrowed until the
 * frame's Finish, like every other draw here. */
typedef struct TitleFrameGlyphDraw {
    const unsigned char *vertices;
    unsigned int vertex_count;
    const unsigned short *indices;
    unsigned int index_count;
    unsigned int base_vertex;
    const void *particle_cb;   /* TITLE_FRAME_GLYPH_PARTICLE_BYTES, verbatim */
    const void *view_proj;     /* TITLE_FRAME_GLYPH_VIEW_PROJ_BYTES, verbatim */
    const void *hdr_cb;        /* TITLE_FRAME_GLYPH_HDR_BYTES, verbatim */
    const SceGxmTexture *texture;
    TitleFrameBlend blend;
    const TitleFrameClip *clip; /* NULL means the full 960x544 panel */
} TitleFrameGlyphDraw;

typedef struct TitleFrameConfig {
    const SceGxmProgram *vertex_program;       /* title_frame_v.cg GXP */
    const SceGxmProgram *rgba_fragment_program; /* title_frame_f.cg GXP */
    const SceGxmProgram *yuv_fragment_program;  /* title_frame_yuv_f.cg GXP */
    bool claim_scanout; /* one-time permission to replace a foreign current base */
} TitleFrameConfig;

/* status is OK only when the operation actually happened.  native_error is
 * the signed SDK/kernel rc for ALLOC/GXM/RETAINED, and 0 for a local refusal
 * such as TITLE_FRAME_LATCH (no SDK call failed). */
typedef struct TitleFrameResult {
    TitleFrameStatus status;
    int native_error;
} TitleFrameResult;

/* A zero-initialised process has no owner.  init may run again only after a
 * clean shutdown (CLOSED); a failed init leaves the owner for shutdown. */
TitleFrameResult title_frame_init(const TitleFrameConfig *config);

/* Start one scene on the back buffer, clearing only that buffer.  Requires a
 * clean previous end and, after the first latched present, the verified front
 * still being current. */
TitleFrameResult title_frame_begin(void);

/* Inside a valid begin/end frame only.  Four vertices are copied into the
 * private GPU-visible block and the fixed u16 indices are used.  A null clip
 * means the full panel.  Any non-OK result has already stopped and closed the
 * scene; the caller must not issue further draws. */
TitleFrameResult title_frame_draw_rgba(const TitleFrameVertex vertices[4],
                                       const SceGxmTexture *texture,
                                       TitleFrameBlend blend,
                                       const TitleFrameClip *clip);
TitleFrameResult title_frame_draw_yuv(const TitleFrameVertex vertices[4],
                                      const SceGxmTexture *y_plane,
                                      const SceGxmTexture *uv_plane,
                                      const float yuv_to_rgb[3][4],
                                      TitleFrameBlend blend,
                                      const TitleFrameClip *clip);

/* Register the optional GUI Texture 2D program pair.  Requires READY and the
 * same owner thread/patcher as init; the pointers must come from the offline
 * build material src/platform/vita/title_gui_2d_gxp.h and stay alive until
 * shutdown.  A repeated call with the exact same two pointers is an idempotent
 * OK with no second registration; any other repeat is STATE.  A local layout
 * refusal leaves the unit READY, but once registration starts any failure
 * retains what was acquired and leaves the unit FAILED for shutdown. */
TitleFrameResult title_frame_enable_gui_2d(const SceGxmProgram *vs,
                                           const SceGxmProgram *fs);

/* Inside a valid begin/end frame, after a successful enable.  Four vertices
 * are copied into the same 160-byte per-draw geometry slot used by the other
 * paths; the shared init-only GUI index sequence {0,1,2,3} is used and no
 * draw rewrites an index.  A null clip means the full panel; a non-null clip
 * must be inside the panel and tile-aligned on all four edges or it is
 * refused.  The texture is borrowed until Finish/shutdown and is never copied
 * or freed here. */
TitleFrameResult title_frame_draw_gui_2d(const TitleFrameGui2DVertex vertices[4],
                                         const SceGxmTexture *texture,
                                         const TitleFrameGui2DUniforms *uniforms,
                                         TitleFrameBlend blend,
                                         TitleFrameGui2DPrimitive primitive,
                                         const TitleFrameClip *clip);

/* A verified run of sequential GUI quads joined by degenerate strip
 * triangles. The run consumes one geometry slot per quad. */
TitleFrameResult title_frame_draw_gui_strip(const TitleFrameGui2DVertex *vertices,
                                            unsigned int quads, const SceGxmTexture *texture,
                                            const TitleFrameGui2DUniforms *uniforms,
                                            TitleFrameBlend blend);

/* Register the optional glyph (TGPUParticle) program pair.  Same rules, same patcher, same
 * owner thread as title_frame_enable_gui_2d: requires READY, accepts a repeat with the exact
 * same two pointers, refuses any other repeat with STATE, and retains what it acquired if an
 * SDK call fails.  The pointers must come from src/platform/vita/title_glyph_gxp.h.  The
 * accepted layout is exact: attributes in_pos/in_color/in_sprite/in_corner at registers
 * 0/4/8/12 (float-slot units) on one stride-32 stream whose four elements are
 * F32 x3 at 0, U8N x4 at 12, U16 x4 at 16 and S16N x2 at 24; uniforms u_particle at float
 * slot 0 (12 floats) and u_view_proj at float slot 12 (108 floats) in a 480-byte vertex
 * default block, and u_hdr at float slot 0 (4 floats) in a 16-byte fragment default block. */
TitleFrameResult title_frame_enable_glyph(const SceGxmProgram *vs,
                                          const SceGxmProgram *fs);

/* Inside a valid begin/end frame, after a successful title_frame_enable_glyph.  The backend
 * splits `indices` on 0xffff, refuses any segment that is not exactly four indices, expands
 * every quad into the triangle list {0,1,2, 0,2,3} (six stride-32 verbatim copies) in its
 * per-frame glyph staging and issues exactly one sceGxmDraw(SCE_GXM_PRIMITIVE_TRIANGLES) from
 * an immutable index ramp.  Triangle-strip order {0,1,2, 1,2,3} would need the same six
 * vertices; the quad split {0,1,2, 0,2,3} is chosen because it keeps vertex 0 (the cell's
 * origin corner) in both triangles, which is the diagonal the IB's own {i,i+1,i+2,i+3} order
 * describes, and because with CULL_NONE the two choices differ only in which diagonal the
 * rasteriser splits on.  When `quads` is non-NULL it receives the quad count of a successful
 * draw.  Any non-OK result has already closed the scene, exactly like the other draws. */
TitleFrameResult title_frame_draw_glyph(const TitleFrameGlyphDraw *draw,
                                        unsigned int *quads);

/* EndScene, Finish, then the single NEXTFRAME present and latch check.  A
 * frame with zero draws is aborted before publication and leaves FAILED.  On
 * a present failure the old front/back indices are not swapped and the state
 * is FAILED. */
TitleFrameResult title_frame_end(void);

/* Strict teardown.  Legal after init failure, READY, FAILED or an abandoned
 * frame; a non-OK result means at least one owner is still retained. */
TitleFrameResult title_frame_shutdown(void);

/* Static read-only detail for the last non-OK call; never NULL. */
const char *title_frame_last_error(void);

#endif /* MHGU_VITA_TITLE_FRAME_H */
