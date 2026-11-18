/* Native control-flow form of the original boot-context constructor 0x0012ACD8
 * and the real app-getter/restart bodies it reaches.
 *
 * WHAT THIS IS
 *   Ordinary native C over typed native state.  The original ARM constructor
 *   body 0x0012ACD8..0x0012ADAC is followed call by call, in its own order, and
 *   the two end-of-chain bodies 0x00127F24..0x00127F3C (prepare) and the real
 *   known bodies 0x0012BA10, 0x00100B7C, 0x001012BC, 0x00100C40/0x00101338,
 *   0x001001B0/0x001001FC/0x001001D4, 0x001017E0 and the three known helper
 *   bodies 0x002E3C44 (push/BL 0x001017E0/pop), 0x002E3C4C (negative-result
 *   check -> 0x00100F98) and 0x002E3CCC (24-byte ARM copy) are native here.
 *   There is no instruction table, no opcode decoder, no PC stepping, no CPU
 *   register file, no per-word guest-memory helper, no original-VA resolver and
 *   no JIT.  No original 3DS address is turned into a host pointer and no host
 *   pointer is truncated into a 32-bit game word.
 *
 * PROVENANCE (read-only)
 *   references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin
 *   12996608 bytes, sha256
 *   961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018
 *   docs/evidence/static-native/engine-entry-chain-v1/
 *     static-boot-driver-dependencies-v1/context-constructor.stdout.bin
 *     static-boot-driver-dependencies-v1/base-constructor.stdout.bin
 *     static-boot-driver-dependencies-v1/memory-helper.stdout.bin
 *     static-boot-driver-dependencies-v1/pre-driver-config.stdout.bin
 *     static-boot-driver-dependencies-v1/precreate-runtime.stdout.bin
 *     static-boot-driver-dependencies-v1/context-finalizer-tail.stdout.bin
 *     static-festa-main-code-scope-v2/driver-context-prepare.stdout.bin
 *     static-context-pointer-lock-v1/ (captured stdout files)
 *     native-boot-context-code-preflight-v1/ (captured stdout files)
 *     native-boot-context-review-preimage-v1/ (fresh static captures)
 *   The extents there are capture ranges, NOT function boundaries.  The exact
 *   bodies implemented below are bounded by their actual prologues/epilogues.
 *
 * ORIGINAL CONTROL FLOW IMPLEMENTED BY mhxx_boot_context_construct()
 *   0x0012C154              base constructor: native marker + real C11 atomic
 *                           initialization (word 1, owner 0, count 0) + byte 0
 *   0x0012ACDC..0x0012ACF8  base call, native CONTEXT marker, 0x0012C12C
 *                           shutdown interface in the OWNED global object
 *   0x0012AD08/0x0012AD0C  frame +0x2418 = NULL; original 0x00D3EF94 = THIS
 *   0x0012AD14..0x0012AD1C  bytes +0x2424/25/26 = 0/1/0
 *   0x0012AD28..0x0012AD2C  frame +0x414 = 0 and the 256 NATIVE pointer slots
 *                           at original +0x14..+0x413 are cleared
 *   0x0012AD30/0x0012AD34  original 0x00D3EF98 / 0x00D3EF9C = 0
 *   0x0012AD38             original +0x2448 exit callback = ABSENT
 *   0x0012AD3C..0x0012AD40 0x0012BA10 -> byte +0x244C
 *   0x0012AD44             required 0x0012B828
 *   0x0012AD48             required 0x0012B9BC
 *   0x0012AD4C..0x0012AD54  required 0x0012C02C(16, 16)
 *   0x0012AD58..0x0012AD60  required 0x0012BAC4, sign branch -> 0x002E3DC8
 *   0x0012AD64             required 0x002FF39A
 *   0x0012AD68..0x0012AD70  required 0x00100218, sign branch -> 0x002E3DC8
 *   0x0012AD74             required 0x00100194
 *   0x0012AD78..0x0012AD7C  0x001001B0 -> frame +0x241C
 *   0x0012AD80..0x0012AD84  required 0x00304EF4 -> frame +0x2420
 *   0x0012AD88..0x0012AD8C  0x001001FC -> frame +0x242C
 *   0x0012AD90..0x0012AD98  0x001001D4 -> frame +0x2430 (24 bytes ONLY)
 *   0x0012AD9C/0x0012ADA0  frame +0x2428 = 30
 *   0x0012ADA4             real 0x00100C40(30) wrapper
 *   0x0012ADA8/0x0012ADAC  return THIS
 *
 *   The three getter entries call the known 0x002E3C44 trampoline straight
 *   into the recovered 0x001017E0 body; 0x002E3C4C then tests the source R0
 *   sign bit and calls 0x00100F98 only when it is 1.  0x002E3CCC is the
 *   known ARM byte-copy used by 0x001001D4.  These are native code, not
 *   dependency callbacks.
 *
 *   mhxx_boot_context_prepare() is the real 0x00127F24 wrapper:
 *   0x00127F28 calls the constructor; 0x00127F30 stores the PREPARED class
 *   marker, 0x00127F38 publishes THIS at original 0x00D308B0, 0x00127F3C
 *   returns THIS.  If the constructor did not reach its actual end, NO prepared
 *   marker and NO 0x00D308B0 publish happen.
 *
 * NOT CLAIMED
 *   A complete constructor control-flow port is NOT a fully initialized game:
 *   the named required operations below are still individual unrestored native
 *   capabilities, and the child list being zero is the constructor's own
 *   starting state for THIS frame, not a prepared sFestaMain/gameMain.  This
 *   file does not restore 0x00127A64, the concrete sFestaMain factory,
 *   constructor, >=16 children, step 0x001CBDA4 or destructor, the 1783 traced
 *   constructors, GXM, audio, CG, menu, resources or VPK output.
 *
 * MEMORY / LAYOUT
 *   The two native records below are LOGICAL projections, not the original
 *   0x2480-byte raw image.  Native pointers stay pointers on both LP64 and the
 *   32-bit ARM target; the source word offsets exist only in the comments.  The
 *   frame has no 0x2480 blob, no reserved padding and no fake virtual table.
 *
 * SCOPE OF THE NAMED DEPENDENCIES
 *   Every one of the eight required unknown operations plus the two distinct
 *   error reports in mhxx_boot_context_deps is a REAL native capability,
 *   never a "guard != 0 => COMPLETE" stub, a fake allocator pointer or a ready
 *   flag.  The three known helper bodies are native code, not members.  A NULL
 *   member means the capability is
 *   missing: the constructor stops at that original VA with the default
 *   INCOMPLETE status and has_result == 0, and every earlier store/call stays
 *   committed (the source has no rollback either).  No native Result is ever
 *   translated into a 3DS Result, handle, allocation or error code.
 */
