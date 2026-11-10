/* Native-only GXM init/context owner provider (first slice); no Guest ABI.
 *
 * Policy, not an SceGxm header guarantee: host is CPU-only
 * (>= SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE); VDM/vertex/fragment use
 * sceGxmMapMemory; fragment USSE uses sceGxmMapFragmentUsseMemory and its
 * returned offset.  The header gives only generic map calls; failures are real
 * SDK rcs, never device-acceptance claims.
 *
 * Caller supplies real SceGxmInitializeParams and a real non-NULL display callback.
 * This provider accepts flags == SCE_GXM_INITIALIZE_FLAG_DEFAULT or
 * DEFAULT|SCE_GXM_INITIALIZE_FLAG_EXTENDED_FORMAT (the ETC1 requirement); the accepted
 * value is passed to sceGxmInitialize unchanged and its real rc is recorded (a device
 * that refuses EXTENDED_FORMAT shows up as that rc, never as a silent fallback).  Any
 * other flag set is refused.  Also required: callback != NULL,
 * maxPending > 0, parameterBufferSize >= 0x40000, host >= SDK minimum, and non-zero
 * block bytes.  Callback/maxPending are provider policy, not SDK hard constraints;
 * no empty callback is installed.  Callback code/deps must live for the process.
 * type/alignment/attrs are caller-explicit; no round/clamp/invented type;
 * alignment 0 means SDK default, non-zero sets HAS_ALIGNMENT and that value.
 *
 * sceGxmInitialize is attempted at most once per SUCCESS (a refused initialize returns the provider to UNSTARTED so a retry with different flags is allowed, refusal recorded); global init/params/callback stay for
 * process lifetime.  release never calls sceGxmTerminate, never re-initializes, and
 * is not a full shutdown.  ALREADY/non-zero init is a failed attempt/raw rc only:
 * no external ownership or ready claim.  Validation failure without a sceGxm* call
 * does not consume the attempt.
 *
 * Ownership/progress: Alloc UID>=0 owns (UID 0 valid, separate flag); GetBase rc0
 * with NULL base is logical ERR_STORAGE (raw 0) and still owned; map rc0 maps;
 * USSE map rc0 makes offset known (offset 0 valid).  Any Map/USSEMap non-zero marks
 * map_uncertain for that block; mapped_mask stays real-map0 only.
 * Create rc0 with non-NULL output owns the context; rc0 with NULL or any non-zero rc
 * is CONTEXT_UNCERTAIN and release refuses all ring cleanup.  A non-NULL ctx output
 * on that failure is retained privately as an unknown pointer, never exported,
 * destroyed or freed; rc0+NULL is the same uncertain state.
 * Before Create, release may clean owned blocks whose mapped or map-uncertain state
 * is pending, in reverse.  Destroy rc0 clears context/owned and continues; any
 * Destroy non-zero keeps the original pointer and every ring root, sets
 * uncertain/CONTEXT_UNCERTAIN, and later release refuses without retrying Destroy on
 * that possibly consumed pointer.  Query shows DESTROY/raw.  This retained root is
 * not a full cleanup guarantee.  For map-uncertain blocks release explicitly
 * attempts the normal/USSE Unmap; only Unmap rc0 clears both flags and is the only
 * license to Free that block.  Unmap non-zero is not guessed as already-unmapped;
 * that block stays pending even if the native map never happened.  Other independent
 * blocks may continue.  Free rc0 clears owned; Free non-zero keeps root.  Late errors
 * do not roll back; consumed objects are never destroyed twice.  Later explicit
 * release retries pending unmaps/frees; Create/Destroy uncertainty blocks all ring
 * cleanup.  Start never auto-cleans/retries/restores.
 *
 * Results: OK == 1; platform_error is the signed native rc, never a Guest Result;
 * bytes_completed is always 0 and bytes_owned is separate in NgxInfo.  last_step/
 * last_block identify the raw rc's SDK call.
 *
 * Threading: start/query/release share one mutex; no lock across SceGxm calls or GPU waits.
 * While busy, query memset(0), snapshot_valid=false, only busy_op is meaningful;
 * phase 0 is not valid UNSTARTED evidence.  Non-busy query reads full state under
 * the mutex and sets snapshot_valid=true.  Lock/unlock failure is FATAL, root kept.
 *
 * Borrow (this process only): ngx_borrow_begin exports the context pointer and pins it.
 * It succeeds only in NGX_PHASE_CONTEXT_OWNED with no live borrow, so an uncertain or
 * partial start is never handed out; a second borrow is MHGU_AOT_ERR_ALREADY.  While a
 * borrow is live ngx_release returns MHGU_AOT_ERR_BUSY and touches nothing: the ring
 * roots, the maps and the context stay exactly as Create left them.  ngx_borrow_end clears
 * the pin only, never destroys or unmaps, and a later ngx_release is the only path that
 * calls Destroy/Unmap/Free.  One borrow at a time, no ownership transfer and no submit or
 * in-flight tracking: the borrower must finish every SceGxm use (sceGxmFinish, display
 * queue drained) before borrow_end, which is exactly what the debug UI does.  No raw
 * pointer is exported to a global and no phase is added.
 *
 * sceGxmFinish is void in the SDK; this provider never fabricates an rc for it.
 */
