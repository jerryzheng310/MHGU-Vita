/* Native control-flow form of the recovered boot-job child cluster:
 *   0x008357F8..0x0083587C  child constructor
 *   0x008358DC..0x00835988  allocation + typed descriptor copy + append
 *   0x00834DE4..0x00834E30  the hardcoded-kind wrapper
 *   0x00835890..0x008358B8  deleting release (allocator free)
 *   0x008358C4..0x008358CC  bare identity/ops reset
 *   0x0012C4D4..0x0012C4E8  allocator selection
 *   0x00B15F50..0x00B15F94  the one-time default 56-byte record initializer
 *   0x00881598..0x0088159C  owner count reader
 *   0x00881414..0x00881434  owner count writer
 * plus the known AOT root-record builder that the 0x008821F4..0x0088229C
 * callsite prepares for 0x00834DE4.
 *
 * WHAT THIS IS
 *   Ordinary native C over typed native state.  Every original source word that
 *   was a function/member pointer becomes a real native function pointer or an
 *   explicit typed closure; no original VA is a native function pointer, no
 *   source VA is loaded at runtime, no pointer is truncated into a 32-bit game
 *   word, and there is no vtable array, address dispatcher, simulated PC,
 *   register file, guest-memory helper or 0x5C-byte ABI blob.
 *
 * KEY SOURCE CORRECTIONS THIS FILE ENCODES
 *   - 0x00835828/0x00835830 load 0x00C897F8 and 0x00C89800, then
 *     0x00835834 subtracts 0x58 from 0x00C89800, giving the READ-ONLY pair at
 *     0x00C897A8.  The default absent pair is therefore C897A8 = {0,0}, NOT the
 *     mutable BSS word 0x00D897A8.
 *   - 0x00D897A0 is BSS (no raw image bytes); 0x00B15F50..0x00B15F94 is the
 *     actual initializer.  Its unwritten second words of the first two member
 *     pairs are BSS zero before that initializer; the typed record below makes
 *     those closures explicitly ABSENT instead of reading an unknown image.
 *   - 0x00C864E8's eight words {0,0,0x00881598,0,0x00881414,0,0,0} contain REAL
 *     MEMBER-FUNCTION POINTERS, not scalars.  The root builder maps the two
 *     known bodies to compiled native functions and never stores those words as
 *     data.
 *   - The source pairs at object +0x40/+0x44 and +0x48/+0x4C are member-function
 *     pairs.  +0x48/+0x4C is invoked by 0x00835740 when nonzero (a typed
 *     predicate member), not an arbitrary u32; this file keeps it as a typed
 *     binding.  The AOT root caller passes {0,0} for it, i.e. ABSENT.
 *   - Object +0x50 / +0x54 are raw 32-bit words that later code often reads as
 *     floats.  The wrapper stores them by exact bit copy; the 0x008821F4 caller's
 *     predicate word 1 stays the bit pattern 0x00000001, never float 1.0.
 *
 * EXACT ORDER PRESERVED
 *   Constructor: install typed ops, provisional empty name/zeros, clear u8
 *   kind, u16 key, u8 flags, copy the initialized default 56-byte semantic
 *   record, store the read-only absent pair at +0x40, zero +0x50/+0x54/+0x58,
 *   store the read-only absent pair at +0x48, return THIS only at the real end.
 *   A missing default record keeps every earlier write and reports INCOMPLETE.
 *   Create: count check FIRST (>=256 is the source's normal provided NULL), then
 *   selector, allocation, constructor, kind/key, typed descriptor copy, typed
 *   predicate copy, flags byte, RELOAD count, increment count BEFORE storing the
 *   base pointer.  A missing later typed closure stops before the descriptor
 *   copy and keeps the earlier real allocation/constructor writes; it never
 *   invents a dummy function or a zero-argument binding.
 *   Release: install typed ops FIRST, then reselect the allocator from the
 *   CURRENT job DTI and call its FREE leaf with the actual native pointer.  A
 *   missing free keeps the node live; the source does not remove a frame child
 *   slot or decrement a count and neither does this body.
 *
 * NOT CLAIMED
 *   This is NOT the whole 0x00881FF8 sFestaMain/base constructor, not the
 *   concrete Main, not an OS thread or tick source, not any of the eight context
 *   platform capabilities, not the 0x0012ADC0 frame finalizer, not the 1783
 *   traced constructors and not a job executor.  No allocator implementation is
 *   provided: allocation/free are explicit native leaf capabilities.  No
 *   original class name is claimed beyond the literal "JobThread" text that the
 *   root descriptor source actually contains.
 *
 * OWNERSHIP / LIFETIME
 *   The environment owns the release ops table, the 64 typed allocator refs and
 *   the default record; it borrows the registered native job DTI.  The
 *   environment, every borrowed descriptor name, every owner view and every
 *   allocator implementation must outlive all nodes created from it.  A job
 *   borrows its descriptor name and owner view; the constructor/append copy only
 *   the typed closures (shallow function-pointer/pointer copies), never their
 *   bodies.  No static mutable globals live in boot_job.c.
 */
