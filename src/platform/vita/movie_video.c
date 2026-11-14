/* Source-aware movie video queue/lease layer (see movie_video.h).
 *
 * This file owns no Guest ABI, GXM, CPU CSC, pixel copy, file log, audio path
 * or thread.  The only AU bytes it handles are the caller's submit argument;
 * the temporary MovieStore is closed after its VIDEO record metadata has been
 * copied into this context and before the NativeAvc NV12 decoder is opened. */
#include "movie_video.h"

#include <stdlib.h>
#include <string.h>

#define MV_LEASE_FREE 0u
#define MV_LEASE_QUEUED 1u
#define MV_LEASE_EXTERNAL 2u
#define MV_LEASE_QUARANTINE 3u

typedef struct MovieVideoSource {
    int64_t pts_us;
    uint64_t size;
    uint32_t source_index;
    uint32_t rank;
    uint32_t flags;
    uint32_t accepted;
    uint32_t returned;
} MovieVideoSource;

typedef struct MovieVideoLease {
    uint32_t state;
    uint32_t rank;
    int64_t pts_us;
    uint64_t size;
    NativeAvcFrame native;
} MovieVideoLease;

struct MovieVideo {
    int ready;
    int fatal;
    int input_ended;
    int drained;
    int started;
    uint32_t source_count;
    uint32_t accepted_count;
    uint32_t returned_count;
    uint32_t next_rank;
    uint32_t max_au_bytes;
    int64_t clip_duration_us;
    MovieStore *store;
    NativeAvc *native;
    MovieVideoSource *sources;
    MovieVideoLease leases[NATIVE_AVC_OUT_SLOTS];
    MovieStoreStatus last_store;
    NativeAvcStatus last_native;
};

static uint32_t mv_lease_count_state(const MovieVideo *ctx, uint32_t state)
{
    uint32_t i;
    uint32_t count = 0u;

    if (ctx == NULL) {
        return 0u;
    }
    for (i = 0u; i < NATIVE_AVC_OUT_SLOTS; i++) {
        if (ctx->leases[i].state == state) {
            count++;
        }
    }
    return count;
}

static uint32_t mv_total_leases(const MovieVideo *ctx)
{
    return mv_lease_count_state(ctx, MV_LEASE_QUEUED) +
           mv_lease_count_state(ctx, MV_LEASE_EXTERNAL) +
           mv_lease_count_state(ctx, MV_LEASE_QUARANTINE);
}

static int mv_rank_has_any_lease(const MovieVideo *ctx, uint32_t rank)
{
    uint32_t i;

    if (ctx == NULL) {
        return 0;
    }
    for (i = 0u; i < NATIVE_AVC_OUT_SLOTS; i++) {
        if (ctx->leases[i].state != MV_LEASE_FREE &&
            ctx->leases[i].rank == rank) {
            return 1;
        }
    }
    return 0;
}

static int mv_free_lease_index(const MovieVideo *ctx, uint32_t *index)
{
    uint32_t i;

    if (ctx == NULL || index == NULL) {
        return 0;
    }
    for (i = 0u; i < NATIVE_AVC_OUT_SLOTS; i++) {
        if (ctx->leases[i].state == MV_LEASE_FREE) {
            *index = i;
            return 1;
        }
    }
    return 0;
}

static void mv_status_init(MovieVideoStatus *status)
{
    if (status == NULL) {
        return;
    }
    memset(status, 0, sizeof *status);
    status->result = MOVIE_VIDEO_STATE;
    status->stage = MOVIE_VIDEO_STAGE_NONE;
}

static MovieVideoResult mv_status_finish(MovieVideoStatus *status,
                                         const MovieVideo *ctx,
                                         MovieVideoResult result,
                                         MovieVideoStage stage)
{
    if (status != NULL) {
        status->result = result;
        status->stage = stage;
        if (ctx != NULL) {
            status->store = ctx->last_store;
            status->native = ctx->last_native;
            status->ready = ctx->ready;
            status->fatal = ctx->fatal;
            status->input_ended = ctx->input_ended;
            status->drained = ctx->drained;
            status->source_count = ctx->source_count;
            status->accepted_count = ctx->accepted_count;
            status->returned_count = ctx->returned_count;
            status->queued_count =
                mv_lease_count_state(ctx, MV_LEASE_QUEUED);
            status->external_count =
                mv_lease_count_state(ctx, MV_LEASE_EXTERNAL);
            status->next_rank = ctx->next_rank;
        }
    }
    return result;
}

