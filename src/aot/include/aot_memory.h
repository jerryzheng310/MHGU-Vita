/* AOT guest memory bridge (Vita): real kernel blocks behind the guest address space.
 *
 * WHAT THIS IS
 *   One real sceKernelAllocMemBlock USER_RW block per mapped guest region.  A guest address is NOT a
 *   native address and there is no GUEST_BASE bias: a view records (guest base, size, offset inside its
 *   backing), an alias view shares that one backing under a reference count, and an explicit borrow pins a
 *   backing so its native pointer stays valid across a call.  Every lookup, table mutation and copy runs
 *   under the real PSV kernel mutex of src/platform/vita/native_mutex.[ch].
 *
 * WHAT THIS IS NOT
 *   Not a guest MMU: guest permissions are source metadata and the real CPU memory is USER_RW, so no
 *   execute/write protection is claimed and nothing is JIT.  mhgu_aot_protect_view finalizes only a
 *   view's guest permission metadata; the real block stays USER_RW.  Not the whole runtime either:
 *   src/aot/runtime/loader.c maps main and sdk through this API, and src/aot/runtime/kernel.c is now
 *   the real Kernel caller (heap, stack, TLS, range and MapMemory operations); the boot/entry point,
 *   HLE and the IPC services are still external, so "mapped" here only means what a caller mapped.
 *
 * ERROR DOMAIN
 *   mhgu_aot_status is this bridge's own native status (0 = nothing was attempted, success is non-zero).
 *   It is never a Switch/3DS Result and never a guest handle.  When a sceKernel* call (or the mutex leaf)
 *   itself fails, its raw native code is carried unchanged in `platform_error` as a diagnostic only.
 *
 * This header is portable C11 with standard types only: no PSP2 type or header reaches the game C.
 */
#ifndef MHGU_AOT_MEMORY_H
#define MHGU_AOT_MEMORY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Logical granularity: PLAT_PAGE (0x1000) from the AOT baseline.  The SDK headers state no minimum
 * allocation unit, so none is claimed; 0x1000 is this bridge's own granularity, its physical size rounding
 * and the alignment it asks the kernel for. */
#define MHGU_AOT_PAGE_SHIFT 12u
#define MHGU_AOT_PAGE_SIZE (1u << MHGU_AOT_PAGE_SHIFT)
/* Every guest range endpoint is checked as uint64 against this bound; nothing wraps back to 0. */
#define MHGU_AOT_GUEST_LIMIT 0x100000000ull

/* Bounded metadata (no growth, no hidden allocation beyond the borrow records): the AOT baseline needs far
 * fewer regions than this, and a full table is a real error, never a silent drop. */
#define MHGU_AOT_MAX_VIEWS 1024u
#define MHGU_AOT_MAX_BACKINGS 1024u
#define MHGU_AOT_MAX_BORROWS 256u

/* Guest permission bits as spelled by the source (loader) metadata.  These are deliberately NOT the
 * SCE_KERNEL_MEMORY_ACCESS_* values and they are checked by this bridge in software only. */
#define MHGU_AOT_PERM_R 0x1u
#define MHGU_AOT_PERM_W 0x2u
#define MHGU_AOT_PERM_X 0x4u
#define MHGU_AOT_PERM_ALL (MHGU_AOT_PERM_R | MHGU_AOT_PERM_W | MHGU_AOT_PERM_X)