#ifndef MHXX_RECOMPILED_BOOT_JOB_H
#define MHXX_RECOMPILED_BOOT_JOB_H

#include <stddef.h>
#include <stdint.h>

#include "boot_context.h"

/* Provenance only.  These are never host pointers, never compared with native
 * addresses and never used to select code; the result field that names one is a
 * debug report of the source point where a native capability stopped. */
#define MHXX_BOOT_JOB_CTOR_VA 0x008357F8u
#define MHXX_BOOT_JOB_CTOR_OPS_VA 0x008357F8u
#define MHXX_BOOT_JOB_DEFAULT_COPY_VA 0x00835850u
#define MHXX_BOOT_JOB_CREATE_VA 0x008358DCu
#define MHXX_BOOT_JOB_SELECT_ALLOC_VA 0x0083591Cu
#define MHXX_BOOT_JOB_ALLOC_CALL_VA 0x00835938u
#define MHXX_BOOT_JOB_CTOR_CALL_VA 0x00835940u
#define MHXX_BOOT_JOB_ALLOC_NULL_DEREF_VA 0x00835944u
#define MHXX_BOOT_JOB_DESCRIPTOR_COPY_VA 0x0083594Cu
/* Debug report only: the separate 0x00835964 VSTMIA predicate-pair copy that
 * follows the complete 56-byte descriptor copy; never used for dispatch. */
#define MHXX_BOOT_JOB_PREDICATE_COPY_VA 0x00835964u
#define MHXX_BOOT_JOB_COUNT_RELOAD_VA 0x0083596Cu
#define MHXX_BOOT_JOB_RELEASE_VA 0x00835890u
#define MHXX_BOOT_JOB_RELEASE_SELECT_VA 0x008358A4u
#define MHXX_BOOT_JOB_RELEASE_FREE_SLOT_VA 0x008358ACu
#define MHXX_BOOT_JOB_RELEASE_FREE_CALL_VA 0x008358B8u
#define MHXX_BOOT_JOB_RESET_VA 0x008358C4u
#define MHXX_BOOT_JOB_SELECTOR_VA 0x0012C4D4u
#define MHXX_BOOT_JOB_DEFAULT_INIT_VA 0x00B15F50u
#define MHXX_BOOT_JOB_OWNER_READ_VA 0x00881598u
#define MHXX_BOOT_JOB_OWNER_WRITE_VA 0x00881414u
#define MHXX_BOOT_JOB_WRAPPER_VA 0x00834DE4u
#define MHXX_BOOT_JOB_ROOT_CALLSITE_VA 0x008821F4u

/* The source selector is `(packed << 3) >> 26`, i.e. bits 23..28 / 64 slots. */
#define MHXX_BOOT_JOB_DTI_PACKED_SHIFT 23u
#define MHXX_BOOT_JOB_ALLOCATOR_SLOTS 64u
#define MHXX_BOOT_JOB_ALLOCATOR_MASK 0x3Fu

/* Literal halfwords the 0x008821F4 callsite stores at descriptor +4/+6.  On the
 * original little-endian memory the pair reads as 0x00800006. */
#define MHXX_BOOT_JOB_ROOT_TAG_LOW 6u
#define MHXX_BOOT_JOB_ROOT_TAG_HIGH 0x0080u

/* Member-binding kind.  The storage is always an explicit uint32_t; the enum
 * only names constants, so a short-enum ABI cannot shrink the marker. */
