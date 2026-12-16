/* Bounded ARM entry/BSS-initialization backend ("entry-a32-bss-recompiled").
 *
 * WHAT THIS IS
 *   A deliberately tiny, static recompilation of the *pinned original* ARM
 *   entry fragment at 0x00100000..0x00100047 into a C dispatch.  It executes
 *   exactly the seven instructions the original image has there:
 *
 *     0x00100000  bl  0x00100024          (link 0x00100004)
 *     0x00100024  ldr r0,[pc,#0x14]       (literal @0x00100040)
 *     0x00100028  ldr r1,[pc,#0x14]       (literal @0x00100044)
 *     0x0010002c  mov r2,#0
 *     0x00100030  cmp r0,r1
 *     0x00100034  strlo r2,[r0],#4        (predicated on C==0, post-index)
 *     0x00100038  blo 0x00100030
 *     0x0010003c  bx  lr
 *
 *   Each supported PC is checked against the real original word through the
 *   guest map before it is dispatched, and the two literals must equal the BSS
 *   region's own base/end (so a wrong literal is a pin mismatch, not a silently
 *   different memset target).  The BSS zero fill is performed by the
 *   recompiled STRLO semantics through gr_map_write_u32(): an ordinary host
 *   memset of the whole section would not be this backend, so it is not done.
 *
 * WHAT THIS IS NOT
 *   It is not a general ARM/Thumb interpreter, not a CPU simulation and not
 *   game execution.  It stops honestly when BX returns to 0x00100004 and
 *   reports "next block unsupported"; it never jumps over that block.  A Thumb
 *   target is reported as unsupported; Thumb is never claimed to work.  The
 *   explicit opt-in profiles above are each a separate builtin ops identity: the
 *   newest one (GR_ENTRY_ARBITER_CALLER_BACKEND_NAME) adds only the five pinned
 *   caller words after the addressed-arbiter wrapper, and every older profile
 *   keeps its own exact stop PC.
 *
 * STATE AND KNOWNNESS
 *   r[0..14] + PC + NZCV are tracked together with a knownness mask.  The launch
 *   contract supplies the PC and declares the ARM state; every other register
 *   and flag starts UNKNOWN (a zeroed host slot is not a guest-known zero).  BL
 *   establishes LR, the two LDRs and the MOV establish r0/r1/r2, CMP establishes
 *   N,Z,C,V, and the predicated store updates r0 only after a successful write.
 *   Reading an unknown register/flag is a fail-closed fault, never a guess.
 *
 * BUDGET
 *   At most GR_ENTRY_MAX_SEMANTIC_STEPS semantic slots per backend lifetime
 *   (the caller's budget is clamped to that).  The reported counter is the real
 *   number of compiled semantic steps evaluated on the host; it is NOT hardware
 *   retired instructions and NOT game progress.
 */
#ifndef MHXX_BACKEND_ENTRY_H
#define MHXX_BACKEND_ENTRY_H

#include "backend.h"
#include "guest_map.h"
#include "log.h"

#include <stddef.h>
#include <stdint.h>

#define GR_ENTRY_BACKEND_NAME "entry-a32-bss-recompiled"
#define GR_ENTRY_CTOR_BACKEND_NAME "entry-a32-ctor-stack-recompiled"
/* Third, explicit mode: the same shared dispatcher extended with the pinned
 * platform-init prefix 0x00100008 -> 0x002E5EE0 -> 0x0012AADC -> 0x0012AAA0 ->
 * the libctru CreateAddressArbiter wrapper, ending at the real user-mode
 * SVC #0x21 at 0x0012B114. */
#define GR_ENTRY_PLATFORM_BACKEND_NAME "entry-a32-platform-svc-prefix"
/* Explicit OPT-IN fourth mode: the same pinned prefix, but the SVC #0x21 is
 * answered through the v2 output contract using a per-run kernel object table.
 * This is a separate backend identity/initialiser, so the platform-prefix
 * backend above keeps refusing at 0x0012b114 exactly as before: nothing that
 * already selects the platform profile silently starts allocating objects. */
#define GR_ENTRY_KERNEL_BACKEND_NAME "entry-a32-kernel-svc-arbiter"
/* Explicit OPT-IN arbiter-wrapper identity: the same pinned prefix and the same
 * real SVC #0x21 answer as the kernel profile, followed by the four pinned
 * original wrapper words the caller really runs after that svc --
 *   0x0012b118 ldr r2,[sp]      (plain load, NOT post-index)
 *   0x0012b11c str r1,[r2]      (the caller's out slot)
 *   0x0012b120 add sp,sp,#4     (S=0: NZCV untouched)
 *   0x0012b124 bx lr            (the REAL LR decides PC/ARM, never a canned return)
 * and then an honest stop at the LR target 0x0012aac4, whose caller is not
 * modelled yet.  The kernel profile above keeps stopping at 0x0012b118 exactly
 * as before; nothing that already selects it starts executing the wrapper. */
