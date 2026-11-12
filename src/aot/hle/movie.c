// nn::movie for the AOT slice: the HLE provider of exactly the 17 strong imports main asks of nn::movie.
// main has 761 imports, 740 are answered by sdk and these 17 by nobody, which is where the loader stopped
// (the first missing one is movie::SetAllocator).  This file exists to get the loader past that wall.  It
// decodes NO video, opens NO container and parses NO metadata, because this slice has no media backend: the
// known original nnMedia subsdk is recognised but never mapped or executed.  Everything it really can do it
// really does (record the game's allocator, core mask, buffer data/capacity and range, and the object
// lifetime), and everything that would need real movie data fails explicitly instead of looking sane.
//
// NO OBJECT LAYOUT IS ASSUMED.  The game allocates Buffer/MediaData/Decoder/Extractor itself and hands the
// pointer in; sizeof, the field order and the alignment are not observable from a symbol name, so this file
// reads and writes NOT ONE BYTE of an object (not even a 4-byte tag).  All state lives in MOVIE_SLOTS
// fixed-size host records keyed by the guest object address.  That address is an IDENTITY only: a guest
// address is a bridge view and not a host pointer, so it is never dereferenced and mhgu_aot_g2h/G2H is
// never used here.  Guest bytes are touched in exactly two places, both through cpu.h's checked accessors:
// the metadata key of a Find* call (byte loads, as abort.c reads a guest string) and the 0 written through a
// Find* out parameter.
//
// THE RETURN TYPES ARE READ OFF THE MANGLED NAMES.  All 17 encode no trailing return type, which under the
// Itanium mangling this module's symbols follow means `void` (a constructor encodes none at all).  So:
//   * the four MediaData Find* report "not found" in BOTH observable ways -- 0 through every out parameter
//     and r0 cleared (AAPCS false).  Writing 0 is what makes a void-returning finder unambiguous; clearing
//     r0 is what makes a bool-returning one honest.  No plausible-looking value is ever returned to let a
//     caller believe metadata was parsed.
//   * Buffer::Size/Offset publish r0 from the side table (0 with no record).  If they really are void, an
//     AAPCS caller ignores r0 and nothing is lost; nothing is claimed about their return type beyond this.
//   * Buffer::SetRange and Buffer::SetDataAndCapacity have no failure channel at all, so a refused range
//     keeps its previous value, is counted and is logged; it is never reported as a success.
//
// Logging is capped (the caps below): lifecycle and repeat lines stop after a bounded number, the counters
// keep counting, and a real failure is never capped away -- the exhausted side table is FATAL and a null
// object pointer is logged uncapped-by-design (the same counter that guards it only guards repetition).
//
// The 17 names, in the order of the missing-import list, each with exactly one HLE_FUNC below:
//   1 SetCoreMask(unsigned long long)                  10 MediaData::MediaData()
//   2 SetAllocator(realloc, free, alloc, user)         11 MediaData::~MediaData()
//   3 Buffer::SetDataAndCapacity(void *, unsigned)      12 Buffer::Size() const
//   4 Buffer::SetRange(int, int)                        13 Buffer::Offset() const
//   5 Buffer::Buffer()                                  14 MediaData::FindString(const char *, const char **) const
//   6 Buffer::~Buffer()                                 15 MediaData::FindRect(const char *, int *, int *, int *, int *) const
//   7 Decoder::Decoder(DecoderType, DecoderOutputFormat, DecoderMode)   16 MediaData::FindInt32(const char *, int *) const
//   8 Extractor::Extractor(ContainerType, CacheSize)    17 MediaData::FindInt64(const char *, long *) const
//   9 MediaData::Clear()
#include <pthread.h>  // the one mutex this table has (input.c gets it through kernel.h; nothing here needs kernel.h)
#include <string.h>

#include "hle.h"

#define MOVIE_SLOTS 32u        // fixed side-table capacity: nothing grows, a full table is a real failure
#define MOVIE_LOG_KEYS 16u     // metadata keys whose first report is remembered
#define MOVIE_KEY_LEN 24u      // a key is kept (and compared) as at most this many bytes, NUL included
#define MOVIE_LIFETIME_LOGS 16u  // constructor/destructor lines written in total
#define MOVIE_SPAM_MAX 8u      // cap for every other repeat: no record, null pointer, refused range