#ifndef MHXX_RECOMPILED_BOOT_CONTEXT_H
#define MHXX_RECOMPILED_BOOT_CONTEXT_H

/* stdint.h before stdatomic.h: VitaSDK's <stdatomic.h> needs int_least8_t and
 * does not include <stdint.h> itself (arm-vita-eabi hard error otherwise). */
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>

#include "application.h"
#include "boot_driver.h"

/* Original addresses recorded as descriptive provenance constants.  They are
 * never used as host pointers and are never compared with native addresses. */
#define MHXX_BOOT_CONTEXT_CTOR_VA 0x0012ACD8u
#define MHXX_BOOT_CONTEXT_PREPARE_VA 0x00127F24u
#define MHXX_BOOT_CONTEXT_BASE_CTOR_VA 0x0012C154u
#define MHXX_BOOT_CONTEXT_SHUTDOWN_SET_VA 0x0012C12Cu
#define MHXX_BOOT_CONTEXT_QUERY_BYTES 0x0012BA10u
#define MHXX_BOOT_CONTEXT_QUERY_WRAPPER_VA 0x00100B7Cu
#define MHXX_BOOT_CONTEXT_QUERY_FLAG_VA 0x001012BCu
#define MHXX_BOOT_CONTEXT_MODE_WRAPPER_VA 0x00100C40u
#define MHXX_BOOT_CONTEXT_SET_MODE_VA 0x00101338u
#define MHXX_BOOT_CONTEXT_APP_FLAG_GETTER_VA 0x001001B0u
#define MHXX_BOOT_CONTEXT_APP_BYTE_GETTER_VA 0x001001FCu
#define MHXX_BOOT_CONTEXT_APP_INFO_GETTER_VA 0x001001D4u
#define MHXX_BOOT_CONTEXT_QUERY_REQUEST_VA 0x001017E0u
#define MHXX_BOOT_CONTEXT_WAIT_SVC_VA 0x002E4C78u