enum {
    MHXX_BOOT_JOB_MEMBER_ABSENT = 0,
    MHXX_BOOT_JOB_MEMBER_COUNT_READER = 1,
    MHXX_BOOT_JOB_MEMBER_COUNT_WRITER = 2,
    MHXX_BOOT_JOB_MEMBER_PREDICATE = 3,
    MHXX_BOOT_JOB_MEMBER_UNSUPPORTED = 4
};

/* BORROWED projection of the REAL native owner identity plus pointers into that
 * owner's own source-equivalent u32 fields.  This is deliberately not a fake
 * sFestaMain/full Main object: owner_identity is the actual native owner (or
 * NULL in an invalid view), word_0084 projects the owner's +0x84 word and
 * capacity_01c0 projects its +0x1C0 word.  The owner keeps those fields; this
 * view only lends the pointers for the call. */
typedef struct mhxx_boot_job_owner_view {
    void *owner_identity;
    uint32_t *word_0084;
    uint32_t *capacity_01c0;
} mhxx_boot_job_owner_view;

/* 0x00881598 returns the source word at owner +0x84.  A structured reply keeps
 * the native capability status separate from the provided word; the default
 * zero-initialised reply is INCOMPLETE with has_result == 0, never a fake 0. */
typedef struct mhxx_boot_job_word_reply {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
    uint32_t blocked_original_va;
    uint32_t word;
} mhxx_boot_job_word_reply;

/* 0x00881414 returns R0 = THIS unchanged after storing the clamped value at
 * owner +0x84.  `owner` is that real native owner identity, not the view. */
typedef struct mhxx_boot_job_owner_reply {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
    uint32_t blocked_original_va;
    void *owner;
} mhxx_boot_job_owner_reply;

typedef mhxx_boot_job_word_reply (*mhxx_boot_job_count_reader_fn)(
    const mhxx_boot_job_owner_view *owner);
typedef mhxx_boot_job_owner_reply (*mhxx_boot_job_count_writer_fn)(
    mhxx_boot_job_owner_view *owner, uint32_t value);

/* The source predicate member at 0x00835740 calls through object +0x48/+0x4C
 * with the owner as THIS and an s0 float argument, then tests R0 against zero.
 * The body itself is NOT restored in this slice; the type exists so a present
 * predicate can be represented as a typed closure rather than a raw word. */
typedef int32_t (*mhxx_boot_job_predicate_fn)(
    mhxx_boot_job_owner_view *owner, float value);

typedef union mhxx_boot_job_member_fn {
    mhxx_boot_job_count_reader_fn count_reader;
    mhxx_boot_job_count_writer_fn count_writer;
    mhxx_boot_job_predicate_fn predicate;
} mhxx_boot_job_member_fn;

/* Typed form of one source member pair (fn pointer + adjust word).  The native
 * record does NOT keep a source adjust word: the source's adjust == 0 case is
 * already projected into the receiver (the owner view).  `reserved` is
 * native-only and must stay 0; a nonzero native extension is not decoded and
 * makes the binding non-copyable.  A present kind with a NULL compiled function
 * is UNSUPPORTED and is never replaced by a dummy or zero-argument function. */
typedef struct mhxx_boot_job_member_binding {
    uint32_t kind;   /* fixed-width storage, see the enum constants above */
    uint32_t reserved;
    mhxx_boot_job_member_fn fn;
} mhxx_boot_job_member_binding;

/* Typed 56-source-BYTE-equivalent descriptor (the source's 56 bytes are 14
 * source words), NOT a raw 14-u32 image.  Field
 * provenance is the original descriptor layout:
 *   +0x00 name, +0x04/+0x06 low/high halfword tags, +0x08 owner view,
 *   +0x0C/+0x10 member 0, +0x14/+0x18 member 1,
 *   +0x1C/+0x20 member 2, +0x24/+0x28 member 3,
 *   +0x2C/+0x30/+0x34 three tail words.
 * Native pointers are wider on LP64; no sizeof == 56 assertion is made. */
typedef struct mhxx_boot_job_descriptor {
    const char *name;
    uint16_t tag_low;
    uint16_t tag_high;
    mhxx_boot_job_owner_view *owner;
    mhxx_boot_job_member_binding members[4];
    uint32_t tail[3];
} mhxx_boot_job_descriptor;