#define GR_ENTRY_ARBITER_WRAPPER_BACKEND_NAME "entry-a32-arbiter-wrapper"
/* Sixth, explicit OPT-IN identity: the same pinned prefix, the same real SVC #0x21
 * answer and the same four wrapper words, followed by the five ORIGINAL caller
 * words the real code runs once that wrapper returns
 * (docs/evidence/runtime/arbiter-caller-c-v1/static-next-words-v1/words.json,
 * code sha256 961dd77c...0018):
 *   0x0012aac4 e2000102  and r0,r0,#0x80000000  (imm 2 ROR 2, S=0: NZCV intact)
 *   0x0012aac8 e3500000  cmp r0,#0               (real NZCV)
 *   0x0012aacc a59d0000  ldrge r0,[sp]           (GE = N==V only)
 *   0x0012aad0 a5840000  strge r0,[r4]           (the caller's DATA global)
 *   0x0012aad4 e8bd8038  pop {r3,r4,r5,pc}       (pc from the saved LR slot)
 * and then an honest stop at the restored PC 0x0012aae4.  0x0012aad8 is the
 * literal 0x00d41058 (never executed) and 0x0012aadc is another helper's entry
 * (not part of this target).  The wrapper profile above keeps stopping at
 * 0x0012aac4 exactly as before: nothing that already selects it starts running
 * the caller. */
#define GR_ENTRY_ARBITER_CALLER_BACKEND_NAME "entry-a32-arbiter-caller"
/* Seventh, explicit OPT-IN identity: the same pinned prefix, the same real SVC
 * #0x21 answer, the same four wrapper words and the same five ORIGINAL caller
 * words, followed by the five pinned ORIGINAL helper words the real code runs at
 * the caller's restored PC 0x0012aae4
 * (docs/evidence/runtime/device-arbiter-caller-v1/static-helper-disassembly-v1,
 * code sha256 961dd77c...0018):
 *   0x0012aae4 eb000024  bl 0x0012ab7c            (link 0x0012aae8)
 *   0x0012ab7c ee1d0f70  mrc p15,0,r0,c13,c0,3   (TPIDRUR0: the ONLY whitelisted
 *                                                  CP15 field; no host MRC and
 *                                                  no other coprocessor read)
 *   0x0012ab80 e59f1004  ldr r1,[pc,#4]          (literal @0x0012ab8c)
 *   0x0012ab84 e5810004  str r0,[r1,#4]          (the caller's DATA word)
 *   0x0012ab88 e12fff1e  bx lr                   (the REAL LR decides PC/state)
 * and then an honest stop at the PC that LR selected (0x0012aae8), which is not
 * fetched.  The MRC answer is the BASE VA OF THE ONE MAPPED TLS REGION this
 * session owns (resolved from the guest map, never a constant and never the
 * Vita host's TLS); the run is therefore only openable when the session was
 * opened with the explicit per-session main-thread TLS profile.  The wrapper
 * (four words), caller (five words, hard stop), kernel, platform and BSS/ctor
 * profiles keep their exact previous stops: nothing that already selects them
 * starts executing this helper. */
#define GR_ENTRY_ARBITER_TLS_BACKEND_NAME "entry-a32-arbiter-tls"
/* Eighth, explicit OPT-IN identity and the newest profile: everything the
 * arbiter-TLS profile really does (pinned entry/BSS/ctor/platform prefix, real
 * SVC #0x21 through the per-run object table, four wrapper words, five caller
 * words, five helper words and the ONE session-owned mapped TLS region) and then
 * a real CONTINUOUS A32 stage.  Once the helper's own `bx` has committed a legal
 * ARM PC, that stage keeps executing the ORIGINAL instruction stream: it fetches
 * each word from the region the guest map really enumerates as executable and
 * decodes a documented A32 subset (the sixteen conditions, data processing with
 * the real shifter, B/BL/BX, word LDR/STR, PUSH/POP and word LDREX/STREX with a
 * real reservation), until the first genuinely unsupported encoding, user-mode
 * SVC, unsupported memory form or the semantic budget.
 *
 * It has NO per-PC pin table and it does not stop because the PC changed.  It is
 * not a general ARM/Thumb interpreter; Thumb stays unsupported and a Thumb target
 * is committed and then stopped by the runtime's existing policy.  Every older
 * profile keeps its exact previous stop, and this profile is only reachable
 * through its own initialiser/ops identity. */
#define GR_ENTRY_STARTUP_BACKEND_NAME "entry-a32-startup-continuous"
#define GR_ENTRY_MAX_SEMANTIC_STEPS 3000000u
#define GR_ENTRY_CPU_REGS 16u
#define GR_ENTRY_ENTRY_PC GR_CODE_VA /* 0x00100000: original ARM entry */
#define GR_ENTRY_RETURN_PC 0x00100004u /* BL link address; next block unsupported */
#define GR_ENTRY_CTOR_RETURN_PC 0x00100008u /* ctor's POP {r4,pc} target: next unsupported */
/* The platform-init prefix does NOT stop at 0x00100008: that word is the next
 * pinned BL there.  Its stop is the SVC itself. */
