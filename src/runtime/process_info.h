/* Compatible-kernel guest-PROCESS descriptor for SVC #0x2B (GetProcessInfo).
 *
 * WHAT THIS IS
 *   The original code at 0x0012BA7C..0x0012BAB4 asks the kernel for one piece of
 *   information about the CURRENT PROCESS:
 *
 *     0x0012BA7C  ldr r0,[pc,#52]   ; literal 0x00CA1AB4 -> the image word 0xFFFF8001
 *     0x0012BA80  push {lr}         ; canonical single PUSH (str lr,[sp,#-4]!)
 *     0x0012BA84  sub sp,sp,#12
 *     0x0012BA88  mov r2,#20        ; ProcessInfoType 20 = LINEAR_BASE_ADDR_OFFSET
 *     0x0012BA8C  ldr r1,[r0]       ; r1 = the value at 0x00CA1AB4 = 0xFFFF8001
 *     0x0012BA90  mov r0,sp         ; R0 = the caller's own out buffer
 *     0x0012BA94  bl 0x0012C254     ; the real wrapper: push {r0} / svc #0x2B /
 *                                   ; ldr r3,[sp] / str r1,[r3] / str r2,[r3,#4] /
 *                                   ; add sp,sp,#4 / bx lr
 *     0x0012BA98  and r1,r0,#0x80000000 / cmp r1,#0 / bllt 0x002E3EA0
 *     0x0012BAA4  ldr r1,[pc,#16]   ; literal 0x00D612D8
 *     0x0012BAA8  ldr r0,[sp]       ; the LOW word the service really returned
 *     0x0012BAAC  str r0,[r1,#4]    ; global store into 0x00D612DC
 *     0x0012BAB0  add sp,sp,#12
 *     0x0012BAB4  pop {pc}          ; canonical single POP (ldr pc,[sp],#4)
 *
 *   This header describes the ONE software-owned guest-process descriptor that
 *   answers that service: a per-session object built ONLY from the exheader bytes
 *   the loader already verified and from the address space/map the session really
 *   owns.
 *
 * WHAT THE ANSWER IS (PROPERTY, NOT MEMORY)
 *   Type 20 answers `FCRAM_PADDR - GetLinearHeapAreaAddress()` as a u32 subtraction
 *   that is then ZERO-EXTENDED to 64 bits (low word = the wrapped difference, high
 *   word = 0 -- never a sign extension):
 *
 *     exheader kernel-release descriptor  (word>>20)&0xFE0 == 0xFC0, exactly one,
 *                                         kernel_version = word & 0xFFFF
 *     kernel_version <  0x22C  -> linear heap base 0x14000000 (legacy)
 *     kernel_version >= 0x22C  -> linear heap base 0x30000000
 *     FCRAM address-policy origin       0x20000000
 *     answer = (uint32_t)(0x20000000u - linear_base), high = 0
 *
 *   For this title's real exheader (release record 0xFC00022E -> version 0x22E) the
 *   answer is low 0xF0000000, high 0.  That is the WHOLE claim.  This is an address
 *   CONVERSION PROPERTY of the compatible kernel, NOT an allocation: no linear
 *   range, size, page table or physical/GPU backing is registered, reserved or
 *   claimed, QueryMemory's managed domain is untouched and no ControlMemory is
 *   implemented.
 *
 * THE PROCESS OBJECT
 *   The object is owned once per session (gr_session embeds it and binds it into the
 *   session's gr_map through gr_map_bind_process()), has an explicit NON-ZERO,
 *   NON-REUSING software ownership generation (which is NOT a guest PID and NOT a
 *   HandleTable handle), a live/dead state, the parsed program id, the unique
 *   release descriptor with its index/raw/offset provenance, the address policy and
 *   the identity of the mapped main stack the policy implies.
 *
 * FAIL CLOSED, AND LEGACY HEADERS
 *   A wrong length, a missing/zero program id, a missing or AMBIGUOUS release
 *   descriptor, a malformed stack size or a stack that does not match the map all
 *   leave `ready == 0`: the descriptor still exists (so a synthetic legacy header
 *   never breaks an older startup open) but SVC #0x2B refuses atomically.  It is
 *   never answered with 0 and never with a default 0x22E.  Exheader bytes are a
 *   compatibility-policy input, not a firmware capture: this model makes no claim
 *   about which retail system the title ran on.
 *
 * The handle check is equally strict: only the current-PROCESS pseudo handle
 * 0xFFFF8001 is accepted.  The current-THREAD pseudo handle 0xFFFF8000, an arbiter
 * handle (1..64), zero and an unknown value are all refused -- the pseudo handle is
 * an architectural identity, not the image word itself and not "whatever value the
 * RO copy happens to contain".
 */