/* Native job record.  The source object is 0x5C bytes laid out as:
 *   +0x00 ops identity, +0x04 u16 key, +0x06 u8 kind, +0x07 u8 flags,
 *   +0x08..+0x3F the 56-byte descriptor, +0x40/+0x44 member pair A,
 *   +0x48/+0x4C member-pair B (the typed predicate), +0x50/+0x54 raw words,
 *   +0x58 zero.
 * The native layout is a projection, not that ABI record; in particular there
 * is deliberately NO sizeof(job) == 0x5C assertion.  The common base MUST be
 * the first physical member so the frame's generic child pointer is the
 * allocation's actual address and release can recover the job. */
typedef struct mhxx_boot_job {
    mhxx_boot_child base;                 /* source +0x00                    */
    uint16_t key;                         /* source +0x04                    */
    uint8_t kind;                         /* source +0x06                    */
    uint8_t flags;                        /* source +0x07                    */
    mhxx_boot_job_descriptor descriptor;  /* source +0x08..+0x3F             */
    mhxx_boot_job_member_binding member_0040; /* source +0x40/+0x44, absent  */
    mhxx_boot_job_member_binding member_0048; /* source +0x48/+0x4C, typed   */
    uint32_t word_0050;                   /* source +0x50, raw bit pattern   */
    uint32_t word_0054;                   /* source +0x54, raw bit pattern   */
    uint32_t word_0058;                   /* source +0x58, ctor writes 0     */
} mhxx_boot_job;

_Static_assert(offsetof(mhxx_boot_job, base) == 0u,
               "the common child base must be the first physical native member");
_Static_assert(sizeof(uint16_t) == 2u,
               "the source key and tag halfwords must stay two bytes");
_Static_assert(sizeof(uint32_t) == 4u,
               "the source kind/marker/raw-word storage must stay four bytes");
_Static_assert(sizeof(uint8_t) == 1u,
               "the source kind/flags bytes must stay one byte");
_Static_assert(sizeof(void *) >= sizeof(uint32_t),
               "native pointers must never be truncated into game words");
_Static_assert(sizeof(mhxx_boot_job_count_reader_fn) == sizeof(void *),
               "the count reader must be a real native function pointer");
_Static_assert(sizeof(mhxx_boot_job_count_writer_fn) == sizeof(void *),
               "the count writer must be a real native function pointer");
_Static_assert(sizeof(mhxx_boot_job_predicate_fn) == sizeof(void *),
               "the predicate must be a real native function pointer");

/* One native allocation request.  It carries BOTH the source leaf's proven
 * arguments (0x5C bytes, 16-byte alignment, the full job DTI id as the third
 * ALLOC argument) and the ACTUAL native size/alignment of mhxx_boot_job.  A
 * provider must allocate native_size bytes with native_align alignment (on LP64
 * that is larger than the source's 92 bytes); returning source-sized storage is
 * a contract violation. */
typedef struct mhxx_boot_job_alloc_request {
    uint32_t original_size;  /* source immediate 0x5C                         */
    uint32_t original_align; /* source immediate 16                           */
    uint32_t type_id;        /* full DTI id, source [DB0878+0x1C]             */
    uint32_t reserved0;      /* must be zero                                  */
    size_t native_size;      /* sizeof(mhxx_boot_job)                         */
    size_t native_align;     /* max(16, _Alignof(mhxx_boot_job))              */
} mhxx_boot_job_alloc_request;

/* ALL fields of this reply are DEFINED on every return: status, has_result,
 * ownership_proven, reserved0, reserved1, storage and storage_bytes.  The
 * ownership trio (storage, storage_bytes, ownership_proven) is native
 * ownership metadata describing any pending block, even when status is an
 * error or has_result == 0; it is independent of the source reply's
 * has_result and is never a fabricated source R0.  status is read FIRST.
 * has_result says the provider authored this reply.  ownership_proven says the
 * provider owns storage_bytes bytes starting at `storage`; it is the token the
 * caller may later release.  COMPLETE with a non-NULL storage but
 * ownership_proven == 0 is not usable for construction. */
typedef struct mhxx_boot_job_alloc_reply {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t ownership_proven;
    uint8_t reserved0;
    uint8_t reserved1;
    void *storage;
    size_t storage_bytes;
} mhxx_boot_job_alloc_reply;