/* The observed `mov r1,pc` values the original getters pass to 0x002E3C4C.
 * In Thumb the read PC is instruction VA + 4: 0x001001C4 -> 0x001001C8,
 * 0x001001E6 -> 0x001001EA (NOT 0x001001E8), 0x00100208 -> 0x0010020C.
 * These are provenance arguments only; no PC is executed, simulated, or used
 * to select code. */
#define MHXX_BOOT_CONTEXT_PC_1001C8 0x001001C8u
#define MHXX_BOOT_CONTEXT_PC_1001EA 0x001001EAu
#define MHXX_BOOT_CONTEXT_PC_10020C 0x0010020Cu

/* The exact native bounds observed in the getter family:
 *   0x001001B0 local word 4 bytes, seeded with the captured read-only word
 *   0x00C90990 (captured raw value bytes ff ff ff ff -> exactly 0xFFFFFFFF
 *   little-endian; 90 09 c9 00 are 0x00C90990's own address bytes, NOT the
 *   stored value), NOT a mutable BSS word and NOT a runtime source-VA load;
 *   0x001001FC local byte
 *   1 byte,
 *   0x001001D4 28-byte temporary but 0x001001EC `movs r2,#24` copies ONLY 24
 *   bytes into frame +0x2430..+0x2447.  The exit callback lives separately at
 *   +0x2448 and is never overwritten by that copy. */
#define MHXX_BOOT_CONTEXT_APP_FLAG_BYTES 4u
#define MHXX_BOOT_CONTEXT_APP_BYTE_BYTES 1u
#define MHXX_BOOT_CONTEXT_APP_TEMP_BYTES 28u
#define MHXX_BOOT_CONTEXT_INFO_WORDS 6u
#define MHXX_BOOT_CONTEXT_INFO_BYTES (MHXX_BOOT_CONTEXT_INFO_WORDS * 4u)

/* Native-only class marker.  It replaces the logical first word the original
 * stores from its vtable identity words (0x00CEBB44 for the base constructor,
 * 0x00CE9A94 for the context constructor and 0x00CED85C for the prepared
 * wrapper).  Those VAs are provenance comments only: no numeric vtable tag is
 * stored, compared or dispatched through here, and no virtual method is
 * fabricated. */
typedef uint32_t mhxx_boot_class_marker;
enum {
    MHXX_BOOT_CLASS_BASE = 0,
    MHXX_BOOT_CLASS_CONTEXT = 1,
    MHXX_BOOT_CLASS_PREPARED = 2
};
/* The storage is an explicit uint32_t so the marker is exactly four bytes by
 * construction on both the 32-bit ARM and the LP64 host ABIs; the enum only
 * names the three constants and no enum type is used for storage. */

/* The source base object 0x0012C154 stores at self+4..+0xF:
 *   0x0012C16C self+4 = 0; 0x0012C174 self+0xC = -1; 0x0012C178 self+8 = 0;
 *   0x002E6034 -> 0x0012DA80 atomically sets self+4 = 1, then writes 0 to
 *   self+8 and self+0xC.  Final state is word 1, owner 0, count 0.  This is a
 *   real owned C11 atomic INITIALIZATION, not an OS mutex creation and not an
 *   implemented recursive lock: no lock, unlock, owner test, SceMutex or OS
 *   wait is provided by this slice, and src/platform/vita/native_mutex.* is
 *   untouched. */
typedef struct mhxx_boot_native_lock {
    _Atomic uint32_t word; /* original self+0x04, 0x0012DA80 exchange 1        */
    uint32_t owner;        /* original self+0x08, 0x002E6044 stores 0        */
    uint32_t count;        /* original self+0x0C, 0x002E6048 stores 0        */
} mhxx_boot_native_lock;

typedef struct mhxx_boot_base {
    mhxx_boot_class_marker marker; /* original +0x00, native marker only       */
    mhxx_boot_native_lock lock;    /* original +0x04..+0x0F                    */
    uint8_t byte_010;              /* original +0x10, 0x0012C184 stores 0      */
} mhxx_boot_base;

