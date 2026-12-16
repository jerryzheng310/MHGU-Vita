/* Private interface of the continuous A32 startup stage
 * ("entry-a32-startup-continuous").
 *
 * WHAT THIS STAGE IS
 *   The older opt-in profiles are bounded word stages: each one names a handful
 *   of pinned original words and stops at the next PC.  This stage is the first
 *   one that does not stop per word and has NO per-PC pin table.  It starts only
 *   after the arbiter-TLS profile's own five helper words really retired and the
 *   helper's real `bx lr` committed a legal ARM PC; from there it keeps
 *   dispatching the ORIGINAL instruction stream it really finds at the PC:
 *
 *     * the word is fetched through the guest map from a region this model
 *       actually enumerates as executable (GR_REGION_TEXT with real read
 *       backing) and, because the text region is all-known, the fetch is a
 *       known read -- an unmapped/unreadable word is a fault, never an invented
 *       instruction;
 *     * the sixteen ARM conditions are evaluated from only the N/Z/C/V bits the
 *       condition really needs, three-valued: a false condition retires exactly
 *       one slot and advances the PC without reading any operand or memory; an
 *       unknown needed flag refuses with zero slots;
 *     * a decoded subset of A32 is executed with real semantics (see
 *       backend_entry_startup_isa.c and backend_entry_startup_excl.c);
 *     * the first genuinely unsupported encoding, user-mode SVC, unsupported
 *       memory form or exhausted semantic budget stops the run honestly.
 *
 * WHAT IT IS NOT
 *   Not a general ARM/Thumb interpreter, not a CPU model, not the game, and not a
 *   scheduler.  Thumb is still unsupported: a `bx`/`pop {..pc}` that selects
 *   Thumb commits the observed state first (the runtime's existing policy) and
 *   then stops.  Nothing here claims the original engine runs.
 *
 * OWNERSHIP
 *   One backend instance owns one run's reservation monitor, and the object
 *   table is still the one the kernel-SVC stage created (never copied, never
 *   re-published).  A PUSH/POP/BX word is executed by the SAME core the older
 *   stages use, so the inline PUSH ledger, the write identity and the atomic
 *   refusal rules are shared, not re-implemented.  A reservation is cleared by
 *   the explicit clear below (called from the one fini) -- this stage models one
 *   main thread and does not claim context switching exists.
 */
#ifndef MHXX_BACKEND_ENTRY_STARTUP_INTERNAL_H
#define MHXX_BACKEND_ENTRY_STARTUP_INTERNAL_H

#include "backend_entry_internal.h"

/* Why the continuous stage stopped for good.  A generic unsupported encoding
 * latches this so a repeated step costs zero slots and does not even fetch; a
 * FAULT deliberately does NOT latch, because an operand/map fault is atomic and
 * must stay correctable through the direct step API. */
#define ENTRY_STARTUP_HALT_NONE 0u
#define ENTRY_STARTUP_HALT_ISA 1u
#define ENTRY_STARTUP_HALT_SVC 2u
#define ENTRY_STARTUP_HALT_MEMORY 3u

/* The ONE ARM hint this stage executes.  The original caller's own word at
 * 0x0012AB24 is 0xE320F000 (`nop {0}`); it is recognised by EXACT word equality
 * AFTER the condition has been decided (so the AL condition is still evaluated
 * three-valued, and an unknown flag is never invented), and it retires one slot
 * with no GPR, flag, memory or reservation change.  It is NOT decoded as a TEQ
 * or an MSR, and no other hint/MSR/MRS word is treated as a NOP: those stay
 * honest refusals. */
#define ENTRY_STARTUP_NOP_HINT_WORD 0xE320F000u

/* The user-mode SVC numbers this stage answers on its own: #0x02 QueryMemory, reached
 * through the original twelve-word wrapper at 0x0012B128, and #0x2B GetProcessInfo.
 * Together with the two compat-service numbers below they are the ONLY answered
 * numbers; every other one (including #0x21) keeps the honest latched stop below. */