typedef enum {
    KIND_NONE = 0,
    KIND_BUFFER,
    KIND_MEDIA,
    KIND_DECODER,
    KIND_EXTRACTOR
} MovieKind;

typedef struct MovieBufferState {
    bool data_seen;        // SetDataAndCapacity really ran: the only source of data and capacity here
    uint32_t data;         // the data address the game handed in, verbatim (0 is a legal hand-in)
    uint32_t capacity;     // the capacity the game handed in, verbatim
    bool range_seen;       // SetRange committed at least once
    bool range_checked;    // that commit was bounded by a recorded capacity (false: nothing to bound it by)
    int32_t offset;        // the committed range
    int32_t size;
    uint32_t range_rejected;  // SetRange calls the boundary check refused
} MovieBufferState;

typedef struct MovieMediaState {
    uint32_t clears;  // MediaData::Clear calls observed
    uint32_t finds;   // Find* calls observed; every single one answered "not found"
} MovieMediaState;

typedef struct MovieDecoderState {
    uint32_t type, format, mode;  // the three constructor registers as AAPCS carried them
} MovieDecoderState;

typedef struct MovieExtractorState {
    uint32_t container, cache_size;  // the two constructor registers as AAPCS carried them
} MovieExtractorState;

typedef struct MovieObject {
    uint32_t object;  // guest address of the game's object; 0 (with KIND_NONE): free slot
    MovieKind kind;   // which class this record was made for; KIND_NONE: free slot
    union {
        MovieBufferState buffer;
        MovieMediaState media;
        MovieDecoderState decoder;
        MovieExtractorState extractor;
    } u;
} MovieObject;

static MovieObject g_objs[MOVIE_SLOTS];
static pthread_mutex_t g_movie_lock = PTHREAD_MUTEX_INITIALIZER;

// The game's own movie configuration, recorded because SetAllocator/SetCoreMask would otherwise be a no-op
// with no trace at all.  Both are read back into the log line, so neither store is a write-only ornament.
// Nothing here ever CALLS the three callbacks and no thread affinity is set: this provider allocates no
// nn::movie object and starts no movie thread, so claiming the allocator or the core mask "took effect"
// would be a claim this file cannot support.
static uint32_t g_allocator[4];  // the four arguments in AAPCS order: r0 realloc-like, r1 free, r2 alloc, r3 user
static uint64_t g_core_mask;     // SetCoreMask's argument, verbatim
static bool g_allocator_seen, g_core_mask_seen;

// Metadata keys already reported, so a per-frame metadata poll cannot flood the log.
static char g_logged_keys[MOVIE_LOG_KEYS][MOVIE_KEY_LEN];
static uint32_t g_logged_count;   // keys remembered; saturates at MOVIE_LOG_KEYS
static uint32_t g_miss_hits;      // Find* reports past the key table (capped)
static uint32_t g_anon_hits;      // reports about an object this provider has no record of (capped)
static uint32_t g_bad_hits;       // null object / null out pointer / refused range (capped)
static uint32_t g_lifetime_hits;  // constructor and destructor lines (capped)

// Capped logging: the caller's counter always counts, only the first `cap` lines are written.  Used only
// for informational and repeat lines -- the two conditions that stop this provider (an exhausted table, a
// null `this`) are reported by side_table_report and are not silently dropped.
static bool spend(uint32_t *counter, uint32_t cap) { return (*counter)++ < cap; }

// ---- the side table (every *_locked helper runs with g_movie_lock held) ------------------------------
// The record of one object, or NULL.  A kind mismatch is handed back through `conflict` instead of being
// treated as "no record": it means an object address was recycled without this provider seeing a destructor
// (Decoder and Extractor are imported WITHOUT one), and a stale record is then replaced by add_locked
// rather than quietly trusted for the new object.
static MovieObject *find_locked(MovieKind kind, uint32_t object, bool *conflict) {
    for (uint32_t i = 0; i < MOVIE_SLOTS; i++) {
        if (g_objs[i].object != object || g_objs[i].kind == KIND_NONE) continue;
        if (g_objs[i].kind != kind) {
            if (conflict != NULL) *conflict = true;
            return NULL;
        }
        return &g_objs[i];
    }
    return NULL;
}

