// movie:: for the MHGU Vita AOT slice: the real source path from the original
// movie::Extractor vtable to the native catalog and packet store.
//
// WHAT IS CONNECTED HERE
//   * The original subsdk0 ABI is movie:: (_ZN5movie...), not nn::movie.  The
//     Extractor construction path writes the real vtable address point and a
//     descriptor for a native-context slot.  All 16 vtable slots are real
//     hle_register(name, HostFn) tags; none is a NULL handler and none is ARM
//     code.  The page is a real mapped guest data page at 0x04000000, size
//     0x1000, type 4: RW while it is built, then R through the bridge's
//     mhgu_aot_protect_view.  That R is SOFTWARE guest-permission metadata, not
//     hardware immutability; the region is process-lifetime and is never
//     unmapped or relocated on failure.
//   * SetDataSource(char const*) and SetDataSource(ClientStreamReader*,
//     char const*) are the baseline-compatible logical resource-key adapter:
//     the key's scheme prefix is stripped, movie_catalog_lookup validates the
//     canonical nativeNX/movie/... key, and only a real movie_store_open +
//     real header/metadata validation + the two real native tracks (video 0,
//     audio 1) make SetDataSource succeed.  A reader value is recorded but its
//     opaque class callbacks are never guessed or called.  This is a resource
//     path adapter, not support for arbitrary custom readers.
//   * Each selected track owns one real prefetched MovieStore packet (host
//     malloc of the actual byte size), its cursor, and the actual PTS/DTS/flags/
//     skip/discard fields from movie_store_get_packet/read_packet.  Read never
//     advances; the caller's real Buffer fields are used and written, and only
//     Advance frees the current head and increments its cursor.  No MP4, RomFS,
//     decoder, GXM or AvPlayer path is involved.  There are no guest allocator
//     callbacks, no runtime instruction fetch/decode and no JIT; the deleting
//     destructor's only guest_call is the original recompiled _ZdlPv, made
//     after the movie lock is released.
//
// STATUS CONTRACT (original evidence, not invented)
//   0     success
//   1000  uninitialized/context/parameter/ENOMEM-class fallback
//   1002  seek found no usable sync point / ran past the end
//   1006  source format unsupported (including the memory source and a store
//         without both real tracks)
//   2000  fetch has no sample now: no selection, records exhausted (internal
//         SOURCE_EXHAUSTED, not a claimed physical EOF), or a previously bad
//         track after its one 5007 report
//   5007  the original fetch read-error result, reported ONCE for a real native
//         SceIO error or short read; the actual native_error/bytes_read/track
//         stay in the host record and are logged.  No Sce code is forged and a
//         short read is never success.
//
// OBJECT/STATE CONTRACT
//   Extractor (guest object):
//     +0 vtable address point (page+8, skipping the two zero vtable words)
//     +4 immutable descriptor guest address for its native-context slot; 0 for
//        a ContainerType outside the original 1..4 constructor range.
//   MediaData (guest object):
//     +0 immutable descriptor guest address for its native-context slot.
//   Buffer (0x24 bytes, the real public ABI):
//     +0 offset, +4 size, +0x10 owns-data byte, +0x14 capacity, +0x20 data.
//   The descriptors contain only magic/slot/version/reserved.  They never
//   contain a host pointer or a host object id disguised as a guest pointer.
//   Host state is keyed by guest object address AND class; a descriptor is
//   accepted only when it names the same host slot and the descriptor bytes
//   still match the immutable page.  Guest private fields are never trusted as
//   native state.
//
// DECODER BOUNDARY
//   Decoder remains the honest unimplemented boundary of this task.  Its
//   constructor records the three register values in the side table and no
//   decoded frame, timestamp, software-rendered image, AvPlayer result or
//   decoder vtable is fabricated here.  The Decoder vtable/API work is a later
//   task; no 19-slot return ABI is claimed.
//
// The exact 17 imports answered by HLE_FUNC below are unchanged in name:
//   SetCoreMask, SetAllocator, Buffer {ctor,dtor,SetDataAndCapacity,SetRange,
//   Size,Offset}, Decoder ctor, Extractor ctor, MediaData {ctor,dtor,Clear,
//   FindInt32,FindInt64,FindString,FindRect}.
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "aot_memory.h"
#include "../../platform/vita/movie_catalog.h"
#include "../../platform/vita/movie_store.h"

#define MOVIE_SLOTS 32u

#define MOVIE_STATUS_OK 0u
#define MOVIE_STATUS_STATE 0x1000u
#define MOVIE_STATUS_SEEK_EOS 0x1002u
#define MOVIE_STATUS_FORMAT 0x1006u
#define MOVIE_STATUS_NO_SAMPLE 0x2000u
#define MOVIE_STATUS_READ_ERROR 0x5007u

// Wire-protocol value invariants: these are the exact status codes produced by
// the original library (see docs/evidence/vita-first-native-release-v1/
// movie-extractor-plt-v1/fn-336e00.asm).  Keep them hexadecimal so a dropped
// 0x prefix cannot silently turn 0x1000 into decimal 1000 again.
_Static_assert(MOVIE_STATUS_OK == 0x0u, "movie wire status OK must be 0x0");
_Static_assert(MOVIE_STATUS_STATE == 0x1000u, "movie wire status STATE must be 0x1000");
_Static_assert(MOVIE_STATUS_SEEK_EOS == 0x1002u, "movie wire status SEEK_EOS must be 0x1002");
_Static_assert(MOVIE_STATUS_FORMAT == 0x1006u, "movie wire status FORMAT must be 0x1006");
_Static_assert(MOVIE_STATUS_NO_SAMPLE == 0x2000u, "movie wire status NO_SAMPLE must be 0x2000");
_Static_assert(MOVIE_STATUS_READ_ERROR == 0x5007u, "movie wire status READ_ERROR must be 0x5007");

// The parent-approved real device media root.  The C API requires an explicit
// root; this is the only root this caller ever hands to movie_catalog_open.
#define MOVIE_MEDIA_ROOT "ux0:/data/mhxx/data/native/media"

// The one real data page.  The address, size and type are fixed by the parent
// review; failure is fatal rather than a move to another address.
#define MOVIE_PAGE_BASE 0x04000000u
#define MOVIE_PAGE_SIZE 0x1000u
#define MOVIE_PAGE_TYPE 4u
#define MOVIE_VTABLE_ADDR (MOVIE_PAGE_BASE + 8u)  // skip offset-to-top and RTTI
#define MOVIE_MIME_OFFSET 0x0080u
#define MOVIE_MIME_VIDEO_ADDR (MOVIE_PAGE_BASE + MOVIE_MIME_OFFSET)
#define MOVIE_MIME_AUDIO_ADDR (MOVIE_MIME_VIDEO_ADDR + 16u)
#define MOVIE_DESC_OFFSET 0x0100u
#define MOVIE_DESC_STRIDE 16u
#define MOVIE_DESC_MAGIC 0x4D445356u  // "MDSV" in the byte order used here
#define MOVIE_DESC_VERSION 1u

#define MOVIE_KEY_BUF 64u
#define MOVIE_PATH_BUF 256u

typedef enum {
    MOVIE_SLOT_FREE = 0,
    MOVIE_SLOT_MEDIA,
    MOVIE_SLOT_DECODER,
    MOVIE_SLOT_EXTRACTOR,
    MOVIE_SLOT_PENDING_EXTRACTOR  // close failed; the real MovieStore owner is kept
} MovieSlotKind;

typedef struct {
    uint32_t cursor;
    uint32_t bytes;
    uint8_t present;
    uint8_t selected;
    uint8_t error;      // a real read error was seen; it is no longer a 5007 source
    uint8_t exhausted;  // internal SOURCE_EXHAUSTED; externally still 2000
    uint8_t head_valid;
    MovieStorePacket packet;
    uint8_t *data;      // host malloc of the actual packet bytes
} MovieTrack;

typedef struct {
    uint32_t container;
    uint32_t cache_size;
    uint32_t desc_addr;
    uint32_t reader_value;   // recorded for slot 15, never called or dereferenced
    uint32_t reader_seen;
    int32_t last_native_error;
    uint32_t last_bytes_read;
    uint32_t failed_track;
    int64_t last_sample_time_us;  // real PTS of the last head current_sample_locked selected
    uint8_t have_last_sample_time;  // last_sample_time_us is meaningful
    uint8_t source_set;      // a real store and both real tracks are ready
    uint8_t both_tracks;
    MovieStore *store;       // per-Extractor owner; kept on a failed close
    MovieStoreInfo info;
    int64_t track_duration_us[2];
    uint8_t track_duration_valid[2];
    MovieTrack track[2];
} MovieExtractorState;

typedef struct {
    uint32_t desc_addr;
    uint32_t mime_addr;
    uint32_t width;
    uint32_t height;
    uint32_t sample_rate;
    uint32_t channels;
    int64_t duration_us;
    uint8_t snapshot_valid;
    uint8_t video;
    uint8_t duration_valid;
} MovieMediaState;

