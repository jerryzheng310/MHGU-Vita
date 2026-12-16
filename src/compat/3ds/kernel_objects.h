/* Per-run 3DS kernel object table (user-mode).
 *
 * WHAT THIS IS
 *   A real, bounded, per-run table of typed kernel objects plus the handle ids
 *   the guest sees.  The only object type implemented so far is the
 *   AddressArbiter created by SVC #0x21 (CreateAddressArbiter).  An
 *   allocation binds a fresh, never-reissued handle to an actually allocated
 *   object; a lookup returns that live object or fails closed.  There is no
 *   global table and no cross-session sharing: the table is owned by exactly
 *   one backend instance for one run and is destroyed with it.
 *
 * WHAT THIS IS NOT
 *   Arbitration itself (svc #0x22 ArbitrateAddress), waiting, signalling and
 *   the guest CloseHandle SVC are NOT implemented here.  The object is born
 *   with an empty address-range count and nothing consumes it; that field is
 *   real object state, not a claim that arbitration exists.  gr_kernel_objects_close()
 *   is an internal lifecycle API for the real owner, not a guest-facing SVC.
 *
 * FAILURE CONTRACT
 *   * a full table refuses with GR_E_BACKEND_FAULT and mutates nothing;
 *   * handle-id exhaustion refuses with GR_E_BACKEND_FAULT instead of wrapping
 *     into an id a stale close could target;
 *   * an unknown, already-closed or wrong-typed handle is GR_E_INVALID_ARG and
 *     never yields an arbitrary object;
 *   * nothing here invents a 3DS native error code or a Result value; the HLE
 *     seam above this table decides what the guest sees.
 *
 * TWO-PHASE CREATION
 *   One creation is a pure prepare plus an atomic commit.  prepare READS the
 *   table (first free slot, next handle id) and fills a plan without mutating
 *   anything; commit revalidates that plan against the same, owner-bound table
 *   and either applies all of it or changes nothing.  A caller that decides the
 *   answer is unusable simply drops the plan: there is no object to close and
 *   no counter to restore, because nothing was ever allocated.
 */
#ifndef MHXX_KERNEL_OBJECTS_H
#define MHXX_KERNEL_OBJECTS_H

#include "runtime.h"

#include <stdint.h>

#define GR_KO_ARBITER_CAPACITY 8u  /* bounded live AddressArbiter objects  */
#define GR_KO_MAX_CAPACITY 64u     /* hard bound a caller may ask for      */
#define GR_KO_HANDLE_INVALID 0u    /* 0 is never a live handle             */
#define GR_HLE_CONTEXT_MAGIC 0x484c4543u /* 'HLEC': a usable per-run context */

typedef enum {
    GR_KO_KIND_NONE = 0u,
    GR_KO_KIND_ADDRESS_ARBITER = 1u,
    /* A ClientSession returned by SVC #0x2D ConnectToPort.  It lives in this SAME
     * typed bank as the AddressArbiter, so its handle is the allocator's next id
     * (2 after the first real Arbiter's 1) and never a chosen number. */
    GR_KO_KIND_CLIENT_SESSION = 2u
} gr_ko_kind;

/* The value that means "this server side has no caller PID bound yet".  It is NOT
 * PID 0 and never a guessed default. */
#define GR_KO_PID_UNBOUND 0xFFFFFFFFu

/* One allocated object record.  `used` says the slot holds a record, `live`
 * says the object has not been closed; both are table bookkeeping, not guest
 * state. */
typedef struct {
    gr_ko_kind kind;
    uint32_t handle;
    uint32_t create_pc;       /* PC of the svc that created it (raw)        */
    uint8_t create_pc_known;  /* 1 = create_pc came from a declared-present PC */
    uint8_t used;
    uint8_t live;
    uint8_t reserved0;
    /* Born with the object.  Address-range registration would increment it;
     * no registration path exists this round, so it stays 0 and nothing
     * downstream reads it as an arbitration result. */
    uint32_t registered_ranges;
    /* ---------- ClientSession-only state (zero for every other kind) ----------
     * The SERVER payload is embedded in the client record on purpose: one guest
     * handle, one record, and a close that releases the real server state along
     * with it.  `service_context` is the opaque owning service context this record
     * was created through, so a close or a destroy can find the endpoint that owns
     * this session WITHOUT decoding a numeric handle -- and it is deliberately not
     * part of the registry fingerprint, which folds logical values only and never a
     * pointer address. */
    uint32_t endpoint_id;      /* the srv endpoint this session is bound to       */
    uint32_t owner_pid;        /* the caller's OWNED virtual PID                 */
    uint32_t owner_generation; /* the caller's opaque lifetime token             */
    uint32_t server_bound_pid; /* GR_KO_PID_UNBOUND until the first handled cmd  */
    uint32_t bound_calls;      /* commands really handled for this session       */
    uint32_t server_packet[3]; /* last server-side packet [hdr,desc,caller PID]  */
    const void *service_context;
} gr_ko_object;

