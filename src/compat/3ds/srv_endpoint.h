/* The compat-kernel "srv:" SERVICE ENDPOINT and its owned virtual-PID realm.
 *
 * WHAT THIS IS
 *   The software-kernel side of the two original SVCs the launcher really uses
 *   to reach the Service Manager:
 *
 *     * `svc #0x2D` ConnectToPort -- takes the ADDRESS of a NUL-terminated port
 *       name in R1 and answers R0 = Result, R1 = the Handle of a ClientSession;
 *     * `svc #0x32` SendSyncRequest32 -- takes that ClientSession handle in R0,
 *       reads the client's command packet out of ITS OWN thread-local buffer and
 *       answers the two-word reply into that same buffer.
 *
 *   This file owns the two things those two services genuinely need and that no
 *   earlier layer had: a real, registered ENDPOINT with a compiled handler, and
 *   an owned VIRTUAL PID REALM bound to one software guest process.  Before this
 *   round there was neither: a port name had nothing to resolve to, so a handle
 *   could only have been fabricated.
 *
 * WHAT AN ENDPOINT IS
 *   A named entry with a real `const gr_srv_endpoint_ops *` -- a compiled
 *   function table this binary contains -- registered BEFORE any connect can
 *   succeed, and retired at lifetime end.  Registration does not allocate: the
 *   table is a fixed, bounded array inside the session-owned context.  An
 *   endpoint is never a boolean "srv is up" flag and a connect never answers a
 *   handle it could not resolve to one of these records.
 *
 * WHAT THE REALM IS
 *   The per-process allocator of the PID a kernel puts into a service command
 *   packet.  Its FIRST pid is 1 by an explicit compatibility policy decided here
 *   -- NOT the old Python harness's 16, NOT the exheader program id, NOT the
 *   host process id, and NOT a re-labelled copy of `gr_pi_model.generation`
 *   (which is a software OWNERSHIP generation with its own non-reusing rule).
 *   The pair (realm identity = that process generation, PID) is what makes the
 *   value meaningful, so two sessions may both legitimately own PID 1 without
 *   ever being able to name each other's objects.
 *
 * FAILURE CONTRACT
 *   Every query here fails closed: a context that was never initialised, that
 *   lost its live process binding, that names another process's generation, an
 *   unknown or non-NUL-terminated name, an unregistered endpoint and an
 *   exhausted PID space all refuse and mutate nothing.  Nothing in this file
 *   invents a Result value, a handle, a PID or a "success" the caller did not
 *   earn, and nothing here writes a guest byte: guest memory is reached only
 *   through the const guest map, and only the bytes a real service must read.
 *
 * NOT CLAIMED
 *   Not the Service Manager: no PM, no ACL, no GetServiceHandle, no
 *   notifications, no async/Two-way completion, no handle table of its own (the
 *   session OBJECT lives in gr_kernel_objects, the same typed bank the real
 *   AddressArbiter was created in) and no scheduler.  This is the bootstrap
 *   command-1 seam only.
 */
#ifndef MHXX_SRV_ENDPOINT_H
#define MHXX_SRV_ENDPOINT_H

#include "guest_map.h"

#include <stdint.h>

/* The one port name this round resolves, and the exact byte count the original
 * caller's string occupies INCLUDING its NUL.  A longer name (`srv:pm`) is a
 * different port and refuses; so is a five-byte prefix without a terminator. */
#define GR_SRV_NAME "srv:"
#define GR_SRV_NAME_BYTES 5u /* 's','r','v',':',0x00                        */

/* Fixed bound of the endpoint table.  Deliberately small: this is a bootstrap
 * seam, and a bounded array that refuses is honest where a growing table would
 * have to pretend it can never fill. */
#define GR_SRV_ENDPOINT_MAX 4u
#define GR_SRV_ENDPOINT_INVALID 0u

/* The owning-process realm: the first PID the kernel hands out, the value that
 * means "no PID bound yet" in a server record, and the top of the id space. */