_Static_assert(sizeof(_Atomic uint32_t) == 4u,
               "the source lock word is exactly four bytes");
_Static_assert(_Alignof(_Atomic uint32_t) == 4u,
               "the source lock word is four-byte aligned");
_Static_assert(sizeof(mhxx_boot_class_marker) == 4u,
               "the native class marker occupies one logical source word");
_Static_assert(offsetof(mhxx_boot_native_lock, word) == 0u,
               "lock word must stay at the start of the lock storage");
_Static_assert(offsetof(mhxx_boot_native_lock, owner) == 4u,
               "lock owner must stay at self+0x08");
_Static_assert(offsetof(mhxx_boot_native_lock, count) == 8u,
               "lock count must stay at self+0x0C");
_Static_assert(offsetof(mhxx_boot_base, lock) == 4u,
               "the lock storage must start at logical self+0x04");
_Static_assert(offsetof(mhxx_boot_base, byte_010) == 0x10u,
               "the base byte must stay at logical self+0x10");

/* The OWNED shutdown interface the original keeps in the global 0x00DB4588
 * object, not in the context frame.  0x0012C12C stores a non-NULL R1 at logical
 * global+0x0C and R2 at global+0x24, and returns global+0x0C.  The native form
 * keeps exactly those two logical fields.  0x0012BD50 and 0x0012CDB8 are pure
 * ARM `bx lr` bodies, so they compile to two distinct native void no-ops: this
 * is not a BX-R0 trampoline and no other behaviour is invented.  The original
 * invocation site of this pair is outside this slice. */
typedef void (*mhxx_boot_shutdown_fn)(void *argument);

typedef struct mhxx_boot_shutdown {
    mhxx_boot_shutdown_fn fn; /* logical original global+0x0C                */
    void *argument;           /* logical original global+0x24                */
} mhxx_boot_shutdown;

_Static_assert(sizeof(mhxx_boot_shutdown_fn) == sizeof(void *),
               "the shutdown function must be a real native function pointer");

struct mhxx_boot_context_frame;

/* File-scope forward declaration.  The release signature below must name this
 * SAME tag at file scope; otherwise its parameter would introduce a distinct
 * prototype-scoped struct and the later definition would be a different type
 * (an actual incompatible function pointer).  The definition follows the ops
 * table. */
struct mhxx_boot_child;

/* Minimal common native child base, shared by every object the boot frame's
 * child list can hold (the job implementation lives in boot_job.[ch]).
 *
 * The original object stores a vtable pointer in its first word; the native
 * form replaces that word with a typed ops pointer.  The ops table carries the
 * compiled native RELEASE capability and the owner environment userdata.  There
 * is no numeric vtable/class tag, no source-VA method word, no raw "+4" slot
 * offset and no address dispatch: a release is an ordinary native indirect call
 * through this typed table.  `owner_environment` is native implementation
 * context, not an original argument.  The frame child array stays an array of
 * these generic base pointers; this base says nothing about the concrete job
 * layout beyond "base is the first member" (asserted in boot_job.h).
 *
 * This makes the base usable for 0x0012ADC0's child->vtable[+4] shape WITHOUT
 * restoring that finalizer: no finalizer, no child removal and no count update
 * are implemented here. */
typedef struct mhxx_boot_child_ops {
    mhxx_native_status (*release)(void *owner_environment,
                                  struct mhxx_boot_child *self);
    void *owner_environment;
} mhxx_boot_child_ops;

typedef struct mhxx_boot_child {
    const mhxx_boot_child_ops *ops; /* source +0x00 identity, now typed native   */
} mhxx_boot_child;

_Static_assert(offsetof(mhxx_boot_child, ops) == 0u,
               "the native child identity must be the first physical member");
_Static_assert(sizeof(((mhxx_boot_child_ops *)0)->release) == sizeof(void *),
               "the compiled release must be a real native function pointer");