// The record of one object, created when this provider never saw its constructor.  That happens for real: a
// statically constructed object can be zero-initialised by the game's own start-up instead of calling the
// imported C1, and its data/range still has to go somewhere.  NULL only when the table is full or the object
// pointer is 0 -- both are reported by side_table_report, never swallowed, and no_room() is what keeps those
// two NULLs apart.  The slot is preferred over a fresh one when it holds the stale record of the same address,
// so one address never has two records.
static MovieObject *add_locked(MovieKind kind, uint32_t object, bool *replaced, bool *added) {
    MovieObject *rec;
    bool conflict = false;
    uint32_t slot = MOVIE_SLOTS;

    rec = find_locked(kind, object, &conflict);
    if (rec != NULL) return rec;
    if (object == 0u) return NULL;
    for (uint32_t i = 0; i < MOVIE_SLOTS; i++) {
        if (g_objs[i].kind == KIND_NONE) {
            if (slot == MOVIE_SLOTS) slot = i;
        } else if (conflict && g_objs[i].object == object) {
            slot = i;
            break;
        }
    }
    if (slot == MOVIE_SLOTS) return NULL;
    rec = &g_objs[slot];
    memset(rec, 0, sizeof *rec);
    rec->object = object;
    rec->kind = kind;
    if (replaced != NULL) *replaced = conflict;
    if (added != NULL) *added = true;
    return rec;
}

// The destructor's side of the contract: the record is dropped, so a recycled object address can never
// inherit another object's data pointer, capacity or range.  false means this provider has no record of that
// object (its constructor was never seen here); it is reported, not invented.
static bool retire_locked(MovieKind kind, uint32_t object) {
    MovieObject *rec = find_locked(kind, object, NULL);
    if (rec == NULL) return false;
    memset(rec, 0, sizeof *rec);
    return true;
}

// One place for the side-table conditions that must not be swallowed.  `full` is fatal on purpose: a Buffer
// whose data pointer was dropped would answer size 0 forever, so an exhausted table stops the run with the
// real symbol and address instead of pretending.  A null object is reported and skipped (a void constructor
// has no way to tell the game anything, so the object simply stays untracked).  Called with the lock
// RELEASED, like every other report in this file.
static void side_table_report(bool full, bool null_object, bool replaced, const char *sym, uint32_t object) {
    if (null_object && spend(&g_bad_hits, MOVIE_SPAM_MAX))
        LOG("[movie] %s got a null object pointer; it stays untracked\n", sym);
    if (replaced && spend(&g_bad_hits, MOVIE_SPAM_MAX))
        LOG("[movie] %s: object %08x held the record of another nn::movie class whose destructor is not among "
            "the 17 imports; the stale record is replaced, not trusted\n", sym, object);
    if (full)
        FATAL("movie: %s: no side-table record left (%u slots, object %08x)\n", sym, (unsigned)MOVIE_SLOTS,
              object);
}

// add_locked's two reasons for returning NULL are different failures and must not be reported as one: a null
// object pointer is logged and skipped, an exhausted table is fatal.
static bool no_room(const MovieObject *rec, uint32_t object) { return rec == NULL && object != 0u; }

// true when this key should be written: the first time a key is seen, and while the overflow counter still
// has room for a key past the table's capacity.  A key is compared as its first MOVIE_KEY_LEN-1 bytes, so two
// keys sharing that prefix share one line -- a logging detail only; nothing the game can observe depends on
// it.  Caller holds g_movie_lock.
static bool key_is_new(const char *key) {
    for (uint32_t i = 0; i < g_logged_count; i++)
        if (strncmp(g_logged_keys[i], key, MOVIE_KEY_LEN - 1) == 0) return false;
    if (g_logged_count < MOVIE_LOG_KEYS) {
        snprintf(g_logged_keys[g_logged_count++], MOVIE_KEY_LEN, "%s", key);
        return true;
    }
    return spend(&g_miss_hits, MOVIE_SPAM_MAX);
}

// The metadata key, copied out of guest memory the way abort.c reads a guest string: byte loads through the
// bridge, no borrow and no G2H (a key is not a buffer this provider keeps a pointer into).  A 0 pointer reads
// as the empty string and is answered the same way as any other key.
static const char *key_text(uint32_t addr, char *buf, size_t size) {
    size_t i = 0;
    if (addr == 0u) {
        buf[0] = '\0';
        return buf;
    }
    for (; i + 1 < size; i++)
        if ((buf[i] = (char)LD8(addr + (uint32_t)i)) == '\0') break;
    buf[i] = '\0';
    return buf;
}