#define ENTRY_MQ_SVC_NUMBER 0x02u
#define ENTRY_MQ_SVC_WORD 0xEF000002u
/* The six-register answer contract of that service: R0 Result, R1 base, R2 size,
 * R3 permission, R4 state, R5 page flags.  Both the value mask and the write mask
 * must be this complete set before anything is committed. */
#define ENTRY_MQ_OUT_ALL 0x3Fu

/* The two COMPAT-SERVICE numbers the dispatcher recognises ONLY while this run's
 * compat-service profile is ON: #0x2D ConnectToPort and #0x32 SendSyncRequest32 (see
 * src/compat/3ds/srv_endpoint.h, whose own comments name them but defines no numeric
 * macro, and whose two service TUs keep their contracts private).  The dispatcher and
 * the witness therefore name the same numbers and the same declared output contract
 * here, and each service still re-checks its OWN constant before it answers, so this is
 * a second statement of a contract that is verified on both sides -- not a substitute
 * for the service's check.  A services-off run never reaches either number: the word
 * keeps the unchanged unsupported-SVC stop with zero slots. */
#define ENTRY_SRV_CONNECT_SVC_NUMBER 0x2Du
#define ENTRY_SRV_IPC_SVC_NUMBER 0x32u
/* The declared contract of each: R0 Result + R1 ClientSession handle for ConnectToPort;
 * the transport Result in R0 ONLY for SendSyncRequest32, whose service Result is the
 * word the original `ldrge r0,[r4,#4]` loads back from the reply and which no register
 * transport writes. */
#define ENTRY_SRV_CONNECT_OUT_MASK 0x3u
#define ENTRY_SRV_IPC_OUT_MASK 0x1u

/* Exclusive-access encodings this model classifies BEFORE any other decode, so
 * an LDREX/STREX (or a byte/half/double exclusive it does not support) can never
 * be misread as a multiply, a swap or a plain single data transfer. */
#define ENTRY_EXCL_NONE 0
#define ENTRY_EXCL_LDREX_WORD 1
#define ENTRY_EXCL_STREX_WORD 2
#define ENTRY_EXCL_OTHER 3

/* ---------- continuous stage core (backend_entry_startup.c) ---------- */

/* Opens the stage at the PC the TLS helper's real bx committed.  Called by the
 * shared dispatcher only for an instance that selected this profile. */
void entry_startup_activate(entry_backend *b);

/* Dispatches exactly one fetched A32 word.  On a committed word it sets
 * *evaluated = 1 and returns ENTRY_DISPATCH_STEP (a false-condition word too); a
 * refused word leaves PC, registers, claims, flags, memory, epochs, the PUSH
 * ledger and the reservation exactly as they were and returns
 * ENTRY_DISPATCH_FAULT with *evaluated == 0. */
entry_dispatch entry_startup_step(entry_backend *b, int *evaluated, char *why, size_t why_len);

/* Copies the continuous-stage receipt into an already zeroed witness. */
void entry_startup_witness(const entry_backend *b, gr_entry_witness *out);

/* Drops any exclusive reservation (lifetime end / close). */
void entry_startup_reservation_clear(entry_backend *b);

/* Consumes ONLY the reservation binding of a successful SVC entry: the word/epoch/
 * backing/armed-owner binding goes away exactly like any real kernel entry would
 * drop a monitor, while this instance's LIVE owner id is kept so a following LDREX
 * on the same run still arms and matches.  The fini path above additionally clears
 * the owner id; this one must never be used at lifetime end and the fini path must
 * not be used for a successful SVC. */
void entry_startup_reservation_release(entry_backend *b);

/* ---------- SVC #0x02 QueryMemory (backend_entry_memory_query.c) ---------- */

/* Answers `svc #2` from the compat-kernel memory model.  Inputs: only R2 (the
 * queried address) must be guest-known; R0/R1 are the guest wrapper's own
 * out-pointers and are never read by the kernel.  Outputs: R0..R5 exactly as
 * ENTRY_MQ_OUT_ALL describes.  The answer commits as one transaction (six values +
 * knownness + PC += 4, one slot) only after the six-register contract and a second
 * revalidation of the live map/model/owner succeed; success also consumes the
 * exclusive reservation binding (owner kept).  A refusal moves nothing, retires
 * zero slots and returns a FAULT (not latched), never a fabricated error Result. */
