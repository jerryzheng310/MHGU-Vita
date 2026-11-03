/* Native control-flow form of the three REQUIRED sFesta worker prerequisite
 * bodies:
 *   0x0088052C..0x00880574  worker-state constructor
 *   0x0012C53C..0x0012C550  stack-subobject constructor
 *   0x0012C4F0..0x0012C534  owned stack allocation
 *
 * WHAT THIS IS
 *   Ordinary native C over typed native state.  No source VA is a host pointer,
 *   no source VA is loaded at runtime, no vptr is dispatched, no original ABI
 *   blob or 0x44-byte shadow object exists, and no CPU/register/guest-memory
 *   helper is introduced.
 *
 * WHAT THIS IS NOT
 *   This is not the 0x00881FF8 MainBase prefix, not a whole known-body
 *   callback, not 0x008815A0 thread-manager/OS-ready logic, not thread or event
 *   creation, not a kernel thread, not a clock/SVC helper, and not the
 *   0x0012C4D4 allocator selector.  0x008815A0's real incoming R1=1 path needs
 *   one worker stack/event/thread; this slice restores only the three
 *   prerequisites and does not claim a started thread or ready Main.
 *
 * SOURCE CORRECTIONS ENCODED HERE
 *   - 0x0012C53C writes data NULL FIRST, the native identity marker SECOND and
 *     size 0 THIRD.  It is pure field initialization: no kernel allocation and
 *     no lock.  Its identity word is a native uint32 marker chosen by this
 *     projection, not the source vptr 0x00CDC7D0.
 *   - 0x0088052C writes a typed ABSENT thread ref (NULL, not a valid handle),
 *     byte 1 at logical +0x04, four zero event/state words at +0x0C/+0x10/
 *     +0x14/+0x18, calls 0x0012C53C on the stack at +0x2C, writes +0x38 zero,
 *     +0x40 0xFFFFFFFF and +0x3C zero, then calls 0x002E6034 with R0 =
 *     worker+0x38, not worker+0x3C.  The source returns the same worker in R0
 *     at 0x00880570/574 (MOV R0,R5; POP), i.e. source THIS.
 *   - 0x002E6034 is a pure one-parameter native store helper, not an OS mutex,
 *     and its block base is the caller's R0 = worker+0x38.  0x0012DA80 loads
 *     R1=1 and LDREX/STREX stores 1 at block+0 = worker+0x38; 0x002E6044/
 *     0x002E6048 store zero at block+4/+8 = worker+0x3C/+0x40.  The caller's
 *     R1 is ignored.  The native form is owned C11 atomic initialization of 0
 *     first, the two source pre-stores, then a relaxed atomic store of 1 and
 *     the two final zero words.  No lock/unlock/owner test/wait/readiness is
 *     provided.
 *   - The quoted source record figure 0x44 is provenance only.  No source
 *     write exists at +0x44.  No sizeof(mhxx_job_worker) == 0x44 assertion
 *     exists; native pointers are wider, and 0x002E6034's block+8 zero is the
 *     explicit +0x40 word rather than a +0x44 word.  Only source-written
 *     fields are initialized; the unwritten source bytes/words at
 *     +0x05..+0x0B and +0x1C..+0x2B are left unchanged, not memset.
 *   - 0x0012C4F0 reads the LIVE fixed fifth slot at 0x00D858FC+0x14, not the
 *     job DTI selector and not job virtual +0x18/+0x24.  Only ALLOCATE at
 *     allocator +0x20 is a typed leaf.  Expanded size is
 *     ((requested + 0xFFF) & 0xFFFFF000) + 0x1000 modulo 2^32; 0x4000 becomes
 *     0x5000 (20 KiB), not 16 KiB.  Unsigned wrap is the only rule: no overflow
 *     error, no clamp, no invented unsupported result.  The expanded size is
 *     stored at stack +0x08 BEFORE the allocator slot is read.  The provider is
 *     called with the live allocator, expanded bytes and alignment 4096, with
 *     no type id.  A non-NULL reply is stored at stack +0x04 and produces source
 *     bool 1; a NULL reply stores NULL and produces source bool 0 (including an
 *     expanded size of 0).  There is no NULL dereference here (unlike the job
 *     create body).
 *
 * OWNERSHIP AND LIFETIME
 *   The allocation environment BORROWS one live native allocator slot.  The
 *   caller keeps the environment, the slot storage, the ops table and the
 *   allocator's environment alive for the call and for any storage whose
 *   ownership is transferred to the stack.  The stack owns raw bytes only
 *   after a successful non-NULL allocation; no FREE/release body is in scope,
 *   so no free API is invented.  Pending storage returned with a non-COMPLETE
 *   receipt is an ownership token the caller must retain; it is never
 *   auto-freed, rolled back or assigned to stack.data.  The public allocation
 *   contract requires a freshly/empty constructed stack, or that the caller
 *   has already retained ownership of any prior stack.data before the call;
 *   this body neither frees nor resets a prior pointer.  The worker owns its
 *   embedded stack and, if later populated, its typed thread/event reference
 *   tokens; this slice creates none of those runtime objects and no SceUID is
 *   mapped to 0.
 */
