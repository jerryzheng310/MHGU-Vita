/* Direct-file movie packet store -- real sceIo implementation (see header). */
#include "movie_store.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>

#include <stdlib.h>
#include <string.h>

#define MOVIE_STORE_CLIP_FILE "clip.idx"
#define MOVIE_STORE_VIDEO_FILE "video.h264"
#define MOVIE_STORE_AUDIO_FILE "audio.aac"
#define MOVIE_STORE_PATH_MAX 512u

struct MovieStore {
    int ready;
    int eos;
    SceUID idx_fd;
    SceUID video_fd;
    SceUID audio_fd;
    int idx_open;
    int video_open;
    int audio_open;
    uint32_t flags;
    uint32_t width;
    uint32_t height;
    uint32_t audio_rate;
    uint32_t audio_channels;
    uint32_t video_count;
    uint32_t audio_count;
    uint64_t video_file_bytes;
    uint64_t audio_file_bytes;
    int64_t clip_duration_us;
    uint32_t aac_asc_value;
    uint32_t aac_asc_bytes;
    uint8_t *records;
};

static MovieStoreResult set_result(MovieStoreStatus *result,
                                   MovieStoreResult value, int native_error)
{
    if (result != NULL) {
        result->result = value;
        result->native_error = native_error;
    }
    return value;
}

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64(const uint8_t *p)
{
    return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4) << 32);
}

static int64_t rd_i64(const uint8_t *p)
{
    uint64_t value = rd_u64(p);
    if (value <= (uint64_t)INT64_MAX) {
        return (int64_t)value;
    }
    return -(int64_t)(~value) - 1;
}

static void decode_record(const uint8_t *p, MovieStorePacket *out)
{
    out->offset = rd_u64(p);
    out->size = rd_u64(p + 8);
    out->pts_us = rd_i64(p + 16);
    out->dts_us = rd_i64(p + 24);
    out->duration_us = rd_u32(p + 32);
    out->flags = rd_u32(p + 36);
    out->source_pos = rd_u64(p + 40);
    out->skip_samples = rd_u32(p + 48);
    out->discard_padding = rd_u32(p + 52);
    out->reserved = rd_u32(p + 56);
    out->track_id = rd_u32(p + 60);
}

static int join_path(char *dst, size_t cap, const char *dir, const char *name)
{
    size_t used = 0;
    size_t index = 0;

    if (dst == NULL || dir == NULL || name == NULL || cap == 0u) {
        return 0;
    }
    while (dir[used] != '\0') {
        if (used + 1u >= cap) {
            return 0;
        }
        dst[used] = dir[used];
        used++;
    }
    if (used == 0u || dst[used - 1u] != '/') {
        if (used + 1u >= cap) {
            return 0;
        }
        dst[used] = '/';
        used++;
    }
    while (name[index] != '\0') {
        if (used + 1u >= cap) {
            return 0;
        }
        dst[used] = name[index];
        used++;
        index++;
    }
    dst[used] = '\0';
    return 1;
}

static MovieStoreResult pread_exact(SceUID fd, void *dst, size_t size,
                                    uint64_t offset, int *native_error)
{
    int rc;

    if (native_error != NULL) {
        *native_error = 0;
    }
    if (offset > (uint64_t)INT64_MAX || size > (size_t)UINT32_MAX) {
        return MOVIE_STORE_LOCAL_FORMAT;
    }
    rc = sceIoPread(fd, dst, (SceSize)size, (SceOff)offset);
    if (rc < 0) {
        if (native_error != NULL) {
            *native_error = rc;
        }
        return MOVIE_STORE_NATIVE_IO;
    }
    if ((size_t)rc != size) {
        return MOVIE_STORE_NATIVE_IO;
    }
    return MOVIE_STORE_OK;
}