entry_dispatch entry_memory_query_svc(entry_backend *b, uint32_t word, int *evaluated, char *why,
                                      size_t why_len);

/* Copies the host-only QueryMemory receipt into an already zeroed witness. */
void entry_memory_query_witness(const entry_backend *b, gr_entry_witness *out);

/* ---------- A32 subset (backend_entry_startup_isa.c) ---------- */

/* Three-valued condition evaluation.  Returns 1 and writes *holds when every
 * flag the condition needs is known; returns 0 (a refusal, zero slots) when one
 * of those flags is unknown.  Only the flags the condition really needs are
 * inspected, so e.g. `beq` never demands C or V. */
int entry_a32_cond_check(entry_backend *b, uint32_t cond, int *holds, char *why, size_t why_len);

/* Data processing: AND/EOR/SUB/ADD/RSB/TST/TEQ/CMP/CMN/ORR/MOV/BIC/MVN with the
 * real shifter (LSL/LSR/ASR/ROR/RRX), imm8 ROR 2*rotate, exact NZCV when S=1
 * (V untouched by the logical group) and NZCV untouched when S=0.  RSB is the ONE
 * added opcode: decoded generically from opcode 3 at ANY PC with its own operand
 * order (`operand2 - Rn`), its own unsigned no-borrow C and signed-overflow V from
 * that order, and the same Rd==sp/pc and unknown-operand rules as every other DP
 * form -- no per-PC special case, no EOR/constant-negation substitute.  ADC/SBC/RSC
 * and anything with an unknown operand are refused, never mis-executed. */
entry_dispatch entry_a32_dp(entry_backend *b, uint32_t word, int imm_form, char *why,
                            size_t why_len);

/* B/BL: real sign-extended imm24<<2, target = pc + 8 + offset, BL links pc + 4. */
entry_dispatch entry_a32_branch(entry_backend *b, uint32_t word, char *why, size_t why_len);

/* LDR/STR word AND LDRB/STRB byte, immediate offset, pre-indexed (with or without
 * writeback) and the literal form [pc, #imm] (base pc + 8).  Every address is
 * checked for 32-bit wrap/underflow, mapping, read permission for a load and owned
 * write permission for a store before anything changes; base writeback happens only
 * after a successful access.  A WORD access must additionally be word aligned, while
 * a byte access is not forced through that rule and needs only the one known bit of
 * that byte (a word still needs all four).  Byte knowledge is only representable on
 * a region that carries a per-byte mask, or -- for a STORE only -- on a word-only
 * tracked word that is ALREADY guest-known: then the store changes one raw byte,
 * keeps the coarse bit true as a fact, leaves the other three raw bytes alone,
 * advances that word's write epoch once and cannot complete a word (so the
 * word-granular counters do not move; the affected aligned word is observed with its
 * real post-write value).  An UNKNOWN word's byte, or an unknown value, is refused
 * rather than rounded up.  Flags are untouched.  Register-offset, post-index and
 * PC-destination forms are still refused as unsupported. */
entry_dispatch entry_a32_transfer(entry_backend *b, uint32_t word, char *why, size_t why_len);

/* PUSH/POP (only those two block-transfer encodings) through the shared cores. */
entry_dispatch entry_a32_block(entry_backend *b, uint32_t word, char *why, size_t why_len);

/* BX register through the shared core in its generic mode: a legal ARM target is
 * committed and execution continues; a Thumb target is committed and the
 * runtime's existing unsupported-Thumb policy then stops the run. */
entry_dispatch entry_a32_bx(entry_backend *b, uint32_t word, char *why, size_t why_len);