/* Typed forms of the two genuinely unrestored allocator leaves: source vtable
 * +0x24 ALLOC and +0x38 FREE.  They are individual native capabilities, not a
 * default malloc and not a generic guest-memory allocator. */
typedef struct mhxx_boot_job_allocator_ops {
    mhxx_boot_job_alloc_reply (*allocate)(
        void *environment, const mhxx_boot_job_alloc_request *request);
    mhxx_native_status (*free_storage)(
        void *environment, void *storage, size_t storage_bytes);
} mhxx_boot_job_allocator_ops;

/* One typed entry of the 64-slot selector table (source 0x00D858FC[index]).
 * `ops` and `environment` are borrowed native implementation context. */
typedef struct mhxx_boot_job_allocator {
    const mhxx_boot_job_allocator_ops *ops;
    void *environment;
} mhxx_boot_job_allocator;

/* Native job environment.  It owns the release ops table, the 64 typed
 * allocator refs and the default record; it BORROWS the registered job DTI.
 * The caller must explicitly zero-initialize this whole object ONCE before the
 * first env_init (every field defined); env_init refuses a re-initialization
 * when metadata_ready is already set, so a LIVE default record and allocator
 * ops are never erased.  The env, every allocator ops implementation and every
 * descriptor name/owner view must outlive all nodes and pending storage,
 * because jobs keep pointers to child_ops, names/owner views and the allocator
 * table.  No static mutable global stands in for this object.  `default_record` is an OWNED MUTABLE global projection: the
 * 0x00835850 constructor reads and copies it LIVE, never a const snapshot. */
typedef struct mhxx_boot_job_env {
    const mhxx_type_descriptor *job_dti; /* borrowed registered native DTI     */
    mhxx_boot_job_allocator allocator_slots[MHXX_BOOT_JOB_ALLOCATOR_SLOTS];
    mhxx_boot_job_descriptor default_record; /* owned, B15F50 projection       */
    mhxx_boot_child_ops child_ops;       /* owned native release identity      */
    uint8_t metadata_ready;              /* env init bound child_ops           */
    uint8_t default_record_ready;        /* explicit B15F50 completion marker  */
    uint8_t reserved0;
    uint8_t reserved1;
} mhxx_boot_job_env;

/* The create input is a VALID owned view over EXISTING 256 child slots and an
 * existing count word (normally a constructed frame's children/child_count).
 * It is deliberately a view, not a fake complete frame: the create body only
 * reads/writes this storage.  The caller guarantees quiescent, defined storage.
 */
typedef struct mhxx_boot_job_child_slots {
    mhxx_boot_child **children; /* 256 existing native base-pointer slots     */
    uint32_t *count;            /* existing source-equivalent count word      */
} mhxx_boot_job_child_slots;

typedef struct mhxx_boot_job_ctor_result {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
    uint32_t blocked_original_va;
    mhxx_boot_job *job; /* valid only when has_result != 0                  */
} mhxx_boot_job_ctor_result;

/* has_result == 1 means the source R0 node result exists and `job` is exactly
 * that result; it may legitimately be NULL for the source's count >= 256 branch
 * (normal capacity full).  On every INCOMPLETE path has_result is 0 and
 * pending_storage is the explicit ownership token (never auto-freed).  A
 * COMPLETE allocation reply with NULL storage is the provider's real allocation
 * failure, but the source would dereference NULL at 0x00835944; it is therefore
 * reported as INCOMPLETE with has_result == 0, not as a normal NULL result. */
typedef struct mhxx_boot_job_create_result {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t pending_owned;      /* 1 = pending_storage ownership was proven  */
    uint8_t reserved0;
    uint8_t reserved1;
    uint32_t blocked_original_va;
    mhxx_boot_job *job;
    void *pending_storage;      /* explicit retained allocation, if any      */
    size_t pending_storage_bytes;
} mhxx_boot_job_create_result;

/* Wrapper result: the inner create outcome plus the wrapper's own source R0.
 * provided_r0 is 1 only after a non-NULL append (the wrapper wrote +0x50 then
 * +0x54) and 0 for the provided capacity-full NULL; it is not defined when the
 * inner outcome has no result.  An inner INCOMPLETE is propagated with
 * has_result == 0, never converted to a boolean 0. */