/* Native-owned global words the boot-driver projection and this constructor
 * observe.  This is the owned runtime view, not an independent mock structure:
 * `runtime` is initialized by the constructor to point at the words in this
 * very object, so boot_driver.c's reset/create/run bodies can use the same
 * storage the original addresses 0x00D3EF98 / 0x00D3EDBC / 0x00D3EDC0 /
 * 0x00D3EDFC / 0x00D3EF94 / 0x00D308B0 designate.  None of those original
 * addresses ever becomes a host pointer.
 *
 * `query_service_word` is the INDEPENDENT word reached by the original
 * 0x001017E0 literal at 0x00101820 (formal raw bytes 8c fa d3 00 -> little
 * endian 0x00D3FA8C).  It is a captured DATA word whose pre-constructor value
 * is zero; it is not BSS, and the constructor never writes it.  The static
 * words at 0x00D3FA8C and 0x00D403A4 are independent: both are zero in the
 * seed, but no equality is inferred.  The caller must zero-initialize this
 * whole object once before construction. */
typedef struct mhxx_boot_globals {
    mhxx_boot_shutdown shutdown; /* original 0x00DB4588 interface              */
    uint32_t source_word;        /* original 0x00D3EF98                        */
    uint32_t word_9c;            /* original 0x00D3EF9C                        */
    uint32_t query_service_word; /* original 0x00D3FA8C, DATA zero; the       */
                                  /* constructor does not write it            */
    uint32_t target_word_014;    /* original 0x00D3EDA8 + 0x14 = 0x00D3EDBC    */
    uint32_t target_word_018;    /* original 0x00D3EDA8 + 0x18 = 0x00D3EDC0    */
    uint32_t exit_word;          /* original 0x00D3EDFC                        */
    struct mhxx_boot_context_frame *published; /* original 0x00D3EF94          */
    struct mhxx_boot_context_frame *prepared;  /* original 0x00D308B0          */
    mhxx_boot_runtime_view runtime; /* owned pointers into the words above     */
} mhxx_boot_globals;

/* Native-owned platform/BSS state this slice actually touches.  This is a
 * logical grouping, not a claim that the original addresses are adjacent.
 *   lazy_guard / lazy_value are the ordinary 0x00D3FF24 / 0x00D3FF20 words
 *   used by 0x0012BA10/0x0030B604.  They are NOT atomic and no CAS is
 *   invented: 0x0030B604 is exactly LDR word / CMP 0 / nonzero RET 0 / else
 *   STR 1 RET 1.  The startup caller must serialize this one-time lazy phase
 *   for the frame lifetime (an explicit caller contract, not a thread-safe
 *   claim).
 *   lazy_failed / lazy_value_valid are native-only bookkeeping.  They prevent a
 *   partial native failure that already stored guard = 1 from turning the
 *   BSS-zero cached byte into a later fake COMPLETE.  No ready flag is exposed
 *   and the constructor does not preseed one.
 *   The 0x001001B0 getter does NOT read a mutable platform word or a BSS
 *   word: its local buffer is initialized from the captured READ-ONLY word
 *   0x00C90990 (captured value bytes ff ff ff ff -> 0xFFFFFFFF).  That exact
 *   constant is compiled into the getter as provenance; no source VA is
 *   loaded at runtime. */
typedef struct mhxx_boot_context_platform {
    uint32_t lazy_guard;              /* original 0x00D3FF24                   */
    int8_t lazy_value;                /* original 0x00D3FF20                   */
    uint8_t lazy_failed;              /* native-only sticky failure            */
    uint8_t lazy_value_valid;         /* native-only: value came from a query  */
    uint8_t reserved0;
    mhxx_native_status lazy_failure_status;
    uint32_t lazy_blocked_original_va;
} mhxx_boot_context_platform;

_Static_assert(sizeof(int8_t) == 1u,
               "the cached lazy byte must stay one signed byte");

/* Native form of frame +0x2430..+0x2447: exactly six words / 24 bytes.  The
 * source queries a 28-byte TLS temporary but copies only 24 bytes into this
 * region; there is deliberately NO seventh word and the +0x2448 exit callback
 * is a separate field inside mhxx_boot_context below. */
typedef struct mhxx_boot_context_info {
    uint32_t word[MHXX_BOOT_CONTEXT_INFO_WORDS];
} mhxx_boot_context_info;

_Static_assert(sizeof(mhxx_boot_context_info) == MHXX_BOOT_CONTEXT_INFO_BYTES,
               "the info region must stay the 24 bytes 0x001001EC copies");
_Static_assert(MHXX_BOOT_CONTEXT_INFO_BYTES == 24u,
               "the source copy length is exactly 24 bytes");