#ifndef MHXX_RECOMPILED_JOB_WORKER_H
#define MHXX_RECOMPILED_JOB_WORKER_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#include "svc_platform.h"

/* Provenance only.  Never host pointers, never runtime address loads and never
 * code selectors. */
#define MHXX_JOB_WORKER_CTOR_VA 0x0088052Cu
#define MHXX_JOB_STACK_CTOR_VA 0x0012C53Cu
#define MHXX_JOB_STACK_ALLOC_VA 0x0012C4F0u
#define MHXX_JOB_WORKER_ATOMIC_INIT_VA 0x002E6034u
#define MHXX_JOB_STACK_ALLOCATOR_SOURCE_VA 0x00D858FCu

/* Fixed source slot selected by 0x0012C4F0: [0x00D858FC + 0x14]. */
#define MHXX_JOB_STACK_ALLOCATOR_SLOT 5u
/* The source ALLOCATE R2 immediate. */
#define MHXX_JOB_STACK_ALIGNMENT 4096u

/* Exact source points reported when a native capability is missing. */
#define MHXX_JOB_STACK_ALLOC_SLOT_LOAD_VA 0x0012C514u
#define MHXX_JOB_STACK_ALLOC_OPS_LOAD_VA 0x0012C518u
#define MHXX_JOB_STACK_ALLOC_ALLOC_LOAD_VA 0x0012C51Cu
#define MHXX_JOB_STACK_ALLOC_CALL_VA 0x0012C524u
#define MHXX_JOB_STACK_ALLOC_RESULT_VA 0x0012C528u

/* Forward declarations only.  The real SceUID/native thread/event backends are
 * not available in this slice.  A NULL pointer is ABSENT; it is not source UID
 * 0 and it is not a ready boolean.  No SceUID is typedef'd or fabricated. */
typedef struct mhxx_job_native_thread mhxx_job_native_thread;
typedef struct mhxx_job_native_event mhxx_job_native_event;

/* Native-only logical identity marker for a stack object.  The storage is an
 * explicit uint32_t so a short-enum ABI cannot shrink it; the enum only names
 * the constant.  It is not the source vptr and is never dispatched through. */
typedef uint32_t mhxx_job_stack_identity;
enum { MHXX_JOB_STACK_IDENTITY = 1 };

/* 0x0012C53C..0x0012C550.  The three source-written fields keep their source
 * order: identity (+0x00), data (+0x04), size (+0x08).  capacity, alignment
 * and owned are native-only ownership metadata and are zeroed only after the
 * three real source writes.  `data` is owned raw stack bytes only when
 * `owned != 0`; it is never a fake raw ABI object.  The native layout is not
 * the source 12-byte ABI and no sizeof == 12 assertion exists. */