typedef struct mhxx_boot_job_wrapper_result {
    mhxx_boot_job_create_result create;
    uint32_t provided_r0;
} mhxx_boot_job_wrapper_result;

typedef struct mhxx_boot_job_release_result {
    mhxx_native_status status;
    uint8_t freed; /* 1 only when the FREE leaf reported COMPLETE             */
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
    uint32_t blocked_original_va;
} mhxx_boot_job_release_result;

/* Bind the native scaffolding ONCE: copy the 64 typed allocator refs (or clear
 * them when `allocators` is NULL), bind child_ops.release and its environment,
 * and store the borrowed DTI.  The env must be an explicitly zero-initialized
 * owned object (all fields defined) on this FIRST call; a call with
 * metadata_ready != 0 is refused with INVALID_PRECONDITION BEFORE the copy/
 * reset, so re-initialization can never erase a LIVE default record or the
 * bound allocator ops.  `allocators` may alias the env's own fresh slots because
 * the copy happens first.  The DTI must be non-NULL and a native descriptor
 * that was actually initialized (identity_word != 0); a zero BSS DTI is refused.
 * The id is NOT required to be nonzero: the source registration auto-id rule
 * can legitimately produce 0.  This does not construct a job, initialize the
 * default record or claim any heap/thread/Main readiness. */
mhxx_native_status mhxx_boot_job_env_init(
    mhxx_boot_job_env *env,
    const mhxx_type_descriptor *job_dti,
    const mhxx_boot_job_allocator *allocators /* 64 entries, or NULL */);

/* Recovered 0x00B15F50..0x00B15F94, the actual one-time default record
 * initializer.  It requires env != NULL, env->metadata_ready != 0 and
 * env->default_record_ready == 0; otherwise it returns INVALID_PRECONDITION
 * BEFORE any write.  It constructs exactly the proven scalars: empty name, two
 * zero tags, NULL owner, four ABSENT member bindings (the source's two unwritten
 * second words are BSS zero there and are explicit ABSENT closures here), and
 * three zero tail words.  It marks ONLY `default_record_ready`; it does not
 * touch the DTI, allocator slots, heap, OS thread or Main, and it is not a lazy
 * hook behind any unrestored 1783 driver phase.  The lifecycle is a once-only
 * sequence over an explicitly zero-initialized env: env_init, then this call.
 * This only prevents a double static reset; it does not freeze the OWNED
 * MUTABLE default_record, which 0x00835850 reads and copies LIVE on every
 * constructor and which other restored writers may update later. */
mhxx_native_status mhxx_boot_job_default_record_init(mhxx_boot_job_env *env);

/* AOT root record builder for the known literal 0x008821F4 callsite: name
 * "JobThread", tag halfwords 6/0x80, the borrowed owner view, compiled
 * count-reader in member 0, compiled count-writer in member 2, member 1/3
 * ABSENT and tail zero.  This is not the whole 0x00881FF8 constructor and does
 * not create a fake owner.  `out` and `owner` must be non-NULL. */
mhxx_native_status mhxx_boot_job_root_record_init(
    mhxx_boot_job_descriptor *out,
    mhxx_boot_job_owner_view *owner);

/* Recovered 0x0012C4D4 selector arithmetic: bits 23..28 of the job DTI packed
 * word, indexing the 64 typed slots.  No source table address is modeled. */
uint32_t mhxx_boot_job_allocator_index(uint32_t packed_word);

/* Recovered selector lookup.  Returns the borrowed env slot, or NULL when the
 * env/DTI is not a usable registered descriptor.  An empty slot is returned as
 * a slot with ops == NULL so create can report the missing ALLOC capability at
 * the exact source point instead of preflighting it. */
mhxx_boot_job_allocator *mhxx_boot_job_select_allocator(
    mhxx_boot_job_env *env);

/* Recovered 0x00881598: return owner +0x84 as the provided word.  Invalid view
 * is INVALID_PRECONDITION with has_result 0; a real word (including 0) is
 * COMPLETE with has_result 1. */
mhxx_boot_job_word_reply mhxx_boot_job_owner_count_read(
    const mhxx_boot_job_owner_view *owner);

/* Recovered 0x00881414, exact order: read owner +0x1C0 capacity first; if the
 * argument is 0 use 1; unsigned-min with capacity; if the result is > 1 clamp to
 * 1; store owner +0x84; return the unchanged owner identity (source R0 = THIS).
 * Invalid view is INVALID_PRECONDITION with no store. */