static MovieStoreResult stat_regular(const char *directory, const char *name,
                                     uint64_t *bytes, int *native_error)
{
    char path[MOVIE_STORE_PATH_MAX];
    SceIoStat st;
    int rc;

    if (!join_path(path, sizeof path, directory, name)) {
        return MOVIE_STORE_LOCAL_FORMAT;
    }
    memset(&st, 0, sizeof st);
    rc = sceIoGetstat(path, &st);
    if (rc < 0) {
        if (native_error != NULL) {
            *native_error = rc;
        }
        return MOVIE_STORE_NATIVE_IO;
    }
    if (native_error != NULL) {
        *native_error = 0;
    }
    if (!SCE_S_ISREG(st.st_mode) || st.st_size < 0) {
        return MOVIE_STORE_LOCAL_FORMAT;
    }
    *bytes = (uint64_t)st.st_size;
    return MOVIE_STORE_OK;
}

/* Validate that the bytes immediately before one raw AAC payload are exactly an
 * ADTS header whose frame length covers that payload.  The store's audio file
 * keeps whole ADTS frames, so packets intentionally skip those headers. */
static MovieStoreResult audio_header(MovieStore *store, uint64_t raw_offset,
                                     uint64_t raw_size, uint32_t *header_bytes,
                                     uint8_t header[7], int *native_error)
{
    int pass;

    for (pass = 0; pass < 2; pass++) {
        uint32_t candidate = (pass == 0) ? 7u : 9u;
        uint64_t header_offset;
        uint8_t h[7];
        uint32_t frame_length;
        uint32_t profile;
        uint32_t frequency_index;
        uint32_t channels;
        MovieStoreResult r;

        if (raw_offset < (uint64_t)candidate) {
            continue;
        }
        header_offset = raw_offset - (uint64_t)candidate;
        r = pread_exact(store->audio_fd, h, sizeof h, header_offset,
                        native_error);
        if (r != MOVIE_STORE_OK) {
            return r;
        }
        if (h[0] != 0xFFu || (h[1] & 0xF6u) != 0xF0u) {
            continue;
        }
        if ((h[1] & 0x01u) != ((candidate == 7u) ? 1u : 0u)) {
            continue;
        }
        frame_length = ((uint32_t)(h[3] & 0x03u) << 11) |
                       ((uint32_t)h[4] << 3) |
                       ((uint32_t)h[5] >> 5);
        if ((uint64_t)frame_length != (uint64_t)candidate + raw_size) {
            continue;
        }
        profile = ((uint32_t)h[2] >> 6) & 0x03u;
        frequency_index = ((uint32_t)h[2] >> 2) & 0x0Fu;
        channels = (((uint32_t)h[2] & 0x01u) << 2) |
                   ((uint32_t)h[3] >> 6);
        if (profile != 1u || frequency_index != 3u || channels != 2u) {
            continue;
        }
        if ((h[6] & 0x03u) != 0u) {
            continue;
        }
        *header_bytes = candidate;
        memcpy(header, h, sizeof h);
        if (native_error != NULL) {
            *native_error = 0;
        }
        return MOVIE_STORE_OK;
    }
    if (native_error != NULL) {
        *native_error = 0;
    }
    return MOVIE_STORE_LOCAL_FORMAT;
}

static MovieStoreResult open_fail(MovieStore **out_store, MovieStore *store,
                                  MovieStoreResult failure, int native_error,
                                  MovieStoreStatus *result)
{
    MovieStoreStatus close_status;
    MovieStoreResult close_result;

    close_status.result = MOVIE_STORE_STATE;
    close_status.native_error = 0;
    close_result = movie_store_close(&store, &close_status);
    if (close_result == MOVIE_STORE_OK) {
        *out_store = NULL;
        return set_result(result, failure, native_error);
    }
    *out_store = store;
    return set_result(result, MOVIE_STORE_NATIVE_IO, close_status.native_error);
}