typedef struct {
    uint32_t type;
    uint32_t format;
    uint32_t mode;
} MovieDecoderState;

typedef struct {
    uint32_t object;
    MovieSlotKind kind;
    union {
        MovieExtractorState extractor;
        MovieMediaState media;
        MovieDecoderState decoder;
    } u;
} MovieSlot;

static MovieSlot g_slots[MOVIE_SLOTS];
static pthread_mutex_t g_movie_lock = PTHREAD_MUTEX_INITIALIZER;

// 0 = never attempted, 1 = the one fixed page is ready, 2 = failed and must not
// be retried at a different address.  A failed map/write/protect is retained.
static int g_page_state;

// One process-lifetime shared catalog.  A failed open is not retried as a new
// source attempt; a non-NULL pending catalog from a failed cleanup close is
// retained so a later explicit close can still release its real FD.
static MovieCatalog *g_catalog;
static MovieCatalog *g_catalog_pending;
static int g_catalog_state;

// The game's movie configuration is recorded exactly as intended by the
// original SetAllocator/SetCoreMask.  No callback is invoked and no function
// pointer is treated as a VitaUID or guest handle.
static uint32_t g_allocator[4];
static uint64_t g_core_mask;
static bool g_allocator_seen;
static bool g_core_mask_seen;

static uint32_t g_spam_hits;
static uint32_t g_life_hits;
static uint32_t g_io_hits;
static uint32_t g_seek_hits;

static bool spend(uint32_t *counter, uint32_t cap) { return (*counter)++ < cap; }

// The 16 real vtable implementations.  These names are registered exactly once
// with hle_register; the returned addresses are the only values written into
// the vtable as function tags.  They are host dispatch addresses, not ARM code.
static void movie_ex_slot_0(Cpu *c);
static void movie_ex_slot_1(Cpu *c);
static void movie_ex_slot_2(Cpu *c);
static void movie_ex_slot_3(Cpu *c);
static void movie_ex_slot_4(Cpu *c);
static void movie_ex_slot_5(Cpu *c);
static void movie_ex_slot_6(Cpu *c);
static void movie_ex_slot_7(Cpu *c);
static void movie_ex_slot_8(Cpu *c);
static void movie_ex_slot_9(Cpu *c);
static void movie_ex_slot_10(Cpu *c);
static void movie_ex_slot_11(Cpu *c);
static void movie_ex_slot_12(Cpu *c);
static void movie_ex_slot_13(Cpu *c);
static void movie_ex_slot_14(Cpu *c);
static void movie_ex_slot_15(Cpu *c);

static const char *const g_ex_slot_names[16] = {
    "movie::Extractor::D1",
    "movie::Extractor::D0",
    "movie::Extractor::SetDataSource(char const*)",
    "movie::Extractor::SetDataSource(void const*,int)",
    "movie::Extractor::GetTrackCount(int*)",
    "movie::Extractor::GetTrackConfiguration(int,movie::MediaData*)",
    "movie::Extractor::SelectTrack(int)",
    "movie::Extractor::UnselectTrack(int)",
    "movie::Extractor::SeekTo(long long)",
    "movie::Extractor::GetTrackIndexForAvailableData(unsigned*)",
    "movie::Extractor::Read(movie::Buffer*)",
    "movie::Extractor::Advance(void)",
    "movie::Extractor::GetSampleTime(long long*)",
    "movie::Extractor::GetSampleMetaData(movie::MediaData*)",
    "movie::Extractor::GetBufferedRange(long long*,long long*)",
    "movie::Extractor::SetDataSource(movie::ClientStreamReader*,char const*)",
};
static const HostFn g_ex_slot_fns[16] = {
    movie_ex_slot_0,  movie_ex_slot_1,  movie_ex_slot_2,  movie_ex_slot_3,
    movie_ex_slot_4,  movie_ex_slot_5,  movie_ex_slot_6,  movie_ex_slot_7,
    movie_ex_slot_8,  movie_ex_slot_9,  movie_ex_slot_10, movie_ex_slot_11,
    movie_ex_slot_12, movie_ex_slot_13, movie_ex_slot_14, movie_ex_slot_15,
};

static uint32_t page_desc_addr(uint32_t slot) {
    return MOVIE_PAGE_BASE + MOVIE_DESC_OFFSET + slot * MOVIE_DESC_STRIDE;
}

static void page_write_string(uint32_t guest, const char *text) {
    uint32_t i = 0;
    for (;;) {
        uint8_t ch = (uint8_t)text[i];
        ST8(guest + i, ch);
        if (ch == 0u) break;
        i++;
    }
}

// Build the one real page.  Caller holds g_movie_lock.  Every failure keeps
// g_page_state=2: the fixed address is never changed, the region is never
// unmapped or retried, and a constructor that cannot form a legal object must
// stop honestly.
static bool page_init_locked(void) {
    mhgu_aot_result r;
    uint32_t i;

    if (g_page_state == 1) return true;
    if (g_page_state == 2) return false;

    r = mhgu_aot_map(MOVIE_PAGE_BASE, MOVIE_PAGE_SIZE, MOVIE_PAGE_TYPE,
                     MHGU_AOT_PERM_R | MHGU_AOT_PERM_W);
    if (r.status != MHGU_AOT_OK) {
        g_page_state = 2;
        LOG("[movie] fixed data page map at %08x size %x type %u failed: status %d platform %d; "
            "no address change and no retry\n", MOVIE_PAGE_BASE, MOVIE_PAGE_SIZE, MOVIE_PAGE_TYPE,
            (int)r.status, r.platform_error);
        return false;
    }

    // Vtable image: offset-to-top = 0, RTTI = 0, then the 16 real tags.
    ST32(MOVIE_PAGE_BASE, 0u);
    ST32(MOVIE_PAGE_BASE + 4u, 0u);
    for (i = 0; i < 16u; i++) {
        uint32_t tag = hle_register(g_ex_slot_names[i], g_ex_slot_fns[i]);
        ST32(MOVIE_VTABLE_ADDR + i * 4u, tag);
    }

    page_write_string(MOVIE_MIME_VIDEO_ADDR, "video/avc");
    page_write_string(MOVIE_MIME_AUDIO_ADDR, "audio/mp4a-latm");

    // 32 immutable slot descriptors.  Only data, never a host pointer.
    for (i = 0; i < MOVIE_SLOTS; i++) {
        uint32_t d = page_desc_addr(i);
        ST32(d + 0u, MOVIE_DESC_MAGIC);
        ST32(d + 4u, i);
        ST32(d + 8u, MOVIE_DESC_VERSION);
        ST32(d + 12u, 0u);  // reserved
    }

    r = mhgu_aot_protect_view(MOVIE_PAGE_BASE, MOVIE_PAGE_SIZE, MHGU_AOT_PERM_R);
    if (r.status != MHGU_AOT_OK) {
        g_page_state = 2;
        LOG("[movie] fixed data page protect R at %08x size %x failed: status %d platform %d; "
            "the region is kept, not unmapped or moved\n", MOVIE_PAGE_BASE, MOVIE_PAGE_SIZE,
            (int)r.status, r.platform_error);
        return false;
    }

    g_page_state = 1;
    LOG("[movie] mapped real data page %08x size %x type %u, 16 registered vtable tags, MIME strings "
        "and 32 descriptors; guest R is software metadata\n", MOVIE_PAGE_BASE, MOVIE_PAGE_SIZE,
        MOVIE_PAGE_TYPE);
    return true;
}

// A descriptor is accepted only for the exact page slot and only while its
// bytes still carry the immutable magic/slot/version/reserved values.
static bool desc_valid(uint32_t addr, uint32_t slot) {
    uint32_t base = MOVIE_PAGE_BASE + MOVIE_DESC_OFFSET;
    uint32_t index;

    if (g_page_state != 1) return false;
    if (addr < base || addr >= base + MOVIE_SLOTS * MOVIE_DESC_STRIDE) return false;
    if ((addr - base) % MOVIE_DESC_STRIDE != 0u) return false;
    index = (addr - base) / MOVIE_DESC_STRIDE;
    if (index != slot) return false;
    return LD32(addr + 0u) == MOVIE_DESC_MAGIC && LD32(addr + 4u) == index &&
           LD32(addr + 8u) == MOVIE_DESC_VERSION && LD32(addr + 12u) == 0u;
}

static uint32_t slot_index(const MovieSlot *slot) { return (uint32_t)(slot - g_slots); }

static MovieSlot *find_slot_locked(MovieSlotKind kind, uint32_t object) {
    uint32_t i;
    for (i = 0; i < MOVIE_SLOTS; i++)
        if (g_slots[i].kind == kind && g_slots[i].object == object) return &g_slots[i];
    return NULL;
}

static MovieSlot *alloc_slot_locked(MovieSlotKind kind, uint32_t object) {
    uint32_t i;
    for (i = 0; i < MOVIE_SLOTS; i++) {
        if (g_slots[i].kind == MOVIE_SLOT_FREE) {
            memset(&g_slots[i], 0, sizeof g_slots[i]);
            g_slots[i].object = object;
            g_slots[i].kind = kind;
            return &g_slots[i];
        }
    }
    return NULL;
}