typedef struct mhxx_job_stack {
    mhxx_job_stack_identity identity; /* logical source +0x00                */
    uint8_t *data;                    /* logical source +0x04, owned bytes   */
    uint32_t size;                    /* logical source +0x08, expanded size */
    size_t capacity;                  /* actual native bytes, 0 until success */
    size_t alignment;                 /* actual native alignment, 0 until success */
    uint8_t owned;                    /* 1 only after a proven non-NULL store */
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
} mhxx_job_stack;

/* One of the two source event slots at logical +0x0C/+0x10 and +0x14/+0x18.
 * A NULL ref is ABSENT: the constructor creates no event.  `state` is the
 * source word initialized to 0, not an event-ready flag. */
typedef struct mhxx_job_worker_event_slot {
    mhxx_job_native_event *ref;
    uint32_t state;
} mhxx_job_worker_event_slot;

/* 0x002E6034 projection: one owned C11 atomic word and the two words the
 * helper zeroes at +4/+8.  The block base is logical worker +0x38, so the
 * three words are worker +0x38/+0x3C/+0x40.  This is NOT an OS mutex,
 * SceMutex, recursive lock or readiness object. */
typedef struct mhxx_job_worker_atomic_block {
    _Atomic uint32_t word; /* logical worker +0x38, 0x0012DA80 stores 1 */
    uint32_t zero_004;     /* logical worker +0x3C, 0x002E6044 stores 0 */
    uint32_t zero_008;     /* logical worker +0x40, 0x002E6048 stores 0 */
} mhxx_job_worker_atomic_block;

/* Native worker-state projection.  Known source layout:
 *   +0x00 typed native thread ref (ABSENT NULL), +0x04 byte 1,
 *   +0x0C/+0x10 event 0, +0x14/+0x18 event 1, +0x1C/+0x20/+0x24/+0x28 four
 *   source words the constructor never writes, +0x2C the embedded stack,
 *   +0x38 the owned atomic block: word +0x38, zero_004 +0x3C, zero_008
 *   +0x40.  No source +0x44 word is written.
 * The four unwritten u32 fields are explicit opaque native fields and are
 * NEVER touched by the constructor.  This is not a 0x44-byte word array and
 * sizeof(mhxx_job_worker) is deliberately not asserted against 0x44. */
typedef struct mhxx_job_worker {
    mhxx_job_native_thread *thread;       /* logical +0x00, ABSENT = NULL   */
    uint8_t byte_004;                     /* logical +0x04, source byte 1  */
    mhxx_job_worker_event_slot events[2]; /* logical +0x0C..+0x1B           */
    uint32_t unwritten_01c;               /* logical +0x1C, left unchanged */
    uint32_t unwritten_020;               /* logical +0x20, left unchanged */
    uint32_t unwritten_024;               /* logical +0x24, left unchanged */
    uint32_t unwritten_028;               /* logical +0x28, left unchanged */
    mhxx_job_stack stack;                 /* logical +0x2C                 */
    mhxx_job_worker_atomic_block atomic_state; /* logical +0x38            */
} mhxx_job_worker;

_Static_assert(sizeof(mhxx_job_stack_identity) == 4u,
               "the native stack identity must stay one logical source word");
_Static_assert(sizeof(uint8_t) == 1u,
               "the source byte fields must stay one byte");
_Static_assert(sizeof(uint32_t) == 4u,
               "the source word metadata must stay four bytes");
_Static_assert(sizeof(void *) >= sizeof(uint32_t),
               "native pointers must never be truncated into game words");
_Static_assert(sizeof(_Atomic uint32_t) == 4u,
               "the source atomic word must stay exactly four bytes");
_Static_assert(_Alignof(_Atomic uint32_t) == 4u,
               "the source atomic word must stay four-byte aligned");
_Static_assert(offsetof(mhxx_job_stack, identity) == 0u,
               "the logical source identity must be the first stack field");