#define GR_ENTRY_PLATFORM_SVC_PC 0x0012b114u /* svc #0x21 (CreateAddressArbiter) */
#define GR_ENTRY_PLATFORM_SVC_NUMBER 0x21u
/* Initialized-data global the zero branch depends on, reached through the
 * literal at 0x0012aad8 (`ldr r4,[pc,#0x2c]` then `ldr r0,[r4]`).  Reading it is
 * a real initialized-data read, not a BSS assumption of zero; the pinned value
 * below is the word actually observed in the original image at file offset
 * 0xc41058.  See docs/evidence/runtime/psv-platform-init-svc-prefix-model/. */
#define GR_ENTRY_PLATFORM_DATA_VA 0x00d41058u
#define GR_ENTRY_PLATFORM_DATA_INITIAL 0x00000000u
/* Canary handed to gr_hle_invoke_v1() as the "Result" slot.  A refusal must
 * leave it untouched, which is how the witness proves that no fabricated
 * ResultSuccess 0 entered the guest state. */
#define GR_ENTRY_SVC_RET_CANARY 0xdeadbeefu
/* Hard bound on the per-run SVC witness ring; svc_attempts stays exact. */
#define GR_ENTRY_SVC_WITNESS 8u

/* Explicit main-stack launch policy (not an exheader/hardware measurement).
 *
 * `ctr-main-stack-10000000` says: map the title's exheader-declared stack size
 * (+0x1C) as owned read/write storage ending at 0x10000000 and mark SP known at
 * that top.  The top follows the repository's existing kernel/loader model of
 * HEAP_VADDR_END = 0x08000000 + 0x08000000 (tools/mhxx/kernel_3ds.py, which
 * code_boot.py already uses to place the canonical stack at
 * HEAP_VADDR_END - stack_size).  It is a launch policy, not a measured hardware
 * stack pointer; a launch that does not select this profile keeps the old
 * stack-less behaviour. */
#define GR_ENTRY_CTOR_STACK_PROFILE 1u
#define GR_ENTRY_CTOR_STACK_TOP 0x10000000u
#define GR_ENTRY_CTOR_STACK_VA_MAX GR_ENTRY_CTOR_STACK_TOP
#define GR_ENTRY_CTOR_STACK_HEAP_BASE 0x08000000u
#define GR_ENTRY_CTOR_STACK_NAME "ctr-main-stack-10000000"

/* Explicit launch description.  Only these fields may be guest-known before the
 * first semantic step; everything else is unknown by construction.  A NULL
 * launch means "the pinned original entry": pc = 0x00100000, ARM state, no
 * register or flag known. */
typedef struct {
    uint32_t pc;      /* initial PC; must be one of the supported dispatch PCs */
    uint32_t r[GR_ENTRY_CPU_REGS]; /* launch-supplied register values (r[15] reserved) */
    uint32_t r_known_mask;         /* bit i: r[i] is guest-known at launch        */
    uint32_t cpsr_nzcv;            /* bit3 N, bit2 Z, bit1 C, bit0 V              */
    uint8_t cpsr_known;            /* which of those four bits are known          */
} gr_entry_launch;

/* Bounded witness of one user-mode SVC boundary reached by the platform-init
 * prefix.  `cpu_unchanged` is a real before/after snapshot comparison of the
 * CPU execution state (PC, raw registers, known-mask, ARM/T/state-known,
 * NZCV/known, semantic steps, guest-write count, BSS/stack known counts) taken
 * immediately around the HLE seam call.  Diagnostic fields (svc_attempts,
 * record count, terminal flag) are excluded from the comparison because they
 * legitimately change.  `ret_before`/`ret_after` record the actual local return
 * buffer value; `ret_buffer_changed` is 1 iff they differ (real comparison, not
 * a claim about detecting same-value write counts).  The record does NOT claim
 * to have measured all guest-memory writes; memory integrity is verified by a
 * separate test that snapshots the full owned data/BSS/stack via gr_map_read. */
typedef struct {
    uint32_t svc_number;   /* 0x21, taken from the real instruction word     */
    uint32_t pc;           /* the svc's own PC; also the stop PC             */
    uint32_t r[4];         /* actual guest argument-register values          */
    uint32_t r_known_mask; /* bits 0..3: which of those values were known    */
    uint32_t hle_result;   /* gr_hle_result observed from the seam           */
    uint32_t ret_before;   /* ret-slot value captured before the seam call   */
    uint32_t ret_after;    /* ret-slot value captured immediately after      */
    uint8_t  ret_buffer_changed; /* 1 if ret_before != ret_after            */
    uint8_t  cpu_unchanged;      /* 1 = CPU snapshot identical across seam   */
    /* v2 output contract as ACTUALLY committed by the backend.  out_value_mask
     * /out_write_mask are the response masks (0 for a refusal and for every
     * legacy ctx-less call).  r_after/r_known_mask_after are the registers and
     * knownness after the caller committed write_mask, so before/after are both
     * real observations.  `handle` is the r1 value the service published (0 =
     * none).  ret_before/ret_after stay the legacy local buffer and are NEVER
     * used as proof that the v2 answer was written. */
    uint32_t out_value_mask;
    uint32_t out_write_mask;
    uint32_t r_after[4];
    uint32_t r_known_mask_after;
    uint32_t handle;
    /* Typed object table state immediately after the seam call. */
    uint32_t kernel_live;
    uint32_t kernel_created;
    uint32_t kernel_closed;
    /* Explicit commit receipt.  `committed` is 1 ONLY when this answer's real
     * registry creation and its register writes both succeeded.  It exists
     * because cpu_unchanged is a seam-bracket comparison: a successful v2 answer
     * is CPU-neutral AT THE SEAM and commits afterwards, so cpu_unchanged alone
     * would make a success look like "nothing changed at all".  A refused answer
     * is committed == 0 with no object allocated. */
    uint8_t committed;
    /* 1 = the legacy ctx-less v1 seam really used its local uint32 return
     * buffer, so ret_before/ret_after/ret_buffer_changed are observations.
     * 0 = the v2 seam has no such buffer: those three fields are NOT APPLICABLE
     * and must be reported as null/absent, never as a constant canary proving
     * "not written". */
    uint8_t ret_buffer_present;
    /* 1 = this record really published a handle (the CreateAddressArbiter answer).
     * 0 = the record has NO handle at all and its `handle` field must be read as NOT
     * APPLICABLE, never as a fabricated zero handle (SVC #0x02 publishes no object).
     * Host-only witness field: the device state document keeps its exact schema. */
    uint8_t handle_present;
} gr_entry_svc_record;