// 0 through each Find* out parameter carried in a register, one checked 32-bit store each.  FindInt32's
// `i` (`Pi`) and FindString's `PS2_` pointer are one word; FindInt64's `x` (`Px`) is `long long *` and is
// eight bytes even in this AArch32 ABI, so that one uses zero_out64 below.  A null out pointer is reported
// and skipped, never written through.  Returns how many pointers really took a 0.
static int zero_out(Cpu *c, int first, int count, const char *sym) {
    int written = 0;
    for (int i = 0; i < count; i++) {
        uint32_t p = ARG((unsigned)(first + i));
        if (p == 0u) {
            if (spend(&g_bad_hits, MOVIE_SPAM_MAX))
                LOG("[movie] %s got a null out parameter (register %d); nothing written there\n", sym, first + i);
            continue;
        }
        ST32(p, 0u);
        written++;
    }
    return written;
}

// 0 through FindInt64's `long long *` out parameter: a full eight-byte zero, not one AArch32 word.  The
// same null guard as zero_out applies, and the store goes through the bridge's checked 64-bit accessor.
static int zero_out64(Cpu *c, int first, const char *sym) {
    uint32_t p = ARG((unsigned)first);
    if (p == 0u) {
        if (spend(&g_bad_hits, MOVIE_SPAM_MAX))
            LOG("[movie] %s got a null out parameter (register %d); nothing written there\n", sym, first);
        return 0;
    }
    ST64(p, 0u);
    return 1;
}

// FindRect's fifth and sixth arguments (the width and height out pointers) arrive on the caller's outgoing
// stack under AAPCS, never in the callee-saved r4/r5.  Same null guard and 32-bit store as zero_out.
static int zero_stack_out(Cpu *c, int index, const char *sym) {
    uint32_t p = STK(index);
    if (p == 0u) {
        if (spend(&g_bad_hits, MOVIE_SPAM_MAX))
            LOG("[movie] %s got a null out parameter (stack word %d); nothing written there\n", sym, index);
        return 0;
    }
    ST32(p, 0u);
    return 1;
}

// The one answer every MediaData query gives, and the record of it: no container was ever opened through
// this provider and no metadata was ever parsed, so the key is NOT FOUND -- 0 through the out parameters and
// r0 cleared, with the real key named in the log so the game's metadata requests stay on the record.
// `tracked` here only says whether this object had a side-table record at all.
static void media_answer(Cpu *c, const char *sym, uint32_t object, const char *key, int written) {
    MovieObject *rec;
    bool tracked, report;

    pthread_mutex_lock(&g_movie_lock);
    rec = find_locked(KIND_MEDIA, object, NULL);
    tracked = rec != NULL;
    if (tracked) rec->u.media.finds++;
    report = key_is_new(key);
    pthread_mutex_unlock(&g_movie_lock);
    RET(0);  // false: nothing was found (and meaningless, if the void return is taken literally)
    if (!report) return;
    if (!tracked && spend(&g_anon_hits, MOVIE_SPAM_MAX))
        LOG("[movie] %s(\"%s\"): no record of object %08x either\n", sym, key, object);
    LOG("[movie] %s(\"%s\") on %08x: no container was ever parsed by this provider; answered not-found "
        "(%d word(s) set to 0, r0 cleared)\n", sym, key, object, written);
}

// ---- 1 and 2: the game's own configuration, recorded and nothing more --------------------------------
// SetCoreMask(unsigned long long): 'y' is the AAPCS even/odd pair r0:r1.  Stored, not honoured: this runtime
// creates no movie thread and pins no core, so the only honest statement is the value and the fact that it
// has no effect here.
HLE_FUNC("_ZN5movie11SetCoreMaskEy", movie_set_core_mask) {
    uint64_t given = ARG64(0);
    uint64_t stored;
    bool first;

    pthread_mutex_lock(&g_movie_lock);
    first = !g_core_mask_seen;
    g_core_mask_seen = true;
    g_core_mask = given;
    stored = g_core_mask;  // read back: what the log reports is the stored value, not the incoming one
    pthread_mutex_unlock(&g_movie_lock);
    if (first)
        LOG("[movie] SetCoreMask stored 0x%016llx; this provider starts no movie thread and pins no core, so "
            "the mask is recorded, never honoured\n", (unsigned long long)stored);
}