static int mv_source_compare(const void *left, const void *right)
{
    const MovieVideoSource *a = (const MovieVideoSource *)left;
    const MovieVideoSource *b = (const MovieVideoSource *)right;

    if (a->pts_us < b->pts_us) {
        return -1;
    }
    if (a->pts_us > b->pts_us) {
        return 1;
    }
    return 0;
}

static int mv_find_source(const MovieVideo *ctx, int64_t pts_us,
                          uint32_t size, uint32_t *out_rank)
{
    uint32_t lo = 0u;
    uint32_t hi;

    if (ctx == NULL || ctx->sources == NULL || out_rank == NULL) {
        return 0;
    }
    hi = ctx->source_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;

        if (ctx->sources[mid].pts_us < pts_us) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo >= ctx->source_count ||
        ctx->sources[lo].pts_us != pts_us ||
        ctx->sources[lo].size != (uint64_t)size) {
        return 0;
    }
    *out_rank = ctx->sources[lo].rank;
    return 1;
}

static uint32_t mv_contiguous_queued(const MovieVideo *ctx, uint32_t start)
{
    uint32_t rank = start;
    uint32_t count = 0u;

    if (ctx == NULL) {
        return 0u;
    }
    while (rank < ctx->source_count) {
        uint32_t i;
        int found = 0;

        for (i = 0u; i < NATIVE_AVC_OUT_SLOTS; i++) {
            if (ctx->leases[i].state == MV_LEASE_QUEUED &&
                ctx->leases[i].rank == rank) {
                found = 1;
                break;
            }
        }
        if (!found) {
            break;
        }
        count++;
        rank++;
    }
    return count;
}

/* Reorder-window exhaustion is a real failure: four internally queued real
 * frames hide next_rank, and none of those queued frames can be released
 * without first acquiring next_rank.  External leases are excluded because the
 * caller can release one, freeing a native slot for the missing rank. */
static int mv_gap_exhausted(const MovieVideo *ctx)
{
    if (ctx == NULL || ctx->next_rank >= ctx->source_count) {
        return 0;
    }
    if (mv_lease_count_state(ctx, MV_LEASE_QUEUED) !=
        NATIVE_AVC_OUT_SLOTS) {
        return 0;
    }
    if (mv_lease_count_state(ctx, MV_LEASE_EXTERNAL) != 0u ||
        mv_lease_count_state(ctx, MV_LEASE_QUARANTINE) != 0u) {
        return 0;
    }
    return mv_rank_has_any_lease(ctx, ctx->next_rank) ? 0 : 1;
}

/* Store one real NativeAvcFrame lease.  The tag is the sole rank authority;
 * it is never compared with the submit that happened to produce this frame.
 * A bad tag keeps the real lease in a quarantine record so native close can
 * still release the exact slot/generation token. */
static MovieVideoResult mv_take_native_frame(MovieVideo *ctx,
                                             const NativeAvcFrame *frame)
{
    MovieVideoSource *src;
    MovieVideoLease *lease;
    uint64_t tag;
    uint32_t index;
    uint32_t rank;

    if (ctx == NULL || frame == NULL) {
        return MOVIE_VIDEO_STATE;
    }
    if (!mv_free_lease_index(ctx, &index)) {
        ctx->fatal = 1;
        return MOVIE_VIDEO_STATE;
    }
    tag = ((uint64_t)frame->pts_upper << 32) | (uint64_t)frame->pts_lower;
    if (frame->pts_upper != 0u || tag == 0u ||
        tag > (uint64_t)ctx->source_count) {
        goto invalid;
    }
    rank = (uint32_t)(tag - 1u);
    src = &ctx->sources[rank];
    if (!src->accepted || src->returned ||
        mv_rank_has_any_lease(ctx, rank)) {
        goto invalid;
    }
    if (frame->slot >= NATIVE_AVC_OUT_SLOTS || frame->data == NULL ||
        frame->data_bytes != NATIVE_AVC_NV12_FRAME_BYTES) {
        goto invalid;
    }

    lease = &ctx->leases[index];
    memset(lease, 0, sizeof *lease);
    lease->state = MV_LEASE_QUEUED;
    lease->rank = rank;
    lease->pts_us = src->pts_us;
    lease->size = src->size;
    lease->native = *frame;
    src->returned = 1u;
    ctx->returned_count++;
    if (mv_gap_exhausted(ctx)) {
        ctx->fatal = 1;
    }
    return MOVIE_VIDEO_OK;

invalid:
    lease = &ctx->leases[index];
    memset(lease, 0, sizeof *lease);
    lease->state = MV_LEASE_QUARANTINE;
    lease->native = *frame;
    ctx->fatal = 1;
    return MOVIE_VIDEO_FORMAT;
}

