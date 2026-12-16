/* Private interface shared between backend_entry.c and its execution TUs
 * (backend_entry_transfer.c, backend_entry_svc.c, backend_entry_wrapper.c and
 * backend_entry_caller.c).  Not part of the public API; never include from
 * outside the backend family. */
#ifndef MHXX_BACKEND_ENTRY_INTERNAL_H
#define MHXX_BACKEND_ENTRY_INTERNAL_H

#include "backend_entry.h"
#include "kernel_objects.h"
/* The compat-kernel memory-query model (SVC #0x02).  It is a plain policy over
 * the guest map, so the entry family includes it instead of the other way
 * round: memory_query.h never includes a backend header (no include cycle). */
#include "memory_query.h"
/* The guest-process descriptor and the compat service context.  Both are plain
 * policy headers over the guest map (neither includes a backend header, so no
 * include cycle is possible), and this family now genuinely needs their DEFINITIONS
 * rather than a forward declaration: the entry backend pins the session's own
 * process descriptor, reaches the service context published through it, and reports
 * both.  Forward-declaring here and re-including in each TU is what previously
 * produced "incomplete type" and "undeclared function" in the newer service TUs. */
#include "process_info.h"
#include "srv_endpoint.h"

/* NZCV bit layout of the modelled CPSR slice.  These five macros used to be
 * private to backend_entry.c; they live here because the continuous startup
 * stage's condition evaluator and data-processing flag logic need the SAME bit
 * meaning.  One definition is what stops the two from drifting apart: the value
 * and the meaning of every bit are unchanged. */
#define ENTRY_NZCV_N 0x8u
#define ENTRY_NZCV_Z 0x4u
#define ENTRY_NZCV_C 0x2u
#define ENTRY_NZCV_V 0x1u
#define ENTRY_NZCV_API 0x0fu

/* ---------- shared mode / capacity macros (moved from main to avoid duplication) ---------- */

#define ENTRY_MODE_BSS_ONLY 0u
#define ENTRY_MODE_CTOR_STACK 1u
#define ENTRY_MODE_PLATFORM_SVC_PREFIX 2u
#define ENTRY_STACK_ALIGN 0x1000u /* exheader stack allocations are page aligned */

/* Backend-instance magic.  It lives here because gr_backend_entry_witness() was
 * moved into backend_entry_init.c (the 64 KiB per-source gate); the value and
 * its uses are unchanged. */
#define ENTRY_MAGIC 0x454e5452u /* 'ENTR' */

#define ENTRY_PUSH_MAX 16u
#define ENTRY_REWRITE_WITNESS 8u
/* The opt-in arbiter-caller stage is exactly the five original caller words the
 * real code runs after the CreateAddressArbiter wrapper's bx (see
 * backend_entry_caller.c); its entry PC is the link address that wrapper's own
 * `bl` set.  It is the ONLY exception to the wrapper profile's four-word hard
 * stop in dispatch_one(), and only after that wrapper's REAL bx committed this
 * PC: then these five words are the open stage, and it closes again after the
 * fifth one (or as soon as PC is not one of the five), so nothing at the restored
 * PC is ever fetched. */
#define ENTRY_CALLER_WORDS 5u
#define ENTRY_CALLER_ENTRY_PC 0x0012aac4u
/* The opt-in arbiter-TLS stage is exactly the five original helper words the real
 * code runs at the caller stage's restored PC (see backend_entry_tls.c).  It only
 * opens after the caller stage's five words really retired, and it closes again
 * after the fifth one (or as soon as PC is not one of the five), so the helper's
 * restored PC is never fetched. */
#define ENTRY_TLS_WORDS 5u
#define ENTRY_TLS_ENTRY_PC 0x0012aae4u

/* ---------- shared type definitions ---------- */

typedef struct {
    uint32_t pc;
    uint32_t word;
} entry_pin;

typedef struct {
    uint32_t slot; /* guest VA of the saved word        */
    uint8_t reg;   /* register index saved from         */
    uint8_t known; /* 1 = the saved value was guest-known */
    uint32_t raw;  /* bit-preserving raw value          */
    uint32_t epoch; /* write epoch of the slot right after this PUSH */
} entry_push_record;

