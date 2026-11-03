/* Execution backend + platform-service HLE seams.
 *
 * An execution backend DOES exist: gr_backend_entry_ops (the pinned entry/BSS
 * fragment), gr_backend_entry_ctor_ops (that plus the pinned constructor and the
 * explicit main stack) and gr_backend_entry_platform_ops (that plus the pinned
 * platform-init prefix, which runs to the real user-mode SVC #0x21 at
 * 0x0012b114).  gr_backend_null_ops remains the default "no backend installed"
 * implementation and reports GR_E_BACKEND_NOT_IMPLEMENTED without claiming any
 * execution.  The interface stays replaceable: a future ARM/Thumb interpreter or
 * recompiled dispatcher plugs in here without changing the loader, the map, or
 * the entry point.
 *
 * Hard rule carried over from docs/psv-port-plan.md §4: a 3DS `svc` must never
 * reach the Vita kernel.  Every user-mode platform call must arrive at
 * gr_hle_invoke()/gr_hle_invoke_v1(), which are implemented fail closed
 * (GR_HLE_UNIMPLEMENTED) — they never return a fabricated Result 0.  No SVC in
 * this runtime is an asm `svc`, a host syscall or a Vita kernel call; the C
 * seam is the only path a guest SVC takes.
 */
#ifndef MHXX_BACKEND_H
#define MHXX_BACKEND_H

#include "guest_map.h"
#include "log.h"
#include "runtime.h"

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *name;
    /* Returns GR_OK only if the backend is genuinely ready to execute. */
    gr_status (*init)(void **self, const gr_map *map, const gr_log *log, char *why, size_t why_len);
    /* Executes at most `budget` guest instructions from *pc.  A backend reports
     * *executed and updates *pc for every stop reason, including a stop that is
     * not GR_OK: the entry backend returns an honest stop (budget exhausted /
     * entry complete / unsupported / fault) after doing real work, and reporting
     * zero there would hide the work.  The count may never exceed the number of
     * semantic steps actually evaluated.  A backend that cannot execute at all
     * (the null backend) returns GR_E_BACKEND_NOT_IMPLEMENTED with *executed == 0. */
    gr_status (*step)(void *self, uint32_t budget, uint32_t *executed, uint32_t *pc, char *why,
                      size_t why_len);
    void (*fini)(void *self);
} gr_backend_ops;

extern const gr_backend_ops gr_backend_null_ops;

/* State carried across one 3DS SVC boundary.  r[0..3] are the ARM argument
 * registers; the HLE layer fills *ret only when it genuinely handled the call.
 *
 * These four members keep their exact historical layout and meaning: a caller
 * that only ever had the argument registers keeps using gr_svc_request and
 * gr_hle_invoke() unchanged. */
typedef struct {
    uint32_t svc_number;
    uint32_t r[4];
} gr_svc_request;

/* Optional extras for one SVC request.  A caller that can observe more of the
 * guest state says so explicitly instead of leaving a field "probably zero":
 * the HLE layer may only read pc / r_known_mask when the matching bit of `have`
 * is set.  That is why the extras live in a v1 struct with a presence mask
 * rather than as two new fields appended to gr_svc_request: an existing caller
 * with an uninitialised tail can never be read through them (no UB), and a zero
 * mask is never mistaken for "the guest knew register 0". */
#define GR_SVC_HAVE_PC 0x1u        /* request->pc is the guest PC of the svc     */
#define GR_SVC_HAVE_RMASK 0x2u     /* request->r_known_mask bits 0..3 are real   */

typedef struct {
    gr_svc_request base;   /* svc number + the four argument registers          */
    uint32_t pc;           /* guest PC of the svc; valid only with GR_SVC_HAVE_PC */
    uint32_t r_known_mask; /* bit i: base.r[i] is guest-known; valid only with   *
                            * GR_SVC_HAVE_RMASK.  An unset bit means UNKNOWN:   *
                            * the value slot holds raw host bits, not a number. */
    uint32_t have;         /* GR_SVC_HAVE_* presence mask                       */
} gr_svc_request_v1;

/* Zeroes the whole v1 request (so no field is ever uninitialised) and records
 * the SVC number.  Callers that know more set pc/r_known_mask and `have` after
 * this; nothing may be read that `have` does not declare present. */
void gr_svc_request_v1_init(gr_svc_request_v1 *request, uint32_t svc_number);

typedef enum {
    GR_HLE_UNIMPLEMENTED = 0, /* no 3DS-side implementation exists yet        */
    GR_HLE_HANDLED = 1,       /* a real 3DS-HLE implementation answered       */
    GR_HLE_FAIL_CLOSED = 2    /* implementation declined; guest must see an error */
} gr_hle_result;

gr_hle_result gr_hle_invoke(const gr_svc_request *request, uint32_t *ret, char *why, size_t why_len);

/* Same seam with the optional v1 extras.  *ret is written ONLY by an
 * implementation that genuinely handled the call, so a refusal leaves the
 * caller's register (and the guest-visible Result) exactly as it was.  A NULL
 * request fails closed. */
gr_hle_result gr_hle_invoke_v1(const gr_svc_request_v1 *request, uint32_t *ret, char *why,
                               size_t why_len);

