/* Native-only GXM colour-clear + frozen XYUV Draw consumer; no Guest ABI.
 *
 * WHAT THIS LIBRARY DOES
 *   It consumes one already-decoded NVN submission through the public
 *   mhgu_nvn_scene_* reader API and executes the strict subset below on the real
 *   GXM GPU.  The old ngr_submit_color_clear entry point still accepts ONLY
 *   source COLOR_CLEAR actions (draw_count == 0, <=64 clears).  The additive
 *   ngr_submit entry point accepts a mixed packet of COLOR_CLEAR and frozen XYUV
 *   Draw actions in original action order.  It does not read the live guest ring,
 *   a "latest" texture, a global movie frame or original RomFS bytes.
 *
 * XYUV DRAW SUBSET (local policy, not an SDK limit)
 *   At most 128 actions, 64 Draws and 64 COLOR_CLEARs per packet.  A Draw is
 *   accepted only for target colour index 0, resolved 2D, depth 1, levels 1,
 *   samples 0 or 1, no depth/stencil attachment, NVN format 0x25 or 0x99 and
 *   full-surface viewport/scissor.  It needs a completed full clear from an
 *   earlier finished packet, or an earlier full clear of the same immutable
 *   identity in THIS packet; a later clear never initialises it.  Its source
 *   pair must be the exact frozen XYUV VS stage 0 + FS stage 1 profile, its
 *   source fixed-function state must be explicitly valid and equal to the
 *   no-blend / no-depth / no-stencil / single-sample predicate, its owned
 *   DrawArrays geometry must be mode 4 or 5 with a complete triangle count, and
 *   it must have exactly one active fragment-stage texture at stage 1 slot 0 with
 *   a frozen sampler profile and a captured linear RGBA8 level-0 payload.  A
 *   sampled texture whose (host handle, epoch) equals any render target of the
 *   packet (including a later one) or an already GPU-written render target is
 *   rejected before resources are prepared, even when its CPU payload is valid.
 *   Any unknown or unsupported action fails the WHOLE packet before BeginScene;
 *   an unsupported Draw after a Clear never becomes a partial clear-then-fail.
 *   Depth/stencil clears, integer/unsigned clears, partial masks, partial
 *   viewport/scissor, non-NULL views, multisampled/3D/mipmapped targets and every
 *   other source format remain rejected.  The source purpose (GUI/Movie) is not
 *   claimed; the frozen pair was selected by a minimum-bytes audit.
 *
 * NATIVE DRAW REPRESENTATION
 *   The XYUV GXP are this project's own ngr_xyuv_v.cg / ngr_xyuv_f.cg compiled by
 *   the parent into shaders/ngr_xyuv_gxp.h; no GXP bytes are authored here and no
 *   shader is compiled on the device.  The vertex program is created per
 *   (stride, attribute offset, resource index) variant, bounded to 8 variants;
 *   the fragment program uses an explicit all-channel/no-blend SceGxmBlendInfo.
 *   Each Draw copies its owned source vertex span, a generated U16 0..count-1
 *   index list and its captured RGBA payload as-is into ONE mapped staging block
 *   (16 MiB combined local cap, 64-bit arithmetic and alignment before alloc),
 *   retains that block through the single whole-packet sceGxmFinish, and uses one
 *   independent SceGxmTexture descriptor per Draw.  There is no CPU colour-space
 *   conversion, no colour flip, no synthetic white texel, no source-index-buffer
 *   fallback and no quad construction.  Every Draw sets its own viewport, region
 *   clip, cull/depth/stencil/polygon/two-sided state and binds its own VP, FP,
 *   texture unit 0, stream 0 and U16 index list.  A count of zero has no owned
 *   geometry span and is rejected before the GPU; a zero-index GXM draw is never
 *   emitted.  The old clear shader never substitutes for a Draw.
 *
 * NATIVE REPRESENTATION
 *   One renderer-owned SceGxmRenderTarget + SceGxmColorSurface + linear CDRAM
 *   colour block is keyed by (source texture opaque handle, texture epoch, full
 *   format/width/height/depth/levels/samples).  The key is never the newest
 *   texture.  Only a full-surface RGBA/BGRA clear defines the whole native image;
 *   this slice does not upload WriteTexels, read back, present, or claim that a
 *   guest render target's initial bytes equal these contents.  A future graphics
 *   consumer may reference only images this library's Clear actually finished.
 *   Slot count and total colour bytes are locally capped (NGR_MAX_RT_SLOTS,
 *   NGR_RT_BYTES_CAP); old epochs are never overwritten by a newer object with
 *   the same handle.  Explicit ngr_release is the only retirement path.  A future
 *   logical-texture finalize needs an explicit retire association; this slice
 *   only prevents epoch ABA and does not grow an unbounded cache.
 *
 * GPU PATH
 *   The library owns its shader patcher, a vertex program with one float4
 *   POSITION input, a fragment program with one float4 uniform `color`, and real
 *   GPU vertex/index buffers.  Each accepted clear is one real
 *   BeginScene -> bind programs/stream -> fragment uniform -> Draw (fullscreen
 *   triangle) -> EndScene.  The colour words are copied with memcpy into floats;
 *   UNORM clamp/round/byte order is left to the native colour surface.  One
 *   sceGxmFinish (void in the SDK) ends the submission; last_completed_* is
 *   published only after that call.  There is no SignalEvent, fake GPU fence,
 *   present, transfer fill, or original-program readiness claim.
 *
 * PROVIDER AND THREADING
 *   The existing native_gxm provider is reused through ngx_start/query/
 *   borrow_begin/borrow_end/release.  The caller's NgxConfig must be real; this
 *   library never installs a fake display callback or guesses initialization
 *   values.  If the provider already owns a context, it is borrowed rather than
 *   treated as this library's own.  The borrow is held until every GPU object and
 *   owned block is cleaned.  One start/submit/release operation is busy at a time;
 *   a second caller gets NGR_BUSY and query reports only the busy op.  No global
 *   mutex is held across SceGxm calls or GPU waits.  A failure before BeginScene
 *   is a zero-GPU-command refusal; a failure after BeginScene records
 *   attempt_had_gpu_work/uncertain and never publishes a completed sequence.
 *   Release retains the actual pointers/UIDs/phases if a close/unmap/free/destroy
 *   has an uncertain result; it never double-destroys or reuses that root.
 *
 * PUBLIC DATA
 *   NgrInfo contains copy progress and counters only: no guest pointer, native
 *   pointer, SceUID or mutable Scene pointer.  native_gpu_ready is true only for
 *   this library's own context/core and at least one surface actually cleared by
 *   a finished submission (slot.cleared); it is not game/Shader/Window ready and
 *   says nothing about any original program, queue or GameRoot.
 *
 * The generated headers `shaders/ngr_clear_gxp.h` and `shaders/ngr_xyuv_gxp.h`
 * must provide
 *   ngr_clear_v_gxp / ngr_clear_f_gxp  (const unsigned char, aligned 16)
 *   ngr_clear_v_gxp_size / ngr_clear_f_gxp_size
 *   ngr_xyuv_v_gxp / ngr_xyuv_f_gxp    (const unsigned char, aligned 16)
 *   ngr_xyuv_v_gxp_size / ngr_xyuv_f_gxp_size
 * from this project's own ngr_clear_{v,f}.cg / ngr_xyuv_{v,f}.cg.  No placeholder
 * GXP bytes belong in this tree and no shader is compiled on the device.
 */
