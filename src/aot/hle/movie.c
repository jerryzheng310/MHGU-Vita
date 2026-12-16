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
//     Advance frees the current head and increments its cursor.
//   * Decoder is the real polling AAC path: a second 19-slot vtable in the same
//     fixed page, 19 real hle_register tags, an audio/mp4a-latm MediaData check
//     (48000 Hz, 2 ch, verified ASC), the real NativeAac AAC-LC ADTS decoder,
//     and real guest input/PCM buffers obtained through the game's own _Znwj
//     and released only through its matched _ZdlPv.  Those two guest calls run
//     with the full Cpu saved/restored and outside g_movie_lock; no host
//     pointer is ever turned into a guest pointer.  No MP4, RomFS, GXM, VPU or
//     AvPlayer path is involved; the AVC decode path is the separate
//     MovieVideo/NativeAvc connection described below.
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
// DECODER STATUS (the original public wrappers' proven fallbacks, plus real
// NativeAac results; all hexadecimal)
//   0x100b invalid decoder index/Buffer argument, including a caller Buffer
//         with no base, too small a capacity or an unwritable object/data span;
//         the input borrow getter still refuses to overwrite an owned Buffer
//   0x100c Configure on an object with no live decoder context
//   0x100e no output buffer is ready yet
//   0x1011 the one input slot has already been acquired
//   0x2002 Start has no configured/opened decoder
//   0x2003 Stop has no usable decoder context
//   0x4000 DecoderType outside the original constructor-supported range 1..5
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
// DECODER BOUNDARY (polling AAC plus the accepted AVC video path)
//   The constructor writes the real Decoder vtable address point and its own
//   descriptor, and records the three register values.  It does not allocate a
//   source, does not open a codec and is not ready.  This stage accepts exactly
//   two original constructor combinations: AVC (type 1, output format 4, mode
//   1) and AAC (type 4, output format 1, mode 1).  Every other combination is
//   an explicit 0x1006, not a guessed path.
//   AAC Configure validates the real audio MediaData snapshot (audio/mp4a-latm,
//   48000 Hz, 2 ch, ASC LC / frequency index 3 / channel config 2) and only
//   then opens NativeAac; the existing decode/PCM algorithm is unchanged.
//   AVC Configure snapshots the encoded video MediaData (960x540 metadata plus
//   the source directory copied by value from the catalog-backed Extractor),
//   opens its own MovieVideo context on that local directory, verifies the real
//   MovieVideoInfo 960x540/max-AU facts, and allocates one guest _Znwj(maxAU)
//   input buffer and one host AU scratch buffer.  It never opens a guest path
//   or ROMFS and never shares Extractor/MovieStore ownership.
//   Start enables the one input slot.  SendInputBufferForDecode copies the real
//   raw AAC payload, adds a 7-byte MPEG-4 ADTS no-CRC transport header derived
//   from the verified ASC (not the original file's header bytes), and calls
//   native_aac_decode_adts.  For AVC it reads the complete guest AU span into
//   the host scratch and submits the original signed PTS and exact source
//   (pts,size) pair to MovieVideo; only a real OK clears the input lease, and
//   AGAIN leaves both the lease and the source record untouched.  AcquireOutput
//   returns one of four HLE logical video slots holding the complete leased
//   MovieVideoFrame; GetOutputBuffer copies the real NV12 Y/UV rectangles into
//   the caller's Buffer destination and ReleaseOutput releases the native
//   lease.  The AAC PCM path keeps its guest output lease until
//   ReleaseOutputBufferIndex(0).
//   RegisterClientEvents accepts the original 16-byte DecoderEvents structure
//   (four guest EventType* values) and delivers input/output/format/error
//   notifications through the real nn::os SignalEvent/ClearEvent guest symbols;
//   the pointers are copied, never treated as kernel handles, and every guest
//   call runs with the full Cpu saved/restored outside g_movie_lock while the
//   decoder instance is pinned by a monotonic generation cookie and a bounded
//   notifying count.  This is real event delivery for the original callers, not
//   a generic asynchronous decoder/renderer.
//   SendInputBufferForDecode accepts exactly flags 0 (a real AU) and flags 4
//   with size 0 (the original explicit EOS marker); flags 2 and every other
//   value remain unsupported FORMAT.  AVC EOS calls the real MovieVideo EndInput
//   step and only a real Stop with produced == 0 marks it drained; the zero-size
//   flags-4 output record is published only after every real tail frame has
//   been acquired/released and the provider reports eos_ready.  AAC has no
//   public drain: its marker is published after every real PCM output lease is
//   released, with no fabricated silence.  Stop/Reset clear EOS/format state and
//   the four guest events; the event pointers themselves survive for a later
//   Configure.  Video Flush, seek/codec-config, flags 2, a GXM renderer, CG-to-
//   menu claim and video reordering remain explicitly unsupported.
//
// The exact 17 imports answered by HLE_FUNC below are unchanged in name:
//   SetCoreMask, SetAllocator, Buffer {ctor,dtor,SetDataAndCapacity,SetRange,
//   Size,Offset}, Decoder ctor, Extractor ctor, MediaData {ctor,dtor,Clear,
//   FindInt32,FindInt64,FindString,FindRect}.
// The 19 Decoder vtable slots are registered with hle_register only; they are
// not HLE_FUNC imports and no external original code is added.
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "aot_memory.h"
#include "os_mem.h"
#include "../../platform/vita/movie_catalog.h"
#include "../../platform/vita/movie_store.h"
#include "../../platform/vita/native_aac.h"
#include "../../platform/vita/movie_video.h"

#define MOVIE_SLOTS 32u

#define MOVIE_STATUS_OK 0u
#define MOVIE_STATUS_STATE 0x1000u
#define MOVIE_STATUS_SEEK_EOS 0x1002u
#define MOVIE_STATUS_FORMAT 0x1006u
#define MOVIE_STATUS_NO_SAMPLE 0x2000u
#define MOVIE_STATUS_READ_ERROR 0x5007u
#define MOVIE_STATUS_INVALID 0x100bu
#define MOVIE_STATUS_DECODER_NULL_IMPL 0x100cu
#define MOVIE_STATUS_OUTPUT_NOT_READY 0x100eu
#define MOVIE_STATUS_INPUT_EMPTY 0x1011u
#define MOVIE_STATUS_START 0x2002u
#define MOVIE_STATUS_STOP 0x2003u
#define MOVIE_STATUS_DECODER_TYPE 0x4000u

// The original flags-4 end-of-input record.  Only exact 0 and exact 4 are
// accepted; the value is a wire flag, not a bit that can be ORed into a codec
// configuration request.
#define MOVIE_EOS 4u
#define MOVIE_EVENT_STRUCT_BYTES 16u
#define MOVIE_EVENT_READABLE_BYTES 8u
// Concurrent pinned Signal/Clear deliveries are allowed for the game's real
// guest threads; reaching this hard bound is a failClosed FATAL, not a silent
// dropped notification.
#define MOVIE_NOTIFY_MAX 64u
#define MOVIE_EVENT_INPUT_BIT (1u << 0)
#define MOVIE_EVENT_OUTPUT_BIT (1u << 1)
#define MOVIE_EVENT_FORMAT_BIT (1u << 2)
#define MOVIE_EVENT_ERROR_BIT (1u << 3)
#define MOVIE_EVENT_ALL_BITS 0xfu
#define MOVIE_SIGNAL_EVENT_SYMBOL "_ZN2nn2os11SignalEventEPNS0_9EventTypeE"
#define MOVIE_CLEAR_EVENT_SYMBOL "_ZN2nn2os10ClearEventEPNS0_9EventTypeE"

// Real video output shape.  These mirror native_avc.h's accepted stream and the
// normalized tight NV12 this HLE caller sees; they are not a claim about other
// SPS shapes or a soft-rendered/color-converted frame.
#define MOVIE_VIDEO_SLOTS 4u
#define MOVIE_VIDEO_Y_BYTES (NATIVE_AVC_VISIBLE_WIDTH * NATIVE_AVC_VISIBLE_HEIGHT)
#define MOVIE_VIDEO_UV_BYTES (NATIVE_AVC_VISIBLE_WIDTH * (NATIVE_AVC_VISIBLE_HEIGHT / 2u))
#define MOVIE_VIDEO_FORMAT_BYTES (MOVIE_VIDEO_Y_BYTES + MOVIE_VIDEO_UV_BYTES)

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
_Static_assert(MOVIE_STATUS_INVALID == 0x100bu, "decoder invalid must be 0x100b");
_Static_assert(MOVIE_STATUS_DECODER_NULL_IMPL == 0x100cu, "decoder null impl must be 0x100c");
_Static_assert(MOVIE_STATUS_OUTPUT_NOT_READY == 0x100eu, "decoder no output must be 0x100e");
_Static_assert(MOVIE_STATUS_INPUT_EMPTY == 0x1011u, "decoder input empty must be 0x1011");
_Static_assert(MOVIE_STATUS_START == 0x2002u, "decoder start fallback must be 0x2002");
_Static_assert(MOVIE_STATUS_STOP == 0x2003u, "decoder stop fallback must be 0x2003");
_Static_assert(MOVIE_STATUS_DECODER_TYPE == 0x4000u, "decoder type range must be 0x4000");
_Static_assert(MOVIE_EOS == 4u, "movie EOS wire flag must be exactly 4");
_Static_assert(MOVIE_EVENT_STRUCT_BYTES == 4u * sizeof(uint32_t),
               "DecoderEvents is four 32-bit EventType pointers");
_Static_assert(MOVIE_EVENT_ALL_BITS == 0xfu, "four registered event bits");
_Static_assert(MOVIE_VIDEO_SLOTS == NATIVE_AVC_OUT_SLOTS,
               "HLE video logical slots must match the provider lease table");

// The parent-approved real device media root.  The C API requires an explicit
// root; this is the only root this caller ever hands to movie_catalog_open.
#define MOVIE_MEDIA_ROOT "ux0:/data/mhxx/data/native/media"

// The one real data page.  The address, size and type are fixed by the parent
// review; failure is fatal rather than a move to another address.
#define MOVIE_PAGE_BASE 0x04000000u
#define MOVIE_PAGE_SIZE 0x1000u
#define MOVIE_PAGE_TYPE 4u
#define MOVIE_VTABLE_ADDR (MOVIE_PAGE_BASE + 8u)  // skip offset-to-top and RTTI
#define MOVIE_DEC_VTABLE_HEADER 0x0050u
#define MOVIE_DEC_VTABLE_ADDR (MOVIE_PAGE_BASE + 0x0058u)
#define MOVIE_DEC_SLOTS 19u
#define MOVIE_MIME_VIDEO_OFFSET 0x0100u
#define MOVIE_MIME_AUDIO_OFFSET 0x0110u
#define MOVIE_MIME_PCM_OFFSET 0x0120u
#define MOVIE_MIME_RAW_VIDEO_OFFSET 0x0130u
#define MOVIE_MIME_VIDEO_ADDR (MOVIE_PAGE_BASE + MOVIE_MIME_VIDEO_OFFSET)
#define MOVIE_MIME_AUDIO_ADDR (MOVIE_PAGE_BASE + MOVIE_MIME_AUDIO_OFFSET)
#define MOVIE_MIME_PCM_ADDR (MOVIE_PAGE_BASE + MOVIE_MIME_PCM_OFFSET)
#define MOVIE_MIME_RAW_VIDEO_ADDR (MOVIE_PAGE_BASE + MOVIE_MIME_RAW_VIDEO_OFFSET)
#define MOVIE_DESC_OFFSET 0x0200u
#define MOVIE_DESC_STRIDE 16u
#define MOVIE_DESC_MAGIC 0x4D445356u  // "MDSV" in the byte order used here
#define MOVIE_DESC_VERSION 1u

// The Extractor table stays at 0x8..0x48.  The independent Decoder table has
// its own offset-to-top/RTTI header at 0x50, an address point at 0x58, and 19
// tags ending at 0xa4.  MIME strings and descriptors live after both tables.
_Static_assert(MOVIE_VTABLE_ADDR + 16u * 4u <= MOVIE_PAGE_BASE + MOVIE_DEC_VTABLE_HEADER,
               "Extractor vtable must end before the Decoder header");
_Static_assert(MOVIE_DEC_VTABLE_ADDR + MOVIE_DEC_SLOTS * 4u <= MOVIE_MIME_VIDEO_ADDR,
               "Decoder vtable must end before the MIME strings");
_Static_assert(MOVIE_MIME_VIDEO_OFFSET + 16u <= MOVIE_MIME_AUDIO_OFFSET,
               "video/audio MIME strings must not overlap");
_Static_assert(MOVIE_MIME_AUDIO_OFFSET + 16u <= MOVIE_MIME_PCM_OFFSET,
               "audio/PCM MIME strings must not overlap");
_Static_assert(MOVIE_MIME_PCM_OFFSET + 16u <= MOVIE_MIME_RAW_VIDEO_OFFSET,
               "PCM/raw-video MIME strings must not overlap");
_Static_assert(MOVIE_MIME_RAW_VIDEO_OFFSET + 16u <= MOVIE_DESC_OFFSET,
               "raw-video MIME must end before descriptors");
_Static_assert(MOVIE_DESC_OFFSET + MOVIE_SLOTS * MOVIE_DESC_STRIDE <= MOVIE_PAGE_SIZE,
               "descriptors must fit the fixed page");

#define MOVIE_KEY_BUF 64u
#define MOVIE_PATH_BUF 256u

typedef enum {
    MOVIE_SLOT_FREE = 0,
    MOVIE_SLOT_MEDIA,
    MOVIE_SLOT_DECODER,
    MOVIE_SLOT_EXTRACTOR,
    MOVIE_SLOT_PENDING_EXTRACTOR,  // close failed; the real MovieStore owner is kept
    MOVIE_SLOT_PENDING_DECODER     // cleanup failed; NativeAac/guest buffers are kept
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
    // Source identity by value only: the local directory built by the catalog
    // for this successful SetDataSource.  It is not a shared timeline, refcount
    // graph or guest pointer and is invalidated on fail/reuse.
    char source_dir[MOVIE_CATALOG_PATH_MAX];
    uint8_t source_dir_valid;
} MovieExtractorState;

typedef struct {
    uint32_t desc_addr;
    uint32_t mime_addr;
    uint32_t width;
    uint32_t height;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t asc_value;   // actual MovieStoreInfo.aac_asc_value (little-endian bytes)
    uint32_t asc_bytes;   // actual MovieStoreInfo.aac_asc_bytes
    int64_t duration_us;
    uint8_t snapshot_valid;
    uint8_t video;
    uint8_t duration_valid;
    uint8_t asc_valid;
    // Encoded video MediaData carries the source identity copied from the
    // Extractor; a decoded/raw output MediaData never does.  decoded_video is
    // set only by the normalized tight-NV12 output fill.
    uint8_t decoded_video;
    uint32_t crop_width;
    uint32_t crop_height;
    uint32_t y_stride;
    uint32_t uv_stride;
    uint32_t y_offset;
    uint32_t uv_offset;
    char source_dir[MOVIE_CATALOG_PATH_MAX];
    uint8_t source_dir_valid;
} MovieMediaState;

typedef enum {
    MOVIE_DECODER_EMPTY = 0,  // constructed, no NativeAac and no guest buffers
    MOVIE_DECODER_CONFIGURED, // NativeAac open succeeded; not started
    MOVIE_DECODER_STARTED,    // queue/decode is legal
    MOVIE_DECODER_PENDING     // a failed native cleanup owner is still visible
} MovieDecoderLife;

typedef struct {
    uint8_t acquired;
    MovieVideoFrame frame;  // complete real lease; rank/pts/native token
} MovieVideoOut;

