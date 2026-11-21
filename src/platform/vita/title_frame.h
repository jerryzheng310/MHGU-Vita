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
 * UNSUPPORTED BY DESIGN
 *   - a single combined YUV420P2/YUV422 texture (only two-plane Y + UV);
 *   - blend modes other than OPAQUE/SRC_ALPHA, premultiplied alpha, custom
 *     colour masks or separate alpha functions;
 *   - more than TITLE_FRAME_MAX_DRAWS draws in one frame;
 *   - clip rectangles outside the 960x544 panel or with x0==x1 / y0==y1;
 *   - texture creation/upload, decoding, ROMFS/ARC parsing, guest hooks,
 *     display-queue/sync-object presentation, or a second GXM context.
 *
 *   This source is not compiled or run by its author and makes no device,
 *   visual or original-flow acceptance claim.
 */
#ifndef MHGU_VITA_TITLE_FRAME_H
#define MHGU_VITA_TITLE_FRAME_H

#include <psp2/gxm.h>

#include <stdbool.h>

#define TITLE_FRAME_WIDTH 960u
#define TITLE_FRAME_HEIGHT 544u
#define TITLE_FRAME_MAX_DRAWS 256u
#define TITLE_FRAME_VERTEX_STRIDE 40u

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

/* EndScene, Finish, then the single NEXTFRAME present and latch check.  On a
 * present failure the old front/back indices are not swapped and the state is
 * FAILED. */
TitleFrameResult title_frame_end(void);

/* Strict teardown.  Legal after init failure, READY, FAILED or an abandoned
 * frame; a non-OK result means at least one owner is still retained. */
TitleFrameResult title_frame_shutdown(void);

/* Static read-only detail for the last non-OK call; never NULL. */
const char *title_frame_last_error(void);

#endif /* MHGU_VITA_TITLE_FRAME_H */