static void drop_head_locked(MovieTrack *track) {
    free(track->data);
    track->data = NULL;
    track->head_valid = 0u;
    track->bytes = 0u;
    memset(&track->packet, 0, sizeof track->packet);
}

static void free_heads_locked(MovieExtractorState *x) {
    drop_head_locked(&x->track[0]);
    drop_head_locked(&x->track[1]);
}

// Close the real store.  A failed close leaves the pointer in the extractor
// record; the caller must mark it pending or otherwise keep that owner.  No
// close is retried automatically.
static int close_store_locked(MovieExtractorState *x) {
    MovieStore *store;
    MovieStoreStatus status;

    if (x->store == NULL) return 0;
    store = x->store;
    status.result = MOVIE_STORE_STATE;
    status.native_error = 0;
    if (movie_store_close(&store, &status) == MOVIE_STORE_OK && store == NULL) {
        x->store = NULL;
        return 0;
    }
    x->store = store;
    LOG("[movie] MovieStore close failed: native_error=%d; the owner pointer is retained\n",
        status.native_error);
    return -1;
}

// Retire an Extractor.  On a real close failure the slot becomes pending and
// keeps the MovieStore pointer; it is never reset or overwritten.
static bool release_extractor_locked(MovieSlot *slot) {
    MovieExtractorState *x = &slot->u.extractor;

    free_heads_locked(x);
    if (x->store != NULL && close_store_locked(x) != 0) {
        slot->kind = MOVIE_SLOT_PENDING_EXTRACTOR;
        x->source_set = 0u;
        x->both_tracks = 0u;
        x->desc_addr = 0u;
        x->track[0].present = x->track[1].present = 0u;
        x->track[0].selected = x->track[1].selected = 0u;
        x->track[0].error = x->track[1].error = 0u;
        x->track[0].exhausted = x->track[1].exhausted = 0u;
        x->track[0].cursor = x->track[1].cursor = 0u;
        memset(&x->info, 0, sizeof x->info);
        x->track_duration_us[0] = x->track_duration_us[1] = 0;
        x->track_duration_valid[0] = x->track_duration_valid[1] = 0u;
        return false;
    }
    memset(slot, 0, sizeof *slot);
    return true;
}

// A later explicit dtor of an object at the same guest address may still close
// a pending real owner from an earlier failed dtor.
static void close_pending_for_object_locked(uint32_t object) {
    uint32_t i;
    for (i = 0; i < MOVIE_SLOTS; i++) {
        if (g_slots[i].kind == MOVIE_SLOT_PENDING_EXTRACTOR && g_slots[i].object == object) {
            if (close_store_locked(&g_slots[i].u.extractor) == 0) memset(&g_slots[i], 0, sizeof g_slots[i]);
        }
    }
}

// The game recycled a guest object address without a destructor.  MediaData and
// Decoder have no native owner; an old Extractor is closed honestly.  A close
// failure turns it into a pending owner and that record is not overwritten.
static void object_reuse_locked(uint32_t object) {
    uint32_t i;
    for (i = 0; i < MOVIE_SLOTS; i++) {
        MovieSlot *slot = &g_slots[i];
        if (slot->kind == MOVIE_SLOT_FREE || slot->object != object) continue;
        switch (slot->kind) {
        case MOVIE_SLOT_MEDIA:
        case MOVIE_SLOT_DECODER:
            memset(slot, 0, sizeof *slot);
            break;
        case MOVIE_SLOT_EXTRACTOR:
            (void)release_extractor_locked(slot);
            break;
        case MOVIE_SLOT_PENDING_EXTRACTOR:
            break;
        case MOVIE_SLOT_FREE:
            break;
        }
    }
}

// The host side of an Extractor object.  The guest's +4 value is only accepted
// when it names this host slot's descriptor; it is never a host pointer.
static MovieExtractorState *extractor_get_locked(uint32_t object, MovieSlot **out_slot) {
    MovieSlot *slot;
    uint32_t desc;

    if (object == 0u) return NULL;
    slot = find_slot_locked(MOVIE_SLOT_EXTRACTOR, object);
    if (slot == NULL) return NULL;
    desc = LD32(object + 4u);
    if (desc != slot->u.extractor.desc_addr) return NULL;
    if (!desc_valid(desc, slot_index(slot))) return NULL;
    if (out_slot != NULL) *out_slot = slot;
    return &slot->u.extractor;
}

// The host side of a MediaData object.  Its +0 descriptor is validated the same
// way; a stale or forged value is simply not a metadata source.
static MovieMediaState *media_get_locked(uint32_t object) {
    MovieSlot *slot;
    uint32_t desc;

    if (object == 0u) return NULL;
    slot = find_slot_locked(MOVIE_SLOT_MEDIA, object);
    if (slot == NULL) return NULL;
    desc = LD32(object + 0u);
    if (desc != slot->u.media.desc_addr) return NULL;
    if (!desc_valid(desc, slot_index(slot))) return NULL;
    return &slot->u.media;
}

static int64_t packet_end_us(const MovieStorePacket *packet) {
    int64_t duration = (int64_t)packet->duration_us;
    if (packet->pts_us > INT64_MAX - duration) return INT64_MAX;
    return packet->pts_us + duration;
}

// One real prefetched packet.  A short read or native error becomes the one
// external 5007 report and locks only this track; the partial host buffer is
// freed before returning and no half packet is visible.
static uint32_t track_prefetch_locked(MovieExtractorState *x, uint32_t track) {
    MovieTrack *tr = &x->track[track];
    MovieStorePacket packet;
    MovieStoreStatus status;
    MovieStoreResult result;
    uint8_t *data;
    uint32_t bytes;
    uint32_t size;

    if (tr->head_valid) return MOVIE_STATUS_OK;
    if (tr->error || tr->exhausted) return MOVIE_STATUS_NO_SAMPLE;
    if (x->store == NULL) return MOVIE_STATUS_STATE;

    status.result = MOVIE_STORE_STATE;
    status.native_error = 0;
    result = movie_store_get_packet(x->store, track, tr->cursor, &packet, &status);
    if (result == MOVIE_STORE_RANGE) {
        tr->exhausted = 1u;
        if (spend(&g_io_hits, 8u))
            LOG("[movie] track %u cursor %u reached the real record end; internal SOURCE_EXHAUSTED, "
                "external 2000\n", track, tr->cursor);
        return MOVIE_STATUS_NO_SAMPLE;
    }
    if (result != MOVIE_STORE_OK) {
        tr->error = 1u;
        LOG("[movie] MovieStore get_packet failed: track %u cursor %u result %d native %d\n", track,
            tr->cursor, (int)result, status.native_error);
        return result == MOVIE_STORE_LOCAL_FORMAT ? MOVIE_STATUS_FORMAT : MOVIE_STATUS_STATE;
    }
    if (packet.size > (uint64_t)UINT32_MAX) {
        tr->error = 1u;
        LOG("[movie] track %u cursor %u packet size %llu exceeds uint32; no truncation is allowed\n",
            track, tr->cursor, (unsigned long long)packet.size);
        return MOVIE_STATUS_FORMAT;
    }
    size = (uint32_t)packet.size;
    data = (uint8_t *)malloc(size != 0u ? (size_t)size : 1u);
    if (data == NULL) {
        LOG("[movie] track %u cursor %u: cannot allocate the actual %u packet bytes\n", track,
            tr->cursor, size);
        return MOVIE_STATUS_STATE;
    }
    bytes = 0u;
    status.result = MOVIE_STORE_STATE;
    status.native_error = 0;
    result = movie_store_read_packet(x->store, track, tr->cursor, data, size, &bytes, &status);
    if (result != MOVIE_STORE_OK || bytes != size) {
        x->last_native_error = status.native_error;
        x->last_bytes_read = bytes;
        x->failed_track = track;
        tr->error = 1u;
        free(data);
        LOG("[movie] native packet read failed: track %u cursor %u result %d native_error %d "
            "bytes_read %u of %u; reported to the game once as 0x%x; this track now has no sample\n",
            track, tr->cursor, (int)result, status.native_error, bytes, size,
            result == MOVIE_STORE_LOCAL_FORMAT ? MOVIE_STATUS_FORMAT : MOVIE_STATUS_READ_ERROR);
        if (result == MOVIE_STORE_LOCAL_FORMAT) return MOVIE_STATUS_FORMAT;
        return MOVIE_STATUS_READ_ERROR;
    }

    tr->packet = packet;
    tr->data = data;
    tr->bytes = size;
    tr->head_valid = 1u;
    return MOVIE_STATUS_OK;
}