typedef struct {
    uint32_t magic;
    const gr_map *map;
    const gr_log *log;
    uint32_t pc;
    uint32_t r[GR_ENTRY_CPU_REGS];
    uint32_t r_known_mask;
    uint32_t cpsr_nzcv;
    uint8_t cpsr_known;
    /* Software guest FPSCR (raw bits + whether the guest established them).  It is
     * UNKNOWN at construction: calloc zeroes the slot, which is not a guest-known
     * zero.  Only the supported VMSR of the modelled value writes it; nothing here
     * ever executes a host VMSR/VMRS, a native FPSCR instruction or any host FP
     * operation, and no other VFP state is claimed to exist. */
    uint32_t fpscr_raw;
    uint8_t fpscr_known;
    uint8_t thumb;       /* 0 = ARM; 1 = a Thumb target was observed */
    uint8_t state_known;
    uint8_t mode;
    uint32_t steps;
    uint32_t writes;
    uint32_t bss_va;
    uint32_t bss_bytes;
    uint32_t bss_words;
    uint32_t bss_words_known;
    uint32_t stack_va;
    uint32_t stack_bytes;
    uint32_t stack_words;
    uint32_t stack_words_known;
    entry_push_record pushes[ENTRY_PUSH_MAX];
    uint32_t push_count;
    struct {
        uint32_t va;
        uint32_t value;
    } rewrites[ENTRY_REWRITE_WITNESS];
    uint32_t rewrite_count;
    /* Bounded user-mode SVC witness (platform-init prefix mode only). */
    gr_entry_svc_record svc_records[GR_ENTRY_SVC_WITNESS];
    uint32_t svc_record_count;
    uint32_t svc_attempts;
    /* Last initialized-data word observed by `ldr r0,[r4]` on the pinned path. */
    uint32_t data_word_va;
    uint32_t data_word_value;
    uint8_t data_word_valid;
    /* Terminal flag: once an SVC was refused (or answered), subsequent step
     * calls return UNSUPPORTED without re-dispatching (cached terminal SVC
     * stop).  No allocation can happen on such a re-step. */
    uint8_t svc_terminal;
    /* Explicit kernel-SVC profile (opt-in).  `hle` is this run's context: the
     * only object table the v2 SVC seam may use.  It is created by the kernel
     * initialiser and destroyed exactly once by gr_backend_entry_fini().
     * kernel_profile == 0 keeps the legacy ctx-less refusal path byte-for-byte. */
    uint8_t kernel_profile;
    gr_hle_context hle;
    uint32_t kernel_last_handle; /* r1 the service published; 0 = none */
    /* Explicit opt-in arbiter-wrapper profile (backend_entry_wrapper.c).  The
     * MODE stays ENTRY_MODE_PLATFORM_SVC_PREFIX on purpose, so every existing
     * prefix pin, literal, data-word and stack check applies unchanged; these
     * members add only what the four pinned wrapper words after the svc need.
     * wrapper_svc_answered is the sticky receipt that this run's svc #0x21 was
     * already committed, so it can never be answered (or allocated) twice. */
    uint8_t wrapper_profile;
    uint8_t wrapper_svc_answered;
    uint8_t wrapper_outptr_valid;
    uint8_t wrapper_steps; /* 0..4 wrapper words executed */
    uint32_t wrapper_outptr; /* out-slot pointer the wrapper's LDR read */
    /* Explicit opt-in arbiter-caller stage (backend_entry_caller.c).  It is the
     * wrapper profile plus the five original caller words at
     * 0x0012aac4..0x0012aad4, entered ONLY when that wrapper's real bx committed
     * 0x0012aac4 as PC (caller_stage).  caller_steps counts the five words that
     * really retired; a false GE condition still retires one slot but touches no
     * operand and no memory.  The *_valid flags say whether the corresponding
     * observation was really made, and caller_data_epoch_valid says whether the
     * DATA region carried per-word write epochs at all (the all-known DATA copy
     * does not, so the two epoch fields then stay 0 and prove nothing). */
    uint8_t caller_profile;
    uint8_t caller_stage;
    uint8_t caller_ge_valid;
    uint8_t caller_ge;
    uint8_t caller_load_valid;
    uint8_t caller_data_valid;
    uint8_t caller_data_epoch_valid;
    uint8_t caller_steps; /* 0..5 caller words executed */
    uint32_t caller_load_va;
    uint32_t caller_load_value;
    uint32_t caller_data_va;
    uint32_t caller_data_value;
    uint32_t caller_data_epoch_before;
    uint32_t caller_data_epoch_after;
    uint32_t caller_pop_pc;
    uint32_t caller_pop_sp;
    /* Explicit opt-in arbiter-TLS stage (backend_entry_tls.c).  It is the caller
     * profile plus the five original helper words at 0x0012aae4..0x0012ab88,
     * entered ONLY when that caller stage is complete (caller_steps == 5) and its
     * POP restored 0x0012aae4 as PC (tls_profile).  tls_steps counts the five
     * words that really retired.  tls_va/tls_len are the ONE mapped TLS region's
     * own base/bytes as resolved from the guest map at init (never a constant),
     * and the MRC re-resolves that region before it answers, so a removed or
     * unbacked region is refused instead of returning a stale VA.  The *_valid
     * flags say whether the corresponding observation was really made, and
     * tls_store_epoch_valid says whether the DATA word carried write epochs at
     * all (the all-known DATA copy does not, so 0 there proves nothing). */
    uint8_t tls_profile;
    uint8_t tls_steps; /* 0..5 helper words executed */
    uint8_t tls_mrc_valid;
    uint8_t tls_ldr_valid;
    uint8_t tls_str_valid;
    uint8_t tls_store_epoch_valid;
    uint8_t tls_bx_valid;
    uint32_t tls_va;
    uint32_t tls_len;
    uint32_t tls_literal_va;
    uint32_t tls_literal_value;
    uint32_t tls_store_va;
    uint32_t tls_store_value;
    uint32_t tls_store_epoch_before;
    uint32_t tls_store_epoch_after;
    uint32_t tls_bx_pc;
    /* DESCRIPTOR IDENTITY of the ONE mapped TLS region, captured ONCE by
     * entry_tls_pin_capture() at successful init and NEVER re-pinned per execution.
     * tls_pin_region is a BY-VALUE copy of the descriptor (not of the backing it
     * points at) and tls_pin_map is the map it was resolved from, so every later
     * MRC -- the pinned helper's own word and the continuous stage's generic Rt --
     * can require the very same owner instead of just the same VA/length.
     * Only scalar identity fields and POINTERS are compared: the bytes, known bits
     * and epoch VALUES behind those pointers belong to the guest and legitimately
     * change with every real store, so they are never part of the identity (no
     * whole-struct memcmp, no padding, no guessed constant or backing). */
    uint8_t tls_pin_valid;
    gr_region tls_pin_region;
    const gr_map *tls_pin_map;
    /* ---------- NEW continuous A32 startup stage (opt-in, default off) ----------
     * Only the explicit "entry-a32-startup-continuous" initialiser sets
     * startup_profile, and startup_active becomes 1 only when the arbiter-TLS
     * helper's own real `bx` committed a legal ARM PC.  From then on the shared
     * dispatcher hands EVERY word to entry_startup_step(): this stage has no
     * per-PC pin table, it decodes the word the guest map really returns at the
     * PC, and only from a region this model enumerates as executable.
     *
     * startup_halt is the explicit latch for a GENERIC unsupported stop (unknown
     * encoding / user-mode SVC / unsupported memory form): a repeated step then
     * costs zero slots and does not even fetch.  A FAULT deliberately does NOT
     * latch, because an operand/map fault is atomic (zero slots, nothing moved)
     * and must stay correctable and retryable through the direct step API.
     *
     * The excl_* members are the whole exclusive monitor of this run: ONE record
     * carrying this instance's real owner id, the word VA, that word's write
     * epoch and the identity of the backing the reservation was taken on.  It is
     * cleared by entry_startup_reservation_clear() at lifetime end.  This runtime
     * models one main thread and does not claim a scheduler exists. */
    uint8_t startup_profile;
    uint8_t startup_active;
    uint8_t startup_halt;
    uint8_t startup_halt_kind;
    uint8_t startup_last_cond;
    uint8_t startup_last_cond_false;
    uint8_t excl_valid;
    uint8_t excl_last_state_valid;
    uint8_t excl_last_ok;
    uint32_t startup_steps;            /* words retired by the continuous stage    */
    uint32_t startup_fetches;          /* successful instruction fetches          */
    uint32_t startup_last_pc;          /* PC of the last word this stage fetched  */
    uint32_t startup_cond_false_slots; /* slots retired with a false condition    */
    uint32_t excl_owner;               /* this instance's real owner id (0 = none)*/
    uint32_t excl_va;                  /* guest word the reservation covers       */
    uint32_t excl_epoch;               /* that word's write epoch when acquired   */
    uint32_t excl_region_va;
    uint32_t excl_region_len;
    const uint8_t *excl_host;          /* backing identity: read pointer          */
    uint8_t *excl_whost;               /* backing identity: write pointer         */
    /* Identity of the monitor binding itself, recorded when LDREX really armed it:
     * the owner id in force at that moment and the region's LIVE write-identity
     * array (gr_region.epoch).  A STREX must still see BOTH unchanged, so a
     * replaced epoch array (or a monitor armed by a superseded owner) can never
     * be mistaken for the same reservation.  Consumed for both architectural
     * outcomes, cleared completely at lifetime end. */
    uint32_t *excl_epoch_array;
    uint32_t excl_live_owner;
    uint32_t excl_acquired;
    uint32_t excl_succeeded;
    uint32_t excl_failed;
    uint32_t excl_cleared;
    uint32_t excl_last_va;
    /* ---------- SVC #0x02 QueryMemory (memory_query.[ch]) ----------
     * `mq` is the ONE compat-kernel memory model of this run, inline in the
     * instance that also owns the reservation monitor: its owner identity is the
     * real excl_owner above, and it is released by the same fini path
     * (entry_startup_reservation_clear()).  It allocates nothing.
     * The mq_* counters and the "last answer" fields are HOST-ONLY diagnostics:
     * they are reported through gr_entry_witness for tests, never added to the
     * device state document.  `mq_last_valid` says whether the MOST RECENT attempt
     * committed; the other mq_last_* fields always describe the last committed
     * answer. */
    gr_mq_model mq;
    uint32_t mq_attempts;
    uint32_t mq_refused;
    uint8_t mq_last_valid;
    uint8_t mq_last_vma;
    uint32_t mq_last_addr;
    uint32_t mq_last_base;
    uint32_t mq_last_size;
    uint32_t mq_last_perm;
    uint32_t mq_last_state;
    uint32_t mq_last_flags;
    uint32_t mq_last_r4;
    uint32_t mq_last_r5;
    /* ---------- SVC #0x2B GetProcessInfo (process_info.[ch]) ----------
     * `pi` is the guest-process descriptor this instance really PINNED at successful
     * init: a pointer to the SESSION's own model (never a copy, never a global) and
     * `pi_generation` is the exact non-reusing ownership generation it pinned.  Every
     * query revalidates pointer, generation, live state and the live map/stack
     * identity, so a substituted, re-initialised or released descriptor can never
     * answer.  A session that binds no descriptor (every legacy open) keeps both at
     * NULL/0 and every svc #0x2b is refused atomically.  The pi_* counters and the
     * last-answer fields are HOST-ONLY diagnostics reported through the witness; the
     * device state document keeps its exact schema. */
    const struct gr_pi_model *pi;
    uint32_t pi_generation;
    uint32_t pi_attempts;
    uint32_t pi_refused;
    uint8_t pi_last_valid;
    uint32_t pi_last_handle;
    uint32_t pi_last_type;
    uint32_t pi_last_low;
    uint32_t pi_last_high;
    /* ---------- compat services: SVC #0x2D ConnectToPort + #0x32 SendSyncRequest32 ----------
     * `srv` is a POINTER to the service context the SESSION owns and published
     * through the pinned process descriptor -- never a copy, never a global, and
     * NULL for every earlier profile and for a session opened without the services
     * profile, in which case both SVCs keep their exact previous refusal.  srv_pid
     * is the process's OWNED virtual PID (the realm's first PID, 1 by policy -- not
     * the generation, not the program id, not the host pid), pinned once and
     * re-verified against the realm on every call.
     *
     * srv_session_handle / srv_connected / srv_last_handle are DIAGNOSTICS ONLY (the
     * most recent observation).  One endpoint serves many sessions, so the IPC
     * service resolves the handle the guest actually passed in R0 from the bank and
     * never trusts a cached one; the endpoint's active-session count is released by
     * the bank's own observer on a real close or destroy.
     *
     * The load_* block is the generic successful-guest-LOAD receipt: the PC that
     * word executed at, the VA the map really read, the destination register, the
     * value returned and that word's write epoch, under this instance's real owner
     * id.  It is recorded only after a load really succeeded, carries NO PC
     * whitelist, and nothing in the decoder reads it -- so it can prove the original
     * `ldrge` at 0x0012ACC8 consumed the reply even though the transport R0 already
     * held the same value. */
    uint8_t srv_profile;
    uint8_t srv_connected;
    uint8_t srv_ipc_last_valid;
    uint8_t srv_reply_committed;
    uint8_t srv_load_valid;
    /* The REAL pure-stage bracket outcome of the LAST compat-service crossing, exported
     * by the adapters themselves: srv_pure_valid is 1 only when the adapter really ran
     * its before/after CPU+FPSCR comparison, and srv_pure_ok is THAT comparison's own
     * result.  Both are cleared at the start of every crossing by the dispatcher, so a
     * witness record can never recycle a previous attempt's success bit, and the record
     * reports the pure stage instead of a whole-crossing comparison that a legal commit
     * would always turn into 0. */
    uint8_t srv_pure_valid;
    uint8_t srv_pure_ok;
    uint32_t srv_endpoint_id;
    uint32_t srv_session_handle;
    uint32_t srv_pid;
    uint32_t srv_pid_generation;
    uint32_t srv_init_seed;
    uint32_t srv_call_count;
    uint32_t srv_packet[3];
    uint32_t srv_reply_va;
    uint32_t srv_reply_word[2];
    uint32_t srv_connect_attempts;
    uint32_t srv_connect_ok;
    uint32_t srv_connect_refused;
    uint32_t srv_ipc_attempts;
    uint32_t srv_ipc_ok;
    uint32_t srv_ipc_refused;
    uint32_t srv_last_handle;
    uint32_t srv_name_va;
    uint32_t srv_load_pc;
    uint32_t srv_load_va;
    uint32_t srv_load_rd;
    uint32_t srv_load_value;
    uint32_t srv_load_epoch;
    gr_srv_context *srv;
} entry_backend;