mhxx_boot_job_owner_reply mhxx_boot_job_owner_count_write(
    mhxx_boot_job_owner_view *owner, uint32_t value);

/* Recovered 0x008357F8 constructor.  `job` is allocated storage for a native
 * job.  The constructor installs the compiled child ops first, performs the
 * provisional writes, clears kind/key/flags, copies the initialized default
 * record, stores the read-only absent pair at +0x40, zeros +0x50/+0x54/+0x58
 * and stores the read-only absent pair at +0x48.  It returns THIS only on
 * COMPLETE.  Missing env metadata stops at 0x008357F8; a missing/uncopyable
 * default record stops at 0x00835850, keeping every earlier write.  An
 * INCOMPLETE job is NOT a constructed job; only its ownership token is valid. */
mhxx_boot_job_ctor_result mhxx_boot_job_construct(
    mhxx_boot_job *job,
    mhxx_boot_job_env *env);

/* Recovered 0x008358DC.  `kind` is the source R1 byte (the wrapper hardcodes
 * 4), `key` is the source R2 halfword, `descriptor` and `member_0048` are
 * borrowed typed records, and `flags_0007` is the source third stack word byte.
 * Order: count check, selector, allocation, constructor, kind/key, typed
 * descriptor copy, typed predicate copy, flags, count reload, increment count,
 * store &job->base into children[reloaded].  The descriptor preflight covers
 * only the 56-byte descriptor block (failure at 0x0083594C); the separate
 * predicate preflight follows the COMPLETED descriptor copy and stops at
 * 0x00835964 with that copy retained.  There is no combined dependency
 * pre-scan and no rollback.  All later native failures retain the earlier
 * allocation/constructor writes in pending_storage; a non-COMPLETE allocator or
 * constructor native status is preserved, and only a COMPLETE, has_result
 * allocation reply that provided NULL is blocked at 0x00835944. */
mhxx_boot_job_create_result mhxx_boot_job_create(
    mhxx_boot_job_env *env,
    mhxx_boot_job_child_slots *slots,
    uint8_t kind,
    uint16_t key,
    const mhxx_boot_job_descriptor *descriptor,
    const mhxx_boot_job_member_binding *member_0048,
    uint8_t flags_0007);

/* Recovered 0x00834DE4.  Hardcodes kind 4, forwards key/descriptor/member_0048/
 * flags to the create body, and only after a non-NULL append writes +0x50 from
 * `predicate_word_0050` and +0x54 from `range_word_0054` by exact u32 bit copy.
 * The source wrapper's own R0 is 1 after that non-NULL append and 0 for the
 * normal capacity-full NULL; an inner INCOMPLETE keeps has_result == 0. */
mhxx_boot_job_wrapper_result mhxx_boot_job_create_wrapper(
    mhxx_boot_job_env *env,
    mhxx_boot_job_child_slots *slots,
    uint16_t key,
    const mhxx_boot_job_descriptor *descriptor,
    uint32_t predicate_word_0050,
    uint32_t range_word_0054,
    const mhxx_boot_job_member_binding *member_0048,
    uint8_t flags_0007);

/* Recovered 0x008358C4: restore the typed child ops identity ONLY.  It does not
 * free, does not change any other field and does not synthesize a vtable word.
 * The source's literal class identity is supplied by the caller-owned env
 * instead of a hard-coded original VA. */
mhxx_native_status mhxx_boot_job_reset_identity(
    mhxx_boot_job_env *env,
    mhxx_boot_child *self);

/* Recovered 0x00835890 deleting release.  It installs the typed child ops
 * FIRST, then reselects the allocator from the CURRENT job DTI and requires the
 * FREE leaf; it calls FREE with the actual native pointer and the native job
 * size.  Missing DTI/slot/free keeps the node live and reports INCOMPLETE.
 * Nothing is read from the node after a successful FREE; no frame child slot or
 * count is removed (the source does neither).  The caller must honour the
 * original finalizer's lifetime contract explicitly. */
mhxx_boot_job_release_result mhxx_boot_job_release(
    mhxx_boot_job_env *env,
    mhxx_boot_child *self);

#endif /* MHXX_RECOMPILED_BOOT_JOB_H */