// SetAllocator(realloc-like, free, alloc, user): the four arguments are kept in AAPCS order as the guest
// addresses they are.  They are never called from here -- this provider constructs no nn::movie object of
// its own and allocates no buffer, so there is nothing for an allocator to do.  A later media implementation
// that really allocates must call them and say so.
HLE_FUNC("_ZN5movie12SetAllocatorEPFPvjjS0_EPFvS0_S0_EPFS0_S0_jS0_ES0_", movie_set_allocator) {
    uint32_t stored[4];
    bool first;

    pthread_mutex_lock(&g_movie_lock);
    first = !g_allocator_seen;
    g_allocator_seen = true;
    g_allocator[0] = ARG(0);
    g_allocator[1] = ARG(1);
    g_allocator[2] = ARG(2);
    g_allocator[3] = ARG(3);
    stored[0] = g_allocator[0];
    stored[1] = g_allocator[1];
    stored[2] = g_allocator[2];
    stored[3] = g_allocator[3];
    pthread_mutex_unlock(&g_movie_lock);
    if (first)
        LOG("[movie] SetAllocator stored callbacks %08x %08x %08x with user %08x; this provider allocates "
            "nothing, so no callback is invoked from here\n", stored[0], stored[1], stored[2], stored[3]);
}

// ---- 3 to 6: Buffer ---------------------------------------------------------------------------------
// Buffer::Buffer(): a side-table record and nothing else.  No byte of the object is written, so a game that
// zero-initialised it, memsetting or constructing it some other way loses nothing to this provider.
HLE_FUNC("_ZN5movie6BufferC1Ev", movie_buffer_ctor) {
    uint32_t object = ARG(0);
    bool replaced = false, added = false, full = false;

    pthread_mutex_lock(&g_movie_lock);
    {
        MovieObject *rec = add_locked(KIND_BUFFER, object, &replaced, &added);
        full = no_room(rec, object);
        if (rec != NULL) memset(&rec->u, 0, sizeof rec->u);  // a constructor starts from nothing
    }
    pthread_mutex_unlock(&g_movie_lock);
    side_table_report(full, object == 0u, replaced, "Buffer::Buffer", object);
    if (added && spend(&g_lifetime_hits, MOVIE_LIFETIME_LOGS))
        LOG("[movie] Buffer %08x registered (side table only; no object byte was touched)\n", object);
}

// Buffer::~Buffer(): the record is dropped.  With no record this provider says so instead of claiming it
// cleaned up something it never saw.
HLE_FUNC("_ZN5movie6BufferD1Ev", movie_buffer_dtor) {
    uint32_t object = ARG(0);
    bool dropped;

    pthread_mutex_lock(&g_movie_lock);
    dropped = retire_locked(KIND_BUFFER, object);
    pthread_mutex_unlock(&g_movie_lock);
    if (dropped) {
        if (spend(&g_lifetime_hits, MOVIE_LIFETIME_LOGS))
            LOG("[movie] Buffer %08x unregistered\n", object);
    } else if (spend(&g_anon_hits, MOVIE_SPAM_MAX)) {
        LOG("[movie] Buffer::~Buffer on %08x: no record here; nothing was dropped\n", object);
    }
}

// Buffer::SetDataAndCapacity(void *, unsigned): both values verbatim.  Nothing is copied, sized, aligned or
// owned here -- this provider never reads the data, it only remembers what the game said the buffer is.  A
// null data pointer beside a non-zero capacity is recorded exactly as handed in and reported, because this
// provider cannot know whether the game meant "no data yet"; it is not turned into capacity 0.
HLE_FUNC("_ZN5movie6Buffer18SetDataAndCapacityEPvj", movie_buffer_set_data) {
    uint32_t object = ARG(0), data = ARG(1), capacity = ARG(2);
    MovieObject *rec;
    bool replaced = false, added = false, full = false, odd;

    pthread_mutex_lock(&g_movie_lock);
    rec = add_locked(KIND_BUFFER, object, &replaced, &added);
    full = no_room(rec, object);
    if (rec != NULL) {
        rec->u.buffer.data = data;
        rec->u.buffer.capacity = capacity;
        rec->u.buffer.data_seen = true;
    }
    pthread_mutex_unlock(&g_movie_lock);
    side_table_report(full, object == 0u, replaced, "Buffer::SetDataAndCapacity", object);
    odd = data == 0u && capacity != 0u;
    if (odd && spend(&g_bad_hits, MOVIE_SPAM_MAX))
        LOG("[movie] Buffer %08x got data 0 with capacity %u; recorded as given, no bound is implied\n", object,
            capacity);
}

