// Bounded diagnostic trace for the Vita AOT slice: every event goes to the real device console FIRST
// (the SDK's sceClibPrintf) and only then to an append-only text file, so the next crash can be read as
// "the last thing the runtime really did" even when the card, the directory or the file is unavailable.
// Diagnostics only: no lock, no heap, no stdio (the SDK's sceClib* formatter is the only formatting) and
// no call back into any aot/fs/kernel path (see runtime/trace.c).  All counters, gates and name-key
// slots are lock-free C11 atomics, checked at compile time, so the hooks may run concurrently on the
// boot thread and on guest workers; a line number is reserved once and passed to the writer as a local.
// The three hooks are the HLE dispatch point (dispatch.c) and the SVC entry plus the main-owner query
// (kernel.c); the hot kernel mutex sites are deliberately NOT instrumented, so the log stays readable.
#pragma once

#include <stdint.h>

// Hard bound on the lines this trace ever emits.  After it, one single "trace capped" notice goes out
// (on the console and to the file, atomically once); later calls return after an atomic capped check.
// The two mkdir reports and eight I/O-failure reports have independent bounded console budgets.
#define TRACE_MAX_LINES 4000
// Per-key bounds: an SVC imm is written at most TRACE_SVC_LIMIT times, an HLE name at most
// TRACE_HLE_LIMIT times; later calls of the same key are counted, never written.
#define TRACE_SVC_LIMIT 8
#define TRACE_HLE_LIMIT 4

// One line: mirrored to the console, then appended to ux0:/data/mhxx/trace.log with its own
// open/write/close inside the call (the canonical ux0:/data and ux0:/data/mhxx are mkdir'ed once, each
// attempt made once).  A missing directory, a failed open, a short write or a failed close changes
// nothing at all for the caller: the console copy already happened and the real mkdir/open/write/close
// return codes are reported to the console under small independent budgets (2 reports for the mkdir
// attempts, 8 for every other I/O result), never retried and never recursive.  A '\n' is appended when
// the text does not end with one; a text longer than the 192-byte line buffer is truncated, always
// keeping room for the newline.
void trace_event(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// An SVC about to be dispatched, with its first four arguments, taken before the switch runs.
void trace_svc(uint32_t imm, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3);

// An HLE call about to be dispatched.  `name` is only read during this call, so a caller may pass a
// pointer to its own stack buffer; NULL is allowed and counts as one shared unnamed key.  Names are
// tracked by a bounded hash of their first characters (a fixed 256-slot table, an 8-slot probe): equal
// keys share one TRACE_HLE_LIMIT budget, which is an identity budget and not a claim of exact string
// equality; a name whose window is full, or whose slot claim was lost to a racing thread, counts into
// one shared overflow budget instead of being dropped.
void trace_hle(const char *name);