typedef struct gr_kernel_objects gr_kernel_objects;

/* A prepared-but-not-applied AddressArbiter creation.
 *
 * `owner` binds the plan to the exact table it was prepared on, so a commit on
 * another run's table is refused instead of allocating into the wrong run.
 * `prepared` is 1 only between a successful prepare and the single commit (or
 * discard) that consumes it.  The plan is plain caller-owned storage: it holds
 * no allocated object and no reference that outlives the table. */
typedef struct gr_ko_arbiter_plan {
    const gr_kernel_objects *owner; /* table this plan was prepared on       */
    uint32_t slot;                  /* free slot prepare selected            */
    uint32_t handle;                /* handle id commit will issue           */
    uint32_t create_pc;             /* PC of the svc that asked (raw)        */
    uint8_t create_pc_known;        /* 1 = create_pc came from a declared PC */
    uint8_t prepared;               /* 1 = commit-able                       */
    uint8_t reserved0;
    uint8_t reserved1;
} gr_ko_arbiter_plan;

/* A prepared-but-not-applied ClientSession creation.  Same two-phase discipline
 * as the arbiter plan: prepare READS the bank and writes nothing; commit
 * revalidates the plan against this exact bank and either applies all of it or
 * nothing.  `owner_generation` and `service_context` are the CALLER's identity
 * (opaque here, never interpreted by this layer): the generation is the caller's
 * lifetime token, and the context is what lets a later close or destroy notify the
 * owning endpoint. */
typedef struct gr_ko_session_plan {
    const gr_kernel_objects *owner;
    uint32_t slot;
    uint32_t handle;
    uint32_t endpoint_id;
    uint32_t owner_pid;
    uint32_t owner_generation;
    const void *service_context;
    uint32_t create_pc;
    uint8_t create_pc_known;
    uint8_t prepared;
    uint8_t reserved0;
    uint8_t reserved1;
} gr_ko_session_plan;

/* Called when a LIVE ClientSession record stops existing -- on a real close AND on
 * a destroy that still holds live sessions.  It receives the record's own
 * endpoint id and owning service context, so the endpoint's active-session count
 * and its server payload are released by the bank, not by a test resetting a
 * counter.  `handle` identifies the record for the owner's bookkeeping. */
typedef void (*gr_ko_session_released)(void *user, uint32_t endpoint_id, uint32_t handle);

/* Installs (or, with a NULL callback, removes) the session release observer.  One
 * owner at a time; a bank with no observer simply retires records silently, which
 * is exactly what every earlier caller sees. */
void gr_kernel_objects_set_session_observer(gr_kernel_objects *objects,
                                            gr_ko_session_released released, void *user);

/* Clears a session plan to "nothing prepared" (safe on NULL). */
void gr_ko_session_plan_init(gr_ko_session_plan *plan);

/* PURE prepare of a ClientSession creation: same free-slot and never-reused-id
 * rules as the arbiter, plus recording the caller's endpoint / owned PID /
 * lifetime token / service context.  Writes nothing to the bank. */
gr_status gr_kernel_objects_prepare_session(const gr_kernel_objects *objects, uint32_t endpoint_id,
                                            uint32_t owner_pid, uint32_t owner_generation,
                                            const void *service_context, uint32_t create_pc,
                                            int create_pc_known, gr_ko_session_plan *plan_out);

/* Atomic commit of a prepared ClientSession.  Same refusal rules as the arbiter
 * commit (foreign or consumed plan, taken slot, moved id sequence); on any failure
 * the bank is byte-identical and *handle_out is invalid.  The new record is born
 * with `server_bound_pid == GR_KO_PID_UNBOUND`, `bound_calls == 0` and an empty
 * server payload -- never with a plausible-looking default. */
gr_status gr_kernel_objects_commit_session(gr_kernel_objects *objects, gr_ko_session_plan *plan,
                                           uint32_t *handle_out);

/* Records one really handled command on a live ClientSession: the FIRST call binds
 * `pid` as the server-side bound PID, a repeated valid call must bind the SAME PID
 * and increments the count, and the server packet is stored in the record.  The
 * caller validates the record first (lookup + kind + identity), which is why this
 * moves state instead of returning a late failure that would leave a half-applied
 * transaction. */
void gr_kernel_objects_session_note_call(gr_kernel_objects *objects, uint32_t handle,
                                         uint32_t pid, const uint32_t packet[3],
                                         uint32_t *count_out);

/* How many LIVE records of exactly `kind` the bank holds.  Lets a report show the
 * Arbiter and the Session separately instead of one undifferentiated total. */
uint32_t gr_kernel_objects_live_of_kind(const gr_kernel_objects *objects, gr_ko_kind kind);

/* The per-run HLE context carried by a v2 SVC request.  It is the ONLY state a
 * service implementation may use: an absent/invalid context (magic mismatch,
 * NULL table) makes every service refuse instead of touching another run's
 * objects.  Stored by value inside the owning backend, zeroed at init. */