/* Complete one failed open.  The temporary store is closed exactly here; if
 * that close fails the real MovieStore pointer stays in the retained context. */
static MovieVideoResult mv_open_fail_before_native(
    MovieVideo *ctx, MovieVideo **out, MovieVideoStatus *status,
    MovieVideoResult result, MovieVideoStage stage,
    const MovieStoreStatus *root_store)
{
    MovieStoreStatus close_status;
    MovieStoreResult close_result;

    if (ctx == NULL || out == NULL) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE, stage);
    }
    if (ctx->native != NULL) {
        /* Not expected on this path; retaining is safer than losing an owner. */
        *out = ctx;
        return mv_status_finish(status, ctx, result, stage);
    }
    if (ctx->store != NULL) {
        memset(&close_status, 0, sizeof close_status);
        close_result = movie_store_close(&ctx->store, &close_status);
        ctx->last_store = close_status;
        if (close_result != MOVIE_STORE_OK) {
            if (status != NULL) {
                mv_status_finish(status, ctx, result, stage);
                if (root_store != NULL) {
                    status->store = *root_store;
                }
                status->cleanup_error = close_status.native_error;
                status->cleanup_stage =
                    MOVIE_VIDEO_STAGE_OPEN_STORE_CLOSE;
            }
            *out = ctx;
            return result;
        }
    }
    if (status != NULL) {
        mv_status_finish(status, ctx, result, stage);
        if (root_store != NULL) {
            status->store = *root_store;
        }
    }
    free(ctx->sources);
    memset(ctx, 0, sizeof *ctx);
    free(ctx);
    *out = NULL;
    return result;
}

