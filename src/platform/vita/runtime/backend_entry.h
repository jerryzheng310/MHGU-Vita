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
 *   target is reported as unsupported; Thumb is never claimed to work.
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
#define GR_ENTRY_MAX_SEMANTIC_STEPS 3000000u
#define GR_ENTRY_CPU_REGS 16u
#define GR_ENTRY_ENTRY_PC GR_CODE_VA /* 0x00100000: original ARM entry */
#define GR_ENTRY_RETURN_PC 0x00100004u /* BL link address; next block unsupported */
#define GR_ENTRY_CTOR_RETURN_PC 0x00100008u /* ctor's POP {r4,pc} target: next unsupported */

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
    uint32_t semantic_steps; /* completed semantic slots (this backend lifetime) */
    uint32_t memory_writes;  /* successful guest word stores                   */
    uint32_t bss_va;
    uint32_t bss_bytes;
    uint32_t bss_words;
    uint32_t bss_words_known;
    /* 0 = BSS-only fragment (stop 0x00100004), 1 = ctor+stack (stop 0x00100008) */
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
     * must leave this at zero; it is exposed for tests only. */
    uint32_t live_record_count;
} gr_entry_witness;

extern const gr_backend_ops gr_backend_entry_ops;
extern const gr_backend_ops gr_backend_entry_ctor_ops;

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
gr_status gr_backend_entry_witness(const void *self, gr_entry_witness *out);
void gr_backend_entry_fini(void *self);

#endif /* MHXX_BACKEND_ENTRY_H */