typedef enum {
    ENTRY_DISPATCH_FAULT = 0,
    ENTRY_DISPATCH_STEP = 1,
    ENTRY_DISPATCH_COMPLETE = 2,
    ENTRY_DISPATCH_UNSUPPORTED = 3,
    /* A user-mode SVC reached the HLE seam and was refused.  Like an
     * unsupported target it is NOT a completed semantic step: nothing in the
     * guest state moved, so it must not inflate the executed count. */
    ENTRY_DISPATCH_SVC_REFUSED = 4
} entry_dispatch;

/* ---------- private helpers exposed across the two TUs ---------- */

void set_why(char *why, size_t why_len, const char *fmt, ...);
int reg_known(const entry_backend *b, uint32_t index);
/* NZCV after `a - c` with unsigned no-borrow C and signed overflow V, plus the
 * four knownness bits.  Shared with the caller stage's real `cmp r0,#0`. */
void set_nzcv_sub(entry_backend *b, uint32_t a, uint32_t c);
int pc_supported(const entry_backend *b, uint32_t pc);
const entry_pin *path_pin_for(const entry_backend *b, uint32_t pc);
int slot_in_stack(const entry_backend *b, uint32_t va, uint32_t len);
/* Pinned-word verification through the guest map: reads the ACTUAL word at `pc`
 * and compares it with `expected`, failing closed with a readable reason. */