#define GR_SRV_PID_FIRST 1u
#define GR_SRV_PID_LAST 0x7FFFFFFFu
#define GR_SRV_PID_NONE 0xFFFFFFFFu

/* The exact command-packet shape the original SM caller uses, and the two words
 * the service writes back.  The offsets are relative to the thread-local region
 * this session really owns: the caller writes the header at +0 and the
 * descriptor count at +4, and reads the reply Result back from +4 with its own
 * conditional LDR.  +8 is the first parameter slot: the request's LOGICAL extent
 * covers it, but this service never reads it, so it may legitimately stay the
 * owner's uninitialized poison (0xC7) or a hostile sentinel. */
#define GR_SRV_TLS_REQUEST_OFF 0x80u
#define GR_SRV_REQUEST_BYTES 12u
#define GR_SRV_REQUEST_HEADER_OFF 0u
#define GR_SRV_REQUEST_DESCRIPTOR_OFF 4u
#define GR_SRV_REQUEST_PLACEHOLDER_OFF 8u
#define GR_SRV_REPLY_WORDS 2u
#define GR_SRV_REPLY_BYTES 8u

/* The two request words this service accepts, EXACTLY:
 *   0x00010002 = current-process header, normal priority, 2 translate descriptors
 *   0x00000020 = 32 DECIMAL (this is the value the original caller's own
 *               `mov r0,#32` stores; "0x20" is 32, not 20)
 * and the two reply words it commits: 0x00010040 (header with the
 * "has-reply"-style low bits this compat layer's historical policy uses) and
 * Result 0.  This reply policy is OUR compat implementation of the quoted
 * behaviour, not a hardware capture. */
#define GR_SRV_PACKET_HEADER 0x00010002u
#define GR_SRV_PACKET_DESCRIPTOR 0x20u
#define GR_SRV_REPLY_HEADER 0x00010040u
#define GR_SRV_REPLY_RESULT 0x00000000u

/* The only command id this round has a handler for. */
#define GR_SRV_CMD_REGISTER_CLIENT 1u

#define GR_SRV_OPS_MAGIC 0x5352564Fu /* 'SRVO': a compiled handler table       */
#define GR_SRV_CONTEXT_MAGIC 0x53525643u /* 'SRVC': a usable per-run context    */
#define GR_SRV_REALM_MAGIC 0x53525652u /* 'SRVR': a live owned PID realm        */

/* The compiled handler table of one endpoint.  A caller registers a pointer to
 * ONE of these static objects, so the registration itself is an identity: the
 * context keeps the pointer and can prove the handler it used is the one that
 * was registered, never a copy that could have drifted. */
typedef struct gr_srv_endpoint_ops {
    uint32_t magic; /* == GR_SRV_OPS_MAGIC                                     */
    const char *name; /* port name, exactly GR_SRV_NAME_BYTES bytes with NUL     */
    uint32_t command; /* the command id this handler implements                  */
    /* Pure handler: builds the command packet the server side sees.  It writes no
     * guest byte, no register and no counter; the SVC adapter is what commits.
     * A refused command leaves *packet untouched and reports a status. */
    gr_status (*cmd1)(const void *handler_context, uint32_t header, uint32_t descriptor,
                      uint32_t caller_pid, uint32_t packet[3], uint32_t *command_out);
} gr_srv_endpoint_ops;

/* One registered endpoint record.  `live` is the READY lifecycle flag: an
 * endpoint is registered live and retired dead, and a dead record resolves to
 * nothing (it is not "still there but offline"). */
typedef struct gr_srv_endpoint {
    uint32_t id; /* endpoint id, never reused; 0 = empty slot                */
    const gr_srv_endpoint_ops *ops; /* the compiled handler table, never NULL    */
    uint32_t registered_pc; /* raw PC of the registration, for the report      */
    uint32_t active_sessions; /* live ClientSessions bound to THIS endpoint     */
    uint32_t calls; /* commands really handled for this endpoint              */
    uint8_t used; /* slot holds a record                                       */
    uint8_t live; /* 1 = ready to resolve                                      */
    uint8_t reserved0;
    uint8_t reserved1;
} gr_srv_endpoint;