/* Bounded snapshot for reporting and for the portable fixtures.  Unknown
 * registers/flags are reported as unknown through the masks, never as 0. */
typedef struct {
    const char *backend;
    uint32_t pc;
    uint8_t arm_state;   /* 1 = ARM, 0 = a Thumb target was observed (unsupported) */
    uint8_t state_known;
    uint32_t r[GR_ENTRY_CPU_REGS];
    uint32_t r_known_mask;
    uint32_t cpsr_nzcv;
    uint8_t cpsr_known;
    /* Software guest FPSCR: raw bits plus whether the guest really established
     * them.  It starts UNKNOWN (a zeroed calloc slot is not a known zero) and only
     * a supported VMSR of the one modelled value can make it known.  No host VMSR,
     * VMRS, CP15 instruction or host FP environment is involved anywhere.  This is
     * a HOST witness: the device state document keeps its exact schema. */
    uint32_t fpscr_raw;
    uint8_t fpscr_known;
    uint32_t semantic_steps; /* completed semantic slots (this backend lifetime) */
    uint32_t memory_writes;  /* successful guest word stores                   */
    uint32_t bss_va;
    uint32_t bss_bytes;
    uint32_t bss_words;
    uint32_t bss_words_known;
    /* 0 = BSS-only fragment (stop 0x00100004), 1 = ctor+stack (stop 0x00100008),
     * 2 = platform-init prefix (stop at the SVC #0x21 at 0x0012b114) */
    uint8_t entry_mode;
    uint32_t stack_va;
    uint32_t stack_bytes;
    uint32_t stack_words;
    uint32_t stack_words_known;
    /* Bounded witness of stores into already-known BSS words (the ctor rewrites).
     * Ring of at most 8; unique-known accounting is separate (see bss_words_known). */
    struct {
        uint32_t va;
        uint32_t value;
    } bss_rewrites[8];
    uint8_t bss_rewrite_count;
    /* Read-only provenance bookkeeping: active PUSH records.  A balanced frame
     * must leave this at zero; it is exposed for tests only.  The platform-init
     * prefix deliberately ends with PARTIAL frames (three nested callers are
     * still live when its SVC is refused), so a non-zero value here is the
     * honest report of that stop, not a leak. */
    uint32_t live_record_count;
    /* Initialized data word observed by `ldr r0,[r4]` on the pinned prefix path
     * (0 valid = never observed).  This is the word the BNE decision was made
     * on; it is reported, never assumed. */
    uint32_t data_word_va;
    uint32_t data_word_value;
    uint8_t data_word_valid;
    /* Bounded user-mode SVC witness (at most 8; svc_attempts is the true total).
     * Every field is observed at the seam: no field is filled with a fabricated
     * Result 0 or a plausible handle. */
    gr_entry_svc_record svc_records[GR_ENTRY_SVC_WITNESS];
    uint8_t svc_record_count;
    uint32_t svc_attempts;
    /* Explicit kernel-SVC profile: live typed object registry as the table
     * itself reports it, plus a real lookup of the last handle the service
     * published.  All zero when the profile is not enabled. */
    uint8_t kernel_profile;
    uint32_t kernel_capacity;
    uint32_t kernel_live;
    uint32_t kernel_created;
    uint32_t kernel_closed;
    uint32_t kernel_last_handle;
    uint8_t kernel_last_handle_live; /* 1 = lookup of that handle succeeded */
    uint32_t kernel_last_kind;       /* gr_ko_kind of that live object       */
    /* Explicit opt-in arbiter-wrapper profile.  wrapper_profile is 1 only for
     * gr_backend_entry_arbiter_wrapper_ops; wrapper_svc_answered is 1 once this
     * run's CreateAddressArbiter svc was really committed (so it can never be
     * answered twice); wrapper_steps counts how many of the four wrapper words
     * really executed (0..4); wrapper_outptr is the out-slot pointer the
     * wrapper's own LDR read (valid only when wrapper_outptr_valid is 1).  All
     * zero for every other profile. */
    uint8_t wrapper_profile;
    uint8_t wrapper_svc_answered;
    uint8_t wrapper_outptr_valid;
    uint8_t wrapper_steps;
    uint32_t wrapper_outptr;
    /* Explicit opt-in arbiter-caller profile (backend_entry_caller.c): the wrapper
     * profile PLUS the five original caller words the real code runs after that
     * wrapper's bx returns.  caller_stage is 1 only once the wrapper's REAL bx
     * committed 0x0012aac4 as PC; caller_steps counts how many of the five words
     * really retired (0..5, one slot each, a false condition included);
     * caller_ge_valid/caller_ge are the real GE decode (N == V, only N and V are
     * consulted) the two conditional words used; caller_load_* is the stack word
     * LDRGE read; caller_data_* is the DATA store STRGE committed, its value and
     * the write epoch before/after -- caller_data_epoch_valid is 0 when that
     * region carries no epoch identity (the all-known DATA copy has none), so 0
     * there never claims a write happened; caller_pop_pc/caller_pop_sp are the PC
     * the saved LR stack slot really restored and the SP after the POP.  All zero
     * for every other profile. */
    uint8_t caller_profile;
    uint8_t caller_stage;
    uint8_t caller_ge_valid;
    uint8_t caller_ge;
    uint8_t caller_load_valid;
    uint8_t caller_data_valid;
    uint8_t caller_data_epoch_valid;
    uint8_t caller_steps;
    uint32_t caller_load_va;
    uint32_t caller_load_value;
    uint32_t caller_data_va;
    uint32_t caller_data_value;
    uint32_t caller_data_epoch_before;
    uint32_t caller_data_epoch_after;
    uint32_t caller_pop_pc;
    uint32_t caller_pop_sp;
    /* Explicit opt-in arbiter-TLS profile (backend_entry_tls.c): the caller
     * profile PLUS the five pinned original helper words at
     * 0x0012aae4..0x0012ab88, entered ONLY after the caller stage's five words
     * really retired and its POP restored 0x0012aae4 as PC (tls_profile).
     * tls_steps counts the five words that really retired (0..5, one slot each).
     * tls_mrc_valid/tls_va/tls_len: the TPIDRUR0 read this run answered and the
     * base VA/bytes of the ONE mapped TLS region it came from (never a constant).
     * tls_ldr_*: the literal the helper's own LDR really read.  tls_str_*: the
     * DATA word the STR committed through the guest map, its value and the write
     * epoch before/after (tls_store_epoch_valid is 0 when that region carries no
     * epoch identity -- the all-known DATA copy has none -- so 0 there never
     * claims a write happened).  tls_bx_*: the PC the helper's REAL LR selected;
     * the stage then stops there without fetching it.  All zero for every other
     * profile. */
    uint8_t tls_profile;
    uint8_t tls_steps;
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
    /* NEW continuous A32 startup stage ("entry-a32-startup-continuous").  Every
     * field stays zero for every other profile: only the startup initialiser sets
     * startup_profile, and startup_active becomes 1 only when the arbiter-TLS
     * helper's own real bx committed a legal ARM PC.
     *
     * startup_halt is the explicit latch of a GENERIC unsupported stop (unknown
     * encoding / user-mode SVC / unsupported memory form), so a repeated step
     * costs zero slots and does not even fetch; a FAULT never latches, because an
     * atomic zero-slot refusal must stay correctable and retryable.
     * startup_steps counts only the words this stage really retired (a
     * false-condition word does count -- it retired; it simply read no operand and
     * no memory).  startup_fetches counts successful instruction fetches.
     *
     * The excl_* block is this run's whole exclusive monitor: the owning
     * instance's real id, the guest word's VA, that word's write epoch when the
     * reservation was taken, the identity (base/length) of the backing it was
     * taken on, the real counters, and the last observed architectural outcome
     * (excl_last_ok 1 = stored, 0 = architectural exclusive failure; meaningful
     * only when excl_last_state_valid is 1). */
    uint8_t startup_profile;
    uint8_t startup_active;
    uint8_t startup_halt;
    uint8_t startup_halt_kind;
    uint8_t startup_last_cond;
    uint8_t startup_last_cond_false;
    uint8_t excl_reserved;
    uint8_t excl_last_state_valid;
    uint8_t excl_last_ok;
    uint32_t startup_steps;
    uint32_t startup_fetches;
    uint32_t startup_last_pc;
    uint32_t startup_cond_false_slots;
    uint32_t excl_owner;
    uint32_t excl_va;
    uint32_t excl_epoch;
    uint32_t excl_region_va;
    uint32_t excl_region_len;
    uint32_t excl_acquired;
    uint32_t excl_succeeded;
    uint32_t excl_failed;
    uint32_t excl_cleared;
    uint32_t excl_last_va;
    /* HOST-ONLY receipt of the SVC #0x02 QueryMemory seam of the continuous stage.
     * It is filled only for an instance whose own initialiser set startup_profile,
     * and it adds no field to the device state document: this is a test/host witness,
     * never a device receipt.  mq_model_usable says whether this run's compat-kernel
     * memory model validated at open; mq_attempts/mq_refused are the real counts of
     * query attempts and refusals; mq_last_valid says whether the MOST RECENT attempt
     * committed, while the mq_last_* values always describe the last COMMITTED answer
     * (R1..R5 plus the extra R4/R5 slots, which the bounded SVC record deliberately
     * does not carry).  Nothing here is synthesised: 0 is only ever reported when it
     * is the real observed value. */
    uint8_t mq_model_usable;
    uint8_t mq_last_valid;
    uint8_t mq_last_vma;
    uint32_t mq_attempts;
    uint32_t mq_refused;
    uint32_t mq_last_addr;
    uint32_t mq_last_base;
    uint32_t mq_last_size;
    uint32_t mq_last_perm;
    uint32_t mq_last_state;
    uint32_t mq_last_flags;
    uint32_t mq_r4;
    uint32_t mq_r5;
    /* HOST-ONLY receipt of the SVC #0x2B GetProcessInfo seam of the continuous stage
     * (backend_entry_process_info.c).  Filled only for an instance whose own
     * initialiser set startup_profile, and it adds NO field to the device state
     * document: this is a test/host witness, never a device receipt.
     *
     * pi_bound/pi_generation name the guest-process descriptor this run really pinned
     * (NULL/0 for every earlier profile and for a session that binds none);
     * pi_ready/pi_program_id_known/pi_release_known report which policy facts the
     * verified exheader really supplied -- an unready descriptor answers nothing and
     * is never reported as a known 0 or a default 0x22E.  pi_offset_low/high are the
     * prepared type-20 answer (a u32 difference and its zero extension), and
     * pi_attempts/pi_refused are the real counts of query attempts and refusals;
     * pi_last_valid says whether the MOST RECENT attempt committed, while the other
     * pi_last_* fields always describe the last COMMITTED answer. */
    uint8_t pi_bound;
    uint8_t pi_ready;
    uint8_t pi_program_id_known;
    uint8_t pi_release_known;
    uint8_t pi_last_valid;
    uint32_t pi_generation;
    uint64_t pi_program_id;
    uint32_t pi_release_raw;
    uint32_t pi_release_off;
    uint32_t pi_kernel_version;
    uint32_t pi_linear_base;
    uint32_t pi_offset_low;
    uint32_t pi_offset_high;
    uint32_t pi_attempts;
    uint32_t pi_refused;
    uint32_t pi_last_handle;
    uint32_t pi_last_type;
    uint32_t pi_last_low;
    uint32_t pi_last_high;
    /* HOST-ONLY receipt of the compat-service seam (backend_entry_srv_connect.c /
     * backend_entry_srv_ipc.c).  Like the mq_/pi_ blocks above, these fields add NO
     * field to the device state document and are filled only for a run that really
     * published a service context; the memset in gr_backend_entry_witness() zeroes them
     * for every other profile, so a run without services reports "nothing happened",
     * never a plausible zero handle.  Every name and type here is the field the two
     * witness functions already assign -- no invented getter, no extra device state.
     *
     * The counts stay SEPARATE on purpose and are never summed: srv_connect_* counts
     * ConnectToPort attempts/commits/refusals, srv_ipc_* counts the SendSyncRequest32
     * transport, srv_call_count counts endpoint commands really handled, and
     * srv_kernel_* is the reply ledger's own word/byte/commit accounting.
     * srv_reply_* is what the ORIGINAL `ldrge r0,[r4,#4]` loads back; the transport
     * Result in R0 is a different fact and is not reported here.
     * srv_session_live is the diagnostic "at least one ClientSession exists" flag (it
     * gates nothing), srv_session_handle/srv_last_handle is the MOST RECENT handle, and
     * srv_endpoint_id 0 means NO endpoint (GR_SRV_ENDPOINT_INVALID), never an object. */
    uint8_t srv_profile;
    uint8_t srv_model_ready;
    uint8_t srv_endpoint_registered;
    uint8_t srv_session_live;
    uint8_t srv_ipc_last_valid;
    uint8_t srv_reply_committed;
    uint32_t srv_endpoint_id;
    uint32_t srv_pid;
    uint32_t srv_pid_owner_generation;
    uint32_t srv_session_handle;
    uint32_t srv_connect_attempts;
    uint32_t srv_connect_ok;
    uint32_t srv_connect_refused;
    uint32_t srv_last_handle;
    uint32_t srv_name_va;
    uint32_t srv_ipc_attempts;
    uint32_t srv_ipc_ok;
    uint32_t srv_ipc_refused;
    uint32_t srv_call_count;
    uint32_t srv_packet[3];
    uint32_t srv_reply_va;
    uint32_t srv_reply_word[2];
    uint32_t srv_kernel_words;
    uint32_t srv_kernel_bytes;
    uint32_t srv_kernel_commits;
    /* HOST-ONLY generic LOAD receipt: the mirror of the backend's private srv_load_*
     * block, added to the SAME bounded witness so the observation is reportable without
     * adding ONE field to the device state document and without inventing any new
     * "known" state.  `srv_load_valid` is 1 only for a word load that really succeeded
     * AND matched this run's CURRENT kernel-reply receipt at replyVA + 4 (the word the
     * original `ldrge r0,[r4,#4]` reads); the five values are what that instruction
     * actually left behind -- its own PC, the VA the map really read, the destination
     * register, the loaded value and that word's write epoch under this instance's real
     * owner id.  They are the observation as it happened, NOT a re-read of the word, so
     * a later guest store cannot rewrite the history of a load that already executed;
     * the map receipt rule (a guest overwrite invalidates the receipt) is what keeps the
     * claim honest at record time.  A run whose reply was never consumed by such a load
     * reports 0 / 0x00000000 for all six -- never a plausible PC and never a value
     * inferred from R0, which the transport wrote separately. */
    uint8_t srv_load_valid;
    uint32_t srv_load_pc;
    uint32_t srv_load_va;
    uint32_t srv_load_rd;
    uint32_t srv_load_value;
    uint32_t srv_load_epoch;
} gr_entry_witness;