typedef struct gr_hle_context {
    uint32_t magic;             /* == GR_HLE_CONTEXT_MAGIC when usable        */
    gr_kernel_objects *objects; /* table owned by the same run; NULL refuses  */
} gr_hle_context;

/* Allocates a table of `capacity` slots (0 or > GR_KO_MAX_CAPACITY: NULL).
 * Returns NULL on allocation failure; the caller owns the result and must
 * destroy it exactly once. */
gr_kernel_objects *gr_kernel_objects_create(uint32_t capacity);

/* Retires every live object (counted in the closed total) and frees the table.
 *
 * NULL is a safe no-op.  A second call with the SAME non-NULL pointer is NOT:
 * this function frees the table struct itself, so a stale pointer would be
 * dereferenced after its lifetime ended (the magic check alone cannot make it
 * safe) and its storage freed twice.  There is no tombstone, no global table and
 * no registry that could turn a dangling pointer into a no-op, so the rule is:
 * the caller destroys a table exactly once and immediately clears its owning
 * pointer, and never passes a dangling pointer back in.  The backend owner does
 * exactly that -- backend_entry.c calls gr_kernel_objects_destroy(b->hle.objects)
 * and then sets b->hle.objects = NULL and b->hle.magic = 0 before freeing the
 * backend. */
void gr_kernel_objects_destroy(gr_kernel_objects *objects);

uint32_t gr_kernel_objects_capacity(const gr_kernel_objects *objects);
uint32_t gr_kernel_objects_live_count(const gr_kernel_objects *objects);
uint32_t gr_kernel_objects_created_count(const gr_kernel_objects *objects);
uint32_t gr_kernel_objects_closed_count(const gr_kernel_objects *objects);

/* Pure handle-sequence check: writes the next id derived from `current` and
 * returns 1, or returns 0 when the 32-bit id space is exhausted.  A handle id
 * is NEVER reused, so a closed handle can never alias a later object. */
int gr_ko_handle_next(uint32_t current, uint32_t *next_out);

/* Clears a plan to "nothing prepared" (safe on NULL). */
void gr_ko_arbiter_plan_init(gr_ko_arbiter_plan *plan);

/* PURE prepare: checks that a creation fits (free slot, handle id available) and
 * fills *plan_out without touching the table.  A full table or an exhausted id
 * space is GR_E_BACKEND_FAULT; a NULL plan or an unusable table is
 * GR_E_INVALID_ARG.  On failure *plan_out holds no prepared plan. */
gr_status gr_kernel_objects_prepare_arbiter(const gr_kernel_objects *objects, uint32_t create_pc,
                                            int create_pc_known, gr_ko_arbiter_plan *plan_out);

/* Atomic commit of a prepared creation.  Refuses (GR_E_INVALID_ARG) a plan made
 * for another table or already consumed, and (GR_E_BACKEND_FAULT) a plan whose
 * slot was taken or whose handle id can no longer be issued.  On any failure
 * the table is byte-identical to before and *handle_out is invalid; a plan is
 * consumed at most once either way. */
gr_status gr_kernel_objects_commit_arbiter(gr_kernel_objects *objects, gr_ko_arbiter_plan *plan,
                                           uint32_t *handle_out);

/* Allocates a real AddressArbiter and binds it to a fresh handle (prepare +
 * commit in one call).  On success *handle_out is non-zero and the table's
 * created/live counters advanced; on any failure *handle_out is
 * GR_KO_HANDLE_INVALID and nothing was mutated. */
gr_status gr_kernel_objects_allocate_arbiter(gr_kernel_objects *objects, uint32_t create_pc,
                                             int create_pc_known, uint32_t *handle_out);

/* Registry fingerprint: a deterministic 32-bit observation of the table's
 * logical fields -- magic, capacity, next_handle, created, closed and, for
 * every slot, kind, handle, create_pc, create_pc_known, used, live,
 * registered_ranges and reserved0 -- folded byte-wise field by field.  Pure and
 * side-effect free; 0 for an unusable table (NULL or bad magic).  It lets a
 * caller show that a refused operation left the observed fields unchanged; it
 * is not a collision proof, exposes no raw bytes, and replaces neither the
 * plan's owner binding nor the table's lifetime rules. */
uint32_t gr_kernel_objects_fingerprint(const gr_kernel_objects *objects);

/* Looks up a LIVE object of exactly `kind`.  On failure *out is NULL. */
gr_status gr_kernel_objects_lookup(const gr_kernel_objects *objects, uint32_t handle,
                                   gr_ko_kind kind, const gr_ko_object **out);

/* Internal lifecycle close (not a guest SVC): retires the live object bound to
 * `handle`.  An unknown/closed/stale handle is GR_E_INVALID_ARG and changes
 * nothing, so a double close is explicit rather than silently accepted. */
gr_status gr_kernel_objects_close(gr_kernel_objects *objects, uint32_t handle);

#endif /* MHXX_KERNEL_OBJECTS_H */