/* The owned virtual-PID realm of ONE software guest process. */
typedef struct gr_srv_pid_realm {
    uint32_t magic; /* == GR_SRV_REALM_MAGIC                                    */
    uint32_t process_generation; /* the gr_pi_model generation it belongs to      */
    uint32_t first_pid; /* GR_SRV_PID_FIRST: the explicit policy value           */
    uint32_t allocated; /* 1 once this realm's own PID exists                    */
    uint32_t pid; /* the realm's PID; GR_SRV_PID_NONE before allocation      */
    uint32_t next_pid; /* next id this realm would issue (never reused)         */
    uint8_t live; /* 1 between init and fini                                   */
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
} gr_srv_pid_realm;

/* The session-owned service context.  It is embedded BY VALUE in the owning
 * session (no allocation, no global, no second owner) and reaches the guest only
 * through the const map it was initialised with.  The reply LEDGER and the TLS
 * kernel mask belong to the session too: this context keeps the pointers it was
 * given and never copies or re-owns them. */
typedef struct gr_srv_context {
    uint32_t magic; /* == GR_SRV_CONTEXT_MAGIC                                  */
    const gr_map *map; /* the address space whose TLS slot the packet lives in   */
    const void *owner; /* opaque authority token (the process descriptor)        */
    uint32_t owner_generation; /* its non-zero, non-reusing generation           */
    uint32_t init_seed; /* independent service-init seed, frozen at init          */
    uint32_t backend_pin; /* the real owner id of the backend that set the pin    */
    uint8_t backend_pinned; /* 1 once a backend pinned this context               */
    gr_srv_pid_realm realm;
    gr_srv_endpoint endpoints[GR_SRV_ENDPOINT_MAX];
    uint32_t endpoint_count; /* records ever registered (ids are never reused)    */
    uint32_t next_endpoint_id;
    gr_map_kernel_reply_ledger *ledger; /* session-owned reply accounting         */
    uint8_t *kernel_mask; /* session-owned TLS kernel-known mask (pinned view)    */
    uint32_t endpoint_region_va; /* TLS region identity the packet offset was     */
    uint32_t endpoint_region_len; /* resolved against, frozen at set-up           */
    uint32_t register_attempts;
    uint32_t register_refused;
    uint32_t connect_attempts;
    uint32_t connect_ok;
    uint32_t ipc_attempts;
    uint32_t ipc_ok;
    uint32_t ipc_refused;
    uint8_t ready; /* 1 only with a live ledger and a live realm PID           */
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
} gr_srv_context;

/* Initialises the context in place: no allocation, ready == 0.  `init_seed` is
 * the caller's independent service-init seed (derived by the session from its
 * own verified facts, NOT from the process generation) and is frozen here. */
void gr_srv_context_init(gr_srv_context *ctx, const gr_map *map, const void *owner,
                         uint32_t owner_generation, uint32_t init_seed);

/* Ends the lifetime: every endpoint goes dead, the realm dies, ready goes to 0.
 * It frees NOTHING -- the context owns no storage and the ledger and kernel mask
 * belong to the session, which outlives this call.  Safe on NULL. */
void gr_srv_context_fini(gr_srv_context *ctx);

int gr_srv_context_valid(const gr_srv_context *ctx);

/* Publishes the session's reply ledger and TLS kernel mask, and allocates this
 * realm's own PID.  Both happen at process-creation time, before any backend can
 * reach the context, so a connect can never see a ready context whose reply
 * ledger is missing.  Refuses a NULL/incomplete context, a NULL ledger, a ledger
 * that is not live, a ledger bound to another map/owner/generation, and a second
 * publication. */
