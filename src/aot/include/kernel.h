// Kernel object types shared by kernel.c and the IPC / service layer.
#pragma once
#include <pthread.h>
#include <setjmp.h>

#include "rt.h"

// ------------------------------------------------------------------ results
#define R_OK_ 0u
#define R_TIMEOUT 0xEA01
#define R_CANCELLED 0xEC01
#define R_INVALID_HANDLE 0xE401
#define R_INVALID_STATE 0xFA01
#define R_INVALID_ADDRESS 0xCC01
#define R_NOT_FOUND 0xF201
#define R_INVALID_ENUM 0xF001
#define R_OUT_OF_RESOURCE 0xD001

// The single guest process identity this runtime exposes: GetProcessId returns it and the IPC seam
// treats it as the only trusted process ID.
#define KERNEL_GUEST_PROCESS_ID 0x81u

typedef struct KThread KThread;

typedef enum { KOBJ_THREAD = 1, KOBJ_EVENT, KOBJ_SESSION, KOBJ_SHMEM, KOBJ_TMEM } KType;
typedef enum { WAIT_NONE = 0, WAIT_MUTEX, WAIT_CONDVAR, WAIT_ARBITER } WaitKind;

typedef struct KObject {
    KType type;
    int refs;
    int holds;  // in-flight IPC request holds and a native producer's own hold (g_klock): a last-handle
                // close waits for both, so an object never dies while a request or its producer is live
    bool signaled;
    // Set by the native event factory on an object whose only guest handle is the READABLE end: its
    // producer is Native, so a guest SignalEvent is refused while ClearEvent and ResetSignal - the calls
    // the real Guest SDK actually makes on such an event - stay legal.  This is an object flag, not a
    // hold test: it keeps the readable end read-only for the Guest even after the producer released its
    // hold.  Every older object (the event pair, sessions, shared memory) keeps it false.
    bool native_event_readable_only;
} KObject;

typedef KObject KEvent;

struct KThread {
    KObject obj;  // signaled when the thread exits
    Cpu cpu;
    pthread_t host;  // detached native pthread; the SDK reclaims its stack/TCB after thread_main
    uint32_t entry, tls;
    uint64_t id;
    uint32_t handle;
    int prio, core;            // guest request, logical 0..2: never clamped, never overwritten by a read-back
    int applied_core;          // -1 until the Native SDK accepted it or a real Get named that singleton; not a
                               // measured "running on this cpu" claim (only SVC 0x10 reads the real CPU id)
    int native_uid;            // this thread's own id from sceKernelGetThreadId; UID 0 is a legal UID
    bool native_uid_valid;     // g_klock: true only while that native thread lives (published on start, cleared
                               // before it signals finished), so a stale UID is never reused
    int native_affinity_mask;  // raw mask the Native SDK last reported for this UID (diagnostics)
    int native_affinity_rc;    // raw Native return code (diagnostics; never handed to the guest as a result)
    bool cancel, in_sync_wait;
    uint32_t sync_handles, sync_count;  // (debug dump) what WaitSynchronization waits on
    // wait state (protected by g_klock)
    WaitKind wait_kind;
    uint32_t wait_addr, wait_mutex;
    uint32_t wait_tag, wait_result;
    KThread *wnext;
    KThread *snext;        // in WaitSynchronization (g_syncwaiters)
    pthread_cond_t cond;   // each thread sleeps on its own condition; wakers signal it directly
    jmp_buf unwind;        // svcExitThread: back to thread_main
    bool started, finished;
    bool native_main_owner;  // Native boot's own main-owner hold; does not depend on a Guest handle
    bool constructing;     // thread_new is still publishing this object (g_klock): never finalize early
    bool reap_pending;     // cond destroy failed: owned by the retry list, not freed
    KThread *anext;        // every thread (g_klock)
    KThread *rnext;        // finalize retry list (g_klock)
};

/* One committed 0x13 map record.  `used` is explicit because guest address 0 is valid; `reserved` and
 * `unmapping` are the in-flight reservation kinds. */
typedef struct KShmemMap {
    uint8_t used, reserved, unmapping, pad;
    uint32_t guest, size, perm;
} KShmemMap;

/* A native-created shared-memory object.  obj.refs counts the native creator (until release_owner
 * consumes it), every guest handle and every committed map record; obj.holds counts the kernel bridge
 * reservation and each native creator window.  Only refs==0 && holds==0 drops the lease and frees the
 * object.  `owner_held` is the one-shot native ownership flag and `inflight` serializes the guest_addr
 * publication and the map records per object. */