// Buffer::SetRange(int offset, int size): the boundary check this provider really can do is against the
// capacity recorded by SetDataAndCapacity.  A negative endpoint, or a range whose 64-bit end leaves that
// capacity, is refused: the previous range stays exactly as it was, the rejection is counted and logged, and
// since the mangled name says void there is no failure channel to pretend otherwise about.  With no capacity
// recorded no bound exists to check, so the range is stored as UNCHECKED and stays labelled that way rather
// than being presented as a checked one.
HLE_FUNC("_ZN5movie6Buffer8SetRangeEii", movie_buffer_set_range) {
    uint32_t object = ARG(0);
    int32_t offset = (int32_t)ARG(1), extent = (int32_t)ARG(2);
    MovieObject *rec;
    bool replaced = false, added = false, full = false;
    bool unchecked = false, rejected = false;
    uint32_t capacity = 0u;   // the state the report needs, snapshotted under the lock
    int32_t kept_offset = 0, kept_size = 0;

    pthread_mutex_lock(&g_movie_lock);
    rec = add_locked(KIND_BUFFER, object, &replaced, &added);
    full = no_room(rec, object);
    if (rec != NULL) {
        MovieBufferState *b = &rec->u.buffer;
        bool ok = offset >= 0 && extent >= 0;
        bool bounded = ok && b->data_seen;
        capacity = b->capacity;
        kept_offset = b->offset;
        kept_size = b->size;
        if (bounded) {
            uint64_t end = (uint64_t)(uint32_t)offset + (uint64_t)(uint32_t)extent;
            ok = end <= (uint64_t)capacity;
        } else if (ok) {
            unchecked = true;  // SetDataAndCapacity never ran here: nothing could be bounded by
        }
        if (ok) {
            b->offset = offset;
            b->size = extent;
            b->range_seen = true;
            b->range_checked = !unchecked;
        } else {
            b->range_rejected++;
            rejected = true;
        }
    }
    pthread_mutex_unlock(&g_movie_lock);
    side_table_report(full, object == 0u, replaced, "Buffer::SetRange", object);
    if (rejected && spend(&g_bad_hits, MOVIE_SPAM_MAX))
        LOG("[movie] Buffer::SetRange(%d, %d) on %08x is out of range (recorded capacity %u); the previous "
            "range %d+%d stays and this void call reports nothing further to the game\n", (int)offset,
            (int)extent, object, capacity, (int)kept_offset, (int)kept_size);
    if (unchecked && spend(&g_bad_hits, MOVIE_SPAM_MAX))
        LOG("[movie] Buffer::SetRange(%d, %d) on %08x recorded UNCHECKED: no capacity was ever handed to this "
            "provider, so no boundary could be tested\n", (int)offset, (int)extent, object);
}