// The current sample is the selected head with the smallest real PTS; on equal
// PTS the lower track index wins.  The per-track record cursor is never sorted
// or reordered.  A first read error propagates as the original 5007 once and
// leaves that track locked for later calls.
static uint32_t current_sample_locked(MovieExtractorState *x, uint32_t *out_track) {
    bool any_selected = false;
    int best = -1;
    int64_t best_pts = 0;
    uint32_t t;
    uint32_t status;

    if (!x->source_set) {
        if (spend(&g_spam_hits, 8u)) LOG("[movie] no sample: no source is ready (2000)\n");
        return MOVIE_STATUS_NO_SAMPLE;
    }
    if (x->store == NULL) return MOVIE_STATUS_STATE;

    for (t = 0; t < 2u; t++) {
        if (!x->track[t].selected) continue;
        any_selected = true;
        if (x->track[t].head_valid || x->track[t].error || x->track[t].exhausted) continue;
        status = track_prefetch_locked(x, t);
        if (status != MOVIE_STATUS_OK) return status;
    }
    if (!any_selected) {
        if (spend(&g_spam_hits, 8u)) LOG("[movie] no sample: no selected track (2000, not EOF)\n");
        return MOVIE_STATUS_NO_SAMPLE;
    }
    for (t = 0; t < 2u; t++) {
        if (!x->track[t].selected || !x->track[t].head_valid) continue;
        if (best < 0 || x->track[t].packet.pts_us < best_pts) {
            best = (int)t;
            best_pts = x->track[t].packet.pts_us;
        }
    }
    if (best < 0) {
        if (spend(&g_spam_hits, 8u))
            LOG("[movie] no sample: selected tracks are exhausted or locked after a real error (2000)\n");
        return MOVIE_STATUS_NO_SAMPLE;
    }
    *out_track = (uint32_t)best;
    x->last_sample_time_us = x->track[best].packet.pts_us;
    x->have_last_sample_time = 1u;
    return MOVIE_STATUS_OK;
}

// The original method's second argument is the int64 target in r2:r3; r1 is
// AAPCS padding and is not a mode.  Next = first video KEY / first audio PTS at
// or after target; Previous = last such point at or before target.  The scan is
// over the real store records, never a host-invented index.
static uint32_t seek_target_locked(MovieExtractorState *x, uint32_t track, int64_t target,
                                   bool next, uint32_t *out_index) {
    uint32_t count = track == 0u ? x->info.video_count : x->info.audio_count;
    bool found = false;
    int64_t best_pts = 0;
    uint32_t best_index = 0;
    uint32_t i;

    for (i = 0; i < count; i++) {
        MovieStorePacket packet;
        MovieStoreStatus status;
        MovieStoreResult result;
        status.result = MOVIE_STORE_STATE;
        status.native_error = 0;
        result = movie_store_get_packet(x->store, track, i, &packet, &status);
        if (result != MOVIE_STORE_OK) {
            LOG("[movie] seek scan failed: track %u record %u result %d native %d\n", track, i,
                (int)result, status.native_error);
            return MOVIE_STATUS_STATE;
        }
        if (track == 0u && (packet.flags & MOVIE_STORE_PACKET_KEY) == 0u) continue;
        if (next) {
            if (packet.pts_us < target) continue;
            if (!found || packet.pts_us < best_pts ||
                (packet.pts_us == best_pts && i < best_index)) {
                found = true;
                best_pts = packet.pts_us;
                best_index = i;
            }
        } else {
            if (packet.pts_us > target) continue;
            if (!found || packet.pts_us > best_pts ||
                (packet.pts_us == best_pts && i > best_index)) {
                found = true;
                best_pts = packet.pts_us;
                best_index = i;
            }
        }
    }
    if (!found) {
        if (spend(&g_seek_hits, 8u))
            LOG("[movie] seek track %u target %lld direction %s has no real sync point (1002)\n",
                track, (long long)target, next ? "next" : "previous");
        return MOVIE_STATUS_SEEK_EOS;
    }
    *out_index = best_index;
    return MOVIE_STATUS_OK;
}

static void media_fill_locked(MovieMediaState *media, const MovieExtractorState *x, uint32_t track) {
    media->mime_addr = track == 0u ? MOVIE_MIME_VIDEO_ADDR : MOVIE_MIME_AUDIO_ADDR;
    media->width = 0u;
    media->height = 0u;
    media->sample_rate = 0u;
    media->channels = 0u;
    media->video = track == 0u ? 1u : 0u;
    media->duration_valid = x->track_duration_valid[track];
    media->duration_us = x->track_duration_us[track];
    if (track == 0u) {
        media->width = x->info.width;
        media->height = x->info.height;
    } else {
        media->sample_rate = x->info.audio_rate;
        media->channels = x->info.audio_channels;
    }
    media->snapshot_valid = 1u;
}

// Clear a failed source attempt.  On a failed close the real MovieStore owner
// stays in this record and is not overwritten; a later dtor can still close it.
static uint32_t source_fail_locked(MovieSlot *slot, uint32_t status) {
    MovieExtractorState *x = &slot->u.extractor;
    uint32_t t;

    free_heads_locked(x);
    x->source_set = 0u;
    x->both_tracks = 0u;
    memset(&x->info, 0, sizeof x->info);
    x->track_duration_us[0] = x->track_duration_us[1] = 0;
    x->track_duration_valid[0] = x->track_duration_valid[1] = 0u;
    for (t = 0; t < 2u; t++) {
        x->track[t].present = 0u;
        x->track[t].selected = 0u;
        x->track[t].error = 0u;
        x->track[t].exhausted = 0u;
        x->track[t].cursor = 0u;
    }
    if (x->store != NULL && close_store_locked(x) != 0)
        LOG("[movie] failed source kept its MovieStore owner for a later close; SetDataSource remains "
            "blocked\n");
    return status;
}

// Shared lazy catalog.  It is never closed on success.  A cleanup close failure
// leaves a non-NULL pending pointer; a later explicit source call may try that
// close again, but a failed catalog open is never retried as a new open.
static MovieCatalog *catalog_get_locked(void) {
    MovieCatalogStatus status;

    if (g_catalog != NULL) return g_catalog;
    if (g_catalog_state == 2) {
        if (g_catalog_pending != NULL) {
            MovieCatalog *pending = g_catalog_pending;
            status.result = MOVIE_CATALOG_STATE;
            status.native_error = 0;
            status.bytes_read = 0;
            if (movie_catalog_close(&pending, &status) == MOVIE_CATALOG_OK && pending == NULL) {
                g_catalog_pending = NULL;
            } else {
                g_catalog_pending = pending;
                LOG("[movie] pending MovieCatalog close still failed: native_error=%d; pointer retained\n",
                    status.native_error);
            }
        }
        return NULL;
    }
    if (g_catalog_state == 0) {
        MovieCatalog *out = NULL;
        MovieCatalogResult result;
        status.result = MOVIE_CATALOG_STATE;
        status.native_error = 0;
        status.bytes_read = 0;
        result = movie_catalog_open(MOVIE_MEDIA_ROOT, &out, &status);
        if (result == MOVIE_CATALOG_OK && out != NULL) {
            g_catalog = out;
            g_catalog_state = 1;
            LOG("[movie] opened shared native movie catalog under %s\n", MOVIE_MEDIA_ROOT);
            return out;
        }
        if (out != NULL) {
            g_catalog_pending = out;
            LOG("[movie] catalog open failed and its cleanup close also failed; owner pointer retained\n");
        }
        g_catalog_state = 2;
        LOG("[movie] catalog open under %s failed: result %d native_error %d bytes_read %u\n",
            MOVIE_MEDIA_ROOT, (int)status.result, status.native_error, status.bytes_read);
        return NULL;
    }
    return NULL;
}

// Copy a guest C string through the checked bridge one byte at a time.  No
// native pointer is formed and no guest buffer is dereferenced directly.
static bool read_guest_cstr(uint32_t addr, char *buf, uint32_t capacity) {
    uint32_t i;
    if (capacity == 0u) return false;
    if (addr == 0u) {
        buf[0] = '\0';
        return true;
    }
    for (i = 0; i + 1u < capacity; i++) {
        uint8_t ch = LD8(addr + i);
        buf[i] = (char)ch;
        if (ch == 0u) return true;
    }
    buf[capacity - 1u] = '\0';
    return false;
}

// Baseline-compatible logical resource key: an optional scheme (the original
// rom:/app:/... prefixes) is removed, and the catalog validates the remaining
// nativeNX/movie/... key exactly.  This is not a translation of arbitrary
// reader callbacks.
static const char *resource_key(const char *key) {
    const char *sep = strstr(key, ":/");
    return sep != NULL ? sep + 2 : key;
}