typedef struct KSharedMem {
    KObject obj;
    uint32_t size;
    uint32_t guest_max_perm;
    mhgu_aot_lease lease;
    uint32_t guest_addr;  // last committed guest base; the map records are authoritative
    bool owner_held;
    bool inflight;
    void (*on_map)(struct KSharedMem *s);  // mapping notification only; never under g_klock
    KShmemMap maps[MHGU_AOT_MAX_SHARED_MAPS];
    // An orphan whose lease drop did not commit stays on the kernel's independent pending_next list.
    // It is never freed while lease != 0 and never re-linked while already parked (no cycle/double free).
    bool pending_parked;
    struct KSharedMem *pending_next;
} KSharedMem;

/* One transfer-memory object (svc 15), the port of the baseline's KTransferMem: the range stays
 * mapped exactly as the bridge already has it (the baseline's plat_commit is this bridge's
 * loader-owned view of the same guest range), the handle is what a service later receives, and
 * perm is the guest's request word kept unchanged for that consumer. */
typedef struct KTransferMem {
    KObject obj;
    uint32_t addr;
    uint32_t size;
    uint32_t perm;
} KTransferMem;

extern pthread_mutex_t g_klock;
extern KThread *g_waitlist;

KObject *handle_get(uint32_t h);
uint32_t kernel_new_handle(KObject *o);
/* IPC copy descriptors: add one reference to a shared-memory object and publish it as a fresh
 * opaque guest handle.  The source lookup, the empty-slot precheck, refs++ and the publication are
 * one g_klock critical section; only KOBJ_SHMEM is copyable in this slice, so THREAD/SESSION/EVENT
 * copies are refused instead of sharing a lifecycle.  Returns the existing Result codes
 * (R_INVALID_HANDLE, R_INVALID_STATE, R_OUT_OF_RESOURCE, R_INVALID_ADDRESS), never a bool and never
 * a FATAL; on failure *out stays 0, no reference is added and no slot is taken. */
uint32_t kernel_duplicate_handle(uint32_t src, uint32_t *out);
bool kernel_close_handle(uint32_t h);  // close one handle: orphaned SESSION is released after g_klock
KObject *kernel_session_acquire(uint32_t h);  // g_klock: handle lookup + one request hold, SESSION only
void kernel_session_release(KObject *o);      // drop the hold; last ref+hold detaches outside g_klock
void ipc_session_release(KObject *o);         // ipc.c: free a session with no guest handle and no hold
void kernel_signal(KObject *o);  // caller holds g_klock
void kernel_init(void);
KThread *kernel_create_main_thread(uint32_t entry, uint32_t stack_size, int prio);
void kernel_run_main(KThread *t, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3);
/* Native boot's own main-owner hold: created before run and independent of the Guest handle.
 * finished: OK with *out_finished; release: OK consumes the hold, BUSY keeps it while the main
 * thread is unfinished, PRECONDITION means this pointer owns nothing.  Release never closes a
 * Guest handle and does not free while Guest references remain; a real condvar teardown failure
 * is KERNEL with its pthread rc and leaves the object on the existing pending root. */
mhgu_aot_result kernel_main_owner_finished(const KThread *owner, bool *out_finished);
mhgu_aot_result kernel_main_owner_release(KThread **owner);
uint32_t kernel_current_thread_handle(void);
Cpu *kernel_current_cpu(void);
/* The current thread's registers by number ({ pc, sp, lr, tpidruro }) for a caller that must not take the
 * register layout: the memory bridge documents that it never includes the guest runtime headers.  false:
 * this host thread has no guest context. */
bool kernel_current_cpu_regs(uint32_t regs[4]);
KThread *kernel_current_thread(void);
KEvent *kernel_create_event_pair(uint32_t *writable, uint32_t *readable);
/* Native-service event: one KOBJ_EVENT whose only guest handle is the READABLE end, published with the
 * native producer's own hold in obj.holds and never with a private writable handle.  out_readable may be
 * NULL: the factory then allocates a real owner-only object (holds 1, refs 0, calloc'd) and no private
 * Guest template handle, which is the shape the response-held copy path uses.  Allocation and a full
 * handle table stay non-fatal Results (R_OUT_OF_RESOURCE) with no handle, no reference and no lost
 * object, and a NULL out_producer is R_INVALID_ADDRESS; every value written stays 0 on failure.  A
 * published handle takes g_klock with checked lock/unlock and a real failure is FATAL with the pthread
 * rc.  The Guest may clear or reset its readable end but may not signal it, because the producer is
 * Native.  kernel_release_native_event consumes the caller's producer hold exactly once (a repeated call
 * on the cleared inout is a plain Result, never a double free), clears the caller's pointer only when
 * that hold really went away, decides the orphan under g_klock and frees outside it; a guest handle that
 * outlives the release keeps the object alive for the Guest alone, and no Native callback runs under
 * g_klock.  The old two-out call keeps its exact behavior. */