int verify_word(entry_backend *b, uint32_t pc, uint32_t expected, char *why, size_t why_len);

/* Shared initialiser for every backend mode.  `kernel` selects the explicit
 * kernel-SVC profile (per-run object table + v2 seam); the object table is the
 * LAST step, so every earlier failure leaves nothing to clean up. */
gr_status entry_init_common(void **self, const gr_map *map, const gr_log *log,
                            const gr_entry_launch *launch, uint8_t mode, int kernel, char *why,
                            size_t why_len);

/* Kernel-profile SVC #0x21 handling (see backend_entry_svc.c): the seam PREPARES
 * the answer (no register, no object, no PC changes), the output contract is then
 * accepted or rejected, and only an accepted answer commits -- registry creation
 * first, then exactly the response's write_mask registers and the 4-byte PC slot.
 * 1 semantic slot on success; on refusal nothing at all.
 */
entry_dispatch entry_svc_kernel(entry_backend *b, int *evaluated, char *why, size_t why_len);

/* Execution-state snapshot used to prove that the seam call itself moved nothing
 * (PC, raw registers, knownness, ARM/T/state-known, NZCV, semantic steps, guest
 * write count, BSS/stack known counts).  Diagnostic counters that legitimately
 * change (svc_attempts, svc_record_count, svc_terminal) are deliberately absent.
 *
 * Both the type and the sampler are shared with the generated fixture: the
 * fixture reproduces the production sequence (snapshot -> real gr_hle_stage_v2()
 * -> snapshot) and then drives the SAME decision below with a deliberately
 * malformed output contract.  No production fault switch exists; the fixture
 * only supplies a different input to the production decision. */
