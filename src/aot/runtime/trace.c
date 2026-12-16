// Bounded diagnostic trace: what the runtime last really did, so the next crash can be read backwards.
//
// Console first.  Every event is mirrored to the real device console with the SDK's own
// sceClibPrintf BEFORE any file is attempted, and only the SDK's sceClibVsnprintf/sceClibSnprintf
// format it: no newlib stdio (printf/vsnprintf/fputs/stderr), no heap, no new lock, no call back into
// aot/fs/kernel.  After the console copy, one append (a real sceIoOpen/sceIoWrite/sceIoClose) to
// ux0:/data/mhxx/trace.log is tried only when the one-time current-session init is ready.  That init
// (trace_begin_session, called by the production main before its guest threads start) creates the two
// canonical directories, unlinks the previous trace.log, exclusive-creates a new empty file and closes
// it; a hook arriving while it runs or after it failed stays console-only.  The init's real
// mkdir/remove/create/close return codes are printed once.  Per-line open/write/close return codes go
// to the console when they are not the expected success, under two small independent budgets (2
// reports for the mkdir attempts, 8 for every other I/O result, including a short write and a failed
// close).  A report never retries, never loops and never re-enters the trace, so a dead card or a full
// card cannot change what the guest does: the console line is already out.  The line itself is built
// on a 192-byte stack buffer.
//
// Counters, gates and key slots are C11 atomics, because the hooks run on the boot thread and on guest
// workers at the same time: a sequence number is reserved by one atomic step and passed down as a local
// (the shared counter is never re-read as "the current line").  The lock-freedom asserted below is the
// whole locking story: no mutex is put on the path this trace exists to observe.  Sequence numbers
// count calls, not I/O successes.

/* Production keeps error reports and the actual capture/submit path.
 * Define MHGU_VERBOSE_PROBES=1 to collect per-call diagnostics. */
#ifndef MHGU_VERBOSE_PROBES
#define MHGU_VERBOSE_PROBES 0
#endif

#include <assert.h>  // static_assert: the C11 spelling of the compile-time lock-free check below
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
// After stdint.h: the SDK's newlib headers need the exact-width typedefs before stdatomic.h parses.
#include <stdatomic.h>

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/threadmgr.h>

#include "trace.h"

#define TRACE_PATH "ux0:/data/mhxx/trace.log"
#define TRACE_DIR "ux0:/data/mhxx"
#define TRACE_DIR_ROOT "ux0:/data"
#define TRACE_DIR_MODE 0x1ffu
#define TRACE_LINE_MAX 192   // the whole stack buffer: sequence number, text, newline and NUL
#define TRACE_SEQ_MAX 10     // the longest decimal sequence number (uint32_t)
#define TRACE_FILE_MODE 0x1a4u  // the file mode 0644: rw-r--r--, an ordinary diagnostic file
#define TRACE_IO_ERR_MAX 8u  // console reports for a failed/short open, write or close, ever
#define TRACE_IO_MKDIR_MAX 2u  // the two mkdir attempts report their real rc once each
// The session is one-shot per process: 0 unclaimed, 1 initializing, 2 ready, 3 file-disabled.
#define TRACE_SESSION_UNCLAIMED 0u
#define TRACE_SESSION_INIT 1u
#define TRACE_SESSION_READY 2u
#define TRACE_SESSION_DISABLED 3u
// The ARM SVC immediate is 8 bits, so one counter per imm value is a complete table, not a sample.
#define TRACE_SVC_SLOTS 256u
// HLE names are identified by a hash of their first characters, held in a direct-mapped table: the
// bounded probe is the only cost, and a name that finds no free slot shares one overflow budget instead
// of being silently dropped.  The key is a hash of at most the first TRACE_NAME_HASH characters, so it
// is an identity budget, NOT an exact string identity: two names with the same hash share one budget,
// and that merge is a known, accepted imprecision of these counts.
#define TRACE_NAME_SLOTS 256u
#define TRACE_NAME_PROBE 8
#define TRACE_NAME_HASH 63u