uint32_t kernel_create_native_event(KEvent **out_producer, uint32_t *out_readable);
uint32_t kernel_release_native_event(KEvent **producer);
/* Native-service shared memory: out_owner is required; out_handle == NULL creates the native
 * owner/lease only (no guest template handle), while a non-NULL out_handle requests both the owner and
 * one guest handle.  If the requested guest handle cannot be published after the lease and creator
 * reference were committed, this returns MHGU_AOT_ERR_FULL with *out_owner still valid and *out_handle
 * 0; the caller must release that owner like any committed owner, so the native ownership/lease is
 * never lost.  On other failures *out_owner is NULL.  The owner release is one-shot and clears the
 * caller's pointer only when the creator reference was consumed (a late Free/unlock failure still
 * consumes it); map records keep the object alive after a handle closes.  native_begin/end is the only
 * creator access window: a checked lease value-pin token, no raw lease base. */
mhgu_aot_result kernel_create_shared_memory(uint32_t size, uint32_t guest_max_perm,
                                            void (*on_map)(KSharedMem *), KSharedMem **out_owner,
                                            uint32_t *out_handle);
mhgu_aot_result kernel_shmem_release_owner(KSharedMem **owner);
mhgu_aot_result kernel_shmem_native_begin(KSharedMem *s, uint32_t offset, uint32_t size,
                                          uint32_t access, void **out_ptr, mhgu_aot_pin *out_pin);
mhgu_aot_result kernel_shmem_native_end(KSharedMem *s, mhgu_aot_pin *pin);
/* Native response holds for copy descriptors.  retain: the caller's creator reference or live hold
 * keeps the KSharedMem* valid while g_klock increments obj.holds; only KOBJ_SHMEM is accepted.
 * allocate_guest_handle_from_held_shared: while that response hold is live, scan the handle table,
 * refs++ and publish a fresh opaque guest handle for the same shared object in one g_klock section; a
 * full table is R_OUT_OF_RESOURCE (non-fatal, *out stays 0), never a FATAL.  release: drop exactly one
 * response hold under g_klock; the last ref+hold follows the accepted destroy/pending path outside
 * g_klock, so no Native callback runs under the lock; a destroy failure is logged/parked by that path
 * (the helper cannot fail a response that already committed). */
void kernel_retain_response_shared(KSharedMem *s);
uint32_t kernel_allocate_guest_handle_from_held_shared(KSharedMem *s, uint32_t *out);
void kernel_release_response_shared(KSharedMem *s);
/* Native response holds for one copied event, the typed counterpart of the shared-memory block above.
 * retain: true only when ev is a KOBJ_EVENT carrying native_event_readable_only, still has a live hold
 * (holds > 0) and one response hold was taken under g_klock; NULL, a non-event, an ordinary writable
 * pair event, or an object kept alive only by Guest refs is refused with nothing retained and no cast.
 * A hold-count saturation is refused instead of wrapping and invents no new Result.
 * allocate_guest_handle_from_held_event: while that response hold is live, publish a fresh Guest
 * READABLE handle for the same object (refs++ and the slot in one g_klock section); a full table is
 * R_OUT_OF_RESOURCE (non-fatal, *out stays 0), never a FATAL and never a 0 handle.  release: drop exactly
 * one response hold under g_klock, wake under the lock, and free the object only when refs and holds are
 * both gone, outside g_klock.  The caller must own a live response hold and call release exactly once;
 * the IPC response clears its slot before calling, so no hold is released twice, and a raw pointer whose
 * object was already freed is a caller contract violation, not something this function can detect.
 * Lock/unlock failures are FATAL with the real rc, like the main-owner API. */
bool kernel_retain_response_event(KEvent *ev);
uint32_t kernel_allocate_guest_handle_from_held_event(KEvent *ev, uint32_t *out);
void kernel_release_response_event(KEvent *ev);
int kernel_stack_callers(uint32_t sp, char *line, size_t size);  // " addr addr ...": the game's calls, from the stack
void kernel_log_guest_stack(const char *tag, const Cpu *c);       // logs tag, lr and those callers
uint32_t kernel_heap_size(void);