_Static_assert(offsetof(mhxx_job_stack, data) >
                   offsetof(mhxx_job_stack, identity),
               "the source data pointer follows the identity");
_Static_assert(offsetof(mhxx_job_stack, size) >
                   offsetof(mhxx_job_stack, data),
               "the source size follows the data pointer");
_Static_assert(offsetof(mhxx_job_worker, thread) == 0u,
               "the source thread ref must be the first worker field");
_Static_assert(offsetof(mhxx_job_worker, events) >
                   offsetof(mhxx_job_worker, byte_004),
               "the source event slots follow the source byte");
_Static_assert(offsetof(mhxx_job_worker, stack) >
                   offsetof(mhxx_job_worker, unwritten_028),
               "the embedded stack follows the four unwritten source words");
_Static_assert(offsetof(mhxx_job_worker, atomic_state) >=
                   offsetof(mhxx_job_worker, stack) +
                       sizeof(mhxx_job_stack),
               "the atomic block follows the embedded source stack");
_Static_assert(offsetof(mhxx_job_worker_atomic_block, zero_004) == 4u,
               "the first zero word must stay at atomic block +4");
_Static_assert(offsetof(mhxx_job_worker_atomic_block, zero_008) == 8u,
               "the second zero word must stay at atomic block +8");
_Static_assert(MHXX_JOB_STACK_ALLOCATOR_SLOT == 5u,
               "the source fixed allocator slot is slot 5");
_Static_assert(MHXX_JOB_STACK_ALIGNMENT == 4096u,
               "the source ALLOCATE alignment is 4096");

/* One genuine unrestored allocator leaf: source vtable +0x20 ALLOC only.  No
 * FREE, selector, DTI type id, kernel allocator or default malloc is added. */
typedef struct mhxx_job_stack_alloc_request {
    uint32_t requested_bytes;   /* source R1 before expansion                 */
    uint32_t expanded_bytes;    /* ((requested + 0xFFF) & ~0xFFF) + 0x1000    */
    uint32_t original_alignment;/* source R2 immediate 4096                   */
    uint32_t reserved0;         /* must be zero                               */
    size_t native_capacity;     /* exact raw bytes requested, == expanded     */
    size_t native_alignment;    /* actual native alignment, >= 4096           */
} mhxx_job_stack_alloc_request;

/* Every field is DEFINED on every provider return, even failure/has_result 0.
 * status/has_result are the native provider receipt, never a source R0.
 * ownership_proven means the provider owns storage_bytes bytes at `storage`;
 * COMPLETE + has_result + non-NULL requires it, capacity >= expanded and
 * alignment >= 4096.  A NULL storage with COMPLETE/has_result is the source's
 * normal allocation failure and a legitimate provided bool 0. */
typedef struct mhxx_job_stack_alloc_reply {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t ownership_proven;
    uint8_t reserved0;
    uint8_t reserved1;
    void *storage;
    size_t storage_bytes;     /* actual native capacity                      */
    size_t storage_alignment; /* actual native alignment                     */
} mhxx_job_stack_alloc_reply;

typedef struct mhxx_job_stack_allocator_ops {
    mhxx_job_stack_alloc_reply (*allocate)(
        void *environment, const mhxx_job_stack_alloc_request *request);
} mhxx_job_stack_allocator_ops;

/* One typed allocator ref.  `ops` and `environment` are borrowed native
 * implementation context; the environment is handed back unchanged. */
typedef struct mhxx_job_stack_allocator {
    const mhxx_job_stack_allocator_ops *ops;
    void *environment;
} mhxx_job_stack_allocator;

/* One valid native view of the LIVE fixed fifth slot.  `fixed_slot_5` may point
 * into a 64-slot owner table at index 5 or directly at the owner's current fifth
 * slot; this view is not the original table VA and no table arithmetic or DTI
 * selector is performed.  The slot is read fresh on every call: the caller must
 * keep it alive and synchronized, and must not replace it during the call. */
typedef struct mhxx_job_stack_alloc_env {
    const mhxx_job_stack_allocator *fixed_slot_5;
} mhxx_job_stack_alloc_env;