typedef struct {
    uint32_t pc;
    uint32_t r[GR_ENTRY_CPU_REGS];
    uint32_t r_known_mask;
    uint32_t cpsr_nzcv;
    uint8_t cpsr_known;
    /* The guest FPSCR belongs to the execution state exactly like NZCV does: a
     * seam that silently wrote it would otherwise be invisible to this bracket.
     * The continuous stage's only FPSCR writer is the supported VMSR, and a
     * prepare/contract/revalidate stage must not be able to move it behind the
     * caller's back. */
    uint32_t fpscr_raw;
    uint8_t fpscr_known;
    uint8_t thumb;
    uint8_t state_known;
    uint32_t steps;
    uint32_t writes;
    uint32_t bss_words_known;
    uint32_t stack_words_known;
} entry_svc_cpu_snapshot;

void entry_svc_snapshot_take(const entry_backend *b, entry_svc_cpu_snapshot *s);
int entry_svc_snapshot_equal(const entry_svc_cpu_snapshot *a, const entry_svc_cpu_snapshot *b);

/* The accept-or-refuse decision for ONE staged answer, i.e. the production tail
 * of entry_svc_kernel().  `before`/`after` bracket the seam call.
 *
 * Accept: commit the prepared creation, then commit write_mask's registers and
 * advance PC by 4; returns ENTRY_DISPATCH_STEP with *evaluated == 1.
 * Refuse (absent/unprepared answer, inconsistent output contract, commit
 * failure): discard the staged plan -- nothing was allocated -- record the
 * refusal and return ENTRY_DISPATCH_SVC_REFUSED with *evaluated == 0.
 */