MovieStoreResult movie_store_open(const char *directory, MovieStore **out_store,
                                  MovieStoreStatus *result)
{
    MovieStore *store = NULL;
    MovieStoreResult failure = MOVIE_STORE_LOCAL_FORMAT;
    MovieStoreResult r;
    uint8_t hdr[MOVIE_STORE_HEADER_BYTES];
    uint8_t first_adts[7] = {0, 0, 0, 0, 0, 0, 0};
    uint32_t flags = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t audio_rate = 0;
    uint32_t audio_channels = 0;
    uint32_t video_count = 0;
    uint32_t audio_count = 0;
    uint32_t packet_bytes = 0;
    uint64_t video_index_offset = 0;
    uint64_t audio_index_offset = 0;
    uint64_t asc_value = 0;
    uint64_t asc_bytes = 0;
    int64_t clip_duration_us = 0;
    uint64_t header_video_bytes = 0;
    uint64_t header_audio_bytes = 0;
    uint64_t actual_video_bytes = 0;
    uint64_t actual_audio_bytes = 0;
    uint64_t idx_size = 0;
    uint64_t total = 0;
    uint64_t rec_bytes = 0;
    uint64_t expected = 0;
    uint64_t video_cursor = 0;
    uint64_t audio_cursor = 0;
    int have_audio = 0;
    int native_error = 0;
    int rc = 0;
    size_t i = 0;
    SceIoStat st;
    char path[MOVIE_STORE_PATH_MAX];

    if (result != NULL) {
        result->result = MOVIE_STORE_STATE;
        result->native_error = 0;
    }
    if (out_store == NULL) {
        return MOVIE_STORE_STATE;
    }
    *out_store = NULL;
    if (directory == NULL || directory[0] == '\0') {
        return set_result(result, MOVIE_STORE_STATE, 0);
    }

    store = (MovieStore *)malloc(sizeof *store);
    if (store == NULL) {
        return set_result(result, MOVIE_STORE_ALLOC, 0);
    }
    memset(store, 0, sizeof *store);
    store->idx_fd = -1;
    store->video_fd = -1;
    store->audio_fd = -1;

    if (!join_path(path, sizeof path, directory, MOVIE_STORE_CLIP_FILE)) {
        goto fail;
    }
    memset(&st, 0, sizeof st);
    rc = sceIoGetstat(path, &st);
    if (rc < 0) {
        native_error = rc;
        failure = MOVIE_STORE_NATIVE_IO;
        goto fail;
    }
    if (!SCE_S_ISREG(st.st_mode) ||
        st.st_size < (SceOff)MOVIE_STORE_HEADER_BYTES) {
        goto fail;
    }
    idx_size = (uint64_t)st.st_size;
    store->idx_fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (store->idx_fd < 0) {
        native_error = (int)store->idx_fd;
        failure = MOVIE_STORE_NATIVE_IO;
        goto fail;
    }
    store->idx_open = 1;
    r = pread_exact(store->idx_fd, hdr, sizeof hdr, 0, &native_error);
    if (r != MOVIE_STORE_OK) {
        failure = r;
        goto fail;
    }

    if (memcmp(hdr, "VMOV", 4u) != 0 ||
        rd_u16(hdr + 4) != (uint16_t)MOVIE_STORE_VERSION ||
        rd_u16(hdr + 6) != (uint16_t)MOVIE_STORE_HEADER_BYTES) {
        goto fail;
    }
    flags = rd_u32(hdr + 8);
    width = rd_u32(hdr + 12);
    height = rd_u32(hdr + 16);
    audio_rate = rd_u32(hdr + 20);
    audio_channels = rd_u32(hdr + 24);
    video_count = rd_u32(hdr + 28);
    audio_count = rd_u32(hdr + 32);
    packet_bytes = rd_u32(hdr + 36);
    clip_duration_us = rd_i64(hdr + 40);
    header_video_bytes = rd_u64(hdr + 48);
    header_audio_bytes = rd_u64(hdr + 56);
    video_index_offset = rd_u64(hdr + 64);
    audio_index_offset = rd_u64(hdr + 72);
    asc_value = rd_u64(hdr + 80);
    asc_bytes = rd_u64(hdr + 88);

    if ((flags & ~(MOVIE_STORE_HAS_VIDEO | MOVIE_STORE_HAS_AUDIO)) != 0u) {
        goto fail;
    }
    if (((video_count > 0u) ? 1u : 0u) !=
        ((flags & MOVIE_STORE_HAS_VIDEO) ? 1u : 0u)) {
        goto fail;
    }
    if (((audio_count > 0u) ? 1u : 0u) !=
        ((flags & MOVIE_STORE_HAS_AUDIO) ? 1u : 0u)) {
        goto fail;
    }
    if (video_count == 0u && audio_count == 0u) {
        goto fail;
    }
    if (video_count > 0u && (width == 0u || height == 0u)) {
        goto fail;
    }
    if (audio_count > 0u &&
        (audio_rate != 48000u || audio_channels != 2u)) {
        goto fail;
    }
    if (packet_bytes != MOVIE_STORE_RECORD_BYTES) {
        goto fail;
    }
    if (clip_duration_us <= 0) {
        goto fail;
    }
    if (video_index_offset != (uint64_t)MOVIE_STORE_HEADER_BYTES) {
        goto fail;
    }
    if (audio_index_offset !=
        (uint64_t)MOVIE_STORE_HEADER_BYTES +
        (uint64_t)MOVIE_STORE_RECORD_BYTES * (uint64_t)video_count) {
        goto fail;
    }
    total = (uint64_t)video_count + (uint64_t)audio_count;
    if (total > ((UINT64_MAX - (uint64_t)MOVIE_STORE_HEADER_BYTES) /
                 (uint64_t)MOVIE_STORE_RECORD_BYTES)) {
        goto fail;
    }
    rec_bytes = total * (uint64_t)MOVIE_STORE_RECORD_BYTES;
    expected = (uint64_t)MOVIE_STORE_HEADER_BYTES + rec_bytes;
    if (expected != idx_size) {
        goto fail;
    }
    if (rec_bytes > (uint64_t)UINT32_MAX ||
        rec_bytes > (uint64_t)SIZE_MAX) {
        failure = MOVIE_STORE_ALLOC;
        goto fail;
    }

    if (video_count > 0u) {
        r = stat_regular(directory, MOVIE_STORE_VIDEO_FILE,
                         &actual_video_bytes, &native_error);
        if (r != MOVIE_STORE_OK) {
            failure = r;
            goto fail;
        }
        if (actual_video_bytes == 0u ||
            actual_video_bytes != header_video_bytes) {
            goto fail;
        }
        if (!join_path(path, sizeof path, directory, MOVIE_STORE_VIDEO_FILE)) {
            goto fail;
        }
        store->video_fd = sceIoOpen(path, SCE_O_RDONLY, 0);
        if (store->video_fd < 0) {
            native_error = (int)store->video_fd;
            failure = MOVIE_STORE_NATIVE_IO;
            goto fail;
        }
        store->video_open = 1;
    } else if (header_video_bytes != 0u) {
        goto fail;
    }

    if (audio_count > 0u) {
        r = stat_regular(directory, MOVIE_STORE_AUDIO_FILE,
                         &actual_audio_bytes, &native_error);
        if (r != MOVIE_STORE_OK) {
            failure = r;
            goto fail;
        }
        if (actual_audio_bytes == 0u ||
            actual_audio_bytes != header_audio_bytes) {
            goto fail;
        }
        if (!join_path(path, sizeof path, directory, MOVIE_STORE_AUDIO_FILE)) {
            goto fail;
        }
        store->audio_fd = sceIoOpen(path, SCE_O_RDONLY, 0);
        if (store->audio_fd < 0) {
            native_error = (int)store->audio_fd;
            failure = MOVIE_STORE_NATIVE_IO;
            goto fail;
        }
        store->audio_open = 1;
    } else if (header_audio_bytes != 0u) {
        goto fail;
    }

    store->records = (uint8_t *)malloc((size_t)rec_bytes);
    if (store->records == NULL) {
        failure = MOVIE_STORE_ALLOC;
        goto fail;
    }
    r = pread_exact(store->idx_fd, store->records, (size_t)rec_bytes,
                    (uint64_t)MOVIE_STORE_HEADER_BYTES, &native_error);
    if (r != MOVIE_STORE_OK) {
        failure = r;
        goto fail;
    }

    for (i = 0; i < (size_t)total; i++) {
        MovieStorePacket pkt;
        decode_record(store->records + i * (size_t)MOVIE_STORE_RECORD_BYTES,
                      &pkt);
        if (pkt.reserved != 0u) {
            goto fail;
        }
        if ((pkt.flags &
             ~(MOVIE_STORE_PACKET_KEY | MOVIE_STORE_PACKET_DISCARD)) != 0u) {
            goto fail;
        }
        if (pkt.size == 0u || pkt.size > (uint64_t)UINT32_MAX) {
            goto fail;
        }
        if (pkt.offset > (uint64_t)INT64_MAX ||
            pkt.size > (uint64_t)INT64_MAX - pkt.offset) {
            goto fail;
        }
        if ((uint64_t)i < (uint64_t)video_count) {
            uint64_t end;
            if (pkt.track_id != MOVIE_STORE_TRACK_VIDEO) {
                goto fail;
            }
            if (pkt.offset > actual_video_bytes ||
                pkt.size > actual_video_bytes - pkt.offset) {
                goto fail;
            }
            if (pkt.offset != video_cursor) {
                goto fail;
            }
            end = pkt.offset + pkt.size;
            video_cursor = end;
        } else {
            uint32_t header_bytes = 0;
            uint8_t adts[7];
            uint64_t end;
            if (pkt.track_id != MOVIE_STORE_TRACK_AUDIO) {
                goto fail;
            }
            if (pkt.offset > actual_audio_bytes ||
                pkt.size > actual_audio_bytes - pkt.offset) {
                goto fail;
            }
            r = audio_header(store, pkt.offset, pkt.size, &header_bytes, adts,
                             &native_error);
            if (r != MOVIE_STORE_OK) {
                failure = r;
                goto fail;
            }
            if (!have_audio) {
                if (pkt.offset != (uint64_t)header_bytes) {
                    goto fail;
                }
                have_audio = 1;
                memcpy(first_adts, adts, sizeof adts);
            } else if (pkt.offset !=
                       audio_cursor + (uint64_t)header_bytes) {
                goto fail;
            }
            end = pkt.offset + pkt.size;
            audio_cursor = end;
        }
    }
    if (video_cursor != actual_video_bytes) {
        goto fail;
    }
    if (audio_cursor != actual_audio_bytes) {
        goto fail;
    }

    if (audio_count > 0u) {
        uint32_t profile = ((uint32_t)first_adts[2] >> 6) & 0x03u;
        uint32_t frequency_index = ((uint32_t)first_adts[2] >> 2) & 0x0Fu;
        uint32_t channels = (((uint32_t)first_adts[2] & 0x01u) << 2) |
                            ((uint32_t)first_adts[3] >> 6);
        /* ADTS profile encodes AudioObjectType minus one; LC raw profile1 -> AOT2 */
        uint32_t asc_bits = ((profile + 1u) << 11) |
                            (frequency_index << 7) |
                            (channels << 3);
        uint32_t asc_le = (asc_bits >> 8) |
                          ((asc_bits & 0xFFu) << 8);
        if (profile != 1u || frequency_index != 3u || channels != 2u) {
            goto fail;
        }
        if (asc_bytes != 2u || asc_value != (uint64_t)asc_le ||
            asc_value > (uint64_t)UINT32_MAX) {
            goto fail;
        }
        store->aac_asc_value = (uint32_t)asc_value;
        store->aac_asc_bytes = 2u;
    } else if (asc_bytes != 0u || asc_value != 0u) {
        goto fail;
    }

    store->flags = flags;
    store->width = width;
    store->height = height;
    store->audio_rate = audio_rate;
    store->audio_channels = audio_channels;
    store->video_count = video_count;
    store->audio_count = audio_count;
    store->video_file_bytes = actual_video_bytes;
    store->audio_file_bytes = actual_audio_bytes;
    store->clip_duration_us = clip_duration_us;
    store->ready = 1;
    *out_store = store;
    return set_result(result, MOVIE_STORE_OK, 0);

fail:
    return open_fail(out_store, store, failure, native_error, result);
}