static uint32_t source_open_locked(MovieSlot *slot, uint32_t path_addr, uint32_t reader,
                                   const char *via) {
    MovieExtractorState *x = &slot->u.extractor;
    char key[MOVIE_PATH_BUF];
    char directory[MOVIE_CATALOG_PATH_MAX];
    const char *catalog_key;
    MovieCatalog *catalog;
    MovieCatalogStatus catalog_status;
    MovieCatalogResult catalog_result;
    MovieStore *store = NULL;
    MovieStoreStatus store_status;
    MovieStoreResult store_result;
    MovieStoreInfo info;
    uint32_t counts[2];
    uint32_t t;

    key[0] = '\0';
    directory[0] = '\0';
    if (x->source_set || x->store != NULL) {
        if (spend(&g_spam_hits, 8u))
            LOG("[movie] %s: a source (or a retained failed-open owner) is already present; second "
                "SetDataSource refused with 0x%x\n", via, MOVIE_STATUS_STATE);
        return MOVIE_STATUS_STATE;
    }

    x->reader_value = reader;
    x->reader_seen = 1u;
    if (!read_guest_cstr(path_addr, key, (uint32_t)sizeof key) || key[0] == '\0') {
        LOG("[movie] %s got an invalid, null or unterminated path; source failure 0x%x\n", via,
            MOVIE_STATUS_STATE);
        return MOVIE_STATUS_STATE;
    }
    catalog_key = resource_key(key);
    if (catalog_key[0] == '\0') return MOVIE_STATUS_STATE;
    LOG("[movie] %s path \"%.120s\" -> catalog resource key \"%.80s\"; reader %08x is recorded but "
        "its opaque callbacks are never called\n", via, key, catalog_key, reader);

    catalog = catalog_get_locked();
    if (catalog == NULL) {
        LOG("[movie] %s: no validated native catalog is available; source failure 0x%x\n", via,
            MOVIE_STATUS_STATE);
        return MOVIE_STATUS_STATE;
    }
    catalog_status.result = MOVIE_CATALOG_STATE;
    catalog_status.native_error = 0;
    catalog_status.bytes_read = 0;
    catalog_result = movie_catalog_lookup(catalog, catalog_key, directory, (uint32_t)sizeof directory,
                                          &catalog_status);
    if (catalog_result != MOVIE_CATALOG_OK) {
        LOG("[movie] %s: catalog lookup for \"%.80s\" failed: result %d native_error %d bytes_read %u; "
            "source failure 0x%x\n", via, catalog_key, (int)catalog_result,
            catalog_status.native_error, catalog_status.bytes_read, MOVIE_STATUS_STATE);
        return MOVIE_STATUS_STATE;
    }

    store_status.result = MOVIE_STORE_STATE;
    store_status.native_error = 0;
    store_result = movie_store_open(directory, &store, &store_status);
    if (store_result != MOVIE_STORE_OK || store == NULL) {
        if (store != NULL) {
            x->store = store;
            LOG("[movie] store open failed and its cleanup close also failed; retained real owner, "
                "native_error=%d\n", store_status.native_error);
        }
        LOG("[movie] %s: native store open \"%.100s\" failed: result %d native_error %d\n", via,
            directory, (int)store_result, store_status.native_error);
        return store_result == MOVIE_STORE_LOCAL_FORMAT ? MOVIE_STATUS_FORMAT : MOVIE_STATUS_STATE;
    }
    x->store = store;

    store_status.result = MOVIE_STORE_STATE;
    store_status.native_error = 0;
    store_result = movie_store_info(store, &info, &store_status);
    if (store_result != MOVIE_STORE_OK) {
        LOG("[movie] native store header/metadata failed: result %d native_error %d\n",
            (int)store_result, store_status.native_error);
        return source_fail_locked(
            slot, store_result == MOVIE_STORE_LOCAL_FORMAT ? MOVIE_STATUS_FORMAT : MOVIE_STATUS_STATE);
    }
    if ((info.flags & MOVIE_STORE_HAS_VIDEO) == 0u || (info.flags & MOVIE_STORE_HAS_AUDIO) == 0u ||
        info.video_count == 0u || info.audio_count == 0u) {
        LOG("[movie] native store does not contain both real tracks (flags %08x video %u audio %u); "
            "format unsupported 0x%x\n", info.flags, info.video_count, info.audio_count,
            MOVIE_STATUS_FORMAT);
        return source_fail_locked(slot, MOVIE_STATUS_FORMAT);
    }

    // Per-track duration is the real max(PTS + duration) over that track's
    // records.  The clip duration is kept separately and is not forced onto
    // every track.
    counts[0] = info.video_count;
    counts[1] = info.audio_count;
    for (t = 0; t < 2u; t++) {
        bool any = false;
        int64_t max_end = 0;
        uint32_t i;
        for (i = 0; i < counts[t]; i++) {
            MovieStorePacket packet;
            MovieStoreStatus packet_status;
            MovieStoreResult packet_result;
            int64_t end;
            packet_status.result = MOVIE_STORE_STATE;
            packet_status.native_error = 0;
            packet_result = movie_store_get_packet(store, t, i, &packet, &packet_status);
            if (packet_result != MOVIE_STORE_OK) {
                LOG("[movie] track %u duration scan failed at record %u: result %d native %d\n", t, i,
                    (int)packet_result, packet_status.native_error);
                return source_fail_locked(
                    slot, packet_result == MOVIE_STORE_LOCAL_FORMAT ? MOVIE_STATUS_FORMAT
                                                                   : MOVIE_STATUS_STATE);
            }
            end = packet_end_us(&packet);
            if (!any || end > max_end) max_end = end;
            any = true;
        }
        x->track_duration_us[t] = max_end;
        x->track_duration_valid[t] = any ? 1u : 0u;
    }

    x->info = info;
    x->source_set = 1u;
    x->both_tracks = 1u;
    for (t = 0; t < 2u; t++) {
        memset(&x->track[t], 0, sizeof x->track[t]);
        x->track[t].present = 1u;
        x->track[t].selected = 1u;
        x->track[t].cursor = 0u;
    }
    LOG("[movie] source ready: %s, clip %lld us, video %u records max-end %lld us, audio %u records "
        "max-end %lld us; first video+audio selected, first sample is available lazily\n", directory,
        (long long)info.clip_duration_us, info.video_count, (long long)x->track_duration_us[0],
        info.audio_count, (long long)x->track_duration_us[1]);
    return MOVIE_STATUS_OK;
}

// ---- the 17 exact HLE_FUNC names ---------------------------------------------------------------
HLE_FUNC("_ZN5movie11SetCoreMaskEy", movie_set_core_mask) {
    uint64_t given = ARG64(0);
    uint64_t stored;
    bool first;

    pthread_mutex_lock(&g_movie_lock);
    first = !g_core_mask_seen;
    g_core_mask_seen = true;
    g_core_mask = given;
    stored = g_core_mask;
    pthread_mutex_unlock(&g_movie_lock);
    if (first)
        LOG("[movie] SetCoreMask stored 0x%016llx; this provider starts no movie thread and pins no "
            "core\n", (unsigned long long)stored);
}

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
        LOG("[movie] SetAllocator stored callbacks %08x %08x %08x user %08x; they are guest addresses, "
            "not VitaUIDs, and this provider does not invoke them\n", stored[0], stored[1], stored[2],
            stored[3]);
}

HLE_FUNC("_ZN5movie6BufferC1Ev", movie_buffer_ctor) {
    uint32_t object = ARG(0);
    uint32_t i;

    if (object == 0u) {
        if (spend(&g_spam_hits, 8u)) LOG("[movie] Buffer::Buffer got this=0; no object to initialize\n");
        RET(0);
        return;
    }
    pthread_mutex_lock(&g_movie_lock);
    object_reuse_locked(object);
    // The proven public Buffer layout is 0x24 bytes.  The default constructor
    // zeroes exactly those words; it allocates no guest memory.
    for (i = 0; i < 9u; i++) ST32(object + i * 4u, 0u);
    pthread_mutex_unlock(&g_movie_lock);
    RET(object);
}

HLE_FUNC("_ZN5movie6BufferD1Ev", movie_buffer_dtor) {
    uint32_t object = ARG(0);

    // The data pointer is caller-owned.  This provider never allocated it and
    // therefore never frees it.
    if (object != 0u) {
        pthread_mutex_lock(&g_movie_lock);
        close_pending_for_object_locked(object);
        pthread_mutex_unlock(&g_movie_lock);
    }
    RET(object);
}

HLE_FUNC("_ZN5movie6Buffer18SetDataAndCapacityEPvj", movie_buffer_set_data) {
    uint32_t object = ARG(0);
    uint32_t data = ARG(1);
    uint32_t capacity = ARG(2);

    if (object == 0u) {
        if (spend(&g_spam_hits, 8u))
            LOG("[movie] Buffer::SetDataAndCapacity got this=0; nothing recorded\n");
        return;
    }
    ST32(object + 0x20u, data);
    ST32(object + 0x14u, capacity);
    ST8(object + 0x10u, 0u);  // owns-data stays false: the guest data remains caller-owned
}

HLE_FUNC("_ZN5movie6Buffer8SetRangeEii", movie_buffer_set_range) {
    uint32_t object = ARG(0);
    uint32_t offset = ARG(1);
    uint32_t size = ARG(2);

    if (object == 0u) {
        if (spend(&g_spam_hits, 8u)) LOG("[movie] Buffer::SetRange got this=0; nothing recorded\n");
        return;
    }
    // Original 0x348590 is a plain 64-bit pair store; the caller's range is
    // public object state and Read performs the real capacity check.
    ST32(object + 0u, offset);
    ST32(object + 4u, size);
}

HLE_FUNC("_ZNK5movie6Buffer4SizeEv", movie_buffer_size) {
    uint32_t object = ARG(0);
    RET(object != 0u ? LD32(object + 4u) : 0u);
}