typedef struct {
    uint32_t desc_addr;
    uint32_t type;
    uint32_t format;
    uint32_t mode;
    uint32_t events[4];        // copied DecoderEvents +0/+4/+8/+12 EventType* values
    uint32_t event_signal_fn;  // real nn::os::SignalEvent guest symbol
    uint32_t event_clear_fn;   // real nn::os::ClearEvent guest symbol
    uint64_t cookie;           // monotonic instance generation; 0 is never issued
    uint32_t notifying;        // bounded pinned out-of-lock Signal/Clear calls
    // Monotonic per-event Signal revision, advanced under g_movie_lock when a
    // delivery is prepared.  A Clear snapshots the same revision so an older
    // Clear that lands after a newer Signal can re-signal instead of losing it.
    uint64_t event_revision[4];
    uint8_t events_set;        // at least one real EventType pointer is registered
    uint8_t stopped;           // Stop/Reset accepted: no new event signal
    uint8_t eos_registered;    // explicit size-0 exact-flags-4 EOS accepted
    uint8_t eos_marker_ready;  // protocol EOS record may be acquired
    uint8_t eos_marker_announced;
    uint8_t eos_marker_published;
    uint8_t format_delivered;  // first real frame/PCM format event was sent
    uint8_t video_drained;     // real MovieVideo EndInput Stop produced 0
    uint32_t video_drain_error;  // mapped later-drain failure; 0 means none
    int64_t eos_pts;           // caller's original signed flags-4 PTS
    uint32_t media_object;  // the real MediaData used for this configuration
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t asc_value;
    uint32_t asc_bytes;
    int32_t last_native_error;  // raw SDK rc only; never a movie/local status
    NativeAac *aac;
    MovieVideo *video;      // independent MovieVideo owner for the AVC path
    MovieVideoInfo video_info;
    uint8_t *host_au;       // one host scratch for reading the guest AU
    uint32_t host_au_cap;
    uint32_t input_capacity;  // real MovieVideoInfo.max_au_bytes
    uint32_t input_guest;   // real guest _Znwj(1536 or maxAU), owned here
    uint32_t output_guest;  // real guest _Znwj(8192) for AAC only; 0 for video
    uint32_t input_acquired;
    uint32_t output_ready;
    uint32_t output_announced;
    uint32_t output_bytes;
    int64_t output_pts;
    uint32_t configuring;
    MovieVideoOut video_out[MOVIE_VIDEO_SLOTS];  // HLE logical slots 0..3
    MovieDecoderLife lifecycle;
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
static uint64_t g_decoder_cookie;  // monotonic Decoder generation; never wraps

static bool spend(uint32_t *counter, uint32_t cap) { return (*counter)++ < cap; }

static bool decoder_has_resources(const MovieDecoderState *decoder) {
    uint32_t i;

    if (decoder->aac != NULL || decoder->video != NULL || decoder->host_au != NULL ||
        decoder->input_guest != 0u || decoder->output_guest != 0u || decoder->configuring != 0u ||
        decoder->notifying != 0u)
        return true;
    for (i = 0u; i < MOVIE_VIDEO_SLOTS; i++)
        if (decoder->video_out[i].acquired) return true;
    return false;
}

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

// The independent 19-slot Decoder vtable.  Each tag is a real hle_register
// address; none is ARM code and none is a NULL handler.
static void movie_dec_slot_0(Cpu *c);
static void movie_dec_slot_1(Cpu *c);
static void movie_dec_slot_2(Cpu *c);
static void movie_dec_slot_3(Cpu *c);
static void movie_dec_slot_4(Cpu *c);
static void movie_dec_slot_5(Cpu *c);
static void movie_dec_slot_6(Cpu *c);
static void movie_dec_slot_7(Cpu *c);
static void movie_dec_slot_8(Cpu *c);
static void movie_dec_slot_9(Cpu *c);
static void movie_dec_slot_10(Cpu *c);
static void movie_dec_slot_11(Cpu *c);
static void movie_dec_slot_12(Cpu *c);
static void movie_dec_slot_13(Cpu *c);
static void movie_dec_slot_14(Cpu *c);
static void movie_dec_slot_15(Cpu *c);
static void movie_dec_slot_16(Cpu *c);
static void movie_dec_slot_17(Cpu *c);
static void movie_dec_slot_18(Cpu *c);

static const char *const g_dec_slot_names[19] = {
    "_ZN5movie7DecoderD1Ev",
    "_ZN5movie7DecoderD0Ev",
    "_ZN5movie7Decoder9ConfigureEPNS_9MediaDataE",
    "_ZN5movie7Decoder20RegisterClientEventsEPNS_13DecoderEventsE",
    "_ZN5movie7Decoder15GetOutputFormatEPNS_9MediaDataE",
    "_ZN5movie7Decoder5StartEv",
    "_ZN5movie7Decoder4StopEv",
    "_ZN5movie7Decoder5ResetEv",
    "_ZN5movie7Decoder5FlushEv",
    "_ZN5movie7Decoder23AcquireInputBufferIndexEPiS1_",
    "_ZN5movie7Decoder14GetInputBufferEiPNS_6BufferE",
    "_ZN5movie7Decoder24SendInputBufferForDecodeEiiixj",
    "_ZN5movie7Decoder24AcquireOutputBufferIndexEPiPxPjS1_",
    "_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferE",
    "_ZN5movie7Decoder19GetOutputBufferSizeEPiS1_",
    "_ZN5movie7Decoder24ReleaseOutputBufferIndexEi",
    "_ZN5movie7Decoder12GetLastErrorEv",
    "_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferEPNS_9MediaDataE",
    "_ZN5movie7Decoder21GetOutputBufferFormatEiPNS_9MediaDataE",
};
static const HostFn g_dec_slot_fns[19] = {
    movie_dec_slot_0,  movie_dec_slot_1,  movie_dec_slot_2,  movie_dec_slot_3,
    movie_dec_slot_4,  movie_dec_slot_5,  movie_dec_slot_6,  movie_dec_slot_7,
    movie_dec_slot_8,  movie_dec_slot_9,  movie_dec_slot_10, movie_dec_slot_11,
    movie_dec_slot_12, movie_dec_slot_13, movie_dec_slot_14, movie_dec_slot_15,
    movie_dec_slot_16, movie_dec_slot_17, movie_dec_slot_18,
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

    // Extractor vtable image: offset-to-top = 0, RTTI = 0, then the 16 tags.
    ST32(MOVIE_PAGE_BASE, 0u);
    ST32(MOVIE_PAGE_BASE + 4u, 0u);
    for (i = 0; i < 16u; i++) {
        uint32_t tag = hle_register(g_ex_slot_names[i], g_ex_slot_fns[i]);
        ST32(MOVIE_VTABLE_ADDR + i * 4u, tag);
    }

    // Independent Decoder vtable: header at 0x50, address point at 0x58.
    ST32(MOVIE_PAGE_BASE + MOVIE_DEC_VTABLE_HEADER, 0u);
    ST32(MOVIE_PAGE_BASE + MOVIE_DEC_VTABLE_HEADER + 4u, 0u);
    for (i = 0; i < MOVIE_DEC_SLOTS; i++) {
        uint32_t tag = hle_register(g_dec_slot_names[i], g_dec_slot_fns[i]);
        ST32(MOVIE_DEC_VTABLE_ADDR + i * 4u, tag);
    }

    page_write_string(MOVIE_MIME_VIDEO_ADDR, "video/avc");
    page_write_string(MOVIE_MIME_AUDIO_ADDR, "audio/mp4a-latm");
    page_write_string(MOVIE_MIME_PCM_ADDR, "audio/raw");
    page_write_string(MOVIE_MIME_RAW_VIDEO_ADDR, "video/raw");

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
    LOG("[movie] mapped real data page %08x size %x type %u, 16 Extractor + 19 Decoder registered "
        "vtable tags, MIME strings and 32 descriptors; guest R is software metadata\n", MOVIE_PAGE_BASE,
        MOVIE_PAGE_SIZE, MOVIE_PAGE_TYPE);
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
        x->source_dir[0] = '\0';
        x->source_dir_valid = 0u;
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

// The game recycled a guest object address without a destructor.  MediaData has
// no native owner; an old Extractor is closed honestly.  A Decoder that still
// owns NativeAac or real guest buffers is moved to a visible PENDING record
// instead of being overwritten, so a later destructor can retry the cleanup.
static void object_reuse_locked(uint32_t object) {
    uint32_t i;
    for (i = 0; i < MOVIE_SLOTS; i++) {
        MovieSlot *slot = &g_slots[i];
        if (slot->kind == MOVIE_SLOT_FREE || slot->object != object) continue;
        switch (slot->kind) {
        case MOVIE_SLOT_MEDIA:
            memset(slot, 0, sizeof *slot);
            break;
        case MOVIE_SLOT_DECODER:
            if (slot->u.decoder.configuring != 0u || slot->u.decoder.notifying != 0u)
                FATAL("movie: object %08x reused while a Decoder Configure/Stop/notification is "
                      "live; no slot or event target is overwritten\n", object);
            if (decoder_has_resources(&slot->u.decoder)) {
                slot->kind = MOVIE_SLOT_PENDING_DECODER;
                LOG("[movie] object %08x reused while its Decoder still owns native/guest resources; "
                    "moved to PENDING_DECODER, not overwritten\n", object);
            } else {
                memset(slot, 0, sizeof *slot);
            }
            break;
        case MOVIE_SLOT_EXTRACTOR:
            (void)release_extractor_locked(slot);
            break;
        case MOVIE_SLOT_PENDING_EXTRACTOR:
        case MOVIE_SLOT_PENDING_DECODER:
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

// ---- Decoder polling AAC path ------------------------------------------------------------------
// The decoder's native state is a host typed side table.  The guest object has
// only +0 vtable and +4 descriptor, exactly like Extractor.  Input/PCM buffers
// are real guest allocations; the host never stores a native pointer in guest
// state and never forms a guest pointer from a host allocation.

static bool decoder_guest_span(uint32_t guest, uint32_t size, uint32_t need, const char *what) {
    mhgu_aot_region_info info;
    mhgu_aot_result result;

    if (size == 0u) return true;
    if (guest == 0u || (uint64_t)guest + (uint64_t)size > MHGU_AOT_GUEST_LIMIT) {
        LOG("[movie] Decoder %s: guest span %08x+%u leaves the 32-bit guest space\n", what, guest,
            size);
        return false;
    }
    // A contiguous NV12 destination can straddle independently backed
    // pool views. The copy bridge splits at these same boundaries. Validate
    // every view before starting Y. Only destinations may request backing.
    const uint64_t end = (uint64_t)guest + size;
    for (uint64_t at = guest; at < end; ) {
        result = (need & MHGU_AOT_PERM_W)
                   ? mhgu_aot_prepare_view((uint32_t)at, &info)
                   : mhgu_aot_query((uint32_t)at, &info);
        if (result.status != MHGU_AOT_OK) {
            LOG("[movie] Decoder %s: %08x within %08x+%u is unmapped (status %d)\n",
                what, (uint32_t)at, guest, size, (int)result.status);
            return false;
        }
        uint64_t next = (uint64_t)info.guest + info.size;
        if (info.guest > at || next <= at || next > MHGU_AOT_GUEST_LIMIT ||
            (info.perm & need) != need) {
            LOG("[movie] Decoder %s: invalid view %08x+%x at %08x, permissions %x need %x\n",
                what, info.guest, info.size, (uint32_t)at, info.perm, need);
            return false;
        }
        at = next;
    }
    return true;
}

static uint32_t decoder_guest_alloc(Cpu *c, uint32_t bytes, const char *what) {
    uint32_t function = loader_find_symbol("_Znwj");
    Cpu saved;
    uint32_t guest;

    if (function == 0u) {
        LOG("[movie] Decoder %s: the real guest _Znwj is not provided by any loaded module; no host "
            "allocation is substituted\n", what);
        return 0u;
    }
    saved = *c;
    c->r[0] = bytes;
    guest_call(c, function);
    guest = c->r[0];
    *c = saved;
    if (guest == 0u) {
        LOG("[movie] Decoder %s: the real guest _Znwj(%u) returned NULL\n", what, bytes);
        return 0u;
    }
    if (!decoder_guest_span(guest, bytes, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W, what)) {
        LOG("[movie] Decoder %s: _Znwj returned %08x but the full %u-byte span is not guest RW; "
            "the pointer is not used\n", what, guest, bytes);
        return 0u;
    }
    LOG("[movie] Decoder %s: real guest _Znwj(%u) -> %08x (native context owns it)\n", what, bytes,
        guest);
    return guest;
}

static bool decoder_guest_free(Cpu *c, uint32_t *guest, const char *what) {
    uint32_t function;
    Cpu saved;

    if (*guest == 0u) return true;
    function = loader_find_symbol("_ZdlPv");
    if (function == 0u) {
        LOG("[movie] Decoder %s: the matched real guest _ZdlPv is unavailable; %08x is retained\n",
            what, *guest);
        return false;
    }
    saved = *c;
    c->r[0] = *guest;
    guest_call(c, function);
    *c = saved;
    LOG("[movie] Decoder %s: real guest _ZdlPv(%08x)\n", what, *guest);
    *guest = 0u;
    return true;
}

// Small-chunk guest-to-guest copy used only by the PCM GetOutputBuffer path.
// Both complete spans were validated before this call; a partial copy is a
// failure and the caller Buffer range is not changed.
static bool decoder_guest_copy(uint32_t dst, uint32_t src, uint32_t bytes, const char *what) {
    uint8_t chunk[512];
    uint32_t done = 0u;

    while (done < bytes) {
        uint32_t n = bytes - done;
        mhgu_aot_result copy;
        if (n > (uint32_t)sizeof chunk) n = (uint32_t)sizeof chunk;
        copy = mhgu_aot_read(src + done, n, chunk);
        if (copy.status != MHGU_AOT_OK || copy.bytes_completed != n) {
            LOG("[movie] Decoder %s: guest read %08x+%u failed: status %d copied %u\n", what,
                src + done, n, (int)copy.status, copy.bytes_completed);
            return false;
        }
        copy = mhgu_aot_write(dst + done, n, chunk);
        if (copy.status != MHGU_AOT_OK || copy.bytes_completed != n) {
            LOG("[movie] Decoder %s: guest write %08x+%u failed: status %d copied %u\n", what,
                dst + done, n, (int)copy.status, copy.bytes_completed);
            return false;
        }
        done += n;
    }
    return true;
}

static bool decoder_save_native_error(MovieDecoderState *decoder, const NativeAacStatus *status) {
    int error = status->native_error;
    if (error == 0) error = status->cleanup_error;
    if (error != 0) decoder->last_native_error = error;
    return error != 0;
}

// Only a real non-zero SDK/store/cleanup rc is kept.  Local format/range/state
// outcomes never synthesize a native code.
static bool decoder_save_movie_error(MovieDecoderState *decoder, const MovieVideoStatus *status) {
    int error = status->native.native_error;
    if (error == 0) error = status->store.native_error;
    if (error == 0) error = status->cleanup_error;
    if (error != 0) decoder->last_native_error = error;
    return error != 0;
}

static uint32_t decoder_movie_code(MovieVideoResult result) {
    switch (result) {
    case MOVIE_VIDEO_OK:
        return MOVIE_STATUS_OK;
    case MOVIE_VIDEO_FORMAT:
    case MOVIE_VIDEO_UNSUPPORTED:
        return MOVIE_STATUS_FORMAT;
    case MOVIE_VIDEO_RANGE:
        return MOVIE_STATUS_INVALID;
    case MOVIE_VIDEO_AGAIN:
        return MOVIE_STATUS_OUTPUT_NOT_READY;
    case MOVIE_VIDEO_ALLOC:
    case MOVIE_VIDEO_STATE:
    case MOVIE_VIDEO_STORE:
    case MOVIE_VIDEO_NATIVE:
        break;
    }
    return MOVIE_STATUS_STATE;
}

// Event 3 is only for a real native/store/internal codec failure; a caller
// format/range/state request is not promoted into an SDK rc or a codec event.
static bool decoder_movie_status_error(const MovieVideoStatus *status) {
    if (status->native.native_error != 0 || status->store.native_error != 0 ||
        status->cleanup_error != 0)
        return true;
    if (status->result == MOVIE_VIDEO_NATIVE || status->result == MOVIE_VIDEO_STORE ||
        status->result == MOVIE_VIDEO_STATE)
        return true;
    return status->result == MOVIE_VIDEO_FORMAT &&
           status->stage == MOVIE_VIDEO_STAGE_END_INPUT_RECORD;
}

static bool decoder_aac_status_error(const NativeAacStatus *status, NativeAacResult result) {
    return result == NATIVE_AAC_NATIVE_ERROR || status->native_error != 0 ||
           status->cleanup_error != 0;
}

// Release every real owner this record holds: the four external video leases
// first (including a frame the caller never passed to GetOutputBuffer), then
// the MovieVideo context (its internal queued leases are its own close work),
// then the host AU scratch, then NativeAac and the real guest buffers.  Any
// failure keeps the actual pointer/frame/guest and stops before the next step,
// so a stopped/pending/destroy path never drops or double-releases an owner.
static bool decoder_cleanup(Cpu *c, MovieDecoderState *decoder) {
    bool ok = true;
    uint32_t i;

    if (decoder->video != NULL) {
        for (i = 0u; i < MOVIE_VIDEO_SLOTS; i++) {
            MovieVideoStatus status;
            MovieVideoResult result;
            if (!decoder->video_out[i].acquired) continue;
            memset(&status, 0, sizeof status);
            result = movie_video_release(decoder->video, &decoder->video_out[i].frame, &status);
            if (result == MOVIE_VIDEO_OK) {
                decoder->video_out[i].acquired = 0u;
                memset(&decoder->video_out[i].frame, 0, sizeof decoder->video_out[i].frame);
            } else {
                decoder_save_movie_error(decoder, &status);
                ok = false;
                LOG("[movie] Decoder video release slot %u failed: result %d; the real lease/frame is "
                    "retained and no context is closed\n", i, (int)result);
                break;
            }
        }
        if (ok) {
            MovieVideo *video = decoder->video;
            MovieVideoStatus status;
            MovieVideoResult result;
            memset(&status, 0, sizeof status);
            result = movie_video_close(&video, &status);
            if (result == MOVIE_VIDEO_OK && video == NULL) {
                decoder->video = NULL;
            } else {
                decoder->video = video;
                decoder_save_movie_error(decoder, &status);
                ok = false;
                LOG("[movie] Decoder movie_video_close failed: result %d; the real context/queued "
                    "leases are retained\n", (int)result);
            }
        } else if (decoder->host_au != NULL || decoder->input_guest != 0u) {
            LOG("[movie] Decoder video cleanup failed; the real host AU/guest input are retained\n");
        }
    }
    if (ok && decoder->host_au != NULL) {
        free(decoder->host_au);
        decoder->host_au = NULL;
        decoder->host_au_cap = 0u;
        decoder->input_capacity = 0u;
    }
    if (ok && decoder->aac != NULL) {
        NativeAac *aac = decoder->aac;
        NativeAacStatus status;
        NativeAacResult result;
        memset(&status, 0, sizeof status);
        result = native_aac_close(&aac, &status);
        if (result == NATIVE_AAC_OK && aac == NULL) {
            decoder->aac = NULL;
        } else {
            decoder->aac = aac;
            decoder_save_native_error(decoder, &status);
            ok = false;
            LOG("[movie] Decoder native_aac_close failed: result %d native_error %d cleanup_error %d; "
                "the owner is kept for a later retry\n", (int)result, status.native_error,
                status.cleanup_error);
        }
    }
    if (ok) {
        if (!decoder_guest_free(c, &decoder->input_guest, "input")) ok = false;
        if (!decoder_guest_free(c, &decoder->output_guest, "PCM output")) ok = false;
    } else if (decoder->input_guest != 0u || decoder->output_guest != 0u) {
        LOG("[movie] Decoder native cleanup failed; the real guest input/PCM buffers are retained\n");
    }
    return ok;
}

static void decoder_keep_pending(uint32_t object, const MovieDecoderState *decoder) {
    MovieSlot *slot;

    pthread_mutex_lock(&g_movie_lock);
    slot = alloc_slot_locked(MOVIE_SLOT_PENDING_DECODER, object);
    if (slot == NULL) {
        pthread_mutex_unlock(&g_movie_lock);
        FATAL("movie: Decoder %08x cleanup failed and no PENDING_DECODER slot is free; the native "
              "owner cannot be dropped\n", object);
    }
    slot->u.decoder = *decoder;
    pthread_mutex_unlock(&g_movie_lock);
    LOG("[movie] Decoder %08x kept a visible PENDING_DECODER owner (aac %p video %p guest %08x/%08x "
        "host AU %p); a later destructor retries it\n", object, (void *)decoder->aac,
        (void *)decoder->video, decoder->input_guest, decoder->output_guest,
        (void *)decoder->host_au);
}

// The host side of a Decoder object.  The guest's +0 vtable and +4 descriptor
// are both checked; a stale/forged value is not a decoder context.
static MovieDecoderState *decoder_get_locked(uint32_t object, MovieSlot **out_slot) {
    MovieSlot *slot;
    uint32_t desc;

    if (object == 0u) return NULL;
    slot = find_slot_locked(MOVIE_SLOT_DECODER, object);
    if (slot == NULL) return NULL;
    if (LD32(object + 0u) != MOVIE_DEC_VTABLE_ADDR) return NULL;
    desc = LD32(object + 4u);
    if (desc != slot->u.decoder.desc_addr) return NULL;
    if (!desc_valid(desc, slot_index(slot))) return NULL;
    if (out_slot != NULL) *out_slot = slot;
    return &slot->u.decoder;
}

// One stack-owned delivery prepared while the producer still holds g_movie_lock.
// The notifying pin is taken before that lock is released, so Stop/Reset/
// Configure/reuse/destruction cannot detach the instance cookie or replace/free
// a registered EventType under a plan that is about to call it.  Every signal
// bit advances its monotonic revision in the same critical section that made
// the mask; a clear plan captures the post-signal value so an older Clear can
// repair a newer Signal that landed first.  No usable pointer means no pin and
// no guest call.  The notifying bound and a 64-bit revision exhaustion are
// failClosed FATALs, never silent dropped notifications.
typedef struct {
    bool active;
    uint32_t object;
    uint64_t cookie;
    uint32_t signal_mask;
    uint32_t clear_mask;
    uint64_t clear_revision[4];
    uint32_t signal_ptr[4];
    uint32_t clear_ptr[4];
    uint32_t signal_fn;
    uint32_t clear_fn;
} MovieEventDelivery;

static bool decoder_event_prepare_locked(uint32_t object, uint64_t cookie,
                                         uint32_t signal_mask, uint32_t clear_mask,
                                         bool allow_stopped, MovieEventDelivery *plan) {
    MovieDecoderState *decoder;
    uint32_t i;
    bool pin = false;

    memset(plan, 0, sizeof *plan);
    if (signal_mask == 0u && clear_mask == 0u) return false;
    decoder = decoder_get_locked(object, NULL);
    if (decoder == NULL || decoder->cookie != cookie || decoder->events_set == 0u) return false;
    if (!allow_stopped &&
        (decoder->lifecycle != MOVIE_DECODER_STARTED || decoder->configuring != 0u ||
         decoder->stopped != 0u))
        return false;
    plan->signal_fn = decoder->event_signal_fn;
    plan->clear_fn = decoder->event_clear_fn;
    for (i = 0u; i < 4u; i++) {
        uint32_t bit = 1u << i;
        if ((signal_mask & bit) != 0u && plan->signal_fn != 0u && decoder->events[i] != 0u &&
            decoder_guest_span(decoder->events[i], MOVIE_EVENT_READABLE_BYTES, MHGU_AOT_PERM_R,
                               "event signal")) {
            plan->signal_ptr[i] = decoder->events[i];
            if (decoder->event_revision[i] == UINT64_MAX) {
                uint32_t count = decoder->notifying;
                pthread_mutex_unlock(&g_movie_lock);
                FATAL("movie: Decoder %08x event %u signal revision is exhausted (notifying %u); "
                      "refusing to wrap or silently drop a prepared notification\n", object, i,
                      count);
            }
            decoder->event_revision[i]++;
        }
        if ((clear_mask & bit) != 0u && plan->clear_fn != 0u && decoder->events[i] != 0u &&
            decoder_guest_span(decoder->events[i], MOVIE_EVENT_READABLE_BYTES, MHGU_AOT_PERM_R,
                               "event clear"))
            plan->clear_ptr[i] = decoder->events[i];
        plan->clear_revision[i] = decoder->event_revision[i];
        if (plan->signal_ptr[i] != 0u || plan->clear_ptr[i] != 0u) pin = true;
    }
    if (!pin) {
        memset(plan, 0, sizeof *plan);
        return false;
    }
    if (decoder->notifying >= MOVIE_NOTIFY_MAX) {
        uint32_t count = decoder->notifying;
        pthread_mutex_unlock(&g_movie_lock);
        FATAL("movie: Decoder %08x notification count %u reached the hard bound; refusing to "
              "silently drop event mask %x/%x\n", object, count, signal_mask, clear_mask);
    }
    decoder->notifying++;
    plan->object = object;
    plan->cookie = cookie;
    plan->signal_mask = signal_mask;
    plan->clear_mask = clear_mask;
    plan->active = true;
    return true;
}

// Run one prepared delivery with g_movie_lock released.  Every real Signal/
// Clear guest call restores the complete Cpu, including the clear-repair call.
// The notifying pin stays held until the repair comparison is complete, so the
// record and its EventType* values cannot be reused or freed.  If a clear bit's
// revision advanced after the plan captured it, a newer Signal may have been
// cleared; re-signal the same pinned event outside the lock.  A harmless extra
// signal is allowed, a lost ready is not.  The final lock only releases this
// plan's own pin; it never overwrites the caller's Cpu context.
static void decoder_event_deliver(Cpu *c, MovieEventDelivery *plan) {
    static const uint32_t order[4] = {0u, 2u, 1u, 3u};
    MovieDecoderState *decoder;
    uint32_t resignal_mask = 0u;
    uint32_t i;

    if (plan == NULL || !plan->active) return;
    for (i = 0u; i < 4u; i++) {
        uint32_t event = order[i];
        if (plan->signal_ptr[event] != 0u) {
            Cpu saved = *c;
            c->r[0] = plan->signal_ptr[event];
            guest_call(c, plan->signal_fn);
            *c = saved;
        }
    }
    for (i = 0u; i < 4u; i++) {
        if (plan->clear_ptr[i] != 0u) {
            Cpu saved = *c;
            c->r[0] = plan->clear_ptr[i];
            guest_call(c, plan->clear_fn);
            *c = saved;
        }
    }
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(plan->object, NULL);
    if (decoder == NULL || decoder->cookie != plan->cookie || decoder->notifying == 0u) {
        pthread_mutex_unlock(&g_movie_lock);
        FATAL("movie: Decoder %08x notification lifetime changed while a pinned Signal/Clear guest "
              "call was live\n", plan->object);
    }
    for (i = 0u; i < 4u; i++)
        if (plan->clear_ptr[i] != 0u && plan->signal_fn != 0u &&
            decoder->event_revision[i] != plan->clear_revision[i])
            resignal_mask |= 1u << i;
    pthread_mutex_unlock(&g_movie_lock);
    if (resignal_mask != 0u) {
        for (i = 0u; i < 4u; i++) {
            if ((resignal_mask & (1u << i)) != 0u) {
                Cpu saved = *c;
                c->r[0] = plan->clear_ptr[i];
                guest_call(c, plan->signal_fn);
                *c = saved;
            }
        }
    }
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(plan->object, NULL);
    if (decoder == NULL || decoder->cookie != plan->cookie || decoder->notifying == 0u) {
        pthread_mutex_unlock(&g_movie_lock);
        FATAL("movie: Decoder %08x notification lifetime changed while a pinned Signal/Clear guest "
              "call was live\n", plan->object);
    }
    decoder->notifying--;
    pthread_mutex_unlock(&g_movie_lock);
    plan->active = false;
}

// Continue the explicit AVC EndInput in bounded steps.  Only a real EndInput
// call can trigger NativeAvc's one Stop/produced check; a normal Send never
// reaches here.  Each produced frame keeps its own display rank, and the
// protocol EOS marker is armed only when the provider says every source rank
// was returned, acquired and released with no queued lease left.
static uint32_t decoder_video_drain_locked(MovieDecoderState *decoder, uint32_t budget,
                                           uint32_t *signal_mask) {
    uint32_t step;

    if (decoder->video == NULL || decoder->eos_registered == 0u) return MOVIE_STATUS_OK;
    if (decoder->video_drain_error != 0u) return decoder->video_drain_error;
    for (step = 0u; step < budget && decoder->video_drained == 0u; step++) {
        MovieVideoStatus status;
        MovieVideoResult result;
        memset(&status, 0, sizeof status);
        result = movie_video_end_input(decoder->video, &status);
        if (decoder_save_movie_error(decoder, &status) || decoder_movie_status_error(&status))
            *signal_mask |= MOVIE_EVENT_ERROR_BIT;
        if (result == MOVIE_VIDEO_OK) {
            if (status.drained) {
                decoder->video_drained = 1u;
            } else {
                if (decoder->format_delivered == 0u) {
                    decoder->format_delivered = 1u;
                    *signal_mask |= MOVIE_EVENT_FORMAT_BIT;
                }
                *signal_mask |= MOVIE_EVENT_OUTPUT_BIT;
            }
            continue;
        }
        if (result == MOVIE_VIDEO_AGAIN) {
            if (!status.input_ended) {
                decoder->video_drain_error = MOVIE_STATUS_STATE;
                *signal_mask |= MOVIE_EVENT_ERROR_BIT;
                return MOVIE_STATUS_STATE;
            }
            break;
        }
        decoder->video_drain_error = decoder_movie_code(result);
        return decoder->video_drain_error;
    }
    if (decoder->video_drained != 0u && decoder->eos_marker_ready == 0u) {
        MovieVideoStatus status;
        MovieVideoResult result;
        int ready = 0;
        memset(&status, 0, sizeof status);
        result = movie_video_eos_ready(decoder->video, &ready, &status);
        if (decoder_save_movie_error(decoder, &status) || decoder_movie_status_error(&status))
            *signal_mask |= MOVIE_EVENT_ERROR_BIT;
        if (result != MOVIE_VIDEO_OK) {
            decoder->video_drain_error = decoder_movie_code(result);
            return decoder->video_drain_error;
        }
        if (ready) {
            decoder->eos_marker_ready = 1u;
            decoder->eos_marker_announced = 0u;
            *signal_mask |= MOVIE_EVENT_OUTPUT_BIT;
        }
    }
    return MOVIE_STATUS_OK;
}

static void media_fill_pcm_locked(MovieMediaState *media, const MovieDecoderState *decoder) {
    media->mime_addr = MOVIE_MIME_PCM_ADDR;
    media->width = 0u;
    media->height = 0u;
    media->sample_rate = decoder->sample_rate != 0u ? decoder->sample_rate
                                                     : NATIVE_AAC_SAMPLING_RATE;
    media->channels = decoder->channels != 0u ? decoder->channels : NATIVE_AAC_CHANNELS;
    // PCM output MediaData carries no AAC ASC; the decoder ASC stays in the
    // decoder record for Configure and ADTS packetization only.
    media->duration_us = 0;
    media->snapshot_valid = 1u;
    media->video = 0u;
    media->duration_valid = 0u;
    // A raw PCM output is not an encoded input: it cannot lend a source identity
    // to another Configure and it carries no decoded-video NV12 layout.
    media->decoded_video = 0u;
    media->crop_width = 0u;
    media->crop_height = 0u;
    media->y_stride = 0u;
    media->uv_stride = 0u;
    media->y_offset = 0u;
    media->uv_offset = 0u;
    media->source_dir[0] = '\0';
    media->source_dir_valid = 0u;
}

// The normalized tight NV12 output MediaData.  It is filled only from the real
// configured MovieVideoInfo; the eight FindInt32 keys below describe that real
// 960x540 frame, not an RGB conversion or a soft-rendered picture.
static void media_fill_video_locked(MovieMediaState *media, const MovieVideoInfo *info) {
    // Decoded NV12 output advertises video/raw; the encoded source MediaData
    // keeps video/avc (see media_fill_locked).
    media->mime_addr = MOVIE_MIME_RAW_VIDEO_ADDR;
    media->width = info->visible_width;
    media->height = info->visible_height;
    media->sample_rate = 0u;
    media->channels = 0u;
    media->asc_value = 0u;
    media->asc_bytes = 0u;
    media->duration_us = 0;
    media->duration_valid = 0u;
    media->asc_valid = 0u;
    media->video = 1u;
    media->decoded_video = 1u;
    media->crop_width = NATIVE_AVC_VISIBLE_WIDTH;
    media->crop_height = NATIVE_AVC_VISIBLE_HEIGHT;
    media->y_stride = NATIVE_AVC_NV12_STRIDE;
    media->uv_stride = NATIVE_AVC_NV12_STRIDE;
    media->y_offset = 0u;
    media->uv_offset = MOVIE_VIDEO_Y_BYTES;
    media->source_dir[0] = '\0';
    media->source_dir_valid = 0u;
    media->snapshot_valid = 1u;
}

// Validate the one real NV12 provider layout and return the visible Y/UV byte
// offsets inside the leased payload.  The coded layout/pitch/data_bytes are
// fixed by NativeAvc; crop is applied only as an even byte offset.
static bool decoder_video_layout(const NativeAvcFrame *frame, uint32_t *y_offset,
                                 uint32_t *uv_offset) {
    uint64_t y;
    uint64_t uv;

    if (frame == NULL || frame->data == NULL) return false;
    if (frame->data_bytes != NATIVE_AVC_NV12_FRAME_BYTES) return false;
    if (frame->frame_width != NATIVE_AVC_CODED_WIDTH ||
        frame->frame_height != NATIVE_AVC_CODED_HEIGHT ||
        frame->frame_pitch != NATIVE_AVC_NV12_STRIDE)
        return false;
    if (frame->visible_width != NATIVE_AVC_VISIBLE_WIDTH ||
        frame->visible_height != NATIVE_AVC_VISIBLE_HEIGHT)
        return false;
    if ((frame->crop_left & 1u) != 0u || (frame->crop_top & 1u) != 0u) return false;
    if ((uint64_t)frame->crop_left + NATIVE_AVC_VISIBLE_WIDTH > frame->frame_pitch) return false;
    if ((uint64_t)frame->crop_top + NATIVE_AVC_VISIBLE_HEIGHT > frame->frame_height) return false;
    y = (uint64_t)frame->crop_top * frame->frame_pitch + frame->crop_left;
    uv = (uint64_t)frame->frame_pitch * frame->frame_height +
         (uint64_t)(frame->crop_top / 2u) * frame->frame_pitch + frame->crop_left;
    if (y + MOVIE_VIDEO_Y_BYTES > frame->data_bytes) return false;
    if (uv + MOVIE_VIDEO_UV_BYTES > frame->data_bytes) return false;
    *y_offset = (uint32_t)y;
    *uv_offset = (uint32_t)uv;
    return true;
}

static uint32_t decoder_configure(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t media_object = ARG(1);
    MovieDecoderState *decoder;
    MovieSlot *slot;
    MovieMediaState *media;
    NativeAac *aac = NULL;
    NativeAacStatus status;
    NativeAacResult result;
    uint32_t input_guest = 0u;
    uint32_t output_guest = 0u;
    uint32_t sample_rate = 0u;
    uint32_t channels = 0u;
    uint32_t asc_value = 0u;
    uint32_t asc_bytes = 0u;
    MovieVideo *video = NULL;
    MovieVideoInfo video_info;
    MovieVideoStatus video_status;
    MovieVideoResult video_result;
    uint8_t *host_au = NULL;
    uint32_t input_capacity = 0u;
    bool video_config = false;
    char directory[MOVIE_CATALOG_PATH_MAX];
    int last_error = 0;
    bool launch = false;
    bool ready = false;
    bool installed = false;
    uint32_t code;

    memset(&status, 0, sizeof status);
    memset(&video_info, 0, sizeof video_info);
    memset(&video_status, 0, sizeof video_status);
    directory[0] = '\0';
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, &slot);
    if (decoder == NULL) {
        code = MOVIE_STATUS_DECODER_NULL_IMPL;
        goto unlock;
    }
    // fn-3420f4 checks the MediaData argument (0x342118) before the type range
    // (0x34212c), so media_object == 0 is INVALID, not 0x4000.
    if (media_object == 0u) {
        code = MOVIE_STATUS_INVALID;
        goto unlock;
    }
    if (decoder->configuring != 0u || decoder->notifying != 0u ||
        decoder->lifecycle != MOVIE_DECODER_EMPTY || decoder_has_resources(decoder)) {
        code = MOVIE_STATUS_STATE;
        goto unlock;
    }
    if (decoder->type < 1u || decoder->type > 5u) {
        code = MOVIE_STATUS_DECODER_TYPE;
        goto unlock;
    }
    media = media_get_locked(media_object);
    if (media == NULL || media->snapshot_valid == 0u) {
        code = MOVIE_STATUS_INVALID;
        goto unlock;
    }
    video_config = decoder->type == 1u && decoder->format == 4u && decoder->mode == 1u;
    if (video_config) {
        // The encoded video snapshot must carry the real 960x540 metadata and a
        // by-value source identity derived from this catalog-backed Extractor.
        if (media->video == 0u || media->decoded_video != 0u ||
            media->mime_addr != MOVIE_MIME_VIDEO_ADDR ||
            media->width != NATIVE_AVC_VISIBLE_WIDTH ||
            media->height != NATIVE_AVC_VISIBLE_HEIGHT ||
            media->source_dir_valid == 0u || media->source_dir[0] == '\0') {
            code = MOVIE_STATUS_FORMAT;
            goto unlock;
        }
        memcpy(directory, media->source_dir, sizeof directory);
    } else if (decoder->type == 4u && decoder->format == 1u && decoder->mode == 1u) {
        if (media->video != 0u || media->mime_addr != MOVIE_MIME_AUDIO_ADDR ||
            media->sample_rate != NATIVE_AAC_SAMPLING_RATE ||
            media->channels != NATIVE_AAC_CHANNELS || media->asc_valid == 0u ||
            media->asc_bytes != 2u) {
            code = MOVIE_STATUS_FORMAT;
            goto unlock;
        }
        {
            uint32_t bits = ((media->asc_value & 0xffu) << 8) | ((media->asc_value >> 8) & 0xffu);
            uint32_t object_type = (bits >> 11) & 0x1fu;
            uint32_t frequency_index = (bits >> 7) & 0x0fu;
            uint32_t channel_config = (bits >> 3) & 0x0fu;
            if (object_type != 2u || frequency_index != 3u || channel_config != 2u) {
                code = MOVIE_STATUS_FORMAT;
                goto unlock;
            }
        }
        sample_rate = media->sample_rate;
        channels = media->channels;
        asc_value = media->asc_value;
        asc_bytes = media->asc_bytes;
    } else {
        code = MOVIE_STATUS_FORMAT;
        goto unlock;
    }
    decoder->configuring = 1u;
    decoder->media_object = media_object;
    launch = true;
    code = MOVIE_STATUS_OK;
unlock:
    pthread_mutex_unlock(&g_movie_lock);
    if (!launch) return code;

    if (video_config) {
        uint32_t released = mhgu_aot_compact_pools();
        LOG("[movie] reclaimed %u bytes from sparse pools before AVC setup\n",
            (unsigned)released);
        video_result = movie_video_open(directory, &video, &video_status);
        if (video_result == MOVIE_VIDEO_OK && video != NULL) {
            MovieVideoInfo opened_info;
            memset(&opened_info, 0, sizeof opened_info);
            video_result = movie_video_info(video, &opened_info, &video_status);
            if (video_result == MOVIE_VIDEO_OK &&
                opened_info.visible_width == NATIVE_AVC_VISIBLE_WIDTH &&
                opened_info.visible_height == NATIVE_AVC_VISIBLE_HEIGHT &&
                opened_info.video_count != 0u &&
                opened_info.max_au_bytes >= NATIVE_AVC_MIN_AU_BYTES &&
                opened_info.max_au_bytes <= NATIVE_AVC_MAX_AU_BYTES) {
                input_capacity = opened_info.max_au_bytes;
                host_au = (uint8_t *)malloc((size_t)input_capacity);
                if (host_au == NULL) {
                    code = MOVIE_STATUS_STATE;
                } else {
                    input_guest = decoder_guest_alloc(c, input_capacity, "video input");
                    if (input_guest == 0u) {
                        code = MOVIE_STATUS_STATE;
                    } else {
                        video_info = opened_info;
                        ready = true;
                        code = MOVIE_STATUS_OK;
                    }
                }
            } else {
                code = video_result == MOVIE_VIDEO_OK ? MOVIE_STATUS_FORMAT
                                                      : decoder_movie_code(video_result);
            }
        } else {
            code = video_result == MOVIE_VIDEO_OK ? MOVIE_STATUS_STATE
                                                  : decoder_movie_code(video_result);
        }
        {
            int mv_error = video_status.native.native_error;
            if (mv_error == 0) mv_error = video_status.store.native_error;
            if (mv_error == 0) mv_error = video_status.cleanup_error;
            if (mv_error != 0) last_error = mv_error;
        }
        if (!ready) {
            // movie_video_open may retain a real *out on a cleanup failure; the
            // exact context must survive into the live PENDING record, never be
            // dropped or reconstructed from a lighter temporary.
            MovieDecoderState leftover;
            memset(&leftover, 0, sizeof leftover);
            leftover.video = video;
            leftover.video_info = video_info;
            leftover.host_au = host_au;
            leftover.host_au_cap = input_capacity;
            leftover.input_capacity = input_capacity;
            leftover.input_guest = input_guest;
            leftover.last_native_error = last_error;
            if (!decoder_cleanup(c, &leftover)) {
                LOG("[movie] Decoder %08x video configure cleanup failed; the remaining real owner "
                    "is retained PENDING\n", object);
            }
            video = leftover.video;
            host_au = leftover.host_au;
            input_capacity = leftover.input_capacity;
            input_guest = leftover.input_guest;
            last_error = leftover.last_native_error;
        }
    } else {
        result = native_aac_open(&aac, &status);
        if (result == NATIVE_AAC_OK && aac != NULL) {
            input_guest = decoder_guest_alloc(c, NATIVE_AAC_MAX_ES_BYTES, "input");
            if (input_guest != 0u)
                output_guest = decoder_guest_alloc(c, NATIVE_AAC_MAX_PCM_BYTES, "PCM output");
            if (input_guest == 0u || output_guest == 0u) {
                MovieDecoderState leftover;
                memset(&leftover, 0, sizeof leftover);
                leftover.aac = aac;
                leftover.input_guest = input_guest;
                leftover.output_guest = output_guest;
                leftover.last_native_error = last_error;
                if (!decoder_cleanup(c, &leftover)) {
                    LOG("[movie] Decoder %08x configure buffer allocation failed and native cleanup "
                        "failed; the remaining owner is retained PENDING\n", object);
                }
                aac = leftover.aac;
                input_guest = leftover.input_guest;
                output_guest = leftover.output_guest;
                last_error = leftover.last_native_error;
                code = MOVIE_STATUS_STATE;
            } else {
                ready = true;
                code = MOVIE_STATUS_OK;
            }
        } else {
            code = (result == NATIVE_AAC_FORMAT || result == NATIVE_AAC_UNSUPPORTED)
                       ? MOVIE_STATUS_FORMAT
                       : MOVIE_STATUS_STATE;
            last_error = status.native_error != 0 ? status.native_error : status.cleanup_error;
        }
    }

    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, &slot);
    if (decoder != NULL && decoder->configuring != 0u) {
        decoder->configuring = 0u;
        decoder->aac = aac;
        decoder->video = video;
        decoder->video_info = video_info;
        decoder->host_au = host_au;
        decoder->host_au_cap = input_capacity;
        decoder->input_capacity = input_capacity;
        decoder->input_guest = input_guest;
        decoder->output_guest = output_guest;
        decoder->sample_rate = sample_rate;
        decoder->channels = channels;
        decoder->asc_value = asc_value;
        decoder->asc_bytes = asc_bytes;
        decoder->last_native_error = last_error;
        decoder->stopped = 0u;
        decoder->eos_registered = 0u;
        decoder->eos_pts = 0;
        decoder->eos_marker_ready = 0u;
        decoder->eos_marker_announced = 0u;
        decoder->eos_marker_published = 0u;
        decoder->format_delivered = 0u;
        decoder->video_drained = 0u;
        decoder->video_drain_error = 0u;
        decoder->lifecycle =
            ready ? MOVIE_DECODER_CONFIGURED
                  : ((aac != NULL || video != NULL || host_au != NULL || input_guest != 0u ||
                      output_guest != 0u)
                         ? MOVIE_DECODER_PENDING
                         : MOVIE_DECODER_EMPTY);
        installed = true;
    }
    pthread_mutex_unlock(&g_movie_lock);
    if (!installed) {
        MovieDecoderState leftover;
        memset(&leftover, 0, sizeof leftover);
        leftover.aac = aac;
        leftover.video = video;
        leftover.video_info = video_info;
        leftover.host_au = host_au;
        leftover.host_au_cap = input_capacity;
        leftover.input_capacity = input_capacity;
        leftover.input_guest = input_guest;
        leftover.output_guest = output_guest;
        leftover.last_native_error = last_error;
        if (!decoder_cleanup(c, &leftover)) decoder_keep_pending(object, &leftover);
        return MOVIE_STATUS_STATE;
    }
    if (ready && video_config) {
        LOG("[movie] Decoder %08x configured: real AVC 960x540, %u video records, max AU %u; "
            "MovieVideo %p independent, guest input %08x, host scratch %p; no AAC output lease\n",
            object, video_info.video_count, input_capacity, (void *)video, input_guest,
            (void *)host_au);
    } else if (ready) {
        LOG("[movie] Decoder %08x configured: real audio/mp4a-latm 48000 Hz 2 ch, ASC %04x/%u "
            "bytes (LC,index3,ch2); NativeAac ready, guest input %08x PCM %08x\n", object, asc_value,
            asc_bytes, input_guest, output_guest);
    } else if (video != NULL || host_au != NULL || aac != NULL || input_guest != 0u ||
               output_guest != 0u) {
        LOG("[movie] Decoder %08x configure did not become ready (native %d); the remaining owner "
            "is retained PENDING (aac %p video %p guest input %08x PCM %08x host AU %p), no "
            "input/output is ready\n", object, last_error, (void *)aac, (void *)video, input_guest,
            output_guest, (void *)host_au);
    } else {
        LOG("[movie] Decoder %08x Configure failed (0x%x, native %d); no decoder owner\n", object,
            code, last_error);
    }
    return code;
}

// Stop and Reset both follow NativeAac's real close ownership.  They detach the
// state, close outside g_movie_lock, and only clear the live record after a
// fully successful close+free.  On failure the retained owner stays visible as
// PENDING; a failed cleanup is never reported as success.
static uint32_t decoder_stop_or_reset(Cpu *c, bool reset) {
    uint32_t object = ARG(0);
    uint32_t unavailable = reset ? MOVIE_STATUS_STATE : MOVIE_STATUS_STOP;
    MovieDecoderState *decoder;
    MovieDecoderState saved;
    uint64_t cookie = 0u;
    bool work = false;
    bool failed = false;
    bool keep_pending = false;
    bool clear_events = false;
    MovieEventDelivery event_plan;
    uint32_t code;

    memset(&saved, 0, sizeof saved);
    memset(&event_plan, 0, sizeof event_plan);
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    if (decoder == NULL) {
        code = unavailable;
        goto unlock;
    }
    if (decoder->lifecycle == MOVIE_DECODER_PENDING || decoder->configuring != 0u ||
        decoder->notifying != 0u) {
        code = unavailable;
        goto unlock;
    }
    cookie = decoder->cookie;
    decoder->stopped = 1u;
    if (!decoder_has_resources(decoder)) {
        decoder->lifecycle = MOVIE_DECODER_EMPTY;
        decoder->input_acquired = 0u;
        decoder->output_ready = 0u;
        decoder->output_announced = 0u;
        decoder->output_bytes = 0u;
        decoder->output_pts = 0;
        decoder->eos_registered = 0u;
        decoder->eos_pts = 0;
        decoder->eos_marker_ready = 0u;
        decoder->eos_marker_announced = 0u;
        decoder->eos_marker_published = 0u;
        decoder->format_delivered = 0u;
        decoder->video_drained = 0u;
        decoder->video_drain_error = 0u;
        memset(&decoder->video_info, 0, sizeof decoder->video_info);
        memset(decoder->video_out, 0, sizeof decoder->video_out);
        decoder->host_au_cap = 0u;
        decoder->input_capacity = 0u;
        decoder->configuring = 1u;  // keep Configure/Stop/dtor out during ClearEvent
        clear_events = true;
        decoder_event_prepare_locked(object, cookie, 0u, MOVIE_EVENT_ALL_BITS, true,
                                     &event_plan);
        code = MOVIE_STATUS_OK;
        goto unlock;
    }
    saved = *decoder;
    decoder->configuring = 1u;
    work = true;
    code = MOVIE_STATUS_OK;
unlock:
    pthread_mutex_unlock(&g_movie_lock);
    if (work) {
        if (!decoder_cleanup(c, &saved)) failed = true;

        pthread_mutex_lock(&g_movie_lock);
        decoder = decoder_get_locked(object, NULL);
        if (decoder != NULL && decoder->configuring != 0u && decoder->cookie == cookie) {
            // saved was mutated by the cleanup above: successfully released
            // frames and closed owners are already cleared, while every failed
            // owner is still the live pointer/frame/guest.  Install the final
            // record before the ClearEvent guest call, never after it.
            *decoder = saved;
            decoder->configuring = 1u;  // still busy through the event clear
            decoder->stopped = 1u;
            if (failed) {
                decoder->lifecycle = MOVIE_DECODER_PENDING;
            } else {
                decoder->lifecycle = MOVIE_DECODER_EMPTY;
                memset(&decoder->video_info, 0, sizeof decoder->video_info);
                memset(decoder->video_out, 0, sizeof decoder->video_out);
                decoder->host_au_cap = 0u;
                decoder->input_capacity = 0u;
                decoder->eos_registered = 0u;
                decoder->eos_pts = 0;
                decoder->eos_marker_ready = 0u;
                decoder->eos_marker_announced = 0u;
                decoder->eos_marker_published = 0u;
                decoder->format_delivered = 0u;
                decoder->video_drained = 0u;
                decoder->video_drain_error = 0u;
            }
            decoder->input_acquired = 0u;
            decoder->output_ready = 0u;
            decoder->output_announced = 0u;
            decoder->output_bytes = 0u;
            decoder->output_pts = 0;
            clear_events = true;
            decoder_event_prepare_locked(object, cookie, 0u, MOVIE_EVENT_ALL_BITS, true,
                                         &event_plan);
        } else if (failed) {
            keep_pending = true;
        }
        pthread_mutex_unlock(&g_movie_lock);
    }
    if (clear_events) {
        decoder_event_deliver(c, &event_plan);
        pthread_mutex_lock(&g_movie_lock);
        decoder = decoder_get_locked(object, NULL);
        if (decoder != NULL && decoder->cookie == cookie && decoder->configuring != 0u)
            decoder->configuring = 0u;
        pthread_mutex_unlock(&g_movie_lock);
    }
    if (keep_pending) decoder_keep_pending(object, &saved);
    return failed ? unavailable : code;
}

// Flush calls the real sceAudiodecClearContext for the AAC path.  While a copied
// output is held, outstanding output returns STATE until explicit Release and
// every lease, the output data and the native decoder state stay untouched.
// With no held output the input slot is returned to the pool and the output
// metadata is cleared.  A configured video context has no NativeAac: Flush
// returns STATE without clearing any queued MovieVideo/HLE video lease.
static uint32_t decoder_flush(Cpu *c) {
    uint32_t object = ARG(0);
    MovieDecoderState *decoder;
    NativeAacStatus status;
    NativeAacResult result;
    uint64_t cookie = 0u;
    uint32_t signal_mask = 0u;
    MovieEventDelivery event_plan;
    uint32_t code;

    memset(&status, 0, sizeof status);
    memset(&event_plan, 0, sizeof event_plan);
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    if (decoder != NULL) cookie = decoder->cookie;
    if (decoder == NULL || decoder->aac == NULL || decoder->configuring != 0u ||
        decoder->lifecycle != MOVIE_DECODER_STARTED) {
        code = MOVIE_STATUS_STATE;
        goto unlock;
    }
    if (decoder->eos_registered != 0u) {
        // Flush after an explicit EOS would discard the marker/lease ordering;
        // the supported reset is Stop/Reset, which clears both states only
        // after a fully successful resource release.
        code = MOVIE_STATUS_STATE;
        goto unlock;
    }
    if (decoder->output_ready != 0u || decoder->output_announced != 0u) {
        // The caller still holds the copied PCM output: no reset and no
        // lease/data/metadata change until ReleaseOutputBufferIndex(0).
        code = MOVIE_STATUS_STATE;
        goto unlock;
    }
    result = native_aac_reset(decoder->aac, &status);
    if (result != NATIVE_AAC_OK) {
        if (decoder_save_native_error(decoder, &status) || decoder_aac_status_error(&status, result))
            signal_mask |= MOVIE_EVENT_ERROR_BIT;
        LOG("[movie] Decoder Flush native_aac_reset failed: result %d native_error %d; queues are "
            "not cleared\n", (int)result, status.native_error);
        code = MOVIE_STATUS_STATE;
    } else {
        decoder->input_acquired = 0u;
        if (decoder->output_ready == 0u) {
            decoder->output_announced = 0u;
            decoder->output_bytes = 0u;
            decoder->output_pts = 0;
        }
        code = MOVIE_STATUS_OK;
    }
unlock:
    if (signal_mask != 0u)
        decoder_event_prepare_locked(object, cookie, signal_mask, 0u, false, &event_plan);
    pthread_mutex_unlock(&g_movie_lock);
    decoder_event_deliver(c, &event_plan);
    return code;
}

// Build exactly the 7-byte MPEG-4 ADTS no-CRC transport header for the real raw
// payload.  The ASC was validated as LC / frequency index 3 / channel config 2.
// This is codec packetization, not a claim that the original file stored these
// header bytes or that an original packet is reconstructed.
static uint32_t decoder_adts_header(uint8_t *header, uint32_t payload_bytes, uint32_t asc_value) {
    uint32_t bits = ((asc_value & 0xffu) << 8) | ((asc_value >> 8) & 0xffu);
    uint32_t object_type = (bits >> 11) & 0x1fu;
    uint32_t frequency_index = (bits >> 7) & 0x0fu;
    uint32_t channel_config = (bits >> 3) & 0x0fu;
    uint32_t frame_length;

    if (object_type != 2u || frequency_index != 3u || channel_config != 2u) return 0u;
    if (payload_bytes > 0x1fffu - 7u) return 0u;
    frame_length = payload_bytes + 7u;
    header[0] = 0xffu;
    header[1] = 0xf1u;  // MPEG-4, layer 0, no CRC
    header[2] = (uint8_t)(((object_type - 1u) << 6) | (frequency_index << 2) |
                          ((channel_config >> 2) & 1u));
    header[3] = (uint8_t)(((channel_config & 3u) << 6) | ((frame_length >> 11) & 3u));
    header[4] = (uint8_t)((frame_length >> 3) & 0xffu);
    header[5] = (uint8_t)(((frame_length & 7u) << 5) | 0x1fu);
    header[6] = 0xfcu;
    return frame_length;
}

static uint32_t decoder_send_eos_locked(MovieDecoderState *decoder, uint32_t object,
                                        uint32_t index, uint32_t offset, uint32_t size,
                                        int64_t pts, uint32_t *signal_mask) {
    if (index != 0u || offset != 0u || size != 0u) return MOVIE_STATUS_INVALID;
    if (decoder->configuring != 0u || decoder->lifecycle != MOVIE_DECODER_STARTED ||
        decoder->stopped != 0u)
        return MOVIE_STATUS_STATE;
    if (decoder->eos_registered != 0u) return MOVIE_STATUS_STATE;
    if (decoder->video == NULL && decoder->aac == NULL) return MOVIE_STATUS_STATE;
    if (decoder->video != NULL) {
        MovieVideoStatus status;
        MovieVideoResult result;
        memset(&status, 0, sizeof status);
        result = movie_video_end_input(decoder->video, &status);
        if (decoder_save_movie_error(decoder, &status) || decoder_movie_status_error(&status))
            *signal_mask |= MOVIE_EVENT_ERROR_BIT;
        if (result == MOVIE_VIDEO_OK) {
            if (status.drained) {
                decoder->video_drained = 1u;
            } else {
                if (decoder->format_delivered == 0u) {
                    decoder->format_delivered = 1u;
                    *signal_mask |= MOVIE_EVENT_FORMAT_BIT;
                }
                *signal_mask |= MOVIE_EVENT_OUTPUT_BIT;
            }
        } else if (result == MOVIE_VIDEO_AGAIN && status.input_ended) {
            // The real EndInput accepted the explicit end; drain waits for a
            // released Native slot and is continued by Acquire/Release.
        } else {
            if (result == MOVIE_VIDEO_AGAIN) {
                if (spend(&g_io_hits, 8u))
                    LOG("[movie] Decoder %08x EndInput AGAIN before input_ended; the input lease and "
                        "EOS stay retryable\n", object);
                return MOVIE_STATUS_OUTPUT_NOT_READY;
            }
            if (spend(&g_io_hits, 8u))
                LOG("[movie] Decoder %08x EndInput failed: result %d stage %d native %d store %d; "
                    "EOS is not registered\n", object, (int)result, (int)status.stage,
                    status.native.native_error, status.store.native_error);
            return decoder_movie_code(result);
        }
    }
    decoder->eos_registered = 1u;
    decoder->eos_pts = pts;
    decoder->input_acquired = 0u;
    if (decoder->video != NULL) {
        // budget 0 cannot call EndInput/Stop again; it only queries the real
        // provider eos_ready fact and arms the independent EOS marker now.
        uint32_t drain_code = decoder_video_drain_locked(decoder, 0u, signal_mask);
        if (drain_code != MOVIE_STATUS_OK) return drain_code;
    }
    if (decoder->video == NULL && decoder->output_ready == 0u &&
        decoder->output_announced == 0u) {
        decoder->eos_marker_ready = 1u;
        *signal_mask |= MOVIE_EVENT_OUTPUT_BIT;
    }
    if (spend(&g_io_hits, 8u))
        LOG("[movie] Decoder %08x explicit EOS registered at caller PTS %lld (size 0, flags 4); %s; "
            "no synthetic frame/PCM is created\n", object, (long long)pts,
            decoder->video != NULL ? "AVC EndInput accepted" : "AAC marker waits for all real PCM");
    return MOVIE_STATUS_OK;
}

static uint32_t decoder_send_input(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t index = ARG(1);
    uint32_t offset = ARG(2);
    uint32_t size = ARG(3);
    uint64_t pts_word;
    uint32_t flags;
    int64_t pts;
    uint8_t frame[7u + NATIVE_AAC_MAX_ES_BYTES];
    MovieDecoderState *decoder;
    NativeAacStatus status;
    NativeAacPcm pcm;
    NativeAacResult result;
    mhgu_aot_result copy;
    uint32_t frame_bytes;
    uint64_t cookie = 0u;
    uint32_t signal_mask = 0u;
    bool notify = false;
    MovieEventDelivery event_plan;
    uint32_t code;

    (void)c;
    memset(&status, 0, sizeof status);
    memset(&pcm, 0, sizeof pcm);
    memset(&event_plan, 0, sizeof event_plan);
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    if (decoder == NULL) {
        code = MOVIE_STATUS_STATE;
    } else {
        cookie = decoder->cookie;
        notify = true;
        flags = STK(2);
        if (flags == MOVIE_EOS) {
            pts_word = ((uint64_t)STK(1) << 32) | (uint64_t)STK(0);
            pts = (int64_t)pts_word;
            code = decoder_send_eos_locked(decoder, object, index, offset, size, pts, &signal_mask);
        } else if (flags != 0u) {
            if (spend(&g_io_hits, 8u))
                LOG("[movie] Decoder SendInput flags %08x are unsupported (only exact 0 and exact 4 "
                    "are accepted); no codec-config/EOS success is fabricated\n", flags);
            code = MOVIE_STATUS_FORMAT;
        } else if (decoder->eos_registered != 0u) {
            code = MOVIE_STATUS_STATE;
        } else if (decoder->video == NULL &&
                   (index != 0u || size == 0u || offset > NATIVE_AAC_MAX_ES_BYTES ||
                    size > NATIVE_AAC_MAX_ES_BYTES - offset ||
                    size > NATIVE_AAC_MAX_ES_BYTES - 7u)) {
            code = MOVIE_STATUS_INVALID;
        } else if (decoder->video != NULL) {
            MovieVideoStatus mv_status;
            MovieVideoResult mv_result;
            if (index != 0u || size == 0u) {
                code = MOVIE_STATUS_INVALID;
            } else if (decoder->configuring != 0u ||
                       decoder->lifecycle != MOVIE_DECODER_STARTED ||
                       decoder->input_acquired == 0u || decoder->input_guest == 0u ||
                       decoder->host_au == NULL ||
                       decoder->input_capacity < NATIVE_AVC_MIN_AU_BYTES) {
                code = MOVIE_STATUS_STATE;
            } else if (offset > decoder->input_capacity ||
                       size > decoder->input_capacity - offset) {
                code = MOVIE_STATUS_INVALID;
            } else if (!decoder_guest_span(decoder->input_guest + offset, size,
                                           MHGU_AOT_PERM_R | MHGU_AOT_PERM_W, "video input")) {
                code = MOVIE_STATUS_STATE;
            } else {
                mhgu_aot_result read = mhgu_aot_read(decoder->input_guest + offset, size,
                                                      decoder->host_au);
                if (read.status != MHGU_AOT_OK || read.bytes_completed != size) {
                    if (spend(&g_io_hits, 8u))
                        LOG("[movie] Decoder video input guest read %08x+%u failed: status %d copied "
                            "%u; the input slot stays acquired\n", decoder->input_guest + offset,
                            size, (int)read.status, read.bytes_completed);
                    code = MOVIE_STATUS_STATE;
                } else {
                    pts_word = ((uint64_t)STK(1) << 32) | (uint64_t)STK(0);
                    pts = (int64_t)pts_word;
                    memset(&mv_status, 0, sizeof mv_status);
                    mv_result = movie_video_submit(decoder->video, decoder->host_au, size, pts,
                                                   &mv_status);
                    if (decoder_save_movie_error(decoder, &mv_status) ||
                        decoder_movie_status_error(&mv_status))
                        signal_mask |= MOVIE_EVENT_ERROR_BIT;
                    if (mv_result == MOVIE_VIDEO_OK) {
                        decoder->input_acquired = 0u;
                        code = MOVIE_STATUS_OK;
                        if (mv_status.queued_count + mv_status.external_count < MOVIE_VIDEO_SLOTS)
                            signal_mask |= MOVIE_EVENT_INPUT_BIT;
                        if (mv_status.returned_count != 0u && decoder->format_delivered == 0u) {
                            decoder->format_delivered = 1u;
                            signal_mask |= MOVIE_EVENT_FORMAT_BIT;
                        }
                        if (mv_status.queued_count != 0u) signal_mask |= MOVIE_EVENT_OUTPUT_BIT;
                        if (spend(&g_io_hits, 8u))
                            LOG("[movie] Decoder video input slot 0 accepted %u bytes at signed PTS "
                                "%lld; the exact source record is accepted\n", size,
                                (long long)pts);
                    } else if (mv_result == MOVIE_VIDEO_AGAIN) {
                        code = MOVIE_STATUS_OUTPUT_NOT_READY;
                        if (spend(&g_io_hits, 8u))
                            LOG("[movie] Decoder video submit returned AGAIN; the input lease and AU "
                                "are not consumed or accepted\n");
                    } else {
                        code = decoder_movie_code(mv_result);
                        if (spend(&g_io_hits, 8u))
                            LOG("[movie] Decoder video submit failed: result %d native %d; the input "
                                "slot stays acquired\n", (int)mv_result,
                                mv_status.native.native_error);
                    }
                }
            }
        } else if (decoder->input_acquired == 0u || decoder->input_guest == 0u) {
            code = MOVIE_STATUS_INVALID;
        } else if (decoder->configuring != 0u || decoder->lifecycle != MOVIE_DECODER_STARTED ||
                   decoder->aac == NULL) {
            code = MOVIE_STATUS_STATE;
        } else if (decoder->output_ready != 0u) {
            if (spend(&g_io_hits, 8u))
                LOG("[movie] Decoder SendInput while output slot 0 is still leased; the real finite "
                    "pool cannot accept another frame\n");
            code = MOVIE_STATUS_STATE;
        } else if ((uint64_t)decoder->input_guest + offset + size > MHGU_AOT_GUEST_LIMIT) {
            code = MOVIE_STATUS_INVALID;
        } else {
            copy = mhgu_aot_read(decoder->input_guest + offset, size, frame + 7u);
            if (copy.status != MHGU_AOT_OK || copy.bytes_completed != size) {
                if (spend(&g_io_hits, 8u))
                    LOG("[movie] Decoder input guest read %08x+%u failed: status %d copied %u; the "
                        "input slot stays acquired\n", decoder->input_guest + offset, size,
                        (int)copy.status, copy.bytes_completed);
                code = MOVIE_STATUS_STATE;
            } else {
                frame_bytes = decoder_adts_header(frame, size, decoder->asc_value);
                if (frame_bytes == 0u) {
                    code = MOVIE_STATUS_FORMAT;
                } else {
                    result = native_aac_decode_adts(decoder->aac, frame, frame_bytes, &pcm, &status);
                    if (result != NATIVE_AAC_OK) {
                        if (decoder_save_native_error(decoder, &status) ||
                            decoder_aac_status_error(&status, result))
                            signal_mask |= MOVIE_EVENT_ERROR_BIT;
                        if (result == NATIVE_AAC_FORMAT || result == NATIVE_AAC_UNSUPPORTED) {
                            code = MOVIE_STATUS_FORMAT;
                        } else if (result == NATIVE_AAC_RANGE) {
                            code = MOVIE_STATUS_INVALID;
                        } else {
                            code = MOVIE_STATUS_STATE;
                        }
                        if (spend(&g_io_hits, 8u))
                            LOG("[movie] NativeAac decode failed: result %d native_error %d stage %d; "
                                "input slot 0 stays acquired and no PCM is published\n", (int)result,
                                status.native_error, (int)status.stage);
                    } else if (pcm.bytes == 0u) {
                        decoder->input_acquired = 0u;
                        code = MOVIE_STATUS_OK;
                        signal_mask |= MOVIE_EVENT_INPUT_BIT;
                        if (spend(&g_io_hits, 8u))
                            LOG("[movie] NativeAac accepted the ADTS frame but produced PCM 0; no "
                                "output slot is created and this is not an EOF result\n");
                    } else if (pcm.data == NULL || pcm.bytes > NATIVE_AAC_MAX_PCM_BYTES ||
                               (pcm.bytes & 3u) != 0u) {
                        LOG("[movie] NativeAac returned an invalid PCM size %u/data %p; no output is "
                            "published\n", pcm.bytes, pcm.data);
                        signal_mask |= MOVIE_EVENT_ERROR_BIT;
                        code = MOVIE_STATUS_STATE;
                    } else {
                        copy = mhgu_aot_write(decoder->output_guest, pcm.bytes, pcm.data);
                        if (copy.status != MHGU_AOT_OK || copy.bytes_completed != pcm.bytes) {
                            if (spend(&g_io_hits, 8u))
                                LOG("[movie] Decoder PCM guest write %08x+%u failed: status %d copied "
                                    "%u; input slot 0 stays acquired\n", decoder->output_guest,
                                    pcm.bytes, (int)copy.status, copy.bytes_completed);
                            code = MOVIE_STATUS_STATE;
                        } else {
                            pts_word = ((uint64_t)STK(1) << 32) | (uint64_t)STK(0);
                            pts = (int64_t)pts_word;
                            decoder->output_ready = 1u;
                            decoder->output_announced = 0u;
                            decoder->output_bytes = pcm.bytes;
                            decoder->output_pts = pts;
                            decoder->input_acquired = 0u;
                            code = MOVIE_STATUS_OK;
                            // The only PCM slot stays busy until the guest releases it.
                            signal_mask |= MOVIE_EVENT_OUTPUT_BIT;
                            if (decoder->format_delivered == 0u) {
                                decoder->format_delivered = 1u;
                                signal_mask |= MOVIE_EVENT_FORMAT_BIT;
                            }
                            if (spend(&g_io_hits, 8u))
                                LOG("[movie] Decoder input slot 0 returned after a real decode and "
                                    "%u-byte PCM copy; output slot 0 holds the submitted PTS %lld\n",
                                    pcm.bytes, (long long)pts);
                        }
                    }
                }
            }
        }
    }
    if (notify && signal_mask != 0u)
        decoder_event_prepare_locked(object, cookie, signal_mask, 0u, false, &event_plan);
    pthread_mutex_unlock(&g_movie_lock);
    decoder_event_deliver(c, &event_plan);
    return code;
}

// A successful SendInputBufferForDecode needs somewhere to put the
// result. Use the same capacity test for polling and input notifications.
// The provider counts both internal queued frames and frames held by HLE.
static bool decoder_has_output_room_locked(const MovieDecoderState *decoder) {
    if (decoder->video == NULL) return decoder->output_ready == 0u;
    MovieVideoInfo info;
    MovieVideoStatus status;
    return movie_video_info(decoder->video, &info, &status) == MOVIE_VIDEO_OK &&
           !status.fatal && !status.input_ended &&
           status.queued_count + status.external_count < MOVIE_VIDEO_SLOTS;
}

static uint32_t decoder_acquire_input(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t index_out = ARG(1);
    uint32_t count_out = ARG(2);
    MovieDecoderState *decoder;
    uint32_t code;

    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    if (decoder == NULL) {
        code = MOVIE_STATUS_STATE;
    } else if (index_out == 0u || count_out == 0u ||
               !decoder_guest_span(index_out, 4u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                   "input index") ||
               !decoder_guest_span(count_out, 4u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                   "input count")) {
        code = MOVIE_STATUS_INVALID;
    } else {
        ST32(index_out, 0xffffffffu);
        ST32(count_out, 0u);
        if (decoder->configuring != 0u || decoder->lifecycle != MOVIE_DECODER_STARTED ||
            decoder->eos_registered != 0u || decoder->input_guest == 0u ||
            (decoder->video != NULL
                 ? (decoder->host_au == NULL ||
                    decoder->input_capacity < NATIVE_AVC_MIN_AU_BYTES)
                 : decoder->aac == NULL)) {
            code = MOVIE_STATUS_STATE;
        } else if (decoder->input_acquired != 0u ||
                   !decoder_has_output_room_locked(decoder)) {
            code = MOVIE_STATUS_INPUT_EMPTY;
        } else {
            ST32(index_out, 0u);
            ST32(count_out, 0u);
            decoder->input_acquired = 1u;
            code = MOVIE_STATUS_OK;
        }
    }
    pthread_mutex_unlock(&g_movie_lock);
    return code;
}

static uint32_t decoder_acquire_output(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t index_out = ARG(1);
    uint32_t time_out = ARG(2);
    uint32_t flags_out = ARG(3);
    uint32_t remaining_out;
    MovieDecoderState *decoder;
    uint64_t cookie = 0u;
    uint32_t signal_mask = 0u;
    uint32_t clear_mask = 0u;
    bool notify = false;
    MovieEventDelivery event_plan;
    uint32_t code;

    memset(&event_plan, 0, sizeof event_plan);
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    if (decoder == NULL) {
        code = MOVIE_STATUS_STATE;
    } else if (index_out == 0u || time_out == 0u || flags_out == 0u) {
        code = MOVIE_STATUS_INVALID;
    } else if ((remaining_out = STK(0)) == 0u) {
        code = MOVIE_STATUS_INVALID;
    } else if (!decoder_guest_span(index_out, 4u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                   "acquire index") ||
               !decoder_guest_span(time_out, 8u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                   "acquire pts") ||
               !decoder_guest_span(flags_out, 4u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                   "acquire flags") ||
               !decoder_guest_span(remaining_out, 4u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                   "acquire remaining")) {
        code = MOVIE_STATUS_INVALID;
    } else {
        uint32_t slot;
        bool free_slot = false;
        cookie = decoder->cookie;
        notify = true;
        ST32(index_out, 0xffffffffu);
        ST64(time_out, 0u);
        ST32(flags_out, 0u);
        ST32(remaining_out, 0u);
        if (decoder->configuring == 0u && decoder->video != NULL &&
            decoder->lifecycle == MOVIE_DECODER_STARTED) {
            for (slot = 0u; slot < MOVIE_VIDEO_SLOTS; slot++) {
                if (!decoder->video_out[slot].acquired) {
                    free_slot = true;
                    break;
                }
            }
            if (!free_slot) {
                code = MOVIE_STATUS_OUTPUT_NOT_READY;
                clear_mask |= MOVIE_EVENT_OUTPUT_BIT;
            } else if (decoder->video_drain_error != 0u) {
                // A previous explicit-EOS drain failed; keep propagating that
                // error instead of reporting a normal no-output condition.
                code = decoder->video_drain_error;
            } else {
                uint32_t drain_code = MOVIE_STATUS_OK;
                if (decoder->eos_registered != 0u && decoder->video_drained == 0u)
                    drain_code = decoder_video_drain_locked(decoder, 4u, &signal_mask);
                if (drain_code != MOVIE_STATUS_OK) {
                    code = drain_code;
                } else {
                    MovieVideoFrame frame;
                    MovieVideoStatus mv_status;
                    MovieVideoResult mv_result;
                    uint32_t remaining = 0u;
                    memset(&frame, 0, sizeof frame);
                    memset(&mv_status, 0, sizeof mv_status);
                    mv_result = movie_video_acquire(decoder->video, &frame, &remaining, &mv_status);
                    if (decoder_save_movie_error(decoder, &mv_status) ||
                        decoder_movie_status_error(&mv_status))
                        signal_mask |= MOVIE_EVENT_ERROR_BIT;
                    if (mv_result == MOVIE_VIDEO_OK) {
                        decoder->video_out[slot].frame = frame;
                        decoder->video_out[slot].acquired = 1u;
                        ST32(index_out, slot);
                        ST64(time_out, (uint64_t)frame.pts_us);
                        ST32(flags_out, 0u);
                        ST32(remaining_out, remaining);
                        if (decoder->format_delivered == 0u) {
                            decoder->format_delivered = 1u;
                            signal_mask |= MOVIE_EVENT_FORMAT_BIT;
                        }
                        if (remaining != 0u || mv_status.queued_count != 0u)
                            signal_mask |= MOVIE_EVENT_OUTPUT_BIT;
                        code = MOVIE_STATUS_OK;
                    } else if (mv_result == MOVIE_VIDEO_AGAIN) {
                        if (decoder->eos_registered != 0u && decoder->eos_marker_ready != 0u &&
                            decoder->eos_marker_announced == 0u &&
                            decoder->eos_marker_published == 0u) {
                            // The independent protocol marker uses guest index
                            // 0 but never a NativeAvc lease or a pixel buffer.
                            ST32(index_out, 0u);
                            ST64(time_out, (uint64_t)decoder->eos_pts);
                            ST32(flags_out, MOVIE_EOS);
                            ST32(remaining_out, 0u);
                            decoder->eos_marker_announced = 1u;
                            decoder->eos_marker_published = 1u;
                            code = MOVIE_STATUS_OK;
                        } else {
                            code = MOVIE_STATUS_OUTPUT_NOT_READY;
                            clear_mask |= MOVIE_EVENT_OUTPUT_BIT;
                        }
                    } else {
                        code = decoder_movie_code(mv_result);
                    }
                }
            }
        } else if (decoder->configuring == 0u && decoder->video == NULL &&
                   decoder->output_ready != 0u && decoder->output_announced == 0u) {
            ST32(index_out, 0u);
            ST64(time_out, (uint64_t)decoder->output_pts);
            ST32(flags_out, 0u);
            ST32(remaining_out, 0u);
            decoder->output_announced = 1u;
            if (decoder->format_delivered == 0u) {
                decoder->format_delivered = 1u;
                signal_mask |= MOVIE_EVENT_FORMAT_BIT;
            }
            code = MOVIE_STATUS_OK;
        } else if (decoder->configuring == 0u && decoder->video == NULL &&
                   decoder->eos_registered != 0u && decoder->output_ready == 0u &&
                   decoder->eos_marker_ready != 0u &&
                   decoder->eos_marker_announced == 0u &&
                   decoder->eos_marker_published == 0u) {
            ST32(index_out, 0u);
            ST64(time_out, (uint64_t)decoder->eos_pts);
            ST32(flags_out, MOVIE_EOS);
            ST32(remaining_out, 0u);
            decoder->eos_marker_announced = 1u;
            decoder->eos_marker_published = 1u;
            code = MOVIE_STATUS_OK;
        } else {
            code = MOVIE_STATUS_OUTPUT_NOT_READY;
            clear_mask |= MOVIE_EVENT_OUTPUT_BIT;
        }
    }
    if (notify && (signal_mask != 0u || clear_mask != 0u))
        decoder_event_prepare_locked(object, cookie, signal_mask, clear_mask, false, &event_plan);
    pthread_mutex_unlock(&g_movie_lock);
    decoder_event_deliver(c, &event_plan);
    return code;
}

static uint32_t decoder_get_input_buffer(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t index = ARG(1);
    uint32_t buffer = ARG(2);
    MovieDecoderState *decoder;
    uint32_t code;
    uint32_t owns;
    uint32_t data;

    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    if (decoder == NULL) {
        code = MOVIE_STATUS_STATE;
    } else if (buffer == 0u || index != 0u || decoder->configuring != 0u ||
               decoder->input_acquired == 0u || decoder->input_guest == 0u ||
               !decoder_guest_span(buffer, 0x24u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                   "input Buffer")) {
        code = MOVIE_STATUS_INVALID;
    } else {
        uint32_t capacity = decoder->video != NULL ? decoder->input_capacity
                                                   : NATIVE_AAC_MAX_ES_BYTES;
        owns = LD8(buffer + 0x10u);
        data = LD32(buffer + 0x20u);
        if (capacity == 0u) {
            code = MOVIE_STATUS_INVALID;
        } else if (owns != 0u && data != 0u) {
            if (spend(&g_spam_hits, 8u))
                LOG("[movie] Decoder GetInputBuffer refuses to overwrite a caller-owned Buffer "
                    "(owns=1 data=%08x); no field is changed\n", data);
            code = MOVIE_STATUS_FORMAT;
        } else {
            ST32(buffer + 0u, 0u);
            ST32(buffer + 4u, 0u);
            ST32(buffer + 0x14u, capacity);
            ST32(buffer + 0x20u, decoder->input_guest);
            ST8(buffer + 0x10u, 0u);
            code = MOVIE_STATUS_OK;
        }
    }
    pthread_mutex_unlock(&g_movie_lock);
    return code;
}

// Original destination semantics (fn-343a38 + fn-348590 + fn-3485a0): the
// caller's Buffer already names data (+0x20) and capacity (+0x14); owns
// (+0x10) is irrelevant.  Only SetRange(offset=0,size=actual) is written after
// a complete copy.  A zero base is 0x100b, and a too-small capacity or an
// unwritable object/data span fails before any field is changed.
static uint32_t decoder_get_output_buffer(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t index = ARG(1);
    uint32_t buffer = ARG(2);
    MovieDecoderState *decoder;
    uint64_t cookie = 0u;
    uint32_t signal_mask = 0u;
    bool notify = false;
    MovieEventDelivery event_plan;
    uint32_t code;
    uint32_t data;
    uint32_t capacity;

    memset(&event_plan, 0, sizeof event_plan);
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    if (decoder == NULL) {
        code = MOVIE_STATUS_STATE;
    } else if (buffer == 0u || decoder->configuring != 0u ||
               !decoder_guest_span(buffer, 0x24u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                   "output Buffer")) {
        code = MOVIE_STATUS_INVALID;
    } else {
        cookie = decoder->cookie;
        notify = true;
        data = LD32(buffer + 0x20u);
        capacity = LD32(buffer + 0x14u);
        if (decoder->video != NULL) {
            if (index < MOVIE_VIDEO_SLOTS && decoder->video_out[index].acquired) {
                if (data == 0u || capacity < MOVIE_VIDEO_FORMAT_BYTES ||
                    !decoder_guest_span(data, MOVIE_VIDEO_FORMAT_BYTES,
                                        MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                        "output destination")) {
                    code = MOVIE_STATUS_INVALID;
                } else {
                    const NativeAvcFrame *frame = &decoder->video_out[index].frame.native;
                    uint32_t y_offset;
                    uint32_t uv_offset;
                    if (!decoder_video_layout(frame, &y_offset, &uv_offset)) {
                        signal_mask |= MOVIE_EVENT_ERROR_BIT;
                        code = MOVIE_STATUS_FORMAT;
                    } else {
                        mhgu_aot_result write_y = mhgu_aot_write(data, MOVIE_VIDEO_Y_BYTES,
                                                                 frame->data + y_offset);
                        if (write_y.status != MHGU_AOT_OK ||
                            write_y.bytes_completed != MOVIE_VIDEO_Y_BYTES) {
                            LOG("[movie] Decoder NV12 Y write %08x+%u failed: status %d copied %u; "
                                "the Buffer range is unchanged\n", data, MOVIE_VIDEO_Y_BYTES,
                                (int)write_y.status, write_y.bytes_completed);
                            code = MOVIE_STATUS_STATE;
                        } else {
                            mhgu_aot_result write_uv =
                                mhgu_aot_write(data + MOVIE_VIDEO_Y_BYTES, MOVIE_VIDEO_UV_BYTES,
                                               frame->data + uv_offset);
                            if (write_uv.status != MHGU_AOT_OK ||
                                write_uv.bytes_completed != MOVIE_VIDEO_UV_BYTES) {
                                LOG("[movie] Decoder NV12 UV write %08x+%u failed: status %d "
                                    "copied %u; the Buffer range is unchanged\n",
                                    data + MOVIE_VIDEO_Y_BYTES, MOVIE_VIDEO_UV_BYTES,
                                    (int)write_uv.status, write_uv.bytes_completed);
                                code = MOVIE_STATUS_STATE;
                            } else {
                                ST32(buffer + 0u, 0u);
                                ST32(buffer + 4u, MOVIE_VIDEO_FORMAT_BYTES);
                                code = MOVIE_STATUS_OK;
                            }
                        }
                    }
                }
            } else if (index == 0u && decoder->eos_marker_announced != 0u) {
                // The independent EOS record has no pixels and no data/cap/
                // owns change: only SetRange(0, 0) is written.
                ST32(buffer + 0u, 0u);
                ST32(buffer + 4u, 0u);
                code = MOVIE_STATUS_OK;
            } else {
                code = MOVIE_STATUS_INVALID;
            }
        } else if (index == 0u && decoder->output_ready == 0u &&
                   decoder->eos_marker_announced != 0u) {
            // AAC EOS marker: no synthetic silence and no pixel/data write.
            ST32(buffer + 0u, 0u);
            ST32(buffer + 4u, 0u);
            code = MOVIE_STATUS_OK;
        } else if (index != 0u || decoder->output_ready == 0u ||
                   decoder->output_announced == 0u || decoder->output_guest == 0u) {
            code = MOVIE_STATUS_INVALID;
        } else if (data == 0u || capacity < decoder->output_bytes ||
                   !decoder_guest_span(decoder->output_guest, decoder->output_bytes,
                                       MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                       "PCM output source") ||
                   !decoder_guest_span(data, decoder->output_bytes,
                                       MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                       "output destination")) {
            code = MOVIE_STATUS_INVALID;
        } else if (decoder->output_bytes != 0u &&
                   !decoder_guest_copy(data, decoder->output_guest, decoder->output_bytes,
                                       "PCM output")) {
            code = MOVIE_STATUS_STATE;
        } else {
            ST32(buffer + 0u, 0u);
            ST32(buffer + 4u, decoder->output_bytes);
            code = MOVIE_STATUS_OK;
        }
    }
    if (notify && signal_mask != 0u)
        decoder_event_prepare_locked(object, cookie, signal_mask, 0u, false, &event_plan);
    pthread_mutex_unlock(&g_movie_lock);
    decoder_event_deliver(c, &event_plan);
    return code;
}

static uint32_t decoder_fill_output_format(uint32_t object, uint32_t index,
                                           uint32_t media_object, bool buffer_format) {
    MovieDecoderState *decoder;
    MovieMediaState *media;
    uint32_t code;

    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    if (decoder == NULL) {
        code = MOVIE_STATUS_STATE;
    } else if (media_object == 0u) {
        code = MOVIE_STATUS_INVALID;
    } else if (decoder->configuring != 0u ||
               (decoder->lifecycle != MOVIE_DECODER_CONFIGURED &&
                decoder->lifecycle != MOVIE_DECODER_STARTED)) {
        code = MOVIE_STATUS_STATE;
    } else if (decoder->video != NULL) {
        if (decoder->video_info.visible_width != NATIVE_AVC_VISIBLE_WIDTH ||
            decoder->video_info.visible_height != NATIVE_AVC_VISIBLE_HEIGHT ||
            decoder->host_au == NULL) {
            code = MOVIE_STATUS_STATE;
        } else if (buffer_format &&
                   (index >= MOVIE_VIDEO_SLOTS || !decoder->video_out[index].acquired) &&
                   !(index == 0u && decoder->eos_marker_announced != 0u)) {
            // Per-frame format is legal only for a real acquired frame or the
            // independent zero-size EOS marker; the marker has no pixels.
            code = MOVIE_STATUS_STATE;
        } else {
            media = media_get_locked(media_object);
            if (media == NULL) {
                code = MOVIE_STATUS_INVALID;
            } else {
                media_fill_video_locked(media, &decoder->video_info);
                code = MOVIE_STATUS_OK;
            }
        }
    } else if (buffer_format &&
               (index != 0u || decoder->output_ready == 0u ||
                decoder->output_announced == 0u) &&
               !(index == 0u && decoder->output_ready == 0u &&
                 decoder->eos_marker_announced != 0u)) {
        // fn-3445b0's output-record scan returns 0x1000 when the index misses.
        code = MOVIE_STATUS_STATE;
    } else {
        media = media_get_locked(media_object);
        if (media == NULL) {
            code = MOVIE_STATUS_INVALID;
        } else {
            media_fill_pcm_locked(media, decoder);
            code = MOVIE_STATUS_OK;
        }
    }
    pthread_mutex_unlock(&g_movie_lock);
    return code;
}

static uint32_t decoder_get_output_size(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t first_out = ARG(1);
    uint32_t second_out = ARG(2);
    MovieDecoderState *decoder;
    uint32_t code;
    uint32_t bytes;

    (void)c;
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    if (decoder == NULL) {
        code = MOVIE_STATUS_STATE;
    } else if (first_out == 0u || second_out == 0u ||
               !decoder_guest_span(first_out, 4u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                   "output size") ||
               !decoder_guest_span(second_out, 4u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                   "output size")) {
        code = MOVIE_STATUS_INVALID;
    } else if (decoder->mode != 1u) {
        // fn-34331c checks mode==1 before touching either out value.
        code = MOVIE_STATUS_FORMAT;
    } else if (decoder->configuring != 0u ||
               (decoder->lifecycle != MOVIE_DECODER_CONFIGURED &&
                decoder->lifecycle != MOVIE_DECODER_STARTED)) {
        code = MOVIE_STATUS_STATE;
    } else if (decoder->video != NULL) {
        if (decoder->type != 1u || decoder->format != 4u ||
            decoder->video_info.visible_width != NATIVE_AVC_VISIBLE_WIDTH ||
            decoder->video_info.visible_height != NATIVE_AVC_VISIBLE_HEIGHT) {
            code = MOVIE_STATUS_FORMAT;
        } else {
            bytes = (uint32_t)(NATIVE_AVC_VISIBLE_WIDTH * NATIVE_AVC_VISIBLE_HEIGHT +
                               2u * (NATIVE_AVC_VISIBLE_WIDTH / 2u) *
                                   (NATIVE_AVC_VISIBLE_HEIGHT / 2u));
            ST32(first_out, bytes);
            ST32(second_out, 1u);
            code = MOVIE_STATUS_OK;
        }
    } else if (decoder->type != 4u || decoder->format != 1u || decoder->aac == NULL ||
               decoder->output_guest == 0u || decoder->channels == 0u ||
               decoder->channels > (NATIVE_AAC_MAX_PCM_BYTES >> 12)) {
        code = MOVIE_STATUS_FORMAT;
    } else {
        bytes = decoder->channels << 12;
        if (bytes > NATIVE_AAC_MAX_PCM_BYTES) {
            code = MOVIE_STATUS_FORMAT;
        } else {
            ST32(first_out, bytes);
            ST32(second_out, 1u);
            code = MOVIE_STATUS_OK;
        }
    }
    pthread_mutex_unlock(&g_movie_lock);
    return code;
}

static uint32_t decoder_release_output(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t index = ARG(1);
    MovieDecoderState *decoder;
    uint64_t cookie = 0u;
    uint32_t signal_mask = 0u;
    bool notify = false;
    MovieEventDelivery event_plan;
    uint32_t code;

    memset(&event_plan, 0, sizeof event_plan);
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    if (decoder == NULL) {
        code = MOVIE_STATUS_STATE;
    } else if (decoder->configuring != 0u) {
        code = MOVIE_STATUS_INVALID;
    } else {
        cookie = decoder->cookie;
        notify = true;
        if (decoder->video != NULL) {
            if (index < MOVIE_VIDEO_SLOTS && decoder->video_out[index].acquired) {
                MovieVideoStatus mv_status;
                MovieVideoResult mv_result;
                memset(&mv_status, 0, sizeof mv_status);
                mv_result = movie_video_release(decoder->video, &decoder->video_out[index].frame,
                                                &mv_status);
                if (decoder_save_movie_error(decoder, &mv_status) ||
                    decoder_movie_status_error(&mv_status))
                    signal_mask |= MOVIE_EVENT_ERROR_BIT;
                if (mv_result == MOVIE_VIDEO_OK) {
                    decoder->video_out[index].acquired = 0u;
                    memset(&decoder->video_out[index].frame, 0,
                           sizeof decoder->video_out[index].frame);
                    if (decoder->eos_registered != 0u) {
                        uint32_t drain_code =
                            decoder_video_drain_locked(decoder, 4u, &signal_mask);
                        if (drain_code != MOVIE_STATUS_OK && spend(&g_io_hits, 8u))
                            LOG("[movie] Decoder video release continued EOS drain and failed "
                                "with 0x%x; the release itself is complete\n", drain_code);
                        // A released slot can expose the next real tail frame or
                        // the provider's eos_ready marker.
                        signal_mask |= MOVIE_EVENT_OUTPUT_BIT;
                    } else if (decoder->lifecycle == MOVIE_DECODER_STARTED &&
                               !decoder->input_acquired && !mv_status.fatal &&
                               mv_status.queued_count + mv_status.external_count ==
                                   MOVIE_VIDEO_SLOTS - 1u) {
                        // Wake only on the transition from full to one free slot.
                        signal_mask |= MOVIE_EVENT_INPUT_BIT;
                    }
                    code = MOVIE_STATUS_OK;
                } else {
                    code = decoder_movie_code(mv_result);
                }
            } else if (index == 0u && decoder->eos_marker_announced != 0u) {
                decoder->eos_marker_announced = 0u;
                code = MOVIE_STATUS_OK;
            } else if (index == 0u && decoder->eos_marker_published != 0u) {
                // Release of an already-released marker is explicitly idempotent
                // and never touches a real frame lease.
                code = MOVIE_STATUS_OK;
            } else {
                code = MOVIE_STATUS_INVALID;
            }
        } else {
            if (index == 0u && decoder->output_ready == 0u &&
                decoder->eos_marker_announced != 0u) {
                decoder->eos_marker_announced = 0u;
                code = MOVIE_STATUS_OK;
            } else if (index == 0u && decoder->output_ready == 0u &&
                       decoder->output_announced == 0u &&
                       decoder->eos_marker_published != 0u) {
                code = MOVIE_STATUS_OK;
            } else if (index == 0u && decoder->output_ready != 0u &&
                       decoder->output_announced != 0u) {
                decoder->output_ready = 0u;
                decoder->output_announced = 0u;
                decoder->output_bytes = 0u;
                decoder->output_pts = 0;
                if (decoder->eos_registered != 0u) {
                    // Every real PCM output is now delivered; the AAC zero-size
                    // marker becomes the next and only output record.
                    decoder->eos_marker_ready = 1u;
                    signal_mask |= MOVIE_EVENT_OUTPUT_BIT;
                } else if (decoder->lifecycle == MOVIE_DECODER_STARTED &&
                           !decoder->input_acquired) {
                    signal_mask |= MOVIE_EVENT_INPUT_BIT;
                }
                code = MOVIE_STATUS_OK;
            } else {
                code = MOVIE_STATUS_INVALID;
            }
        }
    }
    if (notify && signal_mask != 0u)
        decoder_event_prepare_locked(object, cookie, signal_mask, 0u, false, &event_plan);
    pthread_mutex_unlock(&g_movie_lock);
    decoder_event_deliver(c, &event_plan);
    return code;
}

static uint32_t decoder_register_events(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t events = ARG(1);
    uint32_t ptr[4] = {0u, 0u, 0u, 0u};
    uint32_t signal_fn = 0u;
    uint32_t clear_fn = 0u;
    uint64_t cookie = 0u;
    bool any = false;
    bool bad = false;
    MovieDecoderState *decoder;
    uint32_t i;
    uint32_t code = MOVIE_STATUS_STATE;

    (void)c;
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    if (decoder == NULL) {
        code = MOVIE_STATUS_STATE;
        goto unlock;
    }
    // Register is not a producer and prepares no delivery.  A pinned Signal/
    // Clear owns the current EventType* set, so replace/unregister stays STATE
    // until decoder_event_deliver has released that pin; no active event is freed.
    if (decoder->configuring != 0u || decoder->notifying != 0u) {
        code = MOVIE_STATUS_STATE;
        goto unlock;
    }
    cookie = decoder->cookie;
    if (events == 0u) {
        for (i = 0u; i < 4u; i++) decoder->events[i] = 0u;
        decoder->event_signal_fn = 0u;
        decoder->event_clear_fn = 0u;
        decoder->events_set = 0u;
        code = MOVIE_STATUS_OK;
        goto unlock;
    }
    if (!decoder_guest_span(events, MOVIE_EVENT_STRUCT_BYTES, MHGU_AOT_PERM_R,
                            "DecoderEvents")) {
        code = MOVIE_STATUS_STATE;
        goto unlock;
    }
    for (i = 0u; i < 4u; i++) {
        ptr[i] = LD32(events + 4u * i);
        if (ptr[i] != 0u) {
            any = true;
            if (!decoder_guest_span(ptr[i], MOVIE_EVENT_READABLE_BYTES, MHGU_AOT_PERM_R,
                                    "event"))
                bad = true;
        }
    }
    // A validated non-null list still needs symbol lookup and the
    // cookie check below before publishing any event pointers.
    if (!bad) code = MOVIE_STATUS_OK;
unlock:
    pthread_mutex_unlock(&g_movie_lock);
    if (code != MOVIE_STATUS_OK || events == 0u) return code;
    if (any) {
        signal_fn = loader_find_symbol(MOVIE_SIGNAL_EVENT_SYMBOL);
        clear_fn = loader_find_symbol(MOVIE_CLEAR_EVENT_SYMBOL);
        if (signal_fn == 0u || clear_fn == 0u) {
            LOG("[movie] Decoder %08x RegisterClientEvents: real SignalEvent/ClearEvent symbol is "
                "missing (signal %08x clear %08x); no registration is stored\n", object, signal_fn,
                clear_fn);
            return MOVIE_STATUS_STATE;
        }
    }
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    if (decoder == NULL || decoder->cookie != cookie || decoder->configuring != 0u ||
        decoder->notifying != 0u) {
        code = MOVIE_STATUS_STATE;
    } else {
        for (i = 0u; i < 4u; i++) decoder->events[i] = ptr[i];
        decoder->event_signal_fn = signal_fn;
        decoder->event_clear_fn = clear_fn;
        decoder->events_set = any ? 1u : 0u;
        code = MOVIE_STATUS_OK;
        if (spend(&g_io_hits, 8u))
            LOG("[movie] Decoder %08x events registered at guest %08x: %08x %08x %08x %08x "
                "(real SignalEvent %08x ClearEvent %08x)\n", object, events, ptr[0], ptr[1],
                ptr[2], ptr[3], signal_fn, clear_fn);
    }
    pthread_mutex_unlock(&g_movie_lock);
    return code;
}

static uint32_t decoder_get_last_error(Cpu *c) {
    uint32_t object = ARG(0);
    MovieDecoderState *decoder;
    uint32_t code;

    (void)c;
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    code = decoder != NULL ? (uint32_t)decoder->last_native_error : MOVIE_STATUS_STATE;
    pthread_mutex_unlock(&g_movie_lock);
    return code;
}

static void decoder_destroy(Cpu *c, bool deleting) {
    uint32_t object = ARG(0);
    MovieDecoderState snapshots[MOVIE_SLOTS];
    uint32_t count = 0u;
    uint32_t i;
    bool failed = false;

    if (object == 0u) {
        if (spend(&g_life_hits, 8u))
            LOG("[movie] Decoder destructor got this=0; no native owner and no guest free is "
                "fabricated\n");
        RET(0);
        return;
    }
    pthread_mutex_lock(&g_movie_lock);
    /* Fail closed before detaching anything: a configuring record belongs to an
     * in-flight Configure/Stop guest call that also runs with g_movie_lock
     * unlocked.  No slot or owner may be cleared before this check. */
    for (i = 0u; i < MOVIE_SLOTS; i++) {
        const MovieSlot *slot = &g_slots[i];
        if (slot->object != object) continue;
        if (slot->kind != MOVIE_SLOT_DECODER && slot->kind != MOVIE_SLOT_PENDING_DECODER) continue;
        if (slot->u.decoder.configuring != 0u || slot->u.decoder.notifying != 0u) {
            pthread_mutex_unlock(&g_movie_lock);
            FATAL("movie: Decoder %08x destructor re-entered while Configure/Stop or a pinned "
                  "Signal/Clear guest call owns the record; concurrent destruction is not "
                  "supported; every slot and owner is retained\n", object);
        }
    }
    for (i = 0u; i < MOVIE_SLOTS; i++) {
        MovieSlot *slot = &g_slots[i];
        if (slot->object != object) continue;
        if (slot->kind != MOVIE_SLOT_DECODER && slot->kind != MOVIE_SLOT_PENDING_DECODER) continue;
        if (count == MOVIE_SLOTS) {
            pthread_mutex_unlock(&g_movie_lock);
            FATAL("movie: Decoder %08x has more native records than slots\n", object);
        }
        snapshots[count++] = slot->u.decoder;
        memset(slot, 0, sizeof *slot);
    }
    pthread_mutex_unlock(&g_movie_lock);
    if (count == 0u) {
        if (spend(&g_life_hits, 8u))
            LOG("[movie] Decoder destructor on %08x: no registered native Decoder record; no global "
                "delete is fabricated\n", object);
        RET(0);
        return;
    }
    for (i = 0u; i < count; i++) {
        if (!decoder_cleanup(c, &snapshots[i])) {
            failed = true;
            decoder_keep_pending(object, &snapshots[i]);
        }
    }
    if (!deleting) {
        if (failed && spend(&g_life_hits, 8u))
            LOG("[movie] Decoder %08x D1 kept a PENDING owner; guest buffers/slots are retained\n",
                object);
        RET(object);
        return;
    }
    if (failed)
        FATAL("movie: Decoder %08x deleting destructor: native cleanup failed; the PENDING owner and "
              "the guest object stay unfreed\n", object);
    {
        uint32_t del = loader_find_symbol("_ZdlPv");
        Cpu saved;
        if (del == 0u)
            FATAL("movie: Decoder %08x deleting destructor: _ZdlPv is not provided by any loaded "
                  "module; no free is fabricated\n", object);
        if (spend(&g_life_hits, 8u))
            LOG("[movie] Decoder %08x deleting destructor: native cleanup complete; calling the real "
                "global guest delete _ZdlPv at %08x\n", object, del);
        saved = *c;
        c->r[0] = object;
        guest_call(c, del);
        *c = saved;
    }
    RET(object);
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
    media->asc_value = 0u;
    media->asc_bytes = 0u;
    media->video = track == 0u ? 1u : 0u;
    media->decoded_video = 0u;
    media->crop_width = 0u;
    media->crop_height = 0u;
    media->y_stride = 0u;
    media->uv_stride = 0u;
    media->y_offset = 0u;
    media->uv_offset = 0u;
    media->source_dir[0] = '\0';
    media->source_dir_valid = 0u;
    media->duration_valid = x->track_duration_valid[track];
    media->duration_us = x->track_duration_us[track];
    media->asc_valid = 0u;
    if (track == 0u) {
        media->width = x->info.width;
        media->height = x->info.height;
        if (x->source_dir_valid != 0u) {
            memcpy(media->source_dir, x->source_dir, sizeof media->source_dir);
            media->source_dir_valid = 1u;
        }
    } else {
        media->sample_rate = x->info.audio_rate;
        media->channels = x->info.audio_channels;
        media->asc_value = x->info.aac_asc_value;
        media->asc_bytes = x->info.aac_asc_bytes;
        media->asc_valid = x->info.aac_asc_bytes == 2u ? 1u : 0u;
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
    x->source_dir[0] = '\0';
    x->source_dir_valid = 0u;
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

    {
        size_t dir_len = strlen(directory);
        if (dir_len >= sizeof x->source_dir) {
            LOG("[movie] %s: catalog directory is longer than the source identity buffer; source "
                "failure 0x%x\n", via, MOVIE_STATUS_FORMAT);
            return source_fail_locked(slot, MOVIE_STATUS_FORMAT);
        }
        memcpy(x->source_dir, directory, dir_len + 1u);
        x->source_dir_valid = 1u;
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
        media->asc_value = 0u;
        media->asc_bytes = 0u;
        media->asc_valid = 0u;
        media->duration_valid = 0u;
        media->duration_us = 0;
        media->decoded_video = 0u;
        media->crop_width = 0u;
        media->crop_height = 0u;
        media->y_stride = 0u;
        media->uv_stride = 0u;
        media->y_offset = 0u;
        media->uv_offset = 0u;
        media->source_dir[0] = '\0';
        media->source_dir_valid = 0u;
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
        } else if (media->decoded_video && strcmp(key, "crop-width") == 0) {
            ST32(out, media->crop_width);
            found = 1u;
        } else if (media->decoded_video && strcmp(key, "crop-height") == 0) {
            ST32(out, media->crop_height);
            found = 1u;
        } else if (media->decoded_video && strcmp(key, "nv12-y-stride") == 0) {
            ST32(out, media->y_stride);
            found = 1u;
        } else if (media->decoded_video && strcmp(key, "nv12-uv-stride") == 0) {
            ST32(out, media->uv_stride);
            found = 1u;
        } else if (media->decoded_video && strcmp(key, "y-offset") == 0) {
            ST32(out, media->y_offset);
            found = 1u;
        } else if (media->decoded_video && strcmp(key, "uv-offset") == 0) {
            ST32(out, media->uv_offset);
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
    if (!page_init_locked()) {
        pthread_mutex_unlock(&g_movie_lock);
        FATAL("movie: Decoder::Decoder cannot form a legal object: the fixed data page failed\n");
    }
    object_reuse_locked(object);
    ST32(object + 0u, MOVIE_DEC_VTABLE_ADDR);
    ST32(object + 4u, 0u);
    slot = alloc_slot_locked(MOVIE_SLOT_DECODER, object);
    if (slot == NULL) {
        pthread_mutex_unlock(&g_movie_lock);
        FATAL("movie: Decoder::Decoder has no free native-context slot (%u total)\n",
              (unsigned)MOVIE_SLOTS);
    }
    memset(&slot->u.decoder, 0, sizeof slot->u.decoder);
    slot->u.decoder.desc_addr = page_desc_addr(slot_index(slot));
    slot->u.decoder.type = type;
    slot->u.decoder.format = format;
    slot->u.decoder.mode = mode;
    if (g_decoder_cookie == ~(uint64_t)0)
        FATAL("movie: Decoder instance generation is exhausted; no cookie can be issued\n");
    slot->u.decoder.cookie = ++g_decoder_cookie;
    slot->u.decoder.lifecycle = MOVIE_DECODER_EMPTY;
    ST32(object + 4u, slot->u.decoder.desc_addr);
    pthread_mutex_unlock(&g_movie_lock);
    if (spend(&g_life_hits, 8u))
        LOG("[movie] Decoder %08x constructed with registers %u/%u/%u; real vtable/descriptor are "
            "ready, but no MediaData is configured, NativeAac is not open and no input/PCM exists\n",
            object, type, format, mode);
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

// ---- Decoder vtable slots 0..18 -----------------------------------------------------------------
// These are the real hle_register tags in the page.  Every public fallback is
// hexadecimal and matches the original wrapper: Configure 0x100c, Start 0x2002,
// Stop 0x2003, every other missing-context method 0x1000.
static void movie_dec_slot_0(Cpu *c) { decoder_destroy(c, false); }
static void movie_dec_slot_1(Cpu *c) { decoder_destroy(c, true); }
static void movie_dec_slot_2(Cpu *c) { RET(decoder_configure(c)); }
static void movie_dec_slot_3(Cpu *c) { RET(decoder_register_events(c)); }
static void movie_dec_slot_4(Cpu *c) {
    RET(decoder_fill_output_format(ARG(0), 0u, ARG(1), false));
}
static void movie_dec_slot_5(Cpu *c) {
    uint32_t object = ARG(0);
    MovieDecoderState *decoder;
    uint64_t cookie = 0u;
    bool signal_input = false;
    MovieEventDelivery event_plan;
    uint32_t status;

    memset(&event_plan, 0, sizeof event_plan);
    pthread_mutex_lock(&g_movie_lock);
    decoder = decoder_get_locked(object, NULL);
    if (decoder == NULL) {
        status = MOVIE_STATUS_START;
    } else if (decoder->configuring != 0u) {
        status = MOVIE_STATUS_START;
    } else {
        cookie = decoder->cookie;
        if (decoder->lifecycle == MOVIE_DECODER_STARTED) {
            status = MOVIE_STATUS_OK;
            if (decoder->input_acquired == 0u && decoder->eos_registered == 0u &&
                decoder_has_output_room_locked(decoder))
                signal_input = true;
        } else if (decoder->lifecycle != MOVIE_DECODER_CONFIGURED) {
            status = MOVIE_STATUS_START;
        } else if (decoder->video != NULL) {
            if (decoder->video_info.visible_width != NATIVE_AVC_VISIBLE_WIDTH ||
                decoder->video_info.visible_height != NATIVE_AVC_VISIBLE_HEIGHT ||
                decoder->host_au == NULL || decoder->input_guest == 0u ||
                decoder->input_capacity < NATIVE_AVC_MIN_AU_BYTES) {
                status = MOVIE_STATUS_START;
            } else {
                decoder->lifecycle = MOVIE_DECODER_STARTED;
                decoder->stopped = 0u;
                decoder->input_acquired = 0u;
                decoder->output_ready = 0u;
                decoder->output_announced = 0u;
                decoder->output_bytes = 0u;
                decoder->output_pts = 0;
                decoder->eos_registered = 0u;
                decoder->eos_pts = 0;
                decoder->eos_marker_ready = 0u;
                decoder->eos_marker_announced = 0u;
                decoder->eos_marker_published = 0u;
                decoder->format_delivered = 0u;
                decoder->video_drained = 0u;
                decoder->video_drain_error = 0u;
                status = MOVIE_STATUS_OK;
                signal_input = true;
            }
        } else if (decoder->aac == NULL || decoder->input_guest == 0u ||
                   decoder->output_guest == 0u) {
            status = MOVIE_STATUS_START;
        } else {
            decoder->lifecycle = MOVIE_DECODER_STARTED;
            decoder->stopped = 0u;
            decoder->input_acquired = 0u;
            decoder->output_ready = 0u;
            decoder->output_announced = 0u;
            decoder->output_bytes = 0u;
            decoder->output_pts = 0;
            decoder->eos_registered = 0u;
            decoder->eos_pts = 0;
            decoder->eos_marker_ready = 0u;
            decoder->eos_marker_announced = 0u;
            decoder->eos_marker_published = 0u;
            decoder->format_delivered = 0u;
            decoder->video_drained = 0u;
            decoder->video_drain_error = 0u;
            status = MOVIE_STATUS_OK;
            signal_input = true;
        }
    }
    if (signal_input)
        decoder_event_prepare_locked(object, cookie, MOVIE_EVENT_INPUT_BIT, 0u, false,
                                     &event_plan);
    pthread_mutex_unlock(&g_movie_lock);
    decoder_event_deliver(c, &event_plan);
    RET(status);
}
static void movie_dec_slot_6(Cpu *c) { RET(decoder_stop_or_reset(c, false)); }
static void movie_dec_slot_7(Cpu *c) { RET(decoder_stop_or_reset(c, true)); }
static void movie_dec_slot_8(Cpu *c) { RET(decoder_flush(c)); }
static void movie_dec_slot_9(Cpu *c) { RET(decoder_acquire_input(c)); }
static void movie_dec_slot_10(Cpu *c) { RET(decoder_get_input_buffer(c)); }
static void movie_dec_slot_11(Cpu *c) { RET(decoder_send_input(c)); }
static void movie_dec_slot_12(Cpu *c) { RET(decoder_acquire_output(c)); }
static void movie_dec_slot_13(Cpu *c) { RET(decoder_get_output_buffer(c)); }
static void movie_dec_slot_14(Cpu *c) { RET(decoder_get_output_size(c)); }
static void movie_dec_slot_15(Cpu *c) { RET(decoder_release_output(c)); }
static void movie_dec_slot_16(Cpu *c) { RET(decoder_get_last_error(c)); }
static void movie_dec_slot_17(Cpu *c) {
    uint32_t object = ARG(0);
    uint32_t index = ARG(1);
    uint32_t media = ARG(3);
    uint32_t status;

    status = decoder_fill_output_format(object, index, media, true);
    if (status != MOVIE_STATUS_OK) {
        RET(status);
        return;
    }
    RET(decoder_get_output_buffer(c));
}
static void movie_dec_slot_18(Cpu *c) {
    RET(decoder_fill_output_format(ARG(0), ARG(1), ARG(2), true));
}