// Every trace counter is one atomic word, and the trace is only correct-as-documented while such an
// operation needs no lock: this is a compile-time statement about the target, not an assumption.
static_assert(ATOMIC_INT_LOCK_FREE == 2, "trace counters must be lock-free: the trace takes no lock");
static_assert(sizeof(_Atomic unsigned) == sizeof(unsigned),
              "a trace counter must not grow or move the slot it counts");
static_assert((TRACE_SVC_SLOTS & (TRACE_SVC_SLOTS - 1u)) == 0u, "the SVC table is indexed by a mask");
static_assert((TRACE_NAME_SLOTS & (TRACE_NAME_SLOTS - 1u)) == 0u, "the name table is indexed by a mask");

typedef struct { _Atomic unsigned shown, total; } TraceCount;

static _Atomic unsigned trace_lines;   // lines attempted: the cap counts calls, not I/O successes
static _Atomic unsigned trace_capped;  // the single "trace capped" notice was already sent
static _Atomic unsigned trace_session_state;  // 0 unclaimed, 1 initializing, 2 ready, 3 file-disabled
static _Atomic unsigned trace_io_seen;        // per-line open/write/close report budget
static _Atomic unsigned trace_io_mkdir_seen;  // the two init mkdir attempts report once each
// BSS-initialized ownership record for the one-shot EXCL session create: a failed close keeps the real
// fd and rc here, so the console line reports actual retained ownership instead of a bare fd_retained
// token.  owned==0 with fd==-1 means no session-create descriptor is owned.
static struct {
    SceUID fd;
    int owned;
    int close_error;
} trace_create_owner;
static TraceCount svc_counts[TRACE_SVC_SLOTS];
static TraceCount svc_other;       // an imm outside the 8-bit table: impossible for a real SVC, never silent
static TraceCount nameless_count;  // trace_hle(NULL)
static TraceCount name_overflow;   // a name whose probe window was full, or whose slot claim was lost
static struct { _Atomic unsigned key; TraceCount count; } name_counts[TRACE_NAME_SLOTS];

// ---- one console line about the file itself: bounded, console-only, so it cannot recurse
static bool trace_io_allow(_Atomic unsigned *seen, unsigned limit) {
    unsigned cur = atomic_load_explicit(seen, memory_order_relaxed);
    while (cur < limit) {
        if (atomic_compare_exchange_weak_explicit(seen, &cur, cur + 1u,
                                                 memory_order_relaxed, memory_order_relaxed))
            return true;
    }
    return false;  // saturating budget: wraparound cannot reopen a diagnostic gate
}