extern const gr_backend_ops gr_backend_entry_ops;
extern const gr_backend_ops gr_backend_entry_ctor_ops;
extern const gr_backend_ops gr_backend_entry_platform_ops;
extern const gr_backend_ops gr_backend_entry_kernel_ops;
/* Fifth, explicit opt-in identity: kernel SVC answer + the four pinned wrapper
 * words after it, then an honest stop at the real LR target. */
extern const gr_backend_ops gr_backend_entry_arbiter_wrapper_ops;
/* Sixth, explicit opt-in identity: the wrapper profile plus the five pinned caller
 * words, then an honest stop at the PC the saved LR slot restores. */
extern const gr_backend_ops gr_backend_entry_arbiter_caller_ops;
/* Seventh, explicit opt-in identity: the caller profile plus the five pinned
 * helper words that really read TPIDRUR0 and publish the mapped TLS base VA.
 * It requires the explicit per-session main-thread TLS profile (runtime_run.h);
 * the caller profile above keeps stopping at 0x0012aae4 exactly as before. */
/* Eighth, explicit opt-in identity: the arbiter-TLS profile PLUS the continuous
 * A32 stage described above.  It additionally requires the session-owned BSS
 * write-identity array (see gr_session_open_with_specs_startup in runtime_run.h),
 * because a reservation on BSS memory that could not observe a later same-value
 * write would be a fake monitor. */