HLE_FUNC("_ZNK5movie6Buffer6OffsetEv", movie_buffer_offset) {
    uint32_t object = ARG(0);
    RET(object != 0u ? LD32(object + 0u) : 0u);
}

HLE_FUNC("_ZN5movie9MediaDataC1Ev", movie_media_ctor) {
    uint32_t object = ARG(0);
    MovieSlot *slot;

    if (object == 0u) {
        if (spend(&g_spam_hits, 8u)) LOG("[movie] MediaData::MediaData got this=0; no object formed\n");
        RET(0);
        return;
    }
    pthread_mutex_lock(&g_movie_lock);
    if (!page_init_locked()) {
        pthread_mutex_unlock(&g_movie_lock);
        FATAL("movie: MediaData::MediaData cannot form a legal object: the fixed data page failed\n");
    }
    object_reuse_locked(object);
    slot = alloc_slot_locked(MOVIE_SLOT_MEDIA, object);
    if (slot == NULL) {
        pthread_mutex_unlock(&g_movie_lock);
        FATAL("movie: MediaData::MediaData has no free native-context slot (%u total)\n",
              (unsigned)MOVIE_SLOTS);
    }
    memset(&slot->u.media, 0, sizeof slot->u.media);
    slot->u.media.desc_addr = page_desc_addr(slot_index(slot));
    ST32(object + 0u, slot->u.media.desc_addr);
    pthread_mutex_unlock(&g_movie_lock);
    RET(object);
}

HLE_FUNC("_ZN5movie9MediaDataD1Ev", movie_media_dtor) {
    uint32_t object = ARG(0);
    MovieSlot *slot;

    pthread_mutex_lock(&g_movie_lock);
    close_pending_for_object_locked(object);
    slot = object != 0u ? find_slot_locked(MOVIE_SLOT_MEDIA, object) : NULL;
    if (slot != NULL) {
        if (LD32(object + 0u) == slot->u.media.desc_addr) ST32(object + 0u, 0u);
        memset(slot, 0, sizeof *slot);
    }
    pthread_mutex_unlock(&g_movie_lock);
    RET(object);
}

HLE_FUNC("_ZN5movie9MediaData5ClearEv", movie_media_clear) {
    uint32_t object = ARG(0);
    MovieMediaState *media;

    pthread_mutex_lock(&g_movie_lock);
    media = media_get_locked(object);
    if (media != NULL) {
        media->snapshot_valid = 0u;
        media->video = 0u;
        media->mime_addr = 0u;
        media->width = 0u;
        media->height = 0u;
        media->sample_rate = 0u;
        media->channels = 0u;
        media->duration_valid = 0u;
        media->duration_us = 0;
    } else if (spend(&g_spam_hits, 8u)) {
        LOG("[movie] MediaData::Clear on %08x: no registered MediaData context; nothing cleared\n",
            object);
    }
    pthread_mutex_unlock(&g_movie_lock);
}

// FindInt32 is a real bool: 1 only for a value actually present with the right
// type, 0 for a missing key/type or an unusable out pointer.  A missing value is
// never written as a fabricated zero and reported as found.
HLE_FUNC("_ZNK5movie9MediaData9FindInt32EPKcPi", movie_media_find_int32) {
    char key[MOVIE_KEY_BUF];
    uint32_t object = ARG(0);
    uint32_t out = ARG(2);
    bool have_key;
    uint32_t found = 0u;
    MovieMediaState *media;

    key[0] = '\0';
    have_key = read_guest_cstr(ARG(1), key, (uint32_t)sizeof key);
    pthread_mutex_lock(&g_movie_lock);
    media = media_get_locked(object);
    if (have_key && media != NULL && media->snapshot_valid && out != 0u) {
        if (media->video && strcmp(key, "width") == 0) {
            ST32(out, media->width);
            found = 1u;
        } else if (media->video && strcmp(key, "height") == 0) {
            ST32(out, media->height);
            found = 1u;
        } else if (!media->video && strcmp(key, "sample-rate") == 0) {
            ST32(out, media->sample_rate);
            found = 1u;
        } else if (!media->video && strcmp(key, "channel-count") == 0) {
            ST32(out, media->channels);
            found = 1u;
        }
    }
    pthread_mutex_unlock(&g_movie_lock);
    if (!found && spend(&g_spam_hits, 16u))
        LOG("[movie] MediaData::FindInt32(\"%.48s\"): missing or wrong type; no out value written\n",
            have_key ? key : "(unreadable)");
    RET(found);
}

HLE_FUNC("_ZNK5movie9MediaData9FindInt64EPKcPx", movie_media_find_int64) {
    char key[MOVIE_KEY_BUF];
    uint32_t object = ARG(0);
    uint32_t out = ARG(2);
    bool have_key;
    uint32_t found = 0u;
    MovieMediaState *media;

    key[0] = '\0';
    have_key = read_guest_cstr(ARG(1), key, (uint32_t)sizeof key);
    pthread_mutex_lock(&g_movie_lock);
    media = media_get_locked(object);
    if (have_key && media != NULL && media->snapshot_valid && out != 0u &&
        media->duration_valid && strcmp(key, "durationUs") == 0) {
        ST64(out, media->duration_us);
        found = 1u;
    }
    pthread_mutex_unlock(&g_movie_lock);
    if (!found && spend(&g_spam_hits, 16u))
        LOG("[movie] MediaData::FindInt64(\"%.48s\"): missing or wrong type; no out value written\n",
            have_key ? key : "(unreadable)");
    RET(found);
}

HLE_FUNC("_ZNK5movie9MediaData10FindStringEPKcPS2_", movie_media_find_string) {
    char key[MOVIE_KEY_BUF];
    uint32_t object = ARG(0);
    uint32_t out = ARG(2);
    bool have_key;
    uint32_t found = 0u;
    MovieMediaState *media;

    key[0] = '\0';
    have_key = read_guest_cstr(ARG(1), key, (uint32_t)sizeof key);
    pthread_mutex_lock(&g_movie_lock);
    media = media_get_locked(object);
    if (have_key && media != NULL && media->snapshot_valid && out != 0u &&
        strcmp(key, "mime") == 0 && media->mime_addr != 0u) {
        ST32(out, media->mime_addr);
        found = 1u;
    }
    pthread_mutex_unlock(&g_movie_lock);
    if (!found && spend(&g_spam_hits, 16u))
        LOG("[movie] MediaData::FindString(\"%.48s\"): missing or wrong type; no out value written\n",
            have_key ? key : "(unreadable)");
    RET(found);
}

// No rect is parsed or invented, so this is always false.  The x/y out
// pointers are r2/r3 and width/height are STK0/STK1; r4/r5 are not addresses
// and are not touched here.
HLE_FUNC("_ZNK5movie9MediaData8FindRectEPKcPiS3_S3_S3_", movie_media_find_rect) {
    if (spend(&g_spam_hits, 8u))
        LOG("[movie] MediaData::FindRect: no crop rectangle exists in the native snapshot; false, no "
            "out write\n");
    RET(0);
}

HLE_FUNC("_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeE",
         movie_decoder_ctor) {
    uint32_t object = ARG(0);
    uint32_t type = ARG(1);
    uint32_t format = ARG(2);
    uint32_t mode = ARG(3);
    MovieSlot *slot;

    if (object == 0u) {
        if (spend(&g_spam_hits, 8u)) LOG("[movie] Decoder::Decoder got this=0; no object formed\n");
        RET(0);
        return;
    }
    pthread_mutex_lock(&g_movie_lock);
    object_reuse_locked(object);
    slot = alloc_slot_locked(MOVIE_SLOT_DECODER, object);
    if (slot == NULL) {
        pthread_mutex_unlock(&g_movie_lock);
        FATAL("movie: Decoder::Decoder has no free native-context slot (%u total)\n",
              (unsigned)MOVIE_SLOTS);
    }
    slot->u.decoder.type = type;
    slot->u.decoder.format = format;
    slot->u.decoder.mode = mode;
    pthread_mutex_unlock(&g_movie_lock);
    if (spend(&g_life_hits, 8u))
        LOG("[movie] Decoder %08x records constructor registers %u/%u/%u; decoding remains unimplemented "
            "in this task (no frame, timestamp or vtable is fabricated)\n", object, type, format, mode);
    RET(object);
}

