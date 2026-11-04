// Kernel object types shared by kernel.c and the IPC / service layer.
#pragma once
#include <pthread.h>
#include <setjmp.h>

#include "rt.h"

typedef struct KThread KThread;

typedef enum { KOBJ_THREAD = 1, KOBJ_EVENT, KOBJ_SESSION, KOBJ_SHMEM, KOBJ_TMEM } KType;
typedef enum { WAIT_NONE = 0, WAIT_MUTEX, WAIT_CONDVAR, WAIT_ARBITER } WaitKind;

typedef struct KObject {
    KType type;
    int refs;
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

extern pthread_mutex_t g_klock;
extern KThread *g_waitlist;

KObject *handle_get(uint32_t h);
uint32_t kernel_new_handle(KObject *o);
void kernel_signal(KObject *o);  // caller holds g_klock
void kernel_init(void);
KThread *kernel_create_main_thread(uint32_t entry, uint32_t stack_size, int prio);
void kernel_run_main(KThread *t, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3);
uint32_t kernel_current_thread_handle(void);
Cpu *kernel_current_cpu(void);
KThread *kernel_current_thread(void);
KEvent *kernel_create_event_pair(uint32_t *writable, uint32_t *readable);
int kernel_stack_callers(uint32_t sp, char *line, size_t size);  // " addr addr ...": the game's calls, from the stack
void kernel_log_guest_stack(const char *tag, const Cpu *c);       // logs tag, lr and those callers
uint32_t kernel_heap_size(void);