MovieVideoResult movie_video_open(const char *directory, MovieVideo **out,
                                  MovieVideoStatus *status)
{
    MovieVideo *ctx;
    MovieStoreInfo store_info;
    MovieStoreStatus store_status;
    MovieStoreResult store_result;
    NativeAvcStatus native_status;
    NativeAvcResult native_result;
    uint64_t max_size = 0u;
    uint32_t native_max_au;
    uint32_t i;

    mv_status_init(status);
    if (out == NULL) {
        return mv_status_finish(status, NULL, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_OPEN_VALIDATE);
    }
    /* The caller must initialize *out to NULL.  A non-NULL value may be a
     * retained real owner awaiting movie_video_close and is never clobbered. */
    if (*out != NULL) {
        return mv_status_finish(status, NULL, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_OPEN_VALIDATE);
    }
    if (directory == NULL || directory[0] == '\0') {
        return mv_status_finish(status, NULL, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_OPEN_VALIDATE);
    }

    ctx = (MovieVideo *)calloc(1u, sizeof *ctx);
    if (ctx == NULL) {
        return mv_status_finish(status, NULL, MOVIE_VIDEO_ALLOC,
                                MOVIE_VIDEO_STAGE_OPEN_ALLOC);
    }

    memset(&store_status, 0, sizeof store_status);
    store_result = movie_store_open(directory, &ctx->store, &store_status);
    ctx->last_store = store_status;
    if (store_result != MOVIE_STORE_OK) {
        return mv_open_fail_before_native(
            ctx, out, status, MOVIE_VIDEO_STORE,
            MOVIE_VIDEO_STAGE_OPEN_STORE, &store_status);
    }

    memset(&store_info, 0, sizeof store_info);
    memset(&store_status, 0, sizeof store_status);
    store_result = movie_store_info(ctx->store, &store_info, &store_status);
    ctx->last_store = store_status;
    if (store_result != MOVIE_STORE_OK) {
        return mv_open_fail_before_native(
            ctx, out, status, MOVIE_VIDEO_STORE,
            MOVIE_VIDEO_STAGE_OPEN_INFO, &store_status);
    }
    if (store_info.video_count == 0u ||
        (store_info.flags & MOVIE_STORE_HAS_VIDEO) == 0u ||
        store_info.width != NATIVE_AVC_VISIBLE_WIDTH ||
        store_info.height != NATIVE_AVC_VISIBLE_HEIGHT) {
        return mv_open_fail_before_native(
            ctx, out, status, MOVIE_VIDEO_FORMAT,
            MOVIE_VIDEO_STAGE_OPEN_INFO, &store_status);
    }
    if (store_info.video_count > MOVIE_VIDEO_MAX_SOURCES) {
        return mv_open_fail_before_native(
            ctx, out, status, MOVIE_VIDEO_RANGE,
            MOVIE_VIDEO_STAGE_OPEN_INFO, &store_status);
    }

    ctx->source_count = store_info.video_count;
    ctx->clip_duration_us = store_info.clip_duration_us;
    if ((size_t)store_info.video_count >
        SIZE_MAX / sizeof(*ctx->sources)) {
        return mv_open_fail_before_native(
            ctx, out, status, MOVIE_VIDEO_RANGE,
            MOVIE_VIDEO_STAGE_OPEN_ALLOC, &store_status);
    }
    ctx->sources = (MovieVideoSource *)calloc(
        (size_t)store_info.video_count, sizeof(*ctx->sources));
    if (ctx->sources == NULL) {
        return mv_open_fail_before_native(
            ctx, out, status, MOVIE_VIDEO_ALLOC,
            MOVIE_VIDEO_STAGE_OPEN_ALLOC, &store_status);
    }

    for (i = 0u; i < store_info.video_count; i++) {
        MovieStorePacket packet;

        memset(&packet, 0, sizeof packet);
        memset(&store_status, 0, sizeof store_status);
        store_result = movie_store_get_packet(
            ctx->store, MOVIE_STORE_TRACK_VIDEO, i, &packet, &store_status);
        ctx->last_store = store_status;
        if (store_result != MOVIE_STORE_OK) {
            return mv_open_fail_before_native(
                ctx, out, status, MOVIE_VIDEO_STORE,
                MOVIE_VIDEO_STAGE_OPEN_RECORDS, &store_status);
        }
        if (packet.track_id != MOVIE_STORE_TRACK_VIDEO ||
            packet.size == 0u) {
            return mv_open_fail_before_native(
                ctx, out, status, MOVIE_VIDEO_FORMAT,
                MOVIE_VIDEO_STAGE_OPEN_RECORDS, &store_status);
        }
        if (packet.size > (uint64_t)UINT32_MAX ||
            packet.size > (uint64_t)SIZE_MAX ||
            packet.size > (uint64_t)NATIVE_AVC_MAX_AU_BYTES) {
            return mv_open_fail_before_native(
                ctx, out, status, MOVIE_VIDEO_RANGE,
                MOVIE_VIDEO_STAGE_OPEN_RECORDS, &store_status);
        }
        ctx->sources[i].pts_us = packet.pts_us;
        ctx->sources[i].size = packet.size;
        ctx->sources[i].source_index = i;
        ctx->sources[i].flags = packet.flags;
        ctx->sources[i].rank = i;
        ctx->sources[i].accepted = 0u;
        ctx->sources[i].returned = 0u;
        if (packet.size > max_size) {
            max_size = packet.size;
        }
    }
    ctx->max_au_bytes = (uint32_t)max_size;

    qsort(ctx->sources, (size_t)ctx->source_count,
          sizeof(*ctx->sources), mv_source_compare);
    for (i = 1u; i < ctx->source_count; i++) {
        if (ctx->sources[i - 1u].pts_us == ctx->sources[i].pts_us) {
            return mv_open_fail_before_native(
                ctx, out, status, MOVIE_VIDEO_FORMAT,
                MOVIE_VIDEO_STAGE_OPEN_SORT, &store_status);
        }
    }
    for (i = 0u; i < ctx->source_count; i++) {
        ctx->sources[i].rank = i;
    }

    /* The temporary store has supplied all metadata this layer needs.  It must
     * really close before native_avc_open_nv12; a failed close keeps the real
     * MovieStore owner in the non-ready context for movie_video_close retry. */
    memset(&store_status, 0, sizeof store_status);
    store_result = movie_store_close(&ctx->store, &store_status);
    ctx->last_store = store_status;
    if (store_result != MOVIE_STORE_OK) {
        if (status != NULL) {
            mv_status_finish(status, ctx, MOVIE_VIDEO_STORE,
                             MOVIE_VIDEO_STAGE_OPEN_STORE_CLOSE);
            status->cleanup_error = store_status.native_error;
            status->cleanup_stage =
                MOVIE_VIDEO_STAGE_OPEN_STORE_CLOSE;
        }
        *out = ctx;
        return MOVIE_VIDEO_STORE;
    }

    native_max_au = ctx->max_au_bytes;
    if (native_max_au < NATIVE_AVC_MIN_AU_BYTES) {
        native_max_au = NATIVE_AVC_MIN_AU_BYTES;
    }
    memset(&native_status, 0, sizeof native_status);
    native_result = native_avc_open_nv12(&ctx->native, native_max_au,
                                         &native_status);
    ctx->last_native = native_status;
    if (native_result != NATIVE_AVC_OK) {
        if (status != NULL) {
            mv_status_finish(status, ctx, MOVIE_VIDEO_NATIVE,
                             MOVIE_VIDEO_STAGE_OPEN_NATIVE);
            status->native = native_status;
            if (ctx->native != NULL) {
                status->cleanup_error = native_status.cleanup_error;
                status->cleanup_stage =
                    MOVIE_VIDEO_STAGE_OPEN_NATIVE;
            }
        }
        if (ctx->native != NULL) {
            *out = ctx;
            return MOVIE_VIDEO_NATIVE;
        }
        free(ctx->sources);
        memset(ctx, 0, sizeof *ctx);
        free(ctx);
        *out = NULL;
        return MOVIE_VIDEO_NATIVE;
    }

    ctx->ready = 1;
    *out = ctx;
    return mv_status_finish(status, ctx, MOVIE_VIDEO_OK,
                            MOVIE_VIDEO_STAGE_NONE);
}