HLE_FUNC("_ZN5movie9ExtractorC1ENS_13ContainerTypeENS_9CacheSizeE", movie_extractor_ctor) {
    uint32_t object = ARG(0);
    uint32_t container = ARG(1);
    uint32_t cache = ARG(2);
    MovieSlot *slot;

    if (object == 0u) {
        if (spend(&g_spam_hits, 8u)) LOG("[movie] Extractor::Extractor got this=0; no object formed\n");
        RET(0);
        return;
    }
    pthread_mutex_lock(&g_movie_lock);
    if (!page_init_locked()) {
        pthread_mutex_unlock(&g_movie_lock);
        FATAL("movie: Extractor::Extractor cannot form a legal object: the fixed data page failed\n");
    }
    object_reuse_locked(object);
    ST32(object + 0u, MOVIE_VTABLE_ADDR);
    ST32(object + 4u, 0u);
    // The 8-byte guest object is already constructed in both branches.  The
    // native record therefore exists even for a ContainerType outside the
    // original 1..4 range: the original deleting destructor must be able to
    // retire it, while +4 and desc_addr stay 0 and no source is ever opened.
    slot = alloc_slot_locked(MOVIE_SLOT_EXTRACTOR, object);
    if (slot == NULL) {
        pthread_mutex_unlock(&g_movie_lock);
        FATAL("movie: Extractor::Extractor has no free native-context slot (%u total)\n",
              (unsigned)MOVIE_SLOTS);
    }
    memset(&slot->u.extractor, 0, sizeof slot->u.extractor);
    slot->u.extractor.container = container;
    slot->u.extractor.cache_size = cache;
    if (container < 1u || container > 4u) {
        pthread_mutex_unlock(&g_movie_lock);
        if (spend(&g_life_hits, 8u))
            LOG("[movie] Extractor %08x has ContainerType %u outside the original 1..4 range; native "
                "record registered for its destructor, +4=0, desc_addr=0, every method returns 0x%x\n",
                object, container, MOVIE_STATUS_STATE);
        RET(object);
        return;
    }
    slot->u.extractor.desc_addr = page_desc_addr(slot_index(slot));
    ST32(object + 4u, slot->u.extractor.desc_addr);
    pthread_mutex_unlock(&g_movie_lock);
    if (spend(&g_life_hits, 8u))
        LOG("[movie] Extractor %08x constructed (container %u cache %u); vtable/descriptor are ready but "
            "no source is open\n", object, container, cache);
    RET(object);
}

// ---- Extractor vtable slots 0..15 ---------------------------------------------------------------
// D1 (deleting=false) only retires the native context.  Original D0 first destroys its inner
// object(s), then tail-branches to the PLT entry at 0x34ec04, whose relocation target is the
// imported _ZdlPv: a real global guest delete, not a movie allocator callback.  D0 therefore runs
// the same native cleanup and, only after g_movie_lock is released, calls that guest delete on the
// real guest object.  It never host-frees or unmaps guest memory, never invokes the recorded
// allocator, and never holds the movie mutex across guest code.  A NULL/unregistered object is not
// fabricated into a free; a failed native close keeps the PENDING owner and aborts before any free.
static void extractor_destroy(Cpu *c, bool deleting) {
    uint32_t object = ARG(0);
    MovieSlot *slot;
    bool retired = false;
    bool registered = false;
    bool pending_failed = false;
    uint32_t i;

    pthread_mutex_lock(&g_movie_lock);
    if (object != 0u) {
        for (i = 0; i < MOVIE_SLOTS; i++) {
            if (g_slots[i].object == object &&
                (g_slots[i].kind == MOVIE_SLOT_EXTRACTOR ||
                 g_slots[i].kind == MOVIE_SLOT_PENDING_EXTRACTOR))
                registered = true;
        }
    }
    close_pending_for_object_locked(object);
    slot = object != 0u ? find_slot_locked(MOVIE_SLOT_EXTRACTOR, object) : NULL;
    if (slot != NULL) {
        registered = true;
        retired = release_extractor_locked(slot);
        if (!retired)
            LOG("[movie] Extractor %08x destructor could not close its real MovieStore; pending owner "
                "retained, not overwritten\n", object);
    }
    if (object != 0u) {
        for (i = 0; i < MOVIE_SLOTS; i++)
            if (g_slots[i].object == object && g_slots[i].kind == MOVIE_SLOT_PENDING_EXTRACTOR)
                pending_failed = true;
    }
    pthread_mutex_unlock(&g_movie_lock);

    if (retired && spend(&g_life_hits, 8u)) LOG("[movie] Extractor %08x retired\n", object);
    if (!deleting) {
        RET(object);
        return;
    }
    if (registered && pending_failed)
        FATAL("movie: Extractor %08x deleting destructor: native cleanup failed; the PENDING owner and "
              "the guest object stay unfreed\n", object);
    if (!registered) {
        if (spend(&g_life_hits, 8u))
            LOG("[movie] Extractor deleting destructor on %08x: no registered native Extractor record; "
                "no global delete is fabricated\n", object);
        RET(object);
        return;
    }
    uint32_t del = loader_find_symbol("_ZdlPv");
    if (del == 0u)
        FATAL("movie: Extractor %08x deleting destructor: _ZdlPv is not provided by any loaded module; "
              "no free is fabricated\n", object);
    if (spend(&g_life_hits, 8u))
        LOG("[movie] Extractor %08x deleting destructor: native cleanup complete; calling the real global "
            "guest delete _ZdlPv at %08x (0x34ec04 tail provenance), not the movie allocator callback\n",
            object, del);
    Cpu saved = *c;
    c->r[0] = object;
    guest_call(c, del);
    *c = saved;
    RET(object);
}

static void movie_ex_slot_0(Cpu *c) { extractor_destroy(c, false); }
static void movie_ex_slot_1(Cpu *c) { extractor_destroy(c, true); }

static void movie_ex_slot_2(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t path = ARG(1);
    uint32_t status;
    MovieSlot *slot = NULL;
    MovieExtractorState *x;

    pthread_mutex_lock(&g_movie_lock);
    x = extractor_get_locked(object, &slot);
    status = x == NULL ? MOVIE_STATUS_STATE : source_open_locked(slot, path, 0u, "path");
    pthread_mutex_unlock(&g_movie_lock);
    RET(status);
}

static void movie_ex_slot_3(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t status;
    MovieExtractorState *x;

    pthread_mutex_lock(&g_movie_lock);
    x = extractor_get_locked(object, NULL);
    if (x == NULL || x->source_set || x->store != NULL) {
        status = MOVIE_STATUS_STATE;
    } else {
        status = MOVIE_STATUS_FORMAT;
        if (spend(&g_spam_hits, 8u))
            LOG("[movie] Extractor %08x memory SetDataSource(void const*,int) is explicitly unsupported "
                "(1006); no bytes are sampled\n", object);
    }
    pthread_mutex_unlock(&g_movie_lock);
    RET(status);
}

static void movie_ex_slot_4(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t out = ARG(1);
    uint32_t status;
    MovieExtractorState *x;

    pthread_mutex_lock(&g_movie_lock);
    x = extractor_get_locked(object, NULL);
    if (x == NULL || out == 0u) {
        status = MOVIE_STATUS_STATE;
    } else {
        ST32(out, x->source_set ? 2u : 0u);
        status = MOVIE_STATUS_OK;
    }
    pthread_mutex_unlock(&g_movie_lock);
    RET(status);
}

static void movie_ex_slot_5(Cpu *c) {
    uint32_t object = ARG(0);
    int32_t track = (int32_t)ARG(1);
    uint32_t media_object = ARG(2);
    uint32_t status;
    MovieExtractorState *x;
    MovieMediaState *media;

    pthread_mutex_lock(&g_movie_lock);
    x = extractor_get_locked(object, NULL);
    if (x == NULL || !x->source_set || track < 0 || track > 1) {
        status = MOVIE_STATUS_STATE;
    } else {
        media = media_get_locked(media_object);
        if (media == NULL) {
            status = MOVIE_STATUS_STATE;
        } else {
            media_fill_locked(media, x, (uint32_t)track);
            status = MOVIE_STATUS_OK;
        }
    }
    pthread_mutex_unlock(&g_movie_lock);
    RET(status);
}

static void movie_ex_slot_6(Cpu *c) {
    uint32_t object = ARG(0);
    int32_t track = (int32_t)ARG(1);
    uint32_t status;
    MovieExtractorState *x;

    pthread_mutex_lock(&g_movie_lock);
    x = extractor_get_locked(object, NULL);
    if (x == NULL || !x->source_set || track < 0 || track > 1) {
        status = MOVIE_STATUS_STATE;
    } else {
        x->track[(uint32_t)track].selected = 1u;
        status = MOVIE_STATUS_OK;
    }
    pthread_mutex_unlock(&g_movie_lock);
    RET(status);
}

static void movie_ex_slot_7(Cpu *c) {
    uint32_t object = ARG(0);
    int32_t track = (int32_t)ARG(1);
    uint32_t status;
    MovieExtractorState *x;

    pthread_mutex_lock(&g_movie_lock);
    x = extractor_get_locked(object, NULL);
    if (x == NULL || !x->source_set || track < 0 || track > 1) {
        status = MOVIE_STATUS_STATE;
    } else {
        MovieTrack *tr = &x->track[(uint32_t)track];
        tr->selected = 0u;
        drop_head_locked(tr);
        status = MOVIE_STATUS_OK;
    }
    pthread_mutex_unlock(&g_movie_lock);
    RET(status);
}