#ifndef MHGU_NGR_RENDERER_H
#define MHGU_NGR_RENDERER_H

#include <stdbool.h>
#include <stdint.h>

#include "native_gxm.h"
#include "nvn_scene.h"

#define NGR_MAX_RT_SLOTS 8u
#define NGR_RT_BYTES_CAP (32u * 1024u * 1024u)
#define NGR_MAX_CLEARS_PER_SUBMIT 64u
#define NGR_MAX_DRAWS_PER_SUBMIT 64u
#define NGR_MAX_ACTIONS_PER_SUBMIT 128u
#define NGR_DRAW_STAGING_BYTES_CAP (16u * 1024u * 1024u)
#define NGR_XYUV_VP_VARIANTS 8u
#define NGR_MAX_TARGETS_PER_ACTION 9u /* 8 colour targets + depth, as the decoder emits */

/* int32_t status/phase/step values keep the public ABI stable under -fshort-enums. */
typedef int32_t NgrStatus;
#define NGR_OK 0
#define NGR_NOT_READY 1
#define NGR_UNSUPPORTED 2
#define NGR_OVERWRITTEN 3
#define NGR_INCOMPLETE 4
#define NGR_CAPACITY 5
#define NGR_INVALID 6
#define NGR_STATE 7
#define NGR_BUSY 8
#define NGR_ALREADY 9
#define NGR_SDK_ERROR 10
#define NGR_STORAGE 11