MovieVideoResult movie_video_info(MovieVideo *ctx, MovieVideoInfo *out,
                                  MovieVideoStatus *status)
{
    mv_status_init(status);
    if (out != NULL) {
        memset(out, 0, sizeof *out);
    }
    if (ctx == NULL || out == NULL) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_INFO);
    }
    if (!ctx->ready || ctx->native == NULL) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_INFO);
    }
    out->visible_width = NATIVE_AVC_VISIBLE_WIDTH;
    out->visible_height = NATIVE_AVC_VISIBLE_HEIGHT;
    out->max_au_bytes = ctx->max_au_bytes;
    out->video_count = ctx->source_count;
    out->clip_duration_us = ctx->clip_duration_us;
    return mv_status_finish(status, ctx, MOVIE_VIDEO_OK,
                            MOVIE_VIDEO_STAGE_NONE);
}

MovieVideoResult movie_video_submit(MovieVideo *ctx, const void *bytes,
                                    uint32_t size, int64_t guest_pts_us,
                                    MovieVideoStatus *status)
{
    NativeAvcFrame frame;
    NativeAvcStatus native_status;
    NativeAvcResult native_result;
    MovieVideoResult take_result;
    uint32_t produced = 0u;
    uint32_t rank = 0u;

    mv_status_init(status);
    if (ctx == NULL || bytes == NULL) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_SUBMIT_LOOKUP);
    }
    if (!ctx->ready || ctx->native == NULL || ctx->fatal ||
        ctx->input_ended) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_SUBMIT_LOOKUP);
    }
    if (!mv_find_source(ctx, guest_pts_us, size, &rank)) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_FORMAT,
                                MOVIE_VIDEO_STAGE_SUBMIT_LOOKUP);
    }
    if (ctx->sources[rank].accepted) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_SUBMIT_LOOKUP);
    }
    if (rank != 0u && !ctx->started) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_UNSUPPORTED,
                                MOVIE_VIDEO_STAGE_SUBMIT_LOOKUP);
    }
    if (mv_total_leases(ctx) == NATIVE_AVC_OUT_SLOTS) {
        if (mv_gap_exhausted(ctx)) {
            ctx->fatal = 1;
            return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                    MOVIE_VIDEO_STAGE_SUBMIT_DECODE);
        }
        return mv_status_finish(status, ctx, MOVIE_VIDEO_AGAIN,
                                MOVIE_VIDEO_STAGE_SUBMIT_DECODE);
    }

    memset(&frame, 0, sizeof frame);
    memset(&native_status, 0, sizeof native_status);
    native_result = native_avc_decode_annexb(
        ctx->native, bytes, size, (uint64_t)rank + 1u, &frame, &produced,
        &native_status);
    ctx->last_native = native_status;
    if (native_result == NATIVE_AVC_WOULD_BLOCK) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_AGAIN,
                                MOVIE_VIDEO_STAGE_SUBMIT_DECODE);
    }
    if (native_result != NATIVE_AVC_OK) {
        ctx->fatal = 1;
        return mv_status_finish(status, ctx, MOVIE_VIDEO_NATIVE,
                                MOVIE_VIDEO_STAGE_SUBMIT_DECODE);
    }

    /* Native OK is the only point where this AU becomes accepted.  A WOULD_BLOCK
     * above did not mark it and this layer never retries by itself. */
    ctx->sources[rank].accepted = 1u;
    ctx->accepted_count++;
    ctx->started = 1;
    if (produced != 0u) {
        take_result = mv_take_native_frame(ctx, &frame);
        if (take_result != MOVIE_VIDEO_OK) {
            return mv_status_finish(status, ctx, take_result,
                                    MOVIE_VIDEO_STAGE_SUBMIT_RECORD);
        }
    }
    return mv_status_finish(status, ctx, MOVIE_VIDEO_OK,
                            MOVIE_VIDEO_STAGE_NONE);
}

