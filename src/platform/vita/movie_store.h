/* Direct-file movie packet store for the MHGU Vita runtime.
 *
 * This module owns only the on-device I/O side of a clip that the offline tool
 * tools/mhxx/vita_movie_store.py already validated and copied:
 *
 *   <directory>/clip.idx    little-endian v1 index, 96-byte header + 64-byte records
 *   <directory>/video.h264  native Annex B H.264 access units
 *   <directory>/audio.aac   native ADTS AAC-LC frames
 *
 * Two audio read views are exposed and they are not interchangeable:
 *  - movie_store_read_packet(track==AUDIO) keeps the existing raw-packet
 *    contract: the bytes at packet.offset are the raw AAC payload with the
 *    ADTS header excluded.
 *  - movie_store_read_audio_frame returns the original complete ADTS frame at
 *    that same raw offset: the unchanged 7- or 9-byte header (including any
 *    CRC bytes) followed by the raw payload.  It validates the header already
 *    present in audio.aac and never rebuilds or appends one.
 *
 * It never reads MP4, ROMFS, ffmpeg output or a ZIP/VPK.  It is not a decoder,
 * an Extractor, an AvPlayer, an audio-output path or a guest-handle provider;
 * the future HLE layer may map a host token onto a MovieStore pointer, but the
 * opaque pointer here is not a guest handle.
 *
 * The C reader deliberately does not cast the index bytes onto a packed struct:
 * it reads little-endian fields by hand.  The exposed MovieStorePacket mirrors
 * record 64B layout <QQqqIIQIIII> without depending on ABI packing.
 *
 * Ownership contract (single caller, no concurrent close/read):
 *  - Successful movie_store_open stores the opaque owner and its SceUID FDs in
 *    *out_store.  The caller must call movie_store_close exactly when done.
 *  - SceUID 0 is a valid FD; each FD has its own open flag, so 0 is never used
 *    as a closed sentinel.
 *  - If open fails after acquiring an FD, every acquired FD is closed.  If any
 *    close fails, *out_store is left non-NULL and not ready; the caller must
 *    call movie_store_close later and must not read it.  If all closes succeed,
 *    *out_store is NULL.
 *  - close success clears each successfully closed FD flag, frees the object and
 *    sets *store=NULL.  A close failure returns NATIVE_IO, keeps *store non-NULL
 *    and keeps the failed FD ownership; successfully closed FD flags are cleared
 *    and a later close retries only what remains.  The object is freed only when
 *    every owned FD has been closed successfully.
 *
 * Result/native-error contract:
 *  - result is one of the local outcomes below; native_error is the real
 *    negative sceIoOpen/sceIoGetstat/sceIoPread/sceIoClose rc when the result is
 *    NATIVE_IO, otherwise 0.  A local format/range/alloc/state failure is never
 *    disguised as an SceIo error.
 *  - read_packet with capacity smaller than the packet returns RANGE without
 *    touching dst or filling zeros.  A negative Pread rc is NATIVE_IO with that
 *    real rc; a short Pread is NATIVE_IO (never a successful EOF-filled packet)
 *    and bytes_read reports the actual partial count.
 *  - get_packet past a valid track's end may set an internal EOS observation and
 *    returns RANGE; it does not invent an nnSDK error code.
 */
#ifndef MHGU_VITA_MOVIE_STORE_H
#define MHGU_VITA_MOVIE_STORE_H

#include <stdint.h>

#define MOVIE_STORE_VERSION 1u
#define MOVIE_STORE_HEADER_BYTES 96u
#define MOVIE_STORE_RECORD_BYTES 64u

#define MOVIE_STORE_TRACK_VIDEO 0u
#define MOVIE_STORE_TRACK_AUDIO 1u

#define MOVIE_STORE_PACKET_KEY 0x1u
#define MOVIE_STORE_PACKET_DISCARD 0x2u