entry_dispatch entry_svc_kernel_apply(entry_backend *b, gr_svc_staged_v2 *staged,
                                      gr_hle_result hle,
                                      const entry_svc_cpu_snapshot *before,
                                      const entry_svc_cpu_snapshot *after, int *evaluated,
                                      char *why, size_t why_len);

/* Bounded SVC witness ring (backend_entry_svc.c).  Returns a ZEROED record slot and
 * counts it: the next free slot while fewer than GR_ENTRY_SVC_WITNESS records exist,
 * otherwise the ring drops its oldest entry and reuses the last one.  svc_attempts
 * remains the true, uncapped total, so the bounded diagnostics can never block a
 * further SVC crossing. */
gr_entry_svc_record *entry_svc_record_begin(entry_backend *b);

/* ---------- SVC #0x2B GetProcessInfo (backend_entry_process_info.c) ----------
 *
 * Answers `svc #0x2b` from the guest-process descriptor pinned at init.  Inputs: R1
 * (process handle) and R2 (ProcessInfoType) must be guest-known; R0 is the caller's own
 * out pointer and is never read by the kernel, so an unknown R0 still gets the real
 * answer.  Outputs: exactly R0 = Result 0, R1 = low word, R2 = high word.  The answer
 * commits as one transaction (three values + knownness + PC += 4, one slot) only after
 * the contract and a second revalidation of the live descriptor/map/generation/stack
 * succeed; success also consumes the exclusive reservation binding (owner kept).  A
 * refusal moves nothing, retires zero slots and returns a FAULT (not latched), never a
 * fabricated error Result and never a default answer. */