MovieVideoResult movie_video_acquire(MovieVideo *ctx, MovieVideoFrame *out,
                                     uint32_t *remaining,
                                     MovieVideoStatus *status)
{
    MovieVideoLease *lease = NULL;
    uint32_t i;

    mv_status_init(status);
    if (out != NULL) {
        memset(out, 0, sizeof *out);
    }
    if (remaining != NULL) {
        *remaining = 0u;
    }
    if (ctx == NULL || out == NULL || remaining == NULL) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_ACQUIRE);
    }
    if (!ctx->ready || ctx->native == NULL || ctx->fatal) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_ACQUIRE);
    }
    if (ctx->next_rank >= ctx->source_count) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_AGAIN,
                                MOVIE_VIDEO_STAGE_ACQUIRE);
    }
    for (i = 0u; i < NATIVE_AVC_OUT_SLOTS; i++) {
        if (ctx->leases[i].state == MV_LEASE_QUEUED &&
            ctx->leases[i].rank == ctx->next_rank) {
            lease = &ctx->leases[i];
            break;
        }
    }
    if (lease == NULL) {
        if (mv_gap_exhausted(ctx)) {
            ctx->fatal = 1;
            return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                    MOVIE_VIDEO_STAGE_ACQUIRE);
        }
        return mv_status_finish(status, ctx, MOVIE_VIDEO_AGAIN,
                                MOVIE_VIDEO_STAGE_ACQUIRE);
    }

    out->rank = lease->rank;
    out->pts_us = lease->pts_us;
    out->native = lease->native;
    lease->state = MV_LEASE_EXTERNAL;
    ctx->next_rank++;
    *remaining = mv_contiguous_queued(ctx, ctx->next_rank);
    return mv_status_finish(status, ctx, MOVIE_VIDEO_OK,
                            MOVIE_VIDEO_STAGE_NONE);
}

/* Compare every public NativeAvcFrame token field; never compare padding. */
static int mv_native_frame_equal(const NativeAvcFrame *a,
                                 const NativeAvcFrame *b)
{
    return a->slot == b->slot &&
           a->generation == b->generation &&
           a->data == b->data &&
           a->data_bytes == b->data_bytes &&
           a->pixel_type == b->pixel_type &&
           a->frame_pitch == b->frame_pitch &&
           a->frame_width == b->frame_width &&
           a->frame_height == b->frame_height &&
           a->horizontal_size == b->horizontal_size &&
           a->vertical_size == b->vertical_size &&
           a->crop_left == b->crop_left &&
           a->crop_right == b->crop_right &&
           a->crop_top == b->crop_top &&
           a->crop_bottom == b->crop_bottom &&
           a->visible_width == b->visible_width &&
           a->visible_height == b->visible_height &&
           a->pts_upper == b->pts_upper &&
           a->pts_lower == b->pts_lower &&
           a->num_units_in_tick == b->num_units_in_tick &&
           a->time_scale == b->time_scale &&
           a->fixed_frame_rate_flag == b->fixed_frame_rate_flag;
}