/* ---------- guest system registers (backend_entry_startup_sysreg.c) ----------
 *
 * TWO and only two coprocessor/system-register transfers are executed by the
 * continuous stage, both decoded from the word the guest map really returned, both
 * AFTER the condition was decided three-valued (so a false condition is still an
 * ordinary retired slot that reads no operand, and an unknown needed flag is still
 * the atomic zero-slot FAULT):
 *
 *   mrc p15,0,Rt,c13,c0,3   TPIDRUR0 (thread pointer read).  Rt is decoded and may
 *                           be any register except pc; the answer is the base VA of
 *                           the ONE mapped, session-owned, usable TLS region, re-read
 *                           from the map on every execution and then REQUIRED to match
 *                           the descriptor identity AND map pinned once at successful
 *                           init (same kind/VA/length, same read/write backing, same
 *                           knownness grid, same known/fine-mask/epoch array
 *                           POINTERS; never re-pinned, and the values behind those
 *                           arrays may change).  Never a constant, never the Vita
 *                           host's TLS, never a native CP15 instruction.  Rt = sp is
 *                           NOT published directly: it goes through the same shared SP
 *                           preflight/ledger transaction the stage's `add sp,sp,#imm`
 *                           uses, and because this TLS address lies outside the owned
 *                           stack that is the atomic zero-slot FAULT -- never an
 *                           arbitrary SP write.
 *   mcr p10,7,Rt,c1,c0,0    VMSR Rt,FPSCR.  Rt must not be pc and must be guest-known,
 *                           and the ONLY value this software guest FPSCR accepts is
 *                           0x03000000 (the value the original code really writes).
 *                           Nothing else in the VFP state is claimed, no host FP
 *                           environment is touched and no native VMSR/VMRS
 *                           instruction is executed.  Rt is a SOURCE here, so this
 *                           word writes no GPR (sp included).
 *
 * Both forms execute only after that three-valued TRUE decision, so a TRUE conditional
 * word behaves exactly like the AL form and no AL-only gate exists.  Everything else
 * in the coprocessor space -- another CP15 register, an MCR write to CP15, a VMRS read,
 * a cond == 0xF word (the unconditional/extension space), another coprocessor, a
 * coprocessor load/store -- stays an honest latched UNSUPPORTED with zero slots and no
 * state change. */
entry_dispatch entry_startup_sysreg(entry_backend *b, uint32_t word, char *why, size_t why_len);

/* ---------- exclusive monitor (backend_entry_startup_excl.c) ---------- */

int entry_a32_exclusive_class(uint32_t word);

/* LDREX/STREX (word forms only).  The reservation really carries this
 * instance's owner id, the word VA, the word's write epoch and the identity of
 * the backing it was taken on.  A STREX stores through gr_map_write_u32() and
 * publishes Rd = 0 only when every one of those still matches; otherwise Rd = 1
 * with no store (the architectural exclusive failure, which also consumes the
 * reservation).  A byte/half/double exclusive encoding is refused. */
entry_dispatch entry_a32_exclusive(entry_backend *b, uint32_t word, char *why, size_t why_len);

/* ---------- shared helpers implemented by the older TUs ---------- */

/* The single mapped region fully containing [va, va+len), or NULL.
 * (backend_entry.c: the same lookup the pinned profiles use.) */
const gr_region *entry_region_at(const gr_map *map, uint32_t va, uint32_t len);

/* PUSH/POP/BX cores (backend_entry_transfer.c).  The old exec_push/exec_pop/
 * exec_bx are thin wrappers that resolve their pin first and then call these, so
 * every older profile keeps its exact behaviour; the continuous stage passes the
 * word it fetched and, for POP, does not require the resulting PC to be a pinned
 * dispatch point (a real return target is not a stop). */
entry_dispatch entry_push_core(entry_backend *b, uint32_t word, char *why, size_t why_len);
entry_dispatch entry_pop_core(entry_backend *b, uint32_t word, int require_supported_pc, char *why,
                              size_t why_len);
/* Canonical SINGLE-register stack aliases, decoded by their FIELDS at any PC and
 * committed through the very same frame transactions as the list forms:
 *   `str Rt,[sp,#-4]!`  (0xE52DE004 / 0xE52D0004 in the original image)
 *   `ldr Rt,[sp],#4`    (0xE49DF004 in the original image)
 * Rt == sp/pc is refused for the save, Rt == sp for the restore.  A pc restore
 * keeps the full saved-LR proof (known slot, matching push receipt, ARM/aligned
 * target).  The guest word is never replaced by a synthetic E92D/E8BD form. */