// One-time current-process log reset.  The CAS winner performs all directory/create I/O; every other
// caller returns immediately, so a hook racing this init never waits and never appends to a file that
// is about to be unlinked.  The init reports its real return codes itself, once and directly, and it
// never calls trace_event/trace_out (that would recurse into the uninitialized state).
void trace_begin_session(void) {
    unsigned expected = TRACE_SESSION_UNCLAIMED;
    SceUID fd;
    int mkdir_root_rc;
    int mkdir_dir_rc;
    int remove_rc;
    int close_rc;

    if (!atomic_compare_exchange_strong_explicit(&trace_session_state, &expected,
                                                 TRACE_SESSION_INIT,
                                                 memory_order_acq_rel,
                                                 memory_order_acquire))
        return;  // init already claimed (running, ready or failed): never wait, never retry

    mkdir_root_rc = sceIoMkdir(TRACE_DIR_ROOT, TRACE_DIR_MODE);
    if (trace_io_allow(&trace_io_mkdir_seen, TRACE_IO_MKDIR_MAX))
        (void)sceClibPrintf("trace io mkdir %s rc=%d\n", TRACE_DIR_ROOT, mkdir_root_rc);
    mkdir_dir_rc = sceIoMkdir(TRACE_DIR, TRACE_DIR_MODE);
    if (trace_io_allow(&trace_io_mkdir_seen, TRACE_IO_MKDIR_MAX))
        (void)sceClibPrintf("trace io mkdir %s rc=%d\n", TRACE_DIR, mkdir_dir_rc);

    remove_rc = sceIoRemove(TRACE_PATH);
    fd = sceIoOpen(TRACE_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_EXCL, TRACE_FILE_MODE);
    if (fd < 0) {  // SceUID 0 is a valid descriptor, so only a negative value is a failure
        (void)sceClibPrintf("trace session reset reset_on_start=1 delete_previous=1 "
                            "mkdir_root_rc=%d mkdir_dir_rc=%d remove_rc=%d create_rc=0x%08X "
                            "console_only=1 no_retry=1\n",
                            mkdir_root_rc, mkdir_dir_rc, remove_rc, (unsigned int)fd);
        atomic_store_explicit(&trace_session_state, TRACE_SESSION_DISABLED, memory_order_release);
        return;
    }
    trace_create_owner.fd = fd;
    trace_create_owner.owned = 1;
    trace_create_owner.close_error = 0;
    close_rc = sceIoClose(fd);
    if (close_rc != 0) {
        trace_create_owner.close_error = close_rc;
        (void)sceClibPrintf("trace session reset reset_on_start=1 delete_previous=1 "
                            "mkdir_root_rc=%d mkdir_dir_rc=%d remove_rc=%d create_fd=%d "
                            "close_rc=%d owned=%d fd_retained=%d console_only=1 no_retry=1\n",
                            mkdir_root_rc, mkdir_dir_rc, remove_rc,
                            (int)trace_create_owner.fd, trace_create_owner.close_error,
                            trace_create_owner.owned, trace_create_owner.owned);
        atomic_store_explicit(&trace_session_state, TRACE_SESSION_DISABLED, memory_order_release);
        return;
    }
    trace_create_owner.owned = 0;
    trace_create_owner.fd = -1;
    (void)sceClibPrintf("trace session reset reset_on_start=1 delete_previous=1 "
                        "mkdir_root_rc=%d mkdir_dir_rc=%d remove_rc=%d create_fd=%d close_rc=0\n",
                        mkdir_root_rc, mkdir_dir_rc, remove_rc, (int)fd);
    atomic_store_explicit(&trace_session_state, TRACE_SESSION_READY, memory_order_release);
}

// ---- the real output: console first, then one append.  Every I/O result is reported as it really is.
static void trace_out(const char *text, size_t len) {
    SceUID fd;
    int rc;

    (void)sceClibPrintf("%s", text);  // the copy that survives a missing card: the console, first

    if (atomic_load_explicit(&trace_session_state, memory_order_acquire) != TRACE_SESSION_READY) {
        trace_begin_session();  // no-wait fallback; production main normally did this before any hook
        if (atomic_load_explicit(&trace_session_state, memory_order_acquire) != TRACE_SESSION_READY)
            return;  // init running or file-disabled: this line is console-only, no old-file append
    }

    fd = sceIoOpen(TRACE_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, TRACE_FILE_MODE);
    if (fd < 0) {  // SceUID 0 is a valid descriptor, so only a negative value is a failure
        if (trace_io_allow(&trace_io_seen, TRACE_IO_ERR_MAX))
            (void)sceClibPrintf("trace io open %s rc=%d\n", TRACE_PATH, (int)fd);
        return;
    }
    rc = sceIoWrite(fd, text, (SceSize)len);
    if (rc < 0) {
        if (trace_io_allow(&trace_io_seen, TRACE_IO_ERR_MAX))
            (void)sceClibPrintf("trace io write rc=%d\n", rc);
    } else if ((size_t)rc != len) {
        if (trace_io_allow(&trace_io_seen, TRACE_IO_ERR_MAX))  // a partial write: reported once, never retried
            (void)sceClibPrintf("trace io short write rc=%d want=%u\n", rc, (unsigned)len);
    }
    rc = sceIoClose(fd);
    if (rc != 0 && trace_io_allow(&trace_io_seen, TRACE_IO_ERR_MAX))  // a failed close is said, not looped on
        (void)sceClibPrintf("trace io close rc=%d\n", rc);
}