MovieStoreResult movie_store_info(const MovieStore *store, MovieStoreInfo *out,
                                  MovieStoreStatus *result)
{
    if (store == NULL || !store->ready || out == NULL) {
        return set_result(result, MOVIE_STORE_STATE, 0);
    }
    out->clip_duration_us = store->clip_duration_us;
    out->flags = store->flags;
    out->width = store->width;
    out->height = store->height;
    out->audio_rate = store->audio_rate;
    out->audio_channels = store->audio_channels;
    out->video_count = store->video_count;
    out->audio_count = store->audio_count;
    out->video_file_bytes = store->video_file_bytes;
    out->audio_file_bytes = store->audio_file_bytes;
    out->aac_asc_value = store->aac_asc_value;
    out->aac_asc_bytes = store->aac_asc_bytes;
    return set_result(result, MOVIE_STORE_OK, 0);
}

MovieStoreResult movie_store_get_packet(MovieStore *store, uint32_t track,
                                        uint32_t index, MovieStorePacket *out,
                                        MovieStoreStatus *result)
{
    uint32_t count;
    size_t base;

    if (store == NULL || !store->ready || out == NULL) {
        return set_result(result, MOVIE_STORE_STATE, 0);
    }
    if (track == MOVIE_STORE_TRACK_VIDEO) {
        count = store->video_count;
        base = 0;
    } else if (track == MOVIE_STORE_TRACK_AUDIO) {
        count = store->audio_count;
        base = (size_t)store->video_count;
    } else {
        return set_result(result, MOVIE_STORE_RANGE, 0);
    }
    if (index >= count) {
        store->eos = 1;
        return set_result(result, MOVIE_STORE_RANGE, 0);
    }
    decode_record(store->records +
                  (base + (size_t)index) * (size_t)MOVIE_STORE_RECORD_BYTES,
                  out);
    return set_result(result, MOVIE_STORE_OK, 0);
}