/* Every field is DEFINED on every return.  has_result == 1 iff the source bool
 * exists; `provided` is that source bool only then (0 for the legitimate NULL
 * allocation, 1 for a proven non-NULL store).  On every INCOMPLETE path
 * has_result == 0 and provided == 0.  pending_storage/pending_storage_bytes/
 * pending_storage_alignment/pending_owned preserve provider ownership metadata
 * even when status is an error; they are never auto-freed or assigned to
 * stack.data.  blocked_original_va is provenance only. */
typedef struct mhxx_job_stack_alloc_result {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t provided;
    uint8_t pending_owned;
    uint8_t reserved0;
    uint32_t blocked_original_va;
    void *pending_storage;
    size_t pending_storage_bytes;
    size_t pending_storage_alignment;
} mhxx_job_stack_alloc_result;

_Static_assert(sizeof(mhxx_job_stack_allocator_ops) ==
                   sizeof(mhxx_job_stack_alloc_reply (*)(
                       void *, const mhxx_job_stack_alloc_request *)),
               "the ALLOC leaf must be a real native function pointer");

/* Recovered 0x0012C53C..0x0012C550.  A NULL stack is refused BEFORE any write.
 * On COMPLETE the exact source order is data = NULL, identity = native marker,
 * size = 0, followed by native capacity/alignment/owned metadata zeroing.  It
 * does not allocate, lock, create an event/thread or clear any prior pointer;
 * if this is called over a stack that already owns data, the caller retains
 * that old ownership token first. */
mhxx_native_status mhxx_job_stack_construct(mhxx_job_stack *stack);

/* Recovered 0x0088052C..0x00880574.  A NULL worker is refused BEFORE any
 * write.  It writes only the source-written fields, in source order, and calls
 * the typed stack constructor at the embedded stack.  The source moves R5 back
 * into R0 at 0x00880570/574 and returns the same worker (source THIS); this
 * public constructor returns only mhxx_native_status metadata, never a SourceR0.
 * It does not expose or forge a separate SourceResult or turn native status
 * 0/1 into a source Rc: the caller already holds the input native worker
 * pointer, so it can recover the source THIS from that pointer.  It creates no
 * thread and no event, and it does not touch the four unwritten source words
 * or the source byte gap.  COMPLETE means the real source-written field bodies
 * (including the atomic tail) ran; it does NOT mean a thread started, an event
 * exists, or the Main/OS is ready. */
mhxx_native_status mhxx_job_worker_construct(mhxx_job_worker *worker);

/* Recovered 0x0012C4F0..0x0012C534.  `requested_bytes` is source R1.  The
 * expanded size is computed with uint32 wraparound, stored at stack +0x08
 * BEFORE the LIVE fixed slot 5 is read, and the stack data pointer is left
 * unchanged until a COMPLETE/has_result receipt is actually committed.  A
 * missing env/slot/ops/allocate returns INCOMPLETE with has_result 0 at the
 * exact source points 0x0012C514/518/51C/524, keeping the computed size.
 * A provider non-COMPLETE status is preserved; a COMPLETE receipt with
 * has_result 0 becomes INCOMPLETE.  A COMPLETE/has_result NULL stores NULL,
 * clears native ownership and returns provided 0 (legitimate, including
 * expanded 0).  A COMPLETE/has_result non-NULL is committed only with
 * ownership_proven, sufficient capacity and 4096 alignment; otherwise the
 * result is INCOMPLETE and the provider's pending ownership metadata is
 * retained.  The provider is always called for zero/wrapped expanded sizes.
 * The caller keeps env/slot/ops/allocator environment alive. */
mhxx_job_stack_alloc_result mhxx_job_stack_allocate(
    mhxx_job_stack *stack,
    uint32_t requested_bytes,
    const mhxx_job_stack_alloc_env *env);

#endif /* MHXX_RECOMPILED_JOB_WORKER_H */