_Static_assert(MHXX_BOOT_CONTEXT_INFO_BYTES < MHXX_BOOT_CONTEXT_APP_TEMP_BYTES,
               "the copied span must stay smaller than the 28-byte temporary");

/* 256 native child pointer slots, the native form of the original 1024 bytes
 * at frame +0x14..+0x413.  The original finalizer 0x0012ADC0 proves these are
 * pointers: it loads frame +0x414 as the count, frame + [0x14 + 4*i] as a child
 * pointer, then calls child->vtable[+4].  The finalizer itself is NOT restored
 * here: the shared mhxx_boot_child base above only supplies the typed ops
 * pointer and its compiled release capability, and this frame code never calls
 * it.  A zero list is the constructor's legitimate start state for THIS frame,
 * not a prepared sFestaMain/gameMain and not its required children. */
#define MHXX_BOOT_CONTEXT_CHILD_SLOTS 256u

typedef struct mhxx_boot_context_frame {
    mhxx_boot_base base;                 /* original +0x00..+0x10               */
    struct mhxx_boot_child *children[MHXX_BOOT_CONTEXT_CHILD_SLOTS];
                                         /* original +0x14..+0x413              */
    uint32_t child_count;                /* original +0x414                     */
    mhxx_boot_context boot;              /* original +0x2418 instance,          */
                                         /* +0x2426 running, +0x2448 exit pair  */
    uint32_t word_241c;                  /* 0x001001B0 result                   */
    uint32_t word_2420;                  /* 0x00304EF4 result                   */
    uint8_t flag_2424;                   /* 0x0012AD14 stores 0                 */
    uint8_t flag_2425;                   /* 0x0012AD18 stores 1                 */
    uint32_t mode_2428;                  /* 0x0012ADA0 stores 30                */
    uint32_t word_242c;                  /* 0x001001FC result                   */
    mhxx_boot_context_info info_2430;    /* 0x001001D4 copies 24 bytes here     */
    uint8_t result_244c;                 /* 0x0012AD40 stores 0x0012BA10 byte   */
} mhxx_boot_context_frame;

_Static_assert(MHXX_BOOT_CONTEXT_CHILD_SLOTS == 256u,
               "the original child slot count is 256");
_Static_assert(sizeof(((mhxx_boot_context_frame *)0)->children) /
                   sizeof(void *) == MHXX_BOOT_CONTEXT_CHILD_SLOTS,
               "the child array must be exactly 256 native pointer slots");
_Static_assert(sizeof(((mhxx_boot_context_frame *)0)->info_2430) == 24u,
               "frame info must stay 24 bytes");

/* Result of the constructor / prepare wrapper.  CHECK `status` FIRST: only
 * MHXX_NATIVE_STATUS_COMPLETE (1) is the actual end of the source body, and
 * only then is `has_result` meaningful.  `has_result == 1` means this_frame is
 * the original R0 THIS.  On every incomplete path this_frame is NULL and the
 * original 0x00D3EF94 publish may already have happened as a partial SOURCE
 * side effect - that early publish is not a ready object and is not a result. */
typedef struct mhxx_boot_context_result {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t prepared;             /* 1 only after 0x00127F30/0x00127F38      */
    uint8_t reserved0;
    uint8_t reserved1;
    uint32_t blocked_original_va; /* debug source VA where a capability is   */
                                  /* missing; not a simulated PC            */
    mhxx_boot_context_frame *this_frame; /* THIS only when has_result == 1   */
} mhxx_boot_context_result;

/* One source word observed by a required native operation.  `status` is the
 * native capability answer and is checked first.  `has_result == 0` means the
 * operation did not provide the source R0 word; it is NEVER a default zero.
 * A real zero from the source is `status == COMPLETE && has_result != 0` with
 * `value == 0`, exactly as the original can return 0 data. */
typedef struct mhxx_boot_word_op {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
    uint32_t blocked_original_va;
    uint32_t value;
} mhxx_boot_word_op;