entry_dispatch entry_process_info_svc(entry_backend *b, uint32_t word, int *evaluated, char *why,
                                     size_t why_len);

/* Copies the host-only GetProcessInfo receipt into an already zeroed witness. */
void entry_process_info_witness(const entry_backend *b, gr_entry_witness *out);

/* ---------- compat services (backend_entry_srv_connect.c / _srv_ipc.c) ----------
 *
 * entry_srv_setup() runs once from the startup initialiser AFTER the session's
 * guest-process descriptor was pinned and BEFORE any SVC can be dispatched, so a
 * connect can never resolve a name against an unregistered endpoint.  A session
 * that publishes no service context (every earlier open, and every open without
 * the services profile) is NOT an error: the run stays services-off and both SVCs
 * keep their honest previous refusal.  entry_srv_release() drops the endpoint and
 * the context pin from the one backend fini, which the session runs BEFORE it
 * releases the descriptor or frees the TLS backing.
 *
 * Both SVCs follow the same discipline as the two services above: pure prepare,
 * a declared output contract checked before anything is allocated, a real
 * CPU/FPSCR bracket, a full precommit revalidation of the model, the process
 * binding, the endpoint and its compiled handler, the realm PID, the TLS region
 * and its kernel mask, the ledger authority and the plan against the INDEPENDENT
 * intent -- then a failure-free commit.  A refusal moves nothing and retires zero
 * slots, so there is never an object to un-allocate or a register to repair. */
void entry_srv_setup(entry_backend *b, char *why, size_t why_len);
void entry_srv_release(entry_backend *b);
void entry_srv_connect_witness(const entry_backend *b, gr_entry_witness *out);

/* ---------- transfer/stack functions (defined in backend_entry_transfer.c) ---------- */

/* Shared bounded step loop, defined in backend_entry.c and exposed (the only
 * change is the removal of `static`) so the wrapper profile's ops identity runs
 * the identical loop instead of a second copy. */
gr_status entry_ops_step(void *self, uint32_t budget, uint32_t *executed, uint32_t *pc, char *why,
                         size_t why_len);

/* ---------- arbiter-wrapper profile (defined in backend_entry_wrapper.c) ---------- */

/* Answers SVC #0x21 through the real v2 contract (entry_svc_kernel) and then
 * re-opens execution for the four pinned wrapper words.  A repeated dispatch of
 * the same svc is refused without allocating anything. */
entry_dispatch entry_wrapper_svc(entry_backend *b, int *evaluated, char *why, size_t why_len);

/* Dispatches ONE of the four pinned wrapper words by PC.  Each word is
 * re-verified against the guest map, decoded field by field and checked for
 * alignment/range/permissions before anything commits; a refusal leaves the CPU,
 * memory and object table untouched and reports *evaluated == 0.  For every other
 * profile this is an honest UNSUPPORTED stop (0x0012b118 is not executed). */
entry_dispatch entry_wrapper_step(entry_backend *b, int *evaluated, char *why, size_t why_len);

/* Copies the wrapper receipt into an already zeroed witness. */
void entry_wrapper_witness(const entry_backend *b, gr_entry_witness *out);

/* ---------- arbiter-caller stage (defined in backend_entry_caller.c) ---------- */

/* The pinned caller word at `pc`, or NULL when this backend is not the opt-in
 * caller profile.  It is resolved through path_pin_for() so the shared POP (and
 * the pre-dispatch word verification) see the same pin the caller stage does. */
const entry_pin *entry_caller_pin_for(const entry_backend *b, uint32_t pc);

/* Dispatches ONE of the five pinned caller words by PC.  Every word is re-read
 * from the guest map and decoded field by field before anything commits; a
 * refusal leaves PC, registers, NZCV, guest memory, epochs, the write counter,
 * the provenance records and the object table exactly as they were, with
 * *evaluated == 0.  The fifth word is the shared exec_pop(), whose atomic POP
 * restores r3/r4/r5/pc from the real stack; whatever PC it restores is then an
 * unconditional stop (the stage is five words, so it is never fetched).  For
 * every other profile or outside the wrapper's real bx this is an honest stop
 * with no fetch and no slot. */