MovieStoreResult movie_store_read_packet(MovieStore *store, uint32_t track,
                                         uint32_t index, void *dst,
                                         uint32_t capacity, uint32_t *bytes_read,
                                         MovieStoreStatus *result)
{
    MovieStorePacket packet;
    MovieStoreResult r;
    SceUID fd;
    int fd_open;
    int rc;

    if (bytes_read != NULL) {
        *bytes_read = 0;
    }
    if (store == NULL || !store->ready || dst == NULL || bytes_read == NULL) {
        return set_result(result, MOVIE_STORE_STATE, 0);
    }
    r = movie_store_get_packet(store, track, index, &packet, NULL);
    if (r != MOVIE_STORE_OK) {
        return set_result(result, r, 0);
    }
    if (packet.size > (uint64_t)capacity) {
        return set_result(result, MOVIE_STORE_RANGE, 0);
    }
    if (track == MOVIE_STORE_TRACK_VIDEO) {
        fd = store->video_fd;
        fd_open = store->video_open;
    } else {
        fd = store->audio_fd;
        fd_open = store->audio_open;
    }
    if (!fd_open) {
        return set_result(result, MOVIE_STORE_STATE, 0);
    }
    rc = sceIoPread(fd, dst, (SceSize)packet.size, (SceOff)packet.offset);
    if (rc < 0) {
        return set_result(result, MOVIE_STORE_NATIVE_IO, rc);
    }
    *bytes_read = (uint32_t)rc;
    if ((uint64_t)rc != packet.size) {
        return set_result(result, MOVIE_STORE_NATIVE_IO, 0);
    }
    return set_result(result, MOVIE_STORE_OK, 0);
}