typedef enum mhgu_aot_status {
    MHGU_AOT_NOT_STARTED = 0,   /* zero value: a forgotten result can never read as success */
    MHGU_AOT_OK = 1,
    MHGU_AOT_ERR_PRECONDITION = 2, /* NULL/out-of-domain argument; nothing changed */
    MHGU_AOT_ERR_NOT_INIT = 3,     /* the bridge was never initialised (or is shutting down) */
    MHGU_AOT_ERR_ALREADY = 4,      /* second init while live; the existing state is kept */
    MHGU_AOT_ERR_SIZE = 5,         /* size 0 or wider than the 32-bit guest space */
    MHGU_AOT_ERR_OVERFLOW = 6,     /* guest endpoint > 2^32, or rounded physical size overflow */
    MHGU_AOT_ERR_RANGE = 7,        /* unmapped guest address, or a span leaving its view */
    MHGU_AOT_ERR_OVERLAP = 8,      /* the requested guest range meets a live view */
    MHGU_AOT_ERR_FULL = 9,         /* a bounded metadata table is exhausted */
    MHGU_AOT_ERR_PERM = 10,        /* guest permission violated (or a perm mask outside R|W|X) */
    MHGU_AOT_ERR_BUSY = 11,        /* a live pin (or a live view) blocks unmap/shutdown */
    MHGU_AOT_ERR_AMBIGUOUS = 12,   /* several views cover the native address with different guests */
    MHGU_AOT_ERR_NO_BORROW = 13,   /* raw address not inside a borrow of the calling thread */
    MHGU_AOT_ERR_THREAD = 14,      /* borrow closed by a thread other than the opener */
    MHGU_AOT_ERR_STORAGE = 15,     /* host storage for metadata, or a valid native base, was not provided */
    MHGU_AOT_ERR_KERNEL = 16,      /* a sceKernel* call failed; see platform_error */
    MHGU_AOT_ERR_UNLOCK = 17       /* the mutex could not be released; see platform_error */
} mhgu_aot_status;

typedef struct mhgu_aot_result {
    mhgu_aot_status status;
    int platform_error;        /* raw native code, 0 unless status is KERNEL or UNLOCK */
    uint32_t bytes_completed;  /* read/write: bytes really copied before any failure; unmap and
                                  lease_unmap_exact: the logical guest bytes of the view whose metadata
                                  removal committed; lease_map: the mapped size once the SHARED view
                                  committed; all kept even when a later block free or the final unlock
                                  fails; 0 otherwise */
    uint32_t detail;           /* per-call diagnostic: live views/pins/leases, or the failing view
                                  kind/perm or MapMemory live-revocation count (0 otherwise) */
} mhgu_aot_result;

/* Free memory as the kernel just reported it, plus this bridge's own bookkeeping.  size_user is a snapshot
 * budget, not a promise: no device capacity (no "2.5 GB") is assumed anywhere. */
typedef struct mhgu_aot_budget {
    uint64_t user_rw;      /* SceKernelFreeMemorySizeInfo.size_user as returned */
    uint64_t user_cdram;   /* .size_cdram */
    uint64_t user_phycont; /* .size_phycont */
    uint64_t backing_bytes;/* physical bytes of the blocks this bridge owns right now */
    uint32_t live_views;
    uint32_t live_backings;
    uint32_t live_leases;  /* native lease tokens whose real block is still owned */
    uint32_t native_pins;  /* live native creator pins (distinct from guest borrows) */
} mhgu_aot_budget;

/* One mapped guest range as this bridge actually knows it. */
typedef struct mhgu_aot_region_info {
    uint32_t guest;       /* guest base of this view */
    uint32_t size;        /* logical size of this view (the physical block is page-rounded) */
    uint32_t type;        /* caller's region type tag, stored unchanged */
    uint32_t perm;        /* guest permission bits */
    uint32_t backing;     /* internal backing slot: an index, NOT a guest handle and NOT a SceUID */
    uint32_t offset;      /* byte offset of `guest` inside the backing block */
    uint32_t views;       /* live views sharing the backing (>= 1) */
    uint32_t pins;        /* live borrows pinning the backing */
    uint64_t native_uid;  /* the SceUID the kernel actually returned; 0 is a valid uid, not "unowned" */
} mhgu_aot_region_info;

/* Opaque pin record, owned by the bridge.  Never copy it, never close it twice, never keep it across
 * shutdown: borrow_open links it to the calling thread, borrow_close unlinks and frees it. */
typedef struct mhgu_aot_borrow mhgu_aot_borrow;

/* ---- lifecycle (init/shutdown belong to the caller alone, with no guest thread running) --------------
 * init really creates the kernel mutex and really calls sceKernelGetFreeMemorySize before reporting
 * READY.  A repeated init is refused; a partially initialised bridge keeps its resources (the live mutex,
 * any allocated block) so shutdown can release them.  shutdown refuses with BUSY while a view or a borrow
 * is alive, and only then starts releasing.  Neither rolls anything back.  A failed unlock poisons the
 * bridge: later calls return the real native error without re-entering the mutex; only a genuinely fresh
 * init with no live mutex/block/view/pin/lease can clear that poison. */
mhgu_aot_result mhgu_aot_init(void);
mhgu_aot_result mhgu_aot_shutdown(void);
mhgu_aot_result mhgu_aot_query_budget(mhgu_aot_budget *out);