/* Result of the real 0x00100B7C/0x001012BC query family.  `value` is the
 * source R0 word (0x001012BC's slot[1], which is negative when 0x002E3F38
 * returned a negative word); `byte_valid` says whether 0x001012BC actually
 * wrote the caller's local byte.  A negative source RC without a written byte
 * is not a native status and must not be normalized from an uninitialized
 * stack byte: 0x0012BA10 reports it through 0x002E3DC8 and then stops as
 * INCOMPLETE instead of inventing a 0/1. */
typedef struct mhxx_boot_query_result {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t byte_valid;
    uint8_t reserved0;
    uint8_t reserved1;
    uint32_t blocked_original_va;
    uint32_t value;
} mhxx_boot_query_result;

_Static_assert(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE == 0,
               "INCOMPLETE must stay the default zero status");
_Static_assert(MHXX_NATIVE_STATUS_COMPLETE == 1,
               "COMPLETE must stay the one success status");
_Static_assert(sizeof(void *) >= sizeof(uint32_t),
               "native pointers must never be truncated into game words");

/* ------------------------------------------------------------------------- */
/* Required native operation ABI.  Every member below is an individual        */
/* capability whose body is NOT in this slice, never a ported known body.     */
/* The original results that are ignored stay ignored (status only); the ones */
/* the source really observes use mhxx_boot_word_op and MUST set has_result   */
/* when the source word exists.  Eight unknown capabilities plus the two      */
/* distinct reports 0x00100F98 / 0x002E3DC8 remain explicit; no member is a   */
/* default-success stub.                                                      */
/* ------------------------------------------------------------------------- */
typedef mhxx_native_status (*mhxx_boot_fn_void_op)(void *userdata);
typedef mhxx_native_status (*mhxx_boot_fn_void_op2)(void *userdata,
                                                    uint32_t word_000,
                                                    uint32_t word_004);
typedef mhxx_native_status (*mhxx_boot_fn_wordarg_op)(void *userdata,
                                                      uint32_t word_000);
typedef mhxx_boot_word_op (*mhxx_boot_fn_word_op)(void *userdata);

/* 0x00100F98: the required negative-source-result report reached from the
 * known 0x002E3C4C body.  The original 0x002E3C52 call leaves R0 = the source
 * result word UNCHANGED, R1 = the caller's observed `mov r1,pc` value and
 * R2 = R0 >> 31 (1 on this branch).  The source body itself is not restored
 * and its own return is void/dead, so the typed status below is native-only.
 * This is a different capability and site from 0x002E3DC8 and is never
 * substituted by it. */
typedef mhxx_native_status (*mhxx_boot_fn_report_100f98)(void *userdata,
                                                         uint32_t result_word,
                                                         uint32_t observed_pc,
                                                         uint32_t sign_bit);

typedef struct mhxx_boot_context_deps {
    void *userdata;

    /* 0x00100194: guard/init body is NOT restored; return ignored. */
    mhxx_boot_fn_void_op at_00100194;
    /* 0x00100218: returns the word 0x0012AD68 observes.  If this capability
     * is the actual owner of the original 0x00D3FA8C write, it may initialize
     * the caller-owned query_service_word through its owner state; the
     * constructor itself does not write that word and installs no preset. */
    mhxx_boot_fn_word_op at_00100218;
    /* 0x00100F98: required negative-result report from 0x002E3C4C. */
    mhxx_boot_fn_report_100f98 at_00100F98;
    /* 0x0012B828 / 0x0012B9BC: return ignored. */
    mhxx_boot_fn_void_op at_0012B828;
    mhxx_boot_fn_void_op at_0012B9BC;
    /* 0x0012BAC4: returns the word 0x0012AD58 observes. */
    mhxx_boot_fn_word_op at_0012BAC4;
    /* 0x0012C02C(16, 16): return ignored. */
    mhxx_boot_fn_void_op2 at_0012C02C;
    /* The known bodies 0x002E3C44, 0x002E3C4C and 0x002E3CCC are NOT members:
     * they are implemented directly in boot_context.c. */
    /* 0x002E3DC8: the required error report.  The original call sites leave
     * R0 = (source word >> 31), i.e. 1 on the negative branch; the original
     * return is void, so the status below is native capability only. */
    mhxx_boot_fn_wordarg_op at_002E3DC8;
    /* 0x002FF39A: return ignored. */
    mhxx_boot_fn_void_op at_002FF39A;
    /* 0x00304EF4: returns the word 0x0012AD80 observes. */
    mhxx_boot_fn_word_op at_00304EF4;
} mhxx_boot_context_deps;