extern const gr_backend_ops gr_backend_entry_startup_ops;
extern const gr_backend_ops gr_backend_entry_arbiter_tls_ops;

/* Same backend with an explicit launch description (see above).  Production
 * launch goes through gr_backend_entry_ops.init; this constructor exists so the
 * portable fixtures can prove that unknown registers/flags and mid-fragment
 * faults fail closed without inventing guest values. */
gr_status gr_backend_entry_init(void **self, const gr_map *map, const gr_log *log,
                                const gr_entry_launch *launch, char *why, size_t why_len);

/* Constructor+stack backend: the same shared CPU/dispatcher extended with the
 * pinned 0x00100004 -> 0x00127AE0 constructor, the 0x002E5A4C getter, the two
 * zero-branch helpers and the main-stack PUSH/POP transfer.  It requires exactly
 * one GR_REGION_STACK region under the ctr-main-stack-10000000 policy and stops
 * honestly at 0x00100008.  Existing launch members keep their meaning; the
 * stack is supplied by the mapped profile, not by a zeroed config slot. */
gr_status gr_backend_entry_ctor_init(void **self, const gr_map *map, const gr_log *log,
                                     char *why, size_t why_len);
gr_status gr_backend_entry_ctor_init_with_launch(void **self, const gr_map *map,
                                                 const gr_log *log,
                                                 const gr_entry_launch *launch, char *why,
                                                 size_t why_len);