static void movie_ex_slot_8(Cpu *c) {
    uint32_t object = ARG(0);
    int64_t target = (int64_t)ARG64(2);
    uint32_t status;
    MovieExtractorState *x;
    uint32_t current_track;
    uint32_t targets[2] = {0u, 0u};
    uint8_t have_target[2] = {0u, 0u};
    bool selected = false;
    bool next;
    uint32_t t;

    pthread_mutex_lock(&g_movie_lock);
    x = extractor_get_locked(object, NULL);
    if (x == NULL) {
        status = MOVIE_STATUS_STATE;
    } else {
        status = current_sample_locked(x, &current_track);
        if (target < 0) {
            // The original timeUs<0 branch does no seek, no clamp and no reset.
            // It returns the current peek result unchanged, including EOF 2000
            // and a real read error 5007.
        } else if (!x->source_set || x->store == NULL) {
            // Keep the original no-source (2000) / missing-store (1000) result.
        } else {
            for (t = 0; t < 2u; t++)
                if (x->track[t].selected) selected = true;
            if (!selected) {
                // No selected track is the original 2000, not an EOF to seek.
            } else {
                // current_sample_locked has just latched a real current PTS, or
                // the last real PTS survives a 2000/5007.  Only when no real
                // sample time has ever been selected is the deterministic port
                // recovery the previous real sync point; time 0 is never
                // invented and this makes no bit-equivalence claim.
                bool have_current = status == MOVIE_STATUS_OK;
                next = x->have_last_sample_time && x->last_sample_time_us < target;
                for (t = 0; t < 2u; t++) {
                    drop_head_locked(&x->track[t]);
                    x->track[t].error = 0u;
                    x->track[t].exhausted = 0u;
                }
                status = MOVIE_STATUS_OK;
                for (t = 0; t < 2u; t++) {
                    if (!x->track[t].selected) continue;
                    status = seek_target_locked(x, t, target, next, &targets[t]);
                    if (status != MOVIE_STATUS_OK) break;
                    have_target[t] = 1u;
                }
                if (status == MOVIE_STATUS_OK) {
                    for (t = 0; t < 2u; t++) {
                        if (!have_target[t]) continue;
                        x->track[t].cursor = targets[t];
                        x->track[t].head_valid = 0u;
                        memset(&x->track[t].packet, 0, sizeof x->track[t].packet);
                    }
                    if (spend(&g_seek_hits, 8u)) {
                        if (x->have_last_sample_time)
                            LOG("[movie] seek to %lld us from %s real %lld us: %s sync; heads released, "
                                "track errors cleared\n", (long long)target,
                                have_current ? "current" : "latched",
                                (long long)x->last_sample_time_us, next ? "next" : "previous");
                        else
                            LOG("[movie] seek to %lld us with no real sample time ever selected: "
                                "deterministic previous-sync recovery; heads released, track errors "
                                "cleared\n", (long long)target);
                    }
                }
            }
        }
    }
    pthread_mutex_unlock(&g_movie_lock);
    RET(status);
}

static void movie_ex_slot_9(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t out = ARG(1);
    uint32_t status;
    uint32_t track;
    MovieExtractorState *x;

    pthread_mutex_lock(&g_movie_lock);
    x = extractor_get_locked(object, NULL);
    if (x == NULL || out == 0u) {
        status = MOVIE_STATUS_STATE;
    } else {
        status = current_sample_locked(x, &track);
        if (status == MOVIE_STATUS_OK) ST32(out, track);
    }
    pthread_mutex_unlock(&g_movie_lock);
    RET(status);
}

static void movie_ex_slot_10(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t buffer = ARG(1);
    uint32_t status;
    uint32_t track;
    uint32_t capacity;
    uint32_t offset;
    uint32_t data;
    uint32_t size;
    MovieExtractorState *x;
    mhgu_aot_result write_result;

    pthread_mutex_lock(&g_movie_lock);
    x = extractor_get_locked(object, NULL);
    if (x == NULL || buffer == 0u) {
        status = MOVIE_STATUS_STATE;
    } else {
        status = current_sample_locked(x, &track);
        if (status == MOVIE_STATUS_OK) {
            size = x->track[track].bytes;
            capacity = LD32(buffer + 0x14u);
            offset = LD32(buffer + 0u);
            data = LD32(buffer + 0x20u);
            // The logical range must fit the caller-visible capacity, not
            // just the guest mapping: offset+size outside it is refused before
            // any byte or range field changes (the 64-bit address span check
            // below stays separate and is never truncated).
            if (offset > capacity || size > capacity - offset) {
                if (spend(&g_io_hits, 8u))
                    LOG("[movie] Read offset %u + size %u exceeds Buffer capacity %u; 0x%x and the "
                        "Buffer range/data are unchanged (no truncation)\n", offset, size, capacity,
                        MOVIE_STATUS_STATE);
                status = MOVIE_STATUS_STATE;
            } else if (size != 0u && data == 0u) {
                status = MOVIE_STATUS_STATE;
            } else if (size == 0u) {
                ST32(buffer + 0u, 0u);
                ST32(buffer + 4u, 0u);
                status = MOVIE_STATUS_OK;
            } else {
                // Supported native store packets are raw H.264 Annex-B video and
                // raw AAC audio.  The original NuExtractor's extra 4-byte flag
                // word is outside this capability: it is not fabricated here
                // and this is not claimed to be full codec Read equivalence.
                // The real packet bytes go to data+offset and SetRange(0,size)
                // happens only after the whole copy succeeds.
                uint64_t destination = (uint64_t)data + (uint64_t)offset;
                if (destination + (uint64_t)size > 0x100000000ull) {
                    status = MOVIE_STATUS_STATE;
                } else {
                    write_result = mhgu_aot_write((uint32_t)destination, size, x->track[track].data);
                    if (write_result.status != MHGU_AOT_OK ||
                        write_result.bytes_completed != size) {
                        if (spend(&g_io_hits, 8u))
                            LOG("[movie] Read guest write failed at %08llx size %u: status %d copied %u; "
                                "Buffer range is unchanged\n",
                                (unsigned long long)destination, size, (int)write_result.status,
                                write_result.bytes_completed);
                        status = MOVIE_STATUS_STATE;
                    } else {
                        ST32(buffer + 0u, 0u);
                        ST32(buffer + 4u, size);
                        status = MOVIE_STATUS_OK;
                    }
                }
            }
        }
    }
    pthread_mutex_unlock(&g_movie_lock);
    RET(status);
}

static void movie_ex_slot_11(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t status;
    uint32_t track;
    MovieExtractorState *x;

    pthread_mutex_lock(&g_movie_lock);
    x = extractor_get_locked(object, NULL);
    if (x == NULL) {
        status = MOVIE_STATUS_STATE;
    } else {
        status = current_sample_locked(x, &track);
        if (status == MOVIE_STATUS_OK) {
            MovieTrack *tr = &x->track[track];
            drop_head_locked(tr);
            if (tr->cursor != UINT32_MAX) {
                tr->cursor++;
            } else {
                tr->exhausted = 1u;
            }
            status = MOVIE_STATUS_OK;
        }
    }
    pthread_mutex_unlock(&g_movie_lock);
    RET(status);
}

static void movie_ex_slot_12(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t out = ARG(1);
    uint32_t status;
    uint32_t track;
    MovieExtractorState *x;

    pthread_mutex_lock(&g_movie_lock);
    x = extractor_get_locked(object, NULL);
    if (x == NULL || out == 0u) {
        status = MOVIE_STATUS_STATE;
    } else {
        status = current_sample_locked(x, &track);
        if (status == MOVIE_STATUS_OK) ST64(out, x->track[track].packet.pts_us);
    }
    pthread_mutex_unlock(&g_movie_lock);
    RET(status);
}

static void movie_ex_slot_13(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t status;

    pthread_mutex_lock(&g_movie_lock);
    // Original GetSampleMeta is a real no-op once the inner context exists:
    // 0, no MediaData write, no fabricated metadata.
    status = extractor_get_locked(object, NULL) != NULL ? MOVIE_STATUS_OK : MOVIE_STATUS_STATE;
    pthread_mutex_unlock(&g_movie_lock);
    RET(status);
}

static void movie_ex_slot_14(Cpu *c) {
    uint32_t object = ARG(0);
    MovieExtractorState *x;

    pthread_mutex_lock(&g_movie_lock);
    x = extractor_get_locked(object, NULL);
    if (x != NULL && spend(&g_seek_hits, 8u))
        LOG("[movie] GetBufferedRange on a local native file source has no cached-source flags; 0x%x, "
            "no out parameters written\n", MOVIE_STATUS_STATE);
    pthread_mutex_unlock(&g_movie_lock);
    RET(MOVIE_STATUS_STATE);
}

static void movie_ex_slot_15(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t reader = ARG(1);
    uint32_t path = ARG(2);
    uint32_t status;
    MovieSlot *slot = NULL;
    MovieExtractorState *x;

    pthread_mutex_lock(&g_movie_lock);
    x = extractor_get_locked(object, &slot);
    status = x == NULL ? MOVIE_STATUS_STATE
                       : source_open_locked(slot, path, reader, "reader-path");
    pthread_mutex_unlock(&g_movie_lock);
    RET(status);
}