// Buffer::Size() const / Buffer::Offset() const: the side-table value, and 0 when this provider has no
// record or never had a range committed.  Both say which of the two it is, because "0 because the game said
// so" and "0 because nothing was ever recorded" are different facts.  See the header note on the return type:
// r0 is published, and nothing is claimed about whether it is read.
static void buffer_answer(Cpu *c, const char *sym, uint32_t object, bool want_offset) {
    MovieObject *rec;
    uint32_t value = 0u;
    int state;  // 0: the recorded value, 1: no record of this object, 2: no range committed yet

    pthread_mutex_lock(&g_movie_lock);
    rec = find_locked(KIND_BUFFER, object, NULL);
    if (rec == NULL) {
        state = 1;
    } else if (!rec->u.buffer.range_seen) {
        state = 2;
    } else {
        value = want_offset ? (uint32_t)rec->u.buffer.offset : (uint32_t)rec->u.buffer.size;
        state = 0;
    }
    pthread_mutex_unlock(&g_movie_lock);
    RET(value);
    if (state != 0 && spend(&g_anon_hits, MOVIE_SPAM_MAX))
        LOG("[movie] %s on %08x answered 0 (%s)\n", sym, object,
            state == 1 ? "no record of this object: its constructor was never seen here"
                       : "no SetRange was ever committed for it");
}
HLE_FUNC("_ZNK5movie6Buffer4SizeEv", movie_buffer_size) {
    buffer_answer(c, "Buffer::Size", ARG(0), false);
}
HLE_FUNC("_ZNK5movie6Buffer6OffsetEv", movie_buffer_offset) {
    buffer_answer(c, "Buffer::Offset", ARG(0), true);
}

// ---- 7 and 8: Decoder and Extractor -----------------------------------------------------------------
// Both constructors really record the enum values the AAPCS registers carried (the enums' widths and layout
// are not proven by the mangled name, so the raw register words are kept and called what they are) and state
// the one thing that is true: this provider decodes nothing.  No frame is produced, no timestamp exists, no
// audio packet is queued and no start/end time is invented.  No Decoder or Extractor method is among the 17
// imports, so nothing can even be asked of them through this runtime; if one ever shows up as an import it
// must fail closed in the loader's unresolved-strong path, not fabricate media here.
HLE_FUNC("_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeE", movie_decoder_ctor) {
    uint32_t object = ARG(0), type = ARG(1), format = ARG(2), mode = ARG(3);
    bool replaced = false, added = false, full = false;

    pthread_mutex_lock(&g_movie_lock);
    {
        MovieObject *rec = add_locked(KIND_DECODER, object, &replaced, &added);
        full = no_room(rec, object);
        if (rec != NULL) {
            memset(&rec->u, 0, sizeof rec->u);
            rec->u.decoder.type = type;
            rec->u.decoder.format = format;
            rec->u.decoder.mode = mode;
        }
    }
    pthread_mutex_unlock(&g_movie_lock);
    side_table_report(full, object == 0u, replaced, "Decoder::Decoder", object);
    if (added && spend(&g_lifetime_hits, MOVIE_LIFETIME_LOGS))
        LOG("[movie] Decoder %08x registered with the constructor registers %u/%u/%u (enum widths not "
            "proven); this provider decodes no frame, invents no timestamp and has no media backend\n", object,
            type, format, mode);
}
HLE_FUNC("_ZN5movie9ExtractorC1ENS_13ContainerTypeENS_9CacheSizeE", movie_extractor_ctor) {
    uint32_t object = ARG(0), container = ARG(1), cache = ARG(2);
    bool replaced = false, added = false, full = false;

    pthread_mutex_lock(&g_movie_lock);
    {
        MovieObject *rec = add_locked(KIND_EXTRACTOR, object, &replaced, &added);
        full = no_room(rec, object);
        if (rec != NULL) {
            memset(&rec->u, 0, sizeof rec->u);
            rec->u.extractor.container = container;
            rec->u.extractor.cache_size = cache;
        }
    }
    pthread_mutex_unlock(&g_movie_lock);
    side_table_report(full, object == 0u, replaced, "Extractor::Extractor", object);
    if (added && spend(&g_lifetime_hits, MOVIE_LIFETIME_LOGS))
        LOG("[movie] Extractor %08x registered with the constructor registers %u/%u; this provider opens no "
            "container, so it extracts nothing and caches nothing\n", object, container, cache);
}

// ---- 9 to 11 and 14 to 17: MediaData ----------------------------------------------------------------
// MediaData::MediaData(): a side-table record.  The object itself is never written.
HLE_FUNC("_ZN5movie9MediaDataC1Ev", movie_media_ctor) {
    uint32_t object = ARG(0);
    bool replaced = false, added = false, full = false;

    pthread_mutex_lock(&g_movie_lock);
    {
        MovieObject *rec = add_locked(KIND_MEDIA, object, &replaced, &added);
        full = no_room(rec, object);
        if (rec != NULL) memset(&rec->u, 0, sizeof rec->u);
    }
    pthread_mutex_unlock(&g_movie_lock);
    side_table_report(full, object == 0u, replaced, "MediaData::MediaData", object);
    if (added && spend(&g_lifetime_hits, MOVIE_LIFETIME_LOGS))
        LOG("[movie] MediaData %08x registered (side table only)\n", object);
}