entry_dispatch entry_push_single_core(entry_backend *b, uint32_t rt, char *why, size_t why_len);
entry_dispatch entry_pop_single_core(entry_backend *b, uint32_t rt, char *why, size_t why_len);
entry_dispatch entry_bx_core(entry_backend *b, uint32_t word, int generic, char *why,
                             size_t why_len);

/* One real SP move of the continuous stage (`add sp,sp,#imm` / `sub sp,sp,#imm`,
 * or their register forms), executed as one checked transaction:
 *   * SP must be guest-known, word aligned and inside the mapped stack, and the new
 *     value must be word aligned and inside the mapped stack (a downward move is a
 *     frame ALLOCATION, so it is validated but retires nothing);
 *   * after the CPU commit (r13 + PC, one slot) an UPWARD move retires exactly the
 *     PUSH provenance records whose slots fall inside the released interval
 *     [old_sp, new_sp).  Records below old_sp (the still-live caller frames) are
 *     never touched, and no guest byte, knownness bit or write epoch is changed --
 *     a released frame word stays readable memory with its real identity.
 * A refusal is atomic: SP, PC, the ledger and memory are unchanged, zero slots.
 * Any other form that writes SP (MOV/LDR into SP, ADD/SUB with S=1, ...) is refused
 * as unsupported by the decoder instead of silently bypassing this transaction. */
entry_dispatch entry_sp_move_core(entry_backend *b, uint32_t new_sp, char *why, size_t why_len);

/* ---------- compat-service SVC adapters (backend_entry_srv_connect.c /
 * backend_entry_srv_ipc.c) ----------
 *
 * The two declarations entry_srv_setup()/entry_srv_release()/
 * entry_srv_connect_witness() already live in backend_entry_internal.h (the shared
 * backend-private header this file includes), so they are NOT repeated here.  These
 * three are the ones the new service TUs define and the continuous dispatcher plus the
 * witness accessor need to reach:
 *
 *   * `svc #0x2D` ConnectToPort: the name in R1 is read through the guest map, resolved
 *     against the ONE registered "srv:" endpoint, and answered with the bank's real
 *     ClientSession handle (R0 Result, R1 handle, PC + one word, no HLE-side store);
 *   * `svc #0x32` SendSyncRequest32: the transport Result in R0 alone, while the
 *     service's Result is what the ORIGINAL `ldrge r0,[r4,#4]` loads from the reply;
 *   * the host-only IPC receipt, copied into an ALREADY ZEROED witness.
 *
 * Both service bodies are two-phase (pure prepare -> full revalidation -> one commit):
 * a refusal sets *evaluated = 0, moves nothing, retires zero slots and returns
 * ENTRY_DISPATCH_FAULT WITHOUT latching, so a later call with corrected state is still
 * possible.  The dispatcher now routes both numbers: entry_startup_step() recognises
 * #0x2D and #0x32 ONLY while this run's compat-service profile is ON and ONLY after the
 * usual three-valued condition proof, calls the existing adapter (no duplicated
 * protocol, no second backend), and lets the SHARED startup tail retire exactly one
 * slot for a committed answer, exactly like #0x02 and #0x2b; a refusal stays a FAULT
 * with zero slots and no latch, so the corrected state can still be answered later.
 * With the profile OFF the word keeps the identical unsupported-SVC stop. */
entry_dispatch entry_srv_connect_svc(entry_backend *b, uint32_t word, int *evaluated, char *why,
                                     size_t why_len);
entry_dispatch entry_srv_ipc_svc(entry_backend *b, uint32_t word, int *evaluated, char *why,
                                 size_t why_len);
void entry_srv_ipc_witness(const entry_backend *b, gr_entry_witness *out);