typedef int32_t NgrPhase;
#define NGR_PHASE_UNSTARTED 0
#define NGR_PHASE_STARTED 1
#define NGR_PHASE_READY 2
#define NGR_PHASE_FAILED 3
#define NGR_PHASE_RELEASE_PARTIAL 4
#define NGR_PHASE_RELEASED 5

typedef int32_t NgrBusyOp;
#define NGR_BUSY_NONE 0
#define NGR_BUSY_START 1
#define NGR_BUSY_SUBMIT 2
#define NGR_BUSY_RELEASE 3
#define NGR_BUSY_PRESENT 4

typedef int32_t NgrStep;
#define NGR_STEP_NONE 0
#define NGR_STEP_PRECHECK 1
#define NGR_STEP_PROVIDER_QUERY 2
#define NGR_STEP_PROVIDER_START 3
#define NGR_STEP_BORROW 4
#define NGR_STEP_ALLOC 5
#define NGR_STEP_GETBASE 6
#define NGR_STEP_MAP 7
#define NGR_STEP_MAP_USSE 8
#define NGR_STEP_DEPTH_DISABLED 9
#define NGR_STEP_PATCHER_CREATE 10
#define NGR_STEP_PROGRAM_CHECK 11
#define NGR_STEP_PROGRAM_REGISTER 12
#define NGR_STEP_PROGRAM_PARAM 13
#define NGR_STEP_VP_CREATE 14
#define NGR_STEP_FP_CREATE 15
#define NGR_STEP_SURFACE_INIT 16
#define NGR_STEP_SURFACE_CHECK 17
#define NGR_STEP_RT_CREATE 18
#define NGR_STEP_BEGIN_SCENE 19
#define NGR_STEP_SET_STREAM 20
#define NGR_STEP_RESERVE_FRAG_UBO 21
#define NGR_STEP_SET_UNIFORM 22
#define NGR_STEP_SET_FRAG_UBO 23
#define NGR_STEP_DRAW 24
#define NGR_STEP_END_SCENE 25
#define NGR_STEP_FINISH 26
#define NGR_STEP_RELEASE_FP 27
#define NGR_STEP_RELEASE_VP 28
#define NGR_STEP_PATCHER_DESTROY 29
#define NGR_STEP_RT_DESTROY 30
#define NGR_STEP_UNMAP 31
#define NGR_STEP_FREE 32
#define NGR_STEP_BORROW_END 33
#define NGR_STEP_PROVIDER_RELEASE 34
#define NGR_STEP_PROGRAM_UNREGISTER 35
#define NGR_STEP_TEXTURE_INIT 36
#define NGR_STEP_VP_VARIANT 37
#define NGR_STEP_STAGING 38
#define NGR_STEP_SET_FRAG_TEXTURE 39

typedef struct NgrInfo {
    bool snapshot_valid;
    NgrPhase phase;
    NgrBusyOp busy_op;

    bool provider_owned_by_us; /* true only when this library's ngx_start succeeded */
    bool borrowed;             /* the provider lease is still pinned by this library */
    bool native_gpu_ready;     /* our own context + clear programs + >=1 ready surface */
    bool core_ready;
    bool prepared;
    bool gpu_started;          /* any BeginScene ever succeeded in this start */
    bool attempt_gpu_started;
    bool had_gpu_work;         /* any BeginScene ever succeeded in this start */
    bool attempt_had_gpu_work; /* THIS submission reached BeginScene */
    bool attempt_diagnostics_valid; /* origin/format fields belong to THIS attempt */
    bool uncertain;            /* a real SDK result left a retained/uncertain root */
    bool completed;            /* THIS submission reached the real sceGxmFinish */
    bool scene_open;
    bool scene_end_uncertain;  /* EndScene returned nonzero; never replayed/Finish-ed */
    bool finish_after_gpu;     /* a sceGxmFinish was issued after GPU work started */

    uint64_t last_completed_seq;
    uint32_t last_completed_queue;
    uint32_t last_completed_clears;
    uint64_t last_submission_seq;
    uint32_t last_queue;
    NgrStatus last_status;
    NgrStep last_step;
    int last_raw; /* signed native rc; 0 means no SDK rc for that step */

    uint32_t last_action_count;
    uint32_t last_clear_count;
    uint32_t last_draw_count;
    uint32_t clear_draws;
    uint32_t draw_draws;
    uint32_t finish_count;
    uint32_t last_clear_index;
    uint32_t last_format;
    uint32_t last_width;
    uint32_t last_height;
    uint32_t last_stride;
    uint32_t last_samples;
    uint64_t origin_handle; /* first accepted action's source record in this packet */
    uint32_t origin_index;
    uint32_t origin_address;

    uint32_t rt_slots_used;
    uint32_t rt_slots_cap;
    uint32_t rt_bytes_owned;
    uint32_t rt_bytes_cap;

    bool provider_snapshot_valid;
    NgrPhase provider_phase;
    NgrBusyOp provider_busy_op;
    int provider_last_raw;
    uint32_t provider_owned_mask;
    uint32_t provider_mapped_mask;
    bool provider_uncertain;
    bool provider_borrowed;
    bool provider_global_init_owned;
    bool provider_context_owned;
    bool xyuv_ready; /* own XYUV programs/FP are registered and the base VP exists */

    uint32_t present_copy_count;
    uint64_t last_present_copy_seq;
    uint32_t last_present_source_queue;
    uint64_t last_present_source_seq;
    bool present_copy_finished;
    bool present_latched;
    bool display_front_held;
    uint32_t display_front_index; /* 0/1, or 0xFFFFFFFF when no front */
    bool display_uncertain;
} NgrInfo;