/* Recovered 0x0012ACD8 constructor control flow.  PRECONDITIONS: every pointer
 * argument is non-NULL and `frame`, `globals` and `platform` are explicitly
 * zero-initialized native storage ONCE before the first call (a .bss object, an
 * = {0} initializer, or equivalent).  For `globals` this includes the BSS-zero
 * target/exit/prepared words and the DATA-zero query_service_word.  The
 * constructor never writes query_service_word and installs no preset guard or
 * fake handle.  `deps` may be NULL: it is treated as "every required
 * capability is missing", so the constructor still follows the source order and
 * stops at the first required call instead of preflighting all dependencies.
 *
 * On MHXX_NATIVE_STATUS_COMPLETE the constructor ran to 0x0012ADAC, has_result
 * is 1 and this_frame is the original THIS.  On every other status, has_result
 * is 0, this_frame is NULL and blocked_original_va names the missing capability
 * (or the exact TLS/app dependency the failing known body reached).  The early
 * 0x00D3EF94 publish, the zeroed global words and every earlier store/call stay
 * in place on that incomplete path: no rollback is invented. */
mhxx_boot_context_result mhxx_boot_context_construct(
    mhxx_boot_context_frame *frame,
    mhxx_boot_globals *globals,
    mhxx_boot_context_platform *platform,
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    const mhxx_boot_context_deps *deps);

/* Recovered 0x00127F24..0x00127F3C prepare wrapper.  It calls the constructor
 * above.  ONLY when that call really completed does it store the PREPARED class
 * marker at frame +0x00, publish THIS at original 0x00D308B0 and return THIS.
 * An incomplete constructor returns unchanged: no final marker, no prepared
 * publish and this_frame == NULL.  This is not 0x00127A64 and it does not claim
 * a complete game main. */
mhxx_boot_context_result mhxx_boot_context_prepare(
    mhxx_boot_context_frame *frame,
    mhxx_boot_globals *globals,
    mhxx_boot_context_platform *platform,
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    const mhxx_boot_context_deps *deps);

/* Recovered 0x001017E0 query-request body, exposed because its source body is
 * known and must not be replaced by a whole getter callback.  It creates the
 * request object through the existing 0x002E3F10/0x002E3F18 frame bindings,
 * stores the caller's BORROWED native payload pointer at request +0x10 (never
 * a uint32 host address and never a uintptr serialization), records the
 * observed length/command/size words, loads the caller-owned service word at
 * the exact 0x0010180E/0x00101810 site AFTER those stores, calls 0x002E3F38,
 * and returns the request's +0x04 word when the source result is non-negative,
 * or that negative source word unchanged.
 *
 * `query_service_word` is a const pointer to the caller-owned native word for
 * original 0x00D3FA8C (normally &mhxx_boot_globals.query_service_word).  It
 * must stay valid for the duration of this call and is only read at the
 * original load site; it is not the 0x00D403A4 platform word and no source VA
 * is loaded at runtime.  `payload` is valid for the duration of this call only
 * and must point to at least `length` writable bytes; known callers use 1, 4 or
 * 28.
 *
 * The returned native-only metadata says whether the installed provider
 * actually authored the typed request's reply word and how many bytes it
 * wrote into `payload`.  A non-negative provider R0 without both is a native
 * INCOMPLETE (has_result == 0, blocked at 0x002E3F38), never the initial
 * request length and never a default payload byte.  A negative source R0 is a
 * real source result with has_result == 1 and may have zero output bytes; it is
 * not a native status and no 3DS error is fabricated.  A missing frame binding
 * is INCOMPLETE with has_result == 0. */
typedef struct mhxx_boot_query_request_result {
    mhxx_boot_word_op word;       /* source R0 / native capability status     */
    uint8_t reply_word_valid;     /* provider authored request +0x00 reply   */
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
    uint32_t payload_bytes_written; /* actual bytes written into payload      */
} mhxx_boot_query_request_result;

mhxx_boot_query_request_result mhxx_boot_context_query_request(
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    const uint32_t *query_service_word,
    void *payload,
    uint32_t length,
    uint32_t command);

#endif /* MHXX_RECOMPILED_BOOT_CONTEXT_H */