// Reserve the next line number atomically.  Past TRACE_MAX_LINES nothing is emitted except, once and on
// both sinks, the cap notice.  The reserved number is returned to the caller as a local.
static bool trace_reserve(uint32_t *seq) {
    unsigned cur = atomic_load_explicit(&trace_lines, memory_order_relaxed);

    for (;;) {
        if (cur >= (unsigned)TRACE_MAX_LINES) break;  // capped: the counter stays at the bound
        if (atomic_compare_exchange_weak_explicit(&trace_lines, &cur, cur + 1u,
                                                 memory_order_relaxed, memory_order_relaxed)) {
            *seq = (uint32_t)cur + 1u;
            return true;
        }
    }
    if (atomic_exchange_explicit(&trace_capped, 1u, memory_order_acq_rel) == 0u) {
        static const char capped[] = "trace capped\n";
        trace_out(capped, sizeof capped - 1u);  // console and file, exactly once
    }
    return false;
}

// The shown count saturates at the per-key bound; the diagnostic total is modulo unsigned range.
static bool trace_gate(TraceCount *c, uint32_t limit) {
    atomic_fetch_add_explicit(&c->total, 1u, memory_order_relaxed);
    return trace_io_allow(&c->shown, (unsigned)limit);
}

// Write a uint32_t as decimal; returns the number of characters written (at most cap).
static size_t trace_put_u32(char *dst, size_t cap, uint32_t v) {
    char digits[TRACE_SEQ_MAX];
    size_t nd = 0, n = 0;
    do {
        digits[nd++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && nd < sizeof digits);
    while (nd > 0 && n < cap) dst[n++] = digits[--nd];
    return n;
}

// What the formatter really left in the window: the SDK contract says the return is the length it WOULD
// have written, but the emulated SDK returns 0 for a vsnprintf that did write, so the return value is not
// trusted for the count.  The formatter NUL-terminates inside `room` bytes, so the length is the first NUL
// in the window; a window with no NUL is treated as truncated at room-1.
static size_t trace_text_len(const char *s, size_t room) {
    size_t i;
    if (room == 0u) return 0u;
    for (i = 0u; i < room; i++)
        if (s[i] == 0) return i;
    return room - 1u;
}

// "<seq> t<thread> <text>\n" into a stack buffer, one newline byte always kept in reserve.  The
// sequence number is the caller's reserved local, never the shared counter.
static void trace_emit(uint32_t seq, const char *fmt, va_list ap) {
    char line[TRACE_LINE_MAX];
    size_t n, room;
    int rest;

    n = trace_put_u32(line, sizeof line - 2u, seq);
    if (n + 2u < sizeof line) line[n++] = ' ';
    // The thread id separates the guest worker that owns a runtime lock from the boot thread.
    room = sizeof line - n - 1u;
    rest = sceClibSnprintf(line + n, (SceSize)room, "t%08x ", (unsigned)sceKernelGetThreadId());
    if (rest >= 0) n += trace_text_len(line + n, room);  // never past the NUL the formatter wrote
    room = sizeof line - n - 1u;  // the text goes into what is left, newline excluded
    rest = sceClibVsnprintf(line + n, (SceSize)room, fmt, ap);
    if (rest < 0) return;
    n += trace_text_len(line + n, room);
    if (n > 0u && n + 1u < sizeof line && line[n - 1u] != '\n') line[n++] = '\n';
    line[n] = '\0';
    trace_out(line, n);
}

static void trace_write(uint32_t seq, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    trace_emit(seq, fmt, ap);
    va_end(ap);
}

// ---- identity of an HLE name: a bounded FNV-1a over its first characters, never the pointer itself,
// so a caller may pass a stack buffer and a stale entry can never be mistaken for a live one.  Equal
// keys are treated as one name, which is a bounded budget, not a proof of equal strings.
static unsigned trace_name_key(const char *name) {
    uint32_t h = 2166136261u;
    uint32_t i;
    for (i = 0; i < TRACE_NAME_HASH && name[i] != '\0'; i++)
        h = (h ^ (uint8_t)name[i]) * 16777619u;
    return (h == 0u) ? 1u : (unsigned)h;  // 0 marks an empty slot
}

static bool trace_is_capped(void) {
    return atomic_load_explicit(&trace_capped, memory_order_acquire) != 0u;
}

// ---- the interface; a NULL format or name is allowed and every entry point is null-safe
void trace_event(const char *fmt, ...) {
    va_list ap;
    uint32_t seq;

    /* File allocation, IPC entry/exit and lock events are probes too.
     * The session is still reset at startup. Errors use the runtime log. */
    if (!MHGU_VERBOSE_PROBES || fmt == NULL || trace_is_capped()) return;
    if (!trace_reserve(&seq)) return;
    va_start(ap, fmt);
    trace_emit(seq, fmt, ap);
    va_end(ap);
}

void trace_svc(uint32_t imm, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    if (!MHGU_VERBOSE_PROBES) return;
    TraceCount *c;
    uint32_t seq;

    if (trace_is_capped()) return;
    c = (imm < TRACE_SVC_SLOTS) ? &svc_counts[imm] : &svc_other;
    if (!trace_gate(c, TRACE_SVC_LIMIT)) return;
    if (!trace_reserve(&seq)) return;
    trace_write(seq, "svc %02x r0=%08x r1=%08x r2=%08x r3=%08x", imm, r0, r1, r2, r3);
}

void trace_hle(const char *name) {
    if (!MHGU_VERBOSE_PROBES) return;
    unsigned key, h, slot = 0u;
    TraceCount *c;
    bool known = false;
    uint32_t seq;
    int i, empty = -1;

    if (trace_is_capped()) return;
    if (name == NULL) {
        if (trace_gate(&nameless_count, TRACE_HLE_LIMIT) && trace_reserve(&seq))
            trace_write(seq, "hle (unnamed)");
        return;
    }
    key = trace_name_key(name);
    h = key & (TRACE_NAME_SLOTS - 1u);
    for (i = 0; i < TRACE_NAME_PROBE; i++) {
        unsigned k;
        slot = (h + (unsigned)i) & (TRACE_NAME_SLOTS - 1u);
        k = atomic_load_explicit(&name_counts[slot].key, memory_order_acquire);
        if (k == key) { known = true; break; }  // slot is this key's counter
        if (k == 0u && empty < 0) empty = (int)slot;
    }
    if (known) {
        c = &name_counts[slot].count;
    } else if (empty < 0) {
        c = &name_overflow;  // the probe window was full: one shared budget, still visible
    } else {
        unsigned want = 0u;
        slot = (unsigned)empty;
        // One atomic claim, no lock: the winner owns the slot and its counters start at zero; a thread
        // that loses the claim counts into the shared overflow budget instead of spinning.
        if (atomic_compare_exchange_strong_explicit(&name_counts[slot].key, &want, key,
                                                   memory_order_acq_rel, memory_order_relaxed))
            c = &name_counts[slot].count;
        else
            c = &name_overflow;
    }
    if (!trace_gate(c, TRACE_HLE_LIMIT)) return;
    // `name` is read here, while the caller's pointer is live; the key is only the bounded identity.
    if (trace_reserve(&seq)) trace_write(seq, "hle %s", name);
}