/* Generic receipt of a SUCCESSFUL guest WORD load, implemented in
 * backend_entry_startup.c and called by the ISA transfer of
 * backend_entry_startup_isa.c immediately AFTER gr_map_read_u32() really returned the
 * word.  It fills the private srv_load_* receipt -- the instruction's own PC, the VA the
 * map really read, the destination register, the loaded value and that word's write
 * epoch -- for the ONE load that consumed THIS run's CURRENT kernel reply, matched on
 * the reply LEDGER's own receipt VA + 4 and the receipt's own value: there is NO PC
 * whitelist here, and the transport R0 is never treated as proof that anything was
 * read.  The proof needs the real owned service context, the pinned process generation,
 * this backend's own pin, the pinned TLS region carrying the published kernel mask, a
 * live ledger bound to this map and process, and a still-current map receipt, so a guest
 * overwrite of the reply invalidates the observation.  It is a DIAGNOSTIC ONLY: it never
 * moves the CPU, PC, flags, guest memory or a counter and therefore cannot veto an
 * otherwise valid load.  A services-off run, a false-condition word, a refused read, a
 * byte load and an unrelated word all record nothing at all. */
void entry_startup_note_reply_load(entry_backend *b, uint32_t pc_at, uint32_t va, uint32_t rd,
                                    uint32_t value);

/* ---------- the staged register-output PROPOSAL of the two compat services ----------
 *
 * A macro compared with the constant it was defined as only proves that the
 * preprocessor is deterministic.  Both services therefore build the answer they are
 * about to commit as a PROPOSAL carrying the values they really prepared (the candidate
 * handle the bank's own prepare offered, the reply pair the map's prepare accepted) and
 * hand it, together with an INDEPENDENT plan built from the model's own facts (the bank
 * plan, the packet policy, the reply's real extent, the slot an A32 svc consumes), to
 * the pure validator below.  The validator runs BEFORE the bank allocates, BEFORE a reply
 * byte moves, BEFORE the server PID bind and BEFORE any register or PC write, and only
 * an ACCEPTED proposal is committed -- so a refused proposal leaves nothing to roll back.
 *
 * Both sides are plain values, so a later test can drive a deliberately malformed
 * proposal through this SAME production decision: no fault-injection switch, no callback,
 * no test-only branch and no per-PC special case is added to the services. */
typedef struct entry_srv_output_proposal {
    uint32_t value[2];      /* R0 (3DS Result) / R1 (handle) it wants to commit         */
    uint32_t value_mask;    /* lanes the proposal carries                              */
    uint32_t write_mask;    /* registers it actually writes                            */
    uint32_t pc_step;       /* instruction slot it consumes, in bytes                    */
    uint32_t guest_bytes;   /* guest bytes the SAME answer commits elsewhere (0 = none)  */
    uint32_t reply_pair[2]; /* the two reply words it commits, when has_reply != 0      */
    uint8_t has_reply;      /* 1 = reply_pair is part of this answer                     */
    uint8_t handle_required; /* 1 = value[1] must be the handle the plan will issue      */
    uint8_t reserved[2];
} entry_srv_output_proposal;

/* The INDEPENDENT side: what a correct answer must be, derived from the model, not from
 * the proposal.  `reply_va` is the packet address a reply must land on (0 = no reply). */
typedef struct entry_srv_output_plan {
    uint32_t value[2];     /* the answer the model requires (R1 = real handle, 0 = none) */
    uint32_t value_mask;
    uint32_t write_mask;
    uint32_t pc_step;
    uint32_t guest_bytes;
    uint32_t reply_pair[2];
    uint32_t reply_va;
    uint8_t has_reply;
    uint8_t reserved[3];
} entry_srv_output_plan;

/* PURE acceptance of ONE proposal: 1 = the proposal is exactly the answer `plan`
 * requires and its knownness consequence is `known_before | write_mask`, returned in
 * *known_after_out for the commit to use; 0 = refused, `why` naming the exact
 * inconsistency (and never a fabricated success).  Argument errors refuse as well. */
int entry_srv_output_proposal_accept(const entry_srv_output_proposal *proposal,
                                     const entry_srv_output_plan *plan, uint32_t known_before,
                                     uint32_t *known_after_out, char *why, size_t why_len);

#endif /* MHXX_BACKEND_ENTRY_STARTUP_INTERNAL_H */