entry_dispatch entry_caller_step(entry_backend *b, int *evaluated, char *why, size_t why_len);

/* Copies the caller receipt into an already zeroed witness. */
void entry_caller_witness(const entry_backend *b, gr_entry_witness *out);

/* ---------- arbiter-TLS stage (defined in backend_entry_tls.c) ---------- */

/* The pinned helper word at `pc`, or NULL when this backend is not the opt-in
 * TLS profile.  Resolved through path_pin_for() so the shared pre-dispatch word
 * verification sees the same pin the TLS stage does. */
const entry_pin *entry_tls_pin_for(const entry_backend *b, uint32_t pc);

/* The ONE TLS region of a map (NULL when there is none or more than one: an
 * ambiguous address space is never resolved by picking one), and the predicate that
 * decides whether a region may answer a TPIDRUR0 read at all (the pinned TLS slot,
 * real read AND write backing, word-granular tracked knownness).  They are exported
 * from backend_entry_tls.c so the continuous stage's GENERIC `mrc p15,0,Rt,c13,c0,3`
 * resolves the very same session-owned region the pinned helper profile pins -- with
 * a variable Rt, and still never a constant and never the Vita host's TLS. */
const gr_region *entry_tls_unique_region(const gr_map *map);
int entry_tls_region_usable(const gr_region *r, char *why, size_t why_len);

/* Pins the DESCRIPTOR IDENTITY of the one TLS region at successful init (a by-value
 * descriptor copy plus the map identity) and re-checks it later WITHOUT re-pinning.
 * entry_tls_pin_verify() returns 1 only when b still resolves the very same owner:
 * same map, same kind/VA/length, same read/write backing pointers, same knownness
 * mode and granule, the SAME known/fine-mask/epoch array POINTERS and -- when the
 * region carries one -- the SAME optional KERNEL-mask POINTER (identity only: the
 * mask's CONTENTS are as guest-visible as the other arrays, and a session that
 * published no mask keeps the old rule unchanged because NULL still matches NULL).
 * Array
 * CONTENTS are deliberately not compared -- a real guest store may change a byte, a
 * known bit or an epoch value without making the region a different region.  On a
 * mismatch it writes a readable reason and returns 0 (the caller refuses atomically,
 * zero slots). */
void entry_tls_pin_capture(entry_backend *b, const gr_region *region);
int entry_tls_pin_verify(const entry_backend *b, const gr_region *region, char *why,
                         size_t why_len);

/* Dispatches ONE of the five pinned helper words by PC.  Every word is re-read
 * from the guest map and decoded field by field before anything commits: the BL
 * only links the real return address and may only target the pinned MRC; the MRC
 * only answers the whitelisted TPIDRUR0 field and only with the base VA of the
 * ONE usable mapped TLS region; the LDR really reads the pinned literal through
 * the map; the STR validates its pointer (known, aligned, no 32-bit wrap) and
 * the target region (owned/writable DATA) and commits through
 * gr_map_write_u32(), which is the only place the write counter advances; the BX
 * uses the REAL LR to decide PC/state and then ends the stage.  A refusal leaves
 * PC, registers, NZCV, guest memory, epochs, the write counter, the provenance
 * records and the object table exactly as they were, with *evaluated == 0. */
entry_dispatch entry_tls_step(entry_backend *b, int *evaluated, char *why, size_t why_len);

/* Copies the TLS receipt into an already zeroed witness. */
void entry_tls_witness(const entry_backend *b, gr_entry_witness *out);

gr_status verify_stack(entry_backend *b, int sp_supplied, char *why, size_t why_len);
entry_dispatch exec_push(entry_backend *b, char *why, size_t why_len);
entry_dispatch exec_pop(entry_backend *b, char *why, size_t why_len);
entry_dispatch exec_bx(entry_backend *b, char *why, size_t why_len);
entry_dispatch exec_str_to_stack(entry_backend *b, char *why, size_t why_len);
entry_dispatch exec_str_preindex(entry_backend *b, char *why, size_t why_len);

#endif /* MHXX_BACKEND_ENTRY_INTERNAL_H */