/* ---- native shared-memory leases ---------------------------------------------------------------
 * A lease owns one real USER_RW block with no guest view.  create returns a nonzero opaque token only
 * after AllocMemBlock, GetBase and the one real zeroing of that block all succeeded; a failure before
 * that point keeps the allocated block recorded (used + uid) for shutdown and issues no token.  The
 * token is an internal slot+generation value, never a guest handle, a SceUID or a process id, and a
 * recycled slot gets a new generation so a stale token cannot name a later lease.  create accepts only
 * a nonzero page-aligned size, so the 0x13 whole-object map can always publish it; a zero size is
 * ERR_SIZE and a non-page size is ERR_PRECONDITION before any block is allocated.
 *
 * lease_map publishes the whole object at offset 0 as a SHARED view of the same backing: it never
 * copies or clears live bytes, and generic map/alias/protect/shrink/MapMemory/unmap calls refuse a
 * SHARED view.  Up to MHGU_AOT_MAX_SHARED_MAPS guest bases may share one lease; a duplicate or
 * overlapping base, a subrange (size != the lease size), a misaligned span or a permission outside the
 * factory guest_max_perm is refused before any table entry changes.  Guest map permission is only R or
 * RW and is a subset of guest_max_perm; the native creator's R/W/RW window is independent of that
 * guest maximum (RW native access is not widened to the guest).
 *
 * lease_unmap_exact removes only the whole-object SHARED view whose token/generation, backing, offset 0,
 * size and permission all match.  A live guest borrow or native pin on that backing makes it BUSY and
 * changes nothing.  It never frees the block: lease_drop does that after no view, guest pin or native pin
 * remains.  lease_map and lease_unmap_exact set result.bytes_completed to the mapped/removed size when
 * their view mutation committed, even if the final bridge unlock then fails, so a caller never treats a
 * committed mutation as absent or rolls it back.
 *
 * lease_pin is the native creator window: it returns a value pin token (slot + generation, never a
 * pointer) plus a native pointer that is valid only while that pin is held; no raw lease base is
 * exposed.  A stale copy of the token names an old generation and is refused by lease_unpin, so it can
 * never end a later window that reused the same slot.  lease_unpin ends the window.  A token or pin
 * inout is cleared exactly when the drop/unpin committed, including when a late native Free or unlock
 * then fails; a pre-commit error leaves it untouched and does not consume the ownership.  These calls
 * never replace a guest borrow and never share one across threads. */
#define MHGU_AOT_MAX_SHARED_MAPS 4u
typedef uint64_t mhgu_aot_lease; /* 0 invalid; opaque slot+generation, never a guest handle/SceUID */
/* A native pin token: low 32 bits are slot+1, high 32 bits are a nonzero generation; 0 is invalid.  It is
 * a value, not a pointer: a stale copy is detected by the generation and cannot unpin a later window.
 * Generations are never reused; a slot that exhausts its generation is retired. */
typedef uint64_t mhgu_aot_pin;
mhgu_aot_result mhgu_aot_lease_create(uint32_t size, uint32_t guest_max_perm, mhgu_aot_lease *out_lease);
mhgu_aot_result mhgu_aot_lease_map(mhgu_aot_lease lease, uint32_t guest, uint32_t size, uint32_t type,
                                   uint32_t perm);
mhgu_aot_result mhgu_aot_lease_unmap_exact(mhgu_aot_lease lease, uint32_t guest, uint32_t size,
                                           uint32_t perm);
mhgu_aot_result mhgu_aot_lease_pin(mhgu_aot_lease lease, uint32_t offset, uint32_t size, uint32_t access,
                                   mhgu_aot_pin *out_pin, void **out_ptr);
mhgu_aot_result mhgu_aot_lease_unpin(mhgu_aot_lease lease, mhgu_aot_pin *pin);
mhgu_aot_result mhgu_aot_lease_drop(mhgu_aot_lease *lease);