MovieStoreResult movie_store_read_audio_frame(MovieStore *store, uint32_t index,
                                              void *dst, uint32_t capacity,
                                              uint32_t *bytes_read,
                                              MovieStoreStatus *result)
{
    MovieStorePacket packet;
    MovieStoreResult r;
    uint32_t header_bytes = 0;
    uint8_t header[7] = {0, 0, 0, 0, 0, 0, 0};
    uint64_t frame_offset;
    uint64_t frame_size;
    int native_error = 0;
    int rc;

    if (bytes_read != NULL) {
        *bytes_read = 0;
    }
    if (store == NULL || !store->ready || dst == NULL || bytes_read == NULL) {
        return set_result(result, MOVIE_STORE_STATE, 0);
    }
    r = movie_store_get_packet(store, MOVIE_STORE_TRACK_AUDIO, index, &packet,
                               NULL);
    if (r != MOVIE_STORE_OK) {
        return set_result(result, r, 0);
    }
    if (!store->audio_open) {
        return set_result(result, MOVIE_STORE_STATE, 0);
    }
    r = audio_header(store, packet.offset, packet.size, &header_bytes, header,
                     &native_error);
    if (r != MOVIE_STORE_OK) {
        return set_result(result, r, native_error);
    }

    /* packet.offset is the raw payload offset; the original ADTS header sits
     * immediately before it.  audio_header already proved that the stored
     * frame length covers exactly header_bytes + packet.size. */
    if (packet.offset < (uint64_t)header_bytes) {
        return set_result(result, MOVIE_STORE_LOCAL_FORMAT, 0);
    }
    frame_offset = packet.offset - (uint64_t)header_bytes;
    if (packet.size > (uint64_t)UINT32_MAX - (uint64_t)header_bytes) {
        return set_result(result, MOVIE_STORE_RANGE, 0);
    }
    frame_size = packet.size + (uint64_t)header_bytes;
    if (frame_offset > (uint64_t)INT64_MAX ||
        frame_size > (uint64_t)INT64_MAX - frame_offset ||
        frame_size > (uint64_t)SIZE_MAX ||
        frame_size > (uint64_t)UINT32_MAX) {
        return set_result(result, MOVIE_STORE_RANGE, 0);
    }
    if (frame_size > (uint64_t)capacity) {
        return set_result(result, MOVIE_STORE_RANGE, 0);
    }

    rc = sceIoPread(store->audio_fd, dst, (SceSize)frame_size,
                    (SceOff)frame_offset);
    if (rc < 0) {
        return set_result(result, MOVIE_STORE_NATIVE_IO, rc);
    }
    *bytes_read = (uint32_t)rc;
    if ((uint64_t)rc != frame_size) {
        return set_result(result, MOVIE_STORE_NATIVE_IO, 0);
    }
    return set_result(result, MOVIE_STORE_OK, 0);
}