#ifndef MHXX_PROCESS_INFO_H
#define MHXX_PROCESS_INFO_H

#include "guest_map.h"

#include <stddef.h>
#include <stdint.h>

/* Forward declaration only: the compat service context lives in srv_endpoint.h,
 * which is a policy over the guest map exactly like this header is.  The
 * descriptor names the ONE service context published for this process so the
 * backend can reach it through the map's existing process binding instead of
 * through new attributes or a global "current service" pointer. */
struct gr_srv_context;

/* Model identity/version: a model whose version is not this one is not the policy
 * this code implements and is refused instead of being interpreted. */
#define GR_PI_POLICY_VERSION 1u

/* libctru `include/3ds/svc.h`: the pseudo handle naming the CURRENT PROCESS.  It is
 * NOT a HandleTable entry (and not one of this runtime's arbiter handles). */
#define GR_PI_CUR_PROCESS_HANDLE 0xFFFF8001u
/* The CURRENT-THREAD pseudo handle: a different architectural identity, never the
 * process alias. */
#define GR_PI_CUR_THREAD_HANDLE 0xFFFF8000u
/* The only GetProcessInfo type this model answers. */
#define GR_PI_TYPE_LINEAR_BASE 20u

/* The user-mode SVC this model is reached through (`svc #0x2B`), its imm24 number and
 * the exact three-register output mask the answer contract requires (R0 Result, R1
 * low, R2 high).  They live here, next to the policy, so the adapter and the
 * dispatcher name the same service instead of repeating a literal. */
#define GR_PI_SVC_NUMBER 0x2Bu
#define GR_PI_SVC_WORD 0xEF00002Bu
#define GR_PI_OUT_ALL 0x07u

/* Where the policy facts come from inside the verified exheader (exactly 0x400
 * bytes: the ARM11 system-local caps carry the program id, the ARM11 kernel caps
 * carry the release descriptor and the kernel descriptor carries the stack size). */
#define GR_PI_EXHEADER_BYTES 0x400u
#define GR_PI_PROGRAM_ID_OFF 0x200u
#define GR_PI_PROGRAM_ID_BYTES 8u
#define GR_PI_STACK_SIZE_OFF 0x1Cu
#define GR_PI_KERNEL_CAPS_OFF 0x370u
#define GR_PI_KERNEL_CAPS_COUNT 28u
#define GR_PI_KERNEL_CAPS_END (GR_PI_KERNEL_CAPS_OFF + 4u * GR_PI_KERNEL_CAPS_COUNT)
/* kernel-release descriptor: type = word >> 20, (type & 0xFE0) == 0xFC0, and the
 * kernel version is the LOW 16 BITS of the same word. */
#define GR_PI_RELEASE_TYPE_MASK 0xFE0u
#define GR_PI_RELEASE_TYPE_VALUE 0xFC0u
#define GR_PI_RELEASE_VERSION_MASK 0xFFFFu
/* The two documented linear-heap bases and the version that switches between them. */
#define GR_PI_LINEAR_HEAP_LEGACY 0x14000000u
#define GR_PI_LINEAR_HEAP_NEW 0x30000000u
#define GR_PI_RELEASE_SWITCH 0x22Cu
/* FCRAM address-policy origin the type-20 difference is taken from. */
#define GR_PI_FCRAM_PADDR 0x20000000u
/* Main-stack placement policy of this compatible kernel: the title's declared stack
 * sits at the END of the modelled heap region. */
#define GR_PI_HEAP_BASE 0x08000000u
#define GR_PI_HEAP_END 0x10000000u
#define GR_PI_PAGE 0x1000u

/* Immutable init-time logical policy seed.  `gr_pi_init()` copies every fact it
 * verified out of the loader-verified exheader (and out of the live map) into this
 * block ONCE, before the ownership generation is published, and never refreshes it.
 * A later revalidation therefore has an INDEPENDENT copy of the policy: it compares
 * the descriptor's public fields against this seed AND recomputes the derived address
 * policy from the seed's release facts, instead of deriving "expected" values from the
 * very fields a caller might have mutated.  Array CONTENTS are not part of the seed
 * (a stack's bytes legitimately change); pointer identity, layout and knownness mode
 * are.  There is no padding memcmp and no hash anywhere: every comparison is a named
 * field. */