MovieVideoResult movie_video_release(MovieVideo *ctx, MovieVideoFrame *frame,
                                     MovieVideoStatus *status)
{
    NativeAvcStatus native_status;
    NativeAvcResult native_result;
    MovieVideoLease *lease = NULL;
    uint32_t i;
    uint32_t rank;

    mv_status_init(status);
    if (ctx == NULL || frame == NULL) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_RELEASE);
    }
    if (!ctx->ready || ctx->native == NULL) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_RELEASE);
    }
    rank = frame->rank;
    if (rank >= ctx->source_count ||
        frame->pts_us != ctx->sources[rank].pts_us) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_RELEASE);
    }
    for (i = 0u; i < NATIVE_AVC_OUT_SLOTS; i++) {
        if (ctx->leases[i].state == MV_LEASE_EXTERNAL &&
            ctx->leases[i].rank == rank &&
            ctx->leases[i].pts_us == frame->pts_us &&
            mv_native_frame_equal(&ctx->leases[i].native, &frame->native)) {
            lease = &ctx->leases[i];
            break;
        }
    }
    if (lease == NULL) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_RELEASE);
    }

    memset(&native_status, 0, sizeof native_status);
    native_result = native_avc_release_frame(ctx->native, &lease->native,
                                             &native_status);
    ctx->last_native = native_status;
    if (native_result != NATIVE_AVC_OK) {
        /* The complete caller token matched this record, so a native refusal
         * means the layer/native lease graph is no longer trustworthy. */
        ctx->fatal = 1;
        return mv_status_finish(status, ctx, MOVIE_VIDEO_NATIVE,
                                MOVIE_VIDEO_STAGE_RELEASE);
    }
    memset(lease, 0, sizeof *lease);
    memset(frame, 0, sizeof *frame);
    return mv_status_finish(status, ctx, MOVIE_VIDEO_OK,
                            MOVIE_VIDEO_STAGE_NONE);
}

MovieVideoResult movie_video_end_input(MovieVideo *ctx,
                                       MovieVideoStatus *status)
{
    NativeAvcFrame frame;
    NativeAvcStatus native_status;
    NativeAvcResult native_result;
    MovieVideoResult take_result;
    uint32_t produced = 0u;

    mv_status_init(status);
    if (ctx == NULL) {
        return mv_status_finish(status, NULL, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_END_INPUT_CHECK);
    }
    if (!ctx->ready || ctx->native == NULL || ctx->fatal) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_END_INPUT_CHECK);
    }
    if (!ctx->input_ended) {
        if (ctx->accepted_count != ctx->source_count) {
            return mv_status_finish(status, ctx, MOVIE_VIDEO_FORMAT,
                                    MOVIE_VIDEO_STAGE_END_INPUT_CHECK);
        }
        ctx->input_ended = 1;
    }
    if (ctx->drained) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_OK,
                                MOVIE_VIDEO_STAGE_NONE);
    }
    if (mv_total_leases(ctx) == NATIVE_AVC_OUT_SLOTS) {
        if (mv_gap_exhausted(ctx)) {
            ctx->fatal = 1;
            return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                    MOVIE_VIDEO_STAGE_END_INPUT_DRAIN);
        }
        return mv_status_finish(status, ctx, MOVIE_VIDEO_AGAIN,
                                MOVIE_VIDEO_STAGE_END_INPUT_DRAIN);
    }

    memset(&frame, 0, sizeof frame);
    memset(&native_status, 0, sizeof native_status);
    native_result = native_avc_drain(ctx->native, &frame, &produced,
                                     &native_status);
    ctx->last_native = native_status;
    if (native_result == NATIVE_AVC_WOULD_BLOCK) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_AGAIN,
                                MOVIE_VIDEO_STAGE_END_INPUT_DRAIN);
    }
    if (native_result != NATIVE_AVC_OK) {
        ctx->fatal = 1;
        return mv_status_finish(status, ctx, MOVIE_VIDEO_NATIVE,
                                MOVIE_VIDEO_STAGE_END_INPUT_DRAIN);
    }
    if (produced != 0u) {
        take_result = mv_take_native_frame(ctx, &frame);
        if (take_result != MOVIE_VIDEO_OK) {
            return mv_status_finish(status, ctx, take_result,
                                    MOVIE_VIDEO_STAGE_END_INPUT_RECORD);
        }
        return mv_status_finish(status, ctx, MOVIE_VIDEO_OK,
                                MOVIE_VIDEO_STAGE_NONE);
    }
    if (!native_status.drain_done) {
        ctx->fatal = 1;
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_END_INPUT_DRAIN);
    }

    /* Only a real Stop with produced == 0 reaches here. */
    ctx->drained = 1;
    if (ctx->returned_count < ctx->source_count) {
        ctx->fatal = 1;
        return mv_status_finish(status, ctx, MOVIE_VIDEO_FORMAT,
                                MOVIE_VIDEO_STAGE_END_INPUT_RECORD);
    }
    return mv_status_finish(status, ctx, MOVIE_VIDEO_OK,
                            MOVIE_VIDEO_STAGE_NONE);
}