/* Platform-init prefix backend: the SAME dispatcher and the same shared CPU /
 * stack model as the ctor backend, plus the pinned words of
 * 0x00100008 -> 0x002e5ee0 -> 0x0012aadc -> 0x0012aaa0 -> 0x0012b110 -> the SVC
 * at 0x0012b114, its literal 0x0012aad8 = 0x00d41058 and the initialized data
 * word at 0x00d41058 (pinned at init; the load itself takes the CURRENT mapped
 * word, so a mutated global changes the branch instead of being hidden).
 *
 * It takes the same ctr-main-stack-10000000 profile requirement.  At the SVC it
 * builds a real gr_svc_request_v1 (PC + actual r0..r3 + per-register knownness)
 * and calls gr_hle_invoke_v1(); because no 3DS service exists, the request is
 * refused and NOTHING changes: PC stays 0x0012b114, r0..r3, SP, flags, guest
 * memory and the semantic-step count are exactly what they were before the
 * seam, and the SVC slot is never counted as an executed instruction.  The stop
 * is GR_E_BACKEND_UNSUPPORTED: an un-implemented SVC is not progress. */
gr_status gr_backend_entry_platform_init(void **self, const gr_map *map, const gr_log *log,
                                         char *why, size_t why_len);
gr_status gr_backend_entry_platform_init_with_launch(void **self, const gr_map *map,
                                                     const gr_log *log,
                                                     const gr_entry_launch *launch, char *why,
                                                     size_t why_len);