#ifndef MHGU_NATIVE_GXM_H
#define MHGU_NATIVE_GXM_H

#include <stdbool.h>
#include <stdint.h>

#include <psp2/gxm.h>
#include <psp2/kernel/sysmem.h>

#include "aot_memory.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum NgxPhase {
    NGX_PHASE_UNSTARTED = 0,
    NGX_PHASE_START_PARTIAL,
    NGX_PHASE_CONTEXT_OWNED,
    NGX_PHASE_START_FAILED,
    NGX_PHASE_CONTEXT_UNCERTAIN,
    NGX_PHASE_RELEASE_PARTIAL,
    NGX_PHASE_RELEASED
} NgxPhase;

typedef enum NgxBusyOp {
    NGX_BUSY_NONE = 0,
    NGX_BUSY_START,
    NGX_BUSY_RELEASE
} NgxBusyOp;

typedef enum NgxStep {
    NGX_STEP_NONE = 0,
    NGX_STEP_VALIDATE,
    NGX_STEP_INITIALIZE,
    NGX_STEP_ALLOC,
    NGX_STEP_GETBASE,
    NGX_STEP_MAP,
    NGX_STEP_MAP_USSE,
    NGX_STEP_CREATE,
    NGX_STEP_DESTROY,
    NGX_STEP_UNMAP,
    NGX_STEP_UNMAP_USSE,
    NGX_STEP_FREE,
    NGX_STEP_QUERY
} NgxStep;

typedef enum NgxBlockId {
    NGX_BLOCK_HOST = 0,
    NGX_BLOCK_VDM,
    NGX_BLOCK_VERTEX,
    NGX_BLOCK_FRAGMENT,
    NGX_BLOCK_USSE,
    NGX_BLOCK_COUNT
} NgxBlockId;

#define NGX_BLOCK_NONE 0xFFu

typedef struct NgxBlock {
    SceSize bytes;
    SceKernelMemBlockType type;
    SceSize alignment; /* 0: SDK default; non-zero: HAS_ALIGNMENT + this value */
} NgxBlock;

typedef struct NgxConfig {
    SceGxmInitializeParams init; /* full real params; callback must be real */
    NgxBlock blocks[NGX_BLOCK_COUNT]; /* HOST, VDM, VERTEX, FRAGMENT, USSE */
    SceGxmMemoryAttribFlags attrs[3]; /* VDM, VERTEX, FRAGMENT */
} NgxConfig;

typedef struct NgxInfo {
    bool snapshot_valid;
    NgxPhase phase;
    NgxBusyOp busy_op;
    bool global_init_owned;
    bool context_owned;
    bool context_attempted;
    bool context_output_nonnull;
    bool uncertain;
    uint32_t owned_mask; /* bit per NgxBlockId */
    uint32_t mapped_mask; /* bit per NgxBlockId; real map0 only */
    uint32_t map_uncertain_mask; /* bit per NgxBlockId; non-zero Map/USSEMap attempt */
    bool usse_offset_known;
    bool borrowed;     /* a live ngx_borrow_begin pins the context; release then is BUSY */
    int last_raw;
    NgxStep last_step;
    uint32_t last_block; /* NgxBlockId or NGX_BLOCK_NONE */
    uint64_t bytes_owned;
} NgxInfo;

mhgu_aot_result ngx_start(const NgxConfig *cfg);
mhgu_aot_result ngx_query(NgxInfo *out);
mhgu_aot_result ngx_release(void);

/* Controlled borrow of the owned context for one in-process consumer; see the header note.
 * borrow_begin writes *ctx only on OK and leaves it untouched otherwise. */
mhgu_aot_result ngx_borrow_begin(SceGxmContext **ctx);
mhgu_aot_result ngx_borrow_end(void);

#ifdef __cplusplus
}
#endif

#endif /* MHGU_NATIVE_GXM_H */