/* ---- mapping ------------------------------------------------------------
 * map takes a fresh USER_RW block (page-rounded size, explicit HAS_ALIGNMENT + alignment), zeroes the real
 * owned block once, and publishes the view only afterwards.  alias points a second guest range at an
 * existing span - the source span must lie inside one live view, i.e. one contiguous backing - and shares
 * that backing under its reference count; alias never clears memory.  unmap drops one view: the block is
 * freed only by the last reference and only when the kernel confirms it; while any borrow pins the backing
 * the unmap is BUSY and nothing changes.  query reports a mapped address only.  unmap commits removal of
 * exactly one view's metadata before any final block free; when that commit happens result.bytes_completed
 * carries the view's logical size even if the free or the final unlock then fails (a pending owned block is
 * kept for shutdown, never rebuilt).  A SHARED lease view is refused by alias/unmap/protect/shrink/
 * MapMemory; only the exact lease API removes it. */
mhgu_aot_result mhgu_aot_map(uint32_t guest, uint32_t size, uint32_t type, uint32_t perm);
mhgu_aot_result mhgu_aot_alias(uint32_t dst, uint32_t src, uint32_t size, uint32_t type, uint32_t perm);
mhgu_aot_result mhgu_aot_unmap(uint32_t guest);
mhgu_aot_result mhgu_aot_query(uint32_t guest, mhgu_aot_region_info *out);
/* Finalize the guest permission metadata of ONE existing view.  (guest, size) must be exactly the base
 * and logical size of one live view: no subrange, no span across views, no split/merge.  perm must be a
 * non-zero R|W|X mask.  A live borrow pin on the backing makes it BUSY and changes nothing.  Only
 * view->perm is rewritten: the underlying USER_RW block, its type, offset and reference count are
 * untouched, no CPU-level execute/write protection is created, and no rollback is attempted.  loader.c
 * uses it once, after relocations and before any guest thread, for the same three kernel_init regions
 * (text R|X, rodata R; data stays R|W).  A future svcControlMemory range protect must be adapted
 * separately, because this call refuses a range that is not exactly one view. */
mhgu_aot_result mhgu_aot_protect_view(uint32_t guest, uint32_t size, uint32_t perm);

/* ---- range operations used by the AArch32 SVC layer ------------------------------------------------
 * These are the only mutations that may split a view.  The whole request is preflighted under the one
 * bridge lock (complete coverage, no overflow, free view slots, permissions, no live pin) before any
 * metadata changes, so a failed call leaves the table untouched.  A split keeps the backing offset and
 * the backing reference count exact and never reallocates host metadata, so live borrow pointers stay
 * valid.  A subrange split is refused only when another live view really covers the same native bytes
 * (a true alias) or the view is the explicit MapMemory alias; split siblings have disjoint offsets.
 * Guest permissions remain per-view software metadata; the real block stays USER_RW. */
mhgu_aot_result mhgu_aot_protect_range(uint32_t guest, uint32_t size, uint32_t perm);
/* MapMemory: dst is a real alias of [src, src+size), never a copy.  The source span is split out of one
 * live view and its permission becomes 0 (revoked) until the exact mhgu_aot_unmap_memory pair restores
 * the recorded permission and retires the destination view.  While revoked, protect/shrink/unmap of the
 * source fail closed; the pair record carries an explicit kind (a source at guest 0 is legal). */
mhgu_aot_result mhgu_aot_map_memory(uint32_t dst, uint32_t src, uint32_t size);
mhgu_aot_result mhgu_aot_unmap_memory(uint32_t dst, uint32_t src, uint32_t size);
/* Shrink one view's logical size.  The last view of an owned backing keeps its physical block, SceUID
 * and nbyte (query_budget keeps counting it); borrows, revoked views and views whose native bytes are
 * really shared with another live view (a true alias; split siblings are disjoint) refuse with BUSY. */
mhgu_aot_result mhgu_aot_shrink_view(uint32_t guest, uint32_t new_size);
/* QueryMemory's source of truth: 1 = a live view covers guest (out filled); 0 = no view, and the
 * enclosing gap is [*gap_base, *gap_base + *gap_size) with 64-bit endpoints, so the whole 4 GiB space
 * is representable instead of truncating to 0; <0 = -(mhgu_aot_status).  Derived from the live view
 * table only, never from a second region list. */
int mhgu_aot_query_map(uint32_t guest, mhgu_aot_region_info *out, uint32_t *gap_base,
                       uint64_t *gap_size);

/* ---- bulk copy, width-aware across adjacent logical regions ---------------------------------------
 * A span may cross region boundaries that are physically discontiguous: each fragment is copied through its
 * own view's native address, so the bytes after one region's tail are never taken as the next region's
 * continuation.  Unmapped / permission / overflow stops the copy where it stands and reports
 * bytes_completed; bytes already copied are not rolled back.  The caller's buffer must not overlap the guest
 * alias it is copying to or from (no cross-region memmove semantics is invented here). */