typedef struct NgrPresentInfo {
    uint64_t copy_seq;            /* nonzero only after the exact RT copy reached sceGxmFinish */
    uint32_t source_writer_queue; /* the real submit queue that last wrote this exact RT */
    uint64_t source_write_seq;    /* that submit's NGR sequence; never "latest" substituted */
    bool copy_finished;
    bool latched;                 /* SetFrameBuf(NEXTFRAME)+WaitSetFrameBuf both rc0 */
    bool display_front_held;
    uint32_t display_front_index;
    bool display_uncertain;
} NgrPresentInfo;

/* Real caller configuration; passed unchanged to ngx_start when the provider is
 * UNSTARTED.  When the provider already owns a context this library borrows it
 * and does not call ngx_start with invented parameters.  A NULL config is
 * NGR_INVALID only when a start is actually needed. */
NgrStatus ngr_start(const NgxConfig *realcfg);

/* Executes only the COLOR_CLEAR subset of one already-decoded submission.
 * queue_guest is an identity only.  On NGR_OK the one finishing sceGxmFinish
 * returned and last_completed_seq/queue/origin describe this submission. */
NgrStatus ngr_submit_color_clear(uint32_t queue_guest, uint64_t submission_seq);

/* Executes the strict mixed COLOR_CLEAR + frozen XYUV Draw subset of one already
 * decoded submission, in original action order, under one whole-packet Finish.
 * The old ngr_submit_color_clear contract is not widened.  Unknown/unsupported
 * actions fail before BeginScene; the returned status and last_step describe the
 * first refusing check. */
NgrStatus ngr_submit(uint32_t queue_guest, uint64_t submission_seq);

/* Exact-source presentation copy.  key is the full immutable NGR RT identity captured by the window slot:
 * texture handle + texture epoch + format/width/height/depth/levels/samples.  It finds only that slot, requires
 * a real whole-submit Finish write (lastWriteValid), copies its native linear colour RAM into the held native
 * 960x544 back buffer, Finish, SetFrameBuf(NEXTFRAME), WaitSetFrameBuf.  No latest frame, guest readback or
 * DisplayQueue.  On NGR_OK both copy_finished and latched are true.  A copy/latch partial result leaves the
 * native roots retained for release. */
NgrStatus ngr_present_copy_exact(const mhgu_nvn_scene_render_target *key, NgrPresentInfo *out);

/* Copies progress/ownership metadata, never a pointer or UID.  While another
 * operation is busy this returns NGR_BUSY with snapshot_valid=false. */
NgrStatus ngr_query(NgrInfo *out);

/* Explicit retirement.  Finishes the GPU before destroying programs/patcher/
 * render targets, then unmaps/frees owned blocks, ends the borrow and releases
 * the provider only when this library started it.  A failed/uncertain step keeps
 * its real root and returns NGR_STATE; a later explicit call may retry only the
 * still-safe pending unmap/free (never a consumed destroy, unregister or
 * EndScene). */
NgrStatus ngr_release(void);

#endif /* MHGU_NGR_RENDERER_H */