/* Explicit opt-in kernel-SVC profile: the same dispatcher, stack requirement and
 * pinned prefix as the platform backend, plus a per-run typed kernel object
 * table.  At 0x0012b114 it builds a gr_svc_request_v2 carrying that run's HLE
 * context, and only a real AddressArbiter allocation commits r0=Result and
 * r1=handle (PC then advances to 0x0012b118, where the dispatcher stops honestly
 * as unsupported).  A refusal leaves PC, registers, knownness and the object
 * table untouched and consumes no semantic slot.  The table is owned by this
 * backend instance and destroyed once at gr_backend_entry_fini(). */
gr_status gr_backend_entry_kernel_init(void **self, const gr_map *map, const gr_log *log,
                                       char *why, size_t why_len);
gr_status gr_backend_entry_kernel_init_with_launch(void **self, const gr_map *map,
                                                   const gr_log *log,
                                                   const gr_entry_launch *launch, char *why,
                                                   size_t why_len);

/* Explicit opt-in arbiter-wrapper profile: the kernel initialiser plus a
 * verification of the four pinned wrapper words at 0x0012b118..0x0012b124.
 * A word that is not the original one is a pin mismatch at init, before any
 * guest state can move.  At 0x0012b114 the SVC is answered exactly once through
 * the v2 output contract (real Result 0 + real handle, one semantic slot); the
 * profile then re-opens execution so each of the four wrapper words runs as its
 * own semantic slot, each one re-verified, decoded and bounds/permission checked
 * before it commits.  Execution stops with UNSUPPORTED at the LR target
 * (0x0012aac4): the caller is not modelled, and nothing after it is executed. */
gr_status gr_backend_entry_arbiter_wrapper_init(void **self, const gr_map *map, const gr_log *log,
                                                char *why, size_t why_len);
gr_status gr_backend_entry_arbiter_wrapper_init_with_launch(void **self, const gr_map *map,
                                                            const gr_log *log,
                                                            const gr_entry_launch *launch,
                                                            char *why, size_t why_len);

/* Explicit opt-in arbiter-caller profile: the wrapper initialiser plus a
 * verification of the five pinned caller words at 0x0012aac4..0x0012aad4.  A word
 * that is not the original one is a pin mismatch at init, before any guest state
 * can move.  After the wrapper's bx really commits 0x0012aac4 as PC the five words
 * run as their own semantic slots (and r0,r0,#0x80000000 / cmp r0,#0 /
 * ldrge r0,[sp] / strge r0,[r4] / pop {r3,r4,r5,pc}); the POP restores the saved
 * LR from the real stack and the run then stops with UNSUPPORTED at that PC.  An
 * LR target other than 0x0012aac4 is never resumed. */
gr_status gr_backend_entry_arbiter_caller_init(void **self, const gr_map *map, const gr_log *log,
                                              char *why, size_t why_len);
gr_status gr_backend_entry_arbiter_caller_init_with_launch(void **self, const gr_map *map,
                                                           const gr_log *log,
                                                           const gr_entry_launch *launch,
                                                           char *why, size_t why_len);

/* Explicit opt-in arbiter-TLS profile: the caller initialiser plus a verification
 * of the five pinned helper words at 0x0012aae4..0x0012ab88 AND of the one
 * mapped TLS region this session owns (kind GR_REGION_TLS, exact VA/bytes of the
 * pinned TLS slot, real read AND write backing, word-granular tracked knownness).
 * A changed helper word is a pin mismatch; a missing/duplicate TLS region, a
 * declared-but-unbacked slot or a wrong launch profile is refused BEFORE any
 * guest state moves, so the profile can never fabricate a TPIDRUR0 value.  After
 * the five words the run stops honestly at the PC the helper's real LR selected. */
gr_status gr_backend_entry_arbiter_tls_init(void **self, const gr_map *map, const gr_log *log,
                                            char *why, size_t why_len);
gr_status gr_backend_entry_arbiter_tls_init_with_launch(void **self, const gr_map *map,
                                                        const gr_log *log,
                                                        const gr_entry_launch *launch, char *why,
                                                        size_t why_len);

/* Explicit opt-in continuous-startup profile: the TLS initialiser PLUS the
 * requirement that the session's BSS region carries real per-word write identity.
 * A session opened without that array is refused HERE, before any guest byte can
 * move.  Opening it executes nothing: the continuous stage activates only when
 * the TLS helper's own real bx committed a legal ARM PC. */
gr_status gr_backend_entry_startup_init(void **self, const gr_map *map, const gr_log *log,
                                        char *why, size_t why_len);
gr_status gr_backend_entry_startup_init_with_launch(void **self, const gr_map *map,
                                                    const gr_log *log,
                                                    const gr_entry_launch *launch, char *why,
                                                    size_t why_len);
gr_status gr_backend_entry_witness(const void *self, gr_entry_witness *out);
void gr_backend_entry_fini(void *self);

#endif /* MHXX_BACKEND_ENTRY_H */