MovieStoreResult movie_store_close(MovieStore **store,
                                   MovieStoreStatus *result)
{
    MovieStore *current;
    int first_error = 0;
    int failed = 0;
    int rc;

    if (store == NULL || *store == NULL) {
        return set_result(result, MOVIE_STORE_STATE, 0);
    }
    current = *store;
    current->ready = 0;

    if (current->idx_open) {
        rc = sceIoClose(current->idx_fd);
        if (rc < 0) {
            failed = 1;
            if (first_error == 0) {
                first_error = rc;
            }
        } else {
            current->idx_open = 0;
            current->idx_fd = -1;
        }
    }
    if (current->video_open) {
        rc = sceIoClose(current->video_fd);
        if (rc < 0) {
            failed = 1;
            if (first_error == 0) {
                first_error = rc;
            }
        } else {
            current->video_open = 0;
            current->video_fd = -1;
        }
    }
    if (current->audio_open) {
        rc = sceIoClose(current->audio_fd);
        if (rc < 0) {
            failed = 1;
            if (first_error == 0) {
                first_error = rc;
            }
        } else {
            current->audio_open = 0;
            current->audio_fd = -1;
        }
    }
    if (failed) {
        return set_result(result, MOVIE_STORE_NATIVE_IO, first_error);
    }
    free(current->records);
    free(current);
    *store = NULL;
    return set_result(result, MOVIE_STORE_OK, 0);
}