/* ---- versioned output contract (v2) --------------------------------------
 *
 * gr_svc_request_v1 only describes WHAT the guest asked for.  A service that
 * can actually answer also needs (a) the per-run context in which its objects
 * live and (b) a place to say WHICH guest registers it produced, so the caller
 * commits exactly those and nothing else.  That is what this v2 pair adds; the
 * legacy gr_svc_request, gr_svc_request_v1, gr_hle_invoke() and
 * gr_hle_invoke_v1() declarations above keep their exact shape and meaning.
 *
 * struct gr_hle_context is opaque here and defined by the kernel-object table
 * (kernel_objects.h).  A request without a usable context refuses: a service
 * never guesses a run's object table. */
struct gr_hle_context;

typedef struct {
    gr_svc_request_v1 base;     /* svc number, arguments, pc/knownness, have */
    struct gr_hle_context *ctx; /* per-run context; NULL -> the seam refuses  */
} gr_svc_request_v2;

/* Guest registers a service may answer with: r0 is the 3DS Result, r1 the
 * handle of a handle-creating service. */
#define GR_SVC_OUT_R0 0x1u
#define GR_SVC_OUT_R1 0x2u
#define GR_SVC_OUT_ALL (GR_SVC_OUT_R0 | GR_SVC_OUT_R1)

/* The service's answer.  `value[i]` is valid only where bit i of value_mask is
 * set (and therefore guest-known); write_mask names the registers the caller
 * must commit.  A well-formed answer has write_mask != 0 and
 * write_mask subset of value_mask subset of GR_SVC_OUT_ALL. */
typedef struct {
    uint32_t value[2];  /* [0] Result, [1] handle                        */
    uint32_t value_mask; /* which values above are real                   */
    uint32_t write_mask; /* which guest registers the caller must commit  */
} gr_svc_response_v1;

/* Zeroes the whole request and records svc number/context. */
void gr_svc_request_v2_init(gr_svc_request_v2 *request, uint32_t svc_number,
                            struct gr_hle_context *ctx);

/* Zeroes the whole answer (no value, no write). */
void gr_svc_response_v1_init(gr_svc_response_v1 *response);

/* v2 seam.  Returns GR_HLE_HANDLED only when a real implementation answered; in
 * that case `response` carries a well-formed output contract (see above) and
 * the caller commits exactly write_mask's registers.  On GR_HLE_UNIMPLEMENTED /
 * GR_HLE_FAIL_CLOSED the response is NOT written at all (not even zeroed), so a
 * caller that pre-zeroed it keeps zeros and must not read them as success. */
gr_hle_result gr_hle_invoke_v2(const gr_svc_request_v2 *request, gr_svc_response_v1 *response,
                               char *why, size_t why_len);

/* ---- staged v2 answer (prepare / commit) ---------------------------------
 *
 * The seam never mutates the run's object table while it answers: a creation is
 * PREPARED into caller-owned storage and only applied once the caller that owns
 * the guest CPU has accepted the output contract.  A refused answer therefore
 * has nothing to undo -- there is no object to close and no handle to reclaim
 * (closing an object is a lifecycle action, never a rollback).
 *
 * The plan type is defined by the kernel object table (kernel_objects.h) and is
 * opaque here, so this header stays independent of it. */
struct gr_ko_arbiter_plan;

typedef struct {
    gr_svc_response_v1 response;      /* the answer; real only when HANDLED   */
    struct gr_ko_arbiter_plan *plan;  /* caller-owned storage for the creation */
    /* The per-run context the plan was prepared in; set by gr_hle_stage_v2()
     * and required by the commit (owner binding). */
    struct gr_hle_context *ctx;
    uint8_t prepared;  /* 1 = a real creation is prepared in *plan          */
    uint8_t committed; /* 1 = gr_hle_commit_v2() applied it                */
} gr_svc_staged_v2;

/* Zeroes the staged answer and binds caller-owned plan storage.  `plan` must
 * outlive the staged answer. */
void gr_svc_staged_v2_init(gr_svc_staged_v2 *staged, struct gr_ko_arbiter_plan *plan);

/* Prepares the answer WITHOUT touching the object table: validates the request,
 * the per-run context and that a creation would fit, then fills `staged`.  The
 * same results as gr_hle_invoke_v2(), except that nothing is allocated yet: on
 * GR_HLE_HANDLED the caller must commit or discard. */
gr_hle_result gr_hle_stage_v2(const gr_svc_request_v2 *request, gr_svc_staged_v2 *staged,
                              char *why, size_t why_len);

/* Applies the prepared creation to the staged answer's own run table.  Atomic:
 * owner/slot/handle are revalidated first and the commit either applies fully
 * or leaves the table byte-identical.  Refuses a staged answer that is absent,
 * already consumed or prepared on another run's table, and an answer whose
 * handle field is not the handle the creation will issue. */
gr_status gr_hle_commit_v2(gr_svc_staged_v2 *staged, char *why, size_t why_len);

/* Drops an uncommitted answer.  Nothing was allocated, so this only clears the
 * staged state and the plan; it never closes or frees an object. */
void gr_hle_discard_v2(gr_svc_staged_v2 *staged);

#endif /* MHXX_BACKEND_H */