gr_status gr_srv_publish_reply(gr_srv_context *ctx, gr_map_kernel_reply_ledger *ledger,
                               uint8_t *kernel_mask);

/* Registers a compiled endpoint.  Refuses a duplicate name, a name that is not
 * exactly GR_SRV_NAME, an ops table without its magic or handler, and a full
 * table -- all with no mutation.  On success *id_out is non-zero. */
gr_status gr_srv_register_endpoint(gr_srv_context *ctx, const gr_srv_endpoint_ops *ops,
                                   uint32_t *id_out);

/* Retires one endpoint (idempotent refusal for an unknown or dead one).  A live
 * session still bound to it is a refusal: the owner must close the session first. */
gr_status gr_srv_unregister_endpoint(gr_srv_context *ctx, uint32_t id);

/* Resolves a name the CALLER already verified byte-for-byte.  Returns the live
 * record or NULL; never a neighbouring record. */
const gr_srv_endpoint *gr_srv_find_endpoint(const gr_srv_context *ctx, uint32_t id);
const gr_srv_endpoint *gr_srv_endpoint_by_name(const gr_srv_context *ctx, const char *name);

/* Reads exactly GR_SRV_NAME_BYTES bytes of `va` through the const map and
 * requires them to be 's','r','v',':',0x00.  It reads NO other byte, never
 * dereferences a host pointer, and refuses (never truncates) when a byte is not
 * readable.  On success *matched is 1; on a name mismatch it is 0 with GR_OK, so
 * the caller can distinguish "readable, different port" from "could not read". */
gr_status gr_srv_read_port_name(const gr_map *map, uint32_t va, uint8_t bytes_out[5],
                                uint8_t *matched);

/* The realm's own PID.  Returns 0 (and leaves *pid_out at GR_SRV_PID_NONE) unless
 * this context's realm is live, bound to `process_generation`, and has a PID.
 * A context whose process binding moved is refused instead of guessing. */
int gr_srv_pid_of(const gr_srv_context *ctx, uint32_t process_generation, uint32_t *pid_out);

/* 1 when `pid` is exactly this realm's PID.  Used by every revalidation, so a PID
 * taken from another realm can never be accepted as "a plausible value". */
int gr_srv_pid_matches(const gr_srv_context *ctx, uint32_t process_generation, uint32_t pid);

/* Endpoint bookkeeping the SVC adapter calls around one real transaction.  Both
 * are pure predicates first: `can_bind` answers whether a session could be bound
 * to `id` right now (live record, capacity inside the object bank's own bound,
 * context ready), and `note_bound`/`note_call` move exactly one counter and are
 * only ever called after that check. */
int gr_srv_endpoint_can_bind(const gr_srv_context *ctx, uint32_t id);
void gr_srv_endpoint_note_bound(gr_srv_context *ctx, uint32_t id);
void gr_srv_endpoint_note_release(gr_srv_context *ctx, uint32_t id);
void gr_srv_endpoint_note_call(gr_srv_context *ctx, uint32_t id);

/* Runs the registered handler: fills the three-word server packet
 * [header, descriptor, caller PID] and reports the command id it handled.  It
 * performs no state change of its own and never fabricates a packet for an
 * endpoint whose handler refused. */
gr_status gr_srv_handle_cmd1(const gr_srv_context *ctx, const gr_srv_endpoint *endpoint,
                             uint32_t header, uint32_t descriptor, uint32_t caller_pid,
                             uint32_t packet[3], uint32_t *command_out);

/* The one compiled handler of this round, and the pure command-1 body exposed so
 * a test can drive it directly (with a packet buffer of its own) instead of
 * reading the handler's answer out of a copy. */
extern const gr_srv_endpoint_ops gr_srv_sm_endpoint_ops;
gr_status gr_srv_sm_cmd1(const void *handler_context, uint32_t header, uint32_t descriptor,
                         uint32_t caller_pid, uint32_t packet[3], uint32_t *command_out);

#endif /* MHXX_SRV_ENDPOINT_H */