mhgu_aot_result mhgu_aot_read(uint32_t guest, uint32_t size, void *dst);
mhgu_aot_result mhgu_aot_write(uint32_t guest, uint32_t size, const void *src);

/* ---- pins (borrows) ------------------------------------------------------------------
 * A borrow covers one contiguous span inside a single view and pins its backing, so the returned native
 * pointer stays valid across a call.  The record is real bridge-owned storage linked into the opening
 * thread: borrow_close must run on that same thread, exactly once, and owns one handle.  Once the close
 * has removed the pin and retired the slot it clears the caller's handle even if the final unlock then
 * fails (the close still returns ERR_UNLOCK, never a live handle); if an earlier precondition, thread or
 * lock failure leaves the pin in place, the handle is kept.  access uses the guest permission bits above
 * and must be allowed by the view. */
mhgu_aot_result mhgu_aot_borrow_open(uint32_t guest, uint32_t size, uint32_t access,
                                     mhgu_aot_borrow **out_borrow, void **out_ptr);
mhgu_aot_result mhgu_aot_borrow_close(mhgu_aot_borrow **borrow);
/* Within one borrow the view is known, so a native address resolves to that view's guest address even when
 * another alias covers it.  sceKernelFindMemBlockByAddr can only name the block; it cannot say which guest
 * address a native pointer came from. */
mhgu_aot_result mhgu_aot_borrow_ptr(const mhgu_aot_borrow *borrow, uint32_t guest, void **out_ptr);
mhgu_aot_result mhgu_aot_borrow_h2g(const mhgu_aot_borrow *borrow, const void *p, uint32_t *out_guest);
/* Reverse lookup over every live view: ERR_AMBIGUOUS when several views cover p with different guest
 * addresses (the bridge never silently picks an owner or a bias). */
mhgu_aot_result mhgu_aot_h2g(const void *p, uint32_t *out_guest);

/* ---- fast paths used by src/aot/include/cpu.h (generated game code) ---------------------------------
 * These return 0 on success and -(mhgu_aot_status) on failure - a compact code, not a Result - because a
 * guest load has to stay an expression.  A failure is never a silent 0/NULL: the caller in cpu.h turns it
 * into mhgu_aot_fatal, which prints the real guest address, width and code and aborts.  Plain accesses use
 * memcpy, so no unaligned native access and no endianness assumption is involved.
 * width is 1, 2, 4 or 8 bytes; both plain paths and the atomics copy/operate inside one view's native
 * address space per fragment (plain) or require one contiguous view span (atomics). */
int mhgu_aot_ld(uint32_t guest, void *out, uint32_t width);
int mhgu_aot_st(uint32_t guest, const void *in, uint32_t width);
/* The atomics keep the pin held across the __atomic operation and require the span to be inside one view and
 * aligned by width in BOTH the guest and the native address; anything else is an error, never a wide
 * unaligned native access. */
int mhgu_aot_atomic_load(uint32_t guest, uint32_t width, void *out);
int mhgu_aot_atomic_store(uint32_t guest, uint32_t width, const void *val);
/* 0: swapped, 1: not swapped (the observed value stays in *expected, it is never faked into a guest
 * register), <0: -(status).  The exclusive monitor's ordering rules live in cpu.h, not here. */
int mhgu_aot_atomic_cas(uint32_t guest, uint32_t width, void *expected, const void *desired);
int mhgu_aot_atomic_exchange(uint32_t guest, uint32_t width, const void *desired, void *out_old);

/* Raw address translation: allowed ONLY inside a span the calling thread explicitly borrowed.  There is no
 * automatic one-byte borrow and no global bias, so an address outside the calling thread's borrows is a
 * fatal bridge error rather than a dangling pointer. */
void *mhgu_aot_g2h(uint32_t guest);
uint32_t mhgu_aot_h2g_raw(const void *p);

/* Report a failed guest access with its real address, width and native code, then abort. */
_Noreturn void mhgu_aot_fatal(uint32_t guest, uint32_t width, int code, const char *op);

#ifdef __cplusplus
}
#endif

#endif /* MHGU_AOT_MEMORY_H */
