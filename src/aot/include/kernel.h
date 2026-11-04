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
    int holds;  // in-flight IPC request holds (g_klock): a last-handle close waits for them
    bool signaled;
} KObject;

typedef KObject KEvent;

struct KThread {
    KObject obj;  // signaled when the thread exits
    Cpu cpu;
    pthread_t host;  // detached native pthread; the SDK reclaims its stack/TCB after thread_main
    uint32_t entry, tls;
    uint64_t id;
    uint32_t handle;
    int prio, core;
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

extern pthread_mutex_t g_klock;
extern KThread *g_waitlist;

KObject *handle_get(uint32_t h);
uint32_t kernel_new_handle(KObject *o);
bool kernel_close_handle(uint32_t h);  // close one handle: orphaned SESSION is released after g_klock
KObject *kernel_session_acquire(uint32_t h);  // g_klock: handle lookup + one request hold, SESSION only
void kernel_session_release(KObject *o);      // drop the hold; last ref+hold detaches outside g_klock
void ipc_session_release(KObject *o);         // ipc.c: free a session with no guest handle and no hold
void kernel_signal(KObject *o);  // caller holds g_klock
void kernel_init(void);
KThread *kernel_create_main_thread(uint32_t entry, uint32_t stack_size, int prio);
void kernel_run_main(KThread *t, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3);
uint32_t kernel_current_thread_handle(void);
Cpu *kernel_current_cpu(void);
KThread *kernel_current_thread(void);
KEvent *kernel_create_event_pair(uint32_t *writable, uint32_t *readable);
/* Native-service shared memory: create returns the native owner pointer and one guest handle.  The
 * owner release is one-shot and clears the caller's pointer only when the creator reference was
 * consumed (a late Free/unlock failure still consumes it); map records keep the object alive after a
 * handle closes.  native_begin/end is the only creator access window: a checked lease value-pin token,
 * no raw lease base. */
mhgu_aot_result kernel_create_shared_memory(uint32_t size, uint32_t guest_max_perm,
                                            void (*on_map)(KSharedMem *), KSharedMem **out_owner,
                                            uint32_t *out_handle);
mhgu_aot_result kernel_shmem_release_owner(KSharedMem **owner);
mhgu_aot_result kernel_shmem_native_begin(KSharedMem *s, uint32_t offset, uint32_t size,
                                          uint32_t access, void **out_ptr, mhgu_aot_pin *out_pin);
mhgu_aot_result kernel_shmem_native_end(KSharedMem *s, mhgu_aot_pin *pin);
int kernel_stack_callers(uint32_t sp, char *line, size_t size);  // " addr addr ...": the game's calls, from the stack
void kernel_log_guest_stack(const char *tag, const Cpu *c);       // logs tag, lr and those callers
uint32_t kernel_heap_size(void);