MovieVideoResult movie_video_eos_ready(MovieVideo *ctx, int *ready,
                                       MovieVideoStatus *status)
{
    mv_status_init(status);
    if (ready != NULL) {
        *ready = 0;
    }
    if (ctx == NULL || ready == NULL) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_EOS);
    }
    if (!ctx->ready || ctx->native == NULL || ctx->fatal) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_EOS);
    }
    if (!ctx->input_ended || !ctx->drained) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_OK,
                                MOVIE_VIDEO_STAGE_NONE);
    }
    if (ctx->accepted_count != ctx->source_count ||
        ctx->returned_count != ctx->source_count ||
        ctx->next_rank != ctx->source_count ||
        mv_total_leases(ctx) != 0u) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_OK,
                                MOVIE_VIDEO_STAGE_NONE);
    }
    *ready = 1;
    return mv_status_finish(status, ctx, MOVIE_VIDEO_OK,
                            MOVIE_VIDEO_STAGE_NONE);
}

MovieVideoResult movie_video_close(MovieVideo **ctx_out,
                                   MovieVideoStatus *status)
{
    MovieVideo *ctx;
    NativeAvcStatus native_status;
    NativeAvcResult native_result;
    MovieStoreStatus store_status;
    MovieStoreResult store_result;
    uint32_t i;

    mv_status_init(status);
    if (ctx_out == NULL || *ctx_out == NULL) {
        return mv_status_finish(status, NULL, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_CLOSE_RELEASE);
    }
    ctx = *ctx_out;

    /* Never release a frame the caller still owns.  Leave every record, the
     * native context and the store exactly as they are for a later release. */
    if (mv_lease_count_state(ctx, MV_LEASE_EXTERNAL) != 0u) {
        return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                MOVIE_VIDEO_STAGE_CLOSE_RELEASE);
    }

    for (i = 0u; i < NATIVE_AVC_OUT_SLOTS; i++) {
        if (ctx->leases[i].state != MV_LEASE_QUEUED &&
            ctx->leases[i].state != MV_LEASE_QUARANTINE) {
            continue;
        }
        if (ctx->native == NULL) {
            return mv_status_finish(status, ctx, MOVIE_VIDEO_STATE,
                                    MOVIE_VIDEO_STAGE_CLOSE_RELEASE);
        }
        memset(&native_status, 0, sizeof native_status);
        native_result = native_avc_release_frame(
            ctx->native, &ctx->leases[i].native, &native_status);
        ctx->last_native = native_status;
        if (native_result != NATIVE_AVC_OK) {
            if (status != NULL) {
                status->cleanup_error = native_status.native_error;
                status->cleanup_stage =
                    MOVIE_VIDEO_STAGE_CLOSE_RELEASE;
            }
            return mv_status_finish(status, ctx, MOVIE_VIDEO_NATIVE,
                                    MOVIE_VIDEO_STAGE_CLOSE_RELEASE);
        }
        memset(&ctx->leases[i], 0, sizeof ctx->leases[i]);
    }

    if (ctx->native != NULL) {
        memset(&native_status, 0, sizeof native_status);
        native_result = native_avc_close(&ctx->native, &native_status);
        ctx->last_native = native_status;
        if (native_result != NATIVE_AVC_OK) {
            if (status != NULL) {
                status->cleanup_error = native_status.native_error;
                status->cleanup_stage =
                    MOVIE_VIDEO_STAGE_CLOSE_NATIVE;
            }
            return mv_status_finish(status, ctx, MOVIE_VIDEO_NATIVE,
                                    MOVIE_VIDEO_STAGE_CLOSE_NATIVE);
        }
    }

    if (ctx->store != NULL) {
        memset(&store_status, 0, sizeof store_status);
        store_result = movie_store_close(&ctx->store, &store_status);
        ctx->last_store = store_status;
        if (store_result != MOVIE_STORE_OK) {
            if (status != NULL) {
                status->cleanup_error = store_status.native_error;
                status->cleanup_stage =
                    MOVIE_VIDEO_STAGE_CLOSE_STORE;
            }
            return mv_status_finish(status, ctx, MOVIE_VIDEO_STORE,
                                    MOVIE_VIDEO_STAGE_CLOSE_STORE);
        }
    }

    if (status != NULL) {
        mv_status_finish(status, ctx, MOVIE_VIDEO_OK,
                         MOVIE_VIDEO_STAGE_NONE);
        status->ready = 0;
        status->queued_count = 0u;
        status->external_count = 0u;
    }
    free(ctx->sources);
    memset(ctx, 0, sizeof *ctx);
    free(ctx);
    *ctx_out = NULL;
    return MOVIE_VIDEO_OK;
}