typedef struct {
    uint8_t program_id_known; /* ARM11 system-local caps really carried an id   */
    uint32_t program_id_off;  /* ... read from this exheader offset (0x200)     */
    uint64_t program_id;
    uint32_t exheader_len; /* the verified length the facts were read from      */
    uint8_t release_known;
    uint8_t release_index; /* 0..27: the ONE kernel-release descriptor word     */
    uint32_t release_raw;
    uint32_t release_off;
    uint32_t kernel_version;
    uint8_t stack_known;
    uint8_t stack_known_mode;
    uint8_t stack_granule;
    uint32_t stack_index;
    uint32_t stack_va;
    uint32_t stack_len;
    const uint8_t *stack_host;
    uint8_t *stack_whost;
    uint8_t *stack_known_array;
    uint32_t *stack_epoch;
    /* The service attachment, frozen at the moment it was published.  It is the
     * ground truth a later `gr_pi_services_current()` compares against, so a
     * detached, replaced or never-published context cannot certify itself, and a
     * pointer-reusing replacement is still a different owner. */
    uint8_t service_known;         /* 1 = a service context was published        */
    struct gr_srv_context *service_context;
    uint32_t service_init_seed;    /* the context's INDEPENDENT init seed        */
} gr_pi_seed;

/* One prepared answer: the logical policy snapshot of ONE query, pure until the
 * caller commits it.  It is a real transaction snapshot and not only the two answer
 * words: it names the descriptor and address space it was prepared in and repeats
 * every logical fact the answer was derived from, so the caller can prove IMMEDIATELY
 * before it commits that the live descriptor still holds exactly these facts (owner,
 * map, generation, program id/provenance, the release descriptor with
 * raw/index/offset/version, the derived linear base and FCRAM origin, the main-stack
 * identity, and the answer itself).  Comparison is field by field -- no padding
 * memcmp and no collision-free-hash claim -- and array contents are excluded because a
 * guest store into the stack is legitimate. */
typedef struct {
    const struct gr_pi_model *model;
    const gr_map *map;
    uint32_t generation;
    uint8_t program_id_known;
    uint8_t release_known;
    uint8_t release_index;
    uint8_t stack_known;
    uint64_t program_id;
    uint32_t exheader_len;
    uint32_t release_raw;
    uint32_t release_off;
    uint32_t kernel_version;
    uint32_t linear_base;
    uint32_t fcram_paddr;
    uint32_t stack_index;
    uint32_t stack_va;
    uint32_t stack_len;
    const uint8_t *stack_host;
    uint8_t *stack_whost;
    uint8_t *stack_known_array;
    uint32_t *stack_epoch;
    uint32_t low;
    uint32_t high;
} gr_pi_answer;

/* The descriptor.  Every field is either taken from the verified exheader bytes or
 * from the live map; nothing is a default that merely looks plausible. */
typedef struct gr_pi_model {
    const gr_map *map;  /* the address space this descriptor belongs to       */
    uint32_t generation; /* NON-ZERO, NON-REUSING software ownership generation */
    uint32_t version;    /* GR_PI_POLICY_VERSION                               */
    uint8_t live;        /* 1 = this descriptor is the active owner            */
    uint8_t ready;       /* 1 = every policy fact is known and sane            */
    /* Program identity (ARM11 system-local caps, +0x200). */
    uint8_t program_id_known;
    uint32_t program_id_off; /* the exheader offset the id came from (0x200)     */
    uint64_t program_id;
    uint32_t exheader_len; /* provenance: the length the facts were read from  */
    /* The ONE kernel-release descriptor (ARM11 kernel caps, +0x370..). */
    uint8_t release_known;
    uint8_t release_index; /* 0..27: which descriptor word it was             */
    uint32_t release_raw;
    uint32_t release_off;
    uint32_t kernel_version;
    /* Address policy derived from that release, and the u32 difference. */
    uint32_t linear_base;
    uint32_t fcram_paddr;
    uint32_t offset_low;
    uint32_t offset_high;
    /* Main-stack identity the policy implies, matched against the live map. */
    uint8_t stack_known;
    uint8_t stack_known_mode;
    uint8_t stack_granule;
    uint32_t stack_index;
    uint32_t stack_va;
    uint32_t stack_len;
    const uint8_t *stack_host;
    uint8_t *stack_whost;
    uint8_t *stack_known_array;
    uint32_t *stack_epoch;
    /* The independent copy of every fact above, frozen at init (see gr_pi_seed).  It is
     * the ONLY ground truth a later revalidation trusts. */
    gr_pi_seed seed;
    /* The ONE compat service context published for THIS process, plus the
     * generation it was published under.  Both are default NULL/0 for every
     * earlier open and for a session opened without the services profile, which
     * leaves both service SVCs refusing exactly as before -- a missing context is
     * never treated as "services answered with zero". */
    struct gr_srv_context *services;
    uint32_t service_generation;
} gr_pi_model;

/* Initialises `model` for `map` from the ALREADY VERIFIED exheader bytes and the
 * live address space.  Allocates nothing, writes no guest byte and never touches the
 * map's regions.  Returns GR_E_INVALID_ARG for a NULL model/map, GR_E_OUT_OF_MEMORY
 * when the (non-reusing) generation space is exhausted -- then no descriptor can ever
 * be published again -- and GR_OK otherwise, including for a descriptor whose
 * metadata is incomplete: such a descriptor has ready == 0 and every query is
 * refused, which is exactly what a legacy synthetic header must see. */