#define MOVIE_STORE_HAS_VIDEO 0x1u
#define MOVIE_STORE_HAS_AUDIO 0x2u

typedef enum MovieStoreResult {
    MOVIE_STORE_OK = 0,
    MOVIE_STORE_LOCAL_FORMAT = 1,
    MOVIE_STORE_RANGE = 2,
    MOVIE_STORE_ALLOC = 3,
    MOVIE_STORE_STATE = 4,
    MOVIE_STORE_NATIVE_IO = 5
} MovieStoreResult;

typedef struct MovieStoreStatus {
    MovieStoreResult result;
    int native_error;             /* real negative SceIo rc for NATIVE_IO, else 0 */
} MovieStoreStatus;

typedef struct MovieStoreInfo {
    int64_t clip_duration_us;
    uint32_t flags;               /* MOVIE_STORE_HAS_VIDEO | HAS_AUDIO */
    uint32_t width;
    uint32_t height;
    uint32_t audio_rate;
    uint32_t audio_channels;
    uint32_t video_count;
    uint32_t audio_count;
    uint64_t video_file_bytes;
    uint64_t audio_file_bytes;
    uint32_t aac_asc_value;       /* little-endian value of the 2 ASC bytes */
    uint32_t aac_asc_bytes;
} MovieStoreInfo;

/* Mirrors clip.idx record 64B <QQqqIIQIIII>.  offset/size are in the native
 * elementary-stream file: video.h264 AU range for track 0, raw AAC payload
 * (excluding the ADTS header) for track 1. */
typedef struct MovieStorePacket {
    uint64_t offset;
    uint64_t size;
    int64_t pts_us;
    int64_t dts_us;
    uint32_t duration_us;
    uint32_t flags;               /* MOVIE_STORE_PACKET_KEY / DISCARD */
    uint64_t source_pos;          /* UINT64_MAX when the bake had no source pos */
    uint32_t skip_samples;        /* audio only, 0 for video */
    uint32_t discard_padding;     /* audio only, 0 for video */
    uint32_t reserved;            /* on-disk reserved field, must be 0 */
    uint32_t track_id;            /* 0 video, 1 audio */
} MovieStorePacket;

typedef struct MovieStore MovieStore;

MovieStoreResult movie_store_open(const char *directory, MovieStore **out_store,
                                  MovieStoreStatus *result);
MovieStoreResult movie_store_info(const MovieStore *store, MovieStoreInfo *out,
                                  MovieStoreStatus *result);
MovieStoreResult movie_store_get_packet(MovieStore *store, uint32_t track,
                                        uint32_t index, MovieStorePacket *out,
                                        MovieStoreStatus *result);
MovieStoreResult movie_store_read_packet(MovieStore *store, uint32_t track,
                                         uint32_t index, void *dst,
                                         uint32_t capacity, uint32_t *bytes_read,
                                         MovieStoreStatus *result);
/* Read one audio packet as its original complete ADTS frame (header plus raw
 * payload and original CRC bytes) rather than the raw-packet view above.
 * index is an audio packet index (MOVIE_STORE_TRACK_AUDIO only); audio_header
 * revalidates the bytes immediately before the packet's raw offset.  capacity
 * must hold header_bytes + packet.size or RANGE is returned before dst is
 * written (bytes_read is set to 0 on entry).  A short sceIoPread is
 * NATIVE_IO with the actual partial byte count; a negative rc is NATIVE_IO
 * with that real rc preserved.  The store's existing single-caller serial
 * contract applies; no decoder and no reconstructed header is involved. */
MovieStoreResult movie_store_read_audio_frame(MovieStore *store, uint32_t index,
                                              void *dst, uint32_t capacity,
                                              uint32_t *bytes_read,
                                              MovieStoreStatus *result);
MovieStoreResult movie_store_close(MovieStore **store,
                                   MovieStoreStatus *result);

#endif /* MHGU_VITA_MOVIE_STORE_H */