// MediaData::Clear(): the parsed metadata of a MediaData is dropped.  This provider never parsed any, so the
// only honest effect is the record and the counter; the object's bytes stay exactly as the game left them.
HLE_FUNC("_ZN5movie9MediaData5ClearEv", movie_media_clear) {
    uint32_t object = ARG(0);
    MovieObject *rec;
    bool replaced = false, added = false, full = false, had = false;

    pthread_mutex_lock(&g_movie_lock);
    rec = find_locked(KIND_MEDIA, object, NULL);
    had = rec != NULL;
    if (rec == NULL) rec = add_locked(KIND_MEDIA, object, &replaced, &added);
    full = no_room(rec, object);
    if (rec != NULL) rec->u.media.clears++;  // the counters are this provider's own record, not game state
    pthread_mutex_unlock(&g_movie_lock);
    side_table_report(full, object == 0u, replaced, "MediaData::Clear", object);
    if (!had && spend(&g_anon_hits, MOVIE_SPAM_MAX))
        LOG("[movie] MediaData::Clear on %08x had no record here; a fresh one was opened for it\n", object);
}

HLE_FUNC("_ZN5movie9MediaDataD1Ev", movie_media_dtor) {
    uint32_t object = ARG(0);
    bool dropped;

    pthread_mutex_lock(&g_movie_lock);
    dropped = retire_locked(KIND_MEDIA, object);
    pthread_mutex_unlock(&g_movie_lock);
    if (dropped) {
        if (spend(&g_lifetime_hits, MOVIE_LIFETIME_LOGS)) LOG("[movie] MediaData %08x unregistered\n", object);
    } else if (spend(&g_anon_hits, MOVIE_SPAM_MAX)) {
        LOG("[movie] MediaData::~MediaData on %08x: no record here; nothing was dropped\n", object);
    }
}

// Every MediaData query the game can make through this runtime.  All four answer NOT FOUND (see
// media_answer): an empty container is not a container full of defaults, so 0 is written as the absence of a
// value and r0 is cleared as the absence of a result.  FindRect writes all four of its out parameters: a
// half-filled rect would look like a real geometry.
HLE_FUNC("_ZNK5movie9MediaData9FindInt32EPKcPi", movie_media_find_int32) {
    char key[MOVIE_KEY_LEN];
    const char *sym = "MediaData::FindInt32";
    int written;

    key_text(ARG(1), key, sizeof key);
    written = zero_out(c, 2, 1, sym);
    media_answer(c, sym, ARG(0), key, written);
}
HLE_FUNC("_ZNK5movie9MediaData9FindInt64EPKcPx", movie_media_find_int64) {
    char key[MOVIE_KEY_LEN];
    const char *sym = "MediaData::FindInt64";
    int written;

    key_text(ARG(1), key, sizeof key);
    written = zero_out64(c, 2, sym);  // 'x' is `long long *` (`Px`): eight bytes, not one AArch32 word
    media_answer(c, sym, ARG(0), key, written);
}
HLE_FUNC("_ZNK5movie9MediaData10FindStringEPKcPS2_", movie_media_find_string) {
    char key[MOVIE_KEY_LEN];
    const char *sym = "MediaData::FindString";
    int written;

    key_text(ARG(1), key, sizeof key);
    written = zero_out(c, 2, 1, sym);  // the out value is a pointer: NULL means "no string"
    media_answer(c, sym, ARG(0), key, written);
}
HLE_FUNC("_ZNK5movie9MediaData8FindRectEPKcPiS3_S3_S3_", movie_media_find_rect) {
    char key[MOVIE_KEY_LEN];
    const char *sym = "MediaData::FindRect";
    int written;

    key_text(ARG(1), key, sizeof key);
    written = zero_out(c, 2, 2, sym);      // r2/r3: x/y out pointers
    written += zero_stack_out(c, 0, sym);  // stack word 0: w out pointer
    written += zero_stack_out(c, 1, sym);  // stack word 1: h out pointer
    media_answer(c, sym, ARG(0), key, written);
}