gr_status gr_pi_init(gr_pi_model *model, const uint8_t *exheader, uint32_t exheader_len,
                     const gr_map *map, char *why, size_t why_len);

/* Drops the whole binding (lifetime end): the descriptor owns no bytes, so nothing
 * the session owns is freed here.  A released descriptor cannot answer. */
void gr_pi_model_release(gr_pi_model *model);

/* Marks the descriptor dead (session close order / explicit lifetime test).  A dead
 * descriptor refuses every query and can never be revived by re-initialisation. */
void gr_pi_mark_dead(gr_pi_model *model);

/* Re-validates the LIVE state against the recorded descriptor: same version, same
 * address space pointer, non-zero and unchanged generation, still live and ready,
 * and the same mapped stack identity (index/VA/length/backing pointers/knownness
 * mode/granule).  Array CONTENTS are deliberately not compared.  Returns 1, or 0
 * with a reason. */
/* Re-validates the LIVE state against the recorded descriptor AND the init-time seed:
 * same version, the same address space pointer, the map still bound to THIS descriptor
 * (gr_map_process), a non-zero and unchanged generation, live and ready, every known
 * flag / program id / provenance / release raw-index-offset-version / stack identity
 * field still equal to its seed value, and the derived policy (linear base, FCRAM
 * origin, u32 difference, zero high word) still equal to the value RECOMPUTED from the
 * seed's release facts.  Returns 1, or 0 with a reason. */
int gr_pi_revalidate(const gr_pi_model *model, const gr_map *map, uint32_t generation, char *why,
                     size_t why_len);

/* PREPARES the type-20 answer: revalidates first, then requires the CURRENT-PROCESS
 * pseudo handle and exactly type 20, and fills `out` from the recorded policy.  It
 * writes nothing anywhere, so the caller must revalidate again immediately before it
 * commits.  A wrong/unknown handle, another type (including 0), an unready model or a
 * changed address space is refused -- never answered with 0. */
gr_status gr_pi_prepare_type20(const gr_pi_model *model, const gr_map *map, uint32_t generation,
                               uint32_t handle, uint32_t type, gr_pi_answer *out, char *why,
                               size_t why_len);

/* The PURE prepared-plan revalidation the caller runs IMMEDIATELY before it commits
 * (and again on every later retry): it revalidates the live descriptor, then requires
 * that `plan` was built for exactly this descriptor pointer, this address space and this
 * ownership generation, that every logical field in `plan` still equals the init-time
 * seed, and that the answer is exactly the zero-extended u32 policy difference
 * recomputed from the seed (a corrupted low word, a sign-extended or non-zero high word
 * is refused, never "fixed up").  It writes nothing anywhere -- not the plan, not the
 * CPU, not the model -- so a refusal leaves the caller free to refuse atomically.
 * Returns GR_E_INVALID_ARG for a NULL plan, GR_E_MAP_INVALID for every stale, foreign or
 * corrupted plan. */
gr_status gr_pi_answer_revalidate(const gr_pi_model *model, const gr_map *map, uint32_t generation,
                                  const gr_pi_answer *plan, char *why, size_t why_len);

/* Publishes the session's service context on this descriptor, ONCE, at
 * process-creation time.  `init_seed` is the context's own independent
 * service-init seed (the caller derived it from its verified facts; this layer
 * neither recomputes nor interprets it, it only freezes the value it was given).
 * Refuses a NULL model or context, a model that is not live or has no published
 * generation, and a SECOND publication -- including a re-publication of the same
 * pointer, because a service lifetime is not refreshable.  The seed is recorded in
 * the SAME call that sets the field, so there is no window in which a published
 * context has no frozen fact behind it. */
gr_status gr_pi_attach_services(gr_pi_model *model, struct gr_srv_context *services,
                                uint32_t init_seed);

/* 1 only while the attachment is CURRENT, writing the frozen init seed to
 * `seed_out`.  Every fact is re-read from live state and compared with the seed:
 * the descriptor is live and ready, its generation is non-zero and unchanged, the
 * map still binds THIS descriptor (gr_map_process), the context pointer still
 * equals the seed's, the published generation still equals the descriptor's, and
 * the recorded init seed still equals the seed's.  A hash or a self-comparison is
 * never used as owner proof, and a replaced context that happens to look
 * identical is still a different owner. */
int gr_pi_services_current(const gr_pi_model *model, const gr_map *map, uint32_t *seed_out,
                           char *why, size_t why_len);

#endif /* MHXX_PROCESS_INFO_H */
