/* Source-aware movie video queue/lease layer for the MHGU Vita runtime.
 *
 * This layer is deliberately small and native-only.  movie_video_open takes
 * one already-converted local directory (the HLE caller later derives its
 * source_dir by value from the movie catalog; this API never accepts a guest
 * path and never reads ROMFS).  It reads only clip.idx record metadata through
 * movie_store_open/info/get_packet, closes that temporary MovieStore before it
 * opens the one NativeAvc NV12 decoder, and then feeds exactly the Annex B
 * access units the caller submits.  It never reads video.h264 itself, never
 * uses a guest handle, GXM, CPU CSC, pixel copy, file log, audio path or
 * thread.  All calls are serial on the caller's side.
 *
 * SOURCE TABLE / DISPLAY RANK
 *   Every VIDEO record is kept, including records with DISCARD, negative PTS,
 *   or a PTS outside the clip duration.  Records are sorted by their real
 *   signed pts_us to assign display_rank 0..video_count-1; equal PTS values
 *   fail open rather than being guessed apart.  submit looks up an exact
 *   (guest_pts_us, bytes) pair and only accepts the input AU that the source
 *   metadata describes.  The metadata is not a content hash or proof that the
 *   caller passed the same bytes, so the caller must submit that source AU.
 *   The first input accepted by this layer must be rank 0: nonzero initial
 *   seek is not supported.  After rank 0, the caller may submit source AUs in
 *   the original decode order even when their ranks arrive out of order.
 *   A source AU is marked accepted only after native_avc_decode_annexb returns
 *   NATIVE_AVC_OK.  WOULD_BLOCK is returned as MOVIE_VIDEO_AGAIN without
 *   consuming or accepting the AU, and this layer never retries it.
 *
 * TAGS / QUEUES / LEASES
 *   The opaque SDK tag is display_rank + 1, never a microsecond or 90 kHz
 *   value, so negative source PTS values remain private metadata.  The tag is
 *   the only value used to match an SDK output back to its source rank; the
 *   output is not required to belong to the submit call that produced it.
 *   Unknown, unaccepted, duplicate or out-of-range output tags fail closed and
 *   the real new NativeAvcFrame is kept in a quarantine record for cleanup.
 *
 *   At most NATIVE_AVC_OUT_SLOTS real NativeAvcFrame leases are held.  Each
 *   record is either QUEUED (owned by this layer) or EXTERNAL_ACQUIRED (the
 *   caller owns the lease until movie_video_release succeeds).  acquire only
 *   returns the frame whose rank is exactly next_rank; if it is not decoded
 *   yet the result is MOVIE_VIDEO_AGAIN.  remaining reports only the
 *   immediately contiguous queued ranks after the returned frame, never
 *   frames behind a gap.  release validates rank, source PTS and the complete
 *   NativeAvcFrame token before calling native_avc_release_frame; a duplicate
 *   or stale caller frame is rejected and no native lease is changed.
 *   A NativeAvc slot number is never a guest slot number.
 *
 * END OF INPUT / CLOSE
 *   movie_video_end_input is explicit: normal submit never invokes it or any
 *   drain.  It first requires every source record to be accepted; otherwise it
 *   returns MOVIE_VIDEO_FORMAT and does not complete.  Once it starts it locks
 *   submit and performs one native_avc_drain step per call (the provider calls
 *   exactly one real Stop and produces at most one frame).  WOULD_BLOCK while
 *   leases occupy all slots is MOVIE_VIDEO_AGAIN and retains all state.  Only a
 *   real Stop with produced == 0 marks the decoder drained; if fewer distinct
 *   source frames were returned than source records, input completion fails as
 *   a missing picture rather than inventing EOF.
 *
 *   movie_video_eos_ready reports true only after that real drain, with no
 *   queued/external/quarantined Native frame left, every source rank acquired
 *   and released, and every source record returned.  It reports a readiness
 *   fact to the caller, not a "displayed" or "presented" count.
 *
 *   movie_video_close is an abort and may be called without end_input.  With
 *   any EXTERNAL_ACQUIRED frame outstanding it returns MOVIE_VIDEO_STATE and
 *   keeps the context and leases untouched; the caller must release first.
 *   Otherwise it releases all internally owned/quarantined Native frames, then
 *   closes NativeAvc, then closes any retained MovieStore, then frees the
 *   source table/context only after all of those succeeded.  Any failure keeps
 *   the real native/store pointer, lease and heap live for a later retry.
 *
 * STATUS
 *   MovieVideoStatus carries the root result/stage, full MovieStoreStatus and
 *   NativeAvcStatus snapshots, and separate cleanup_error/cleanup_stage.  A
 *   local format/range/alloc/state/would-block outcome never fabricates an SDK
 *   native_error; only the store/native snapshot can contain a real rc.
 */
#ifndef MHGU_VITA_MOVIE_VIDEO_H
#define MHGU_VITA_MOVIE_VIDEO_H

#include <stdint.h>

#include "movie_store.h"
#include "native_avc.h"

#define MOVIE_VIDEO_MAX_SOURCES 65536u

typedef enum MovieVideoResult {
    MOVIE_VIDEO_OK = 0,
    MOVIE_VIDEO_FORMAT = 1,        /* source metadata/input/output does not fit */
    MOVIE_VIDEO_RANGE = 2,         /* local count/size/overflow policy */
    MOVIE_VIDEO_ALLOC = 3,         /* host allocation failure */
    MOVIE_VIDEO_STATE = 4,         /* lifetime/owner/duplicate state */
    MOVIE_VIDEO_AGAIN = 5,         /* no slot/frame now; no input consumed */
    MOVIE_VIDEO_UNSUPPORTED = 6,   /* nonzero initial seek/unsupported request */
    MOVIE_VIDEO_STORE = 7,         /* root cause is MovieStore; see status.store */
    MOVIE_VIDEO_NATIVE = 8         /* root cause is NativeAvc; see status.native */
} MovieVideoResult;

typedef enum MovieVideoStage {
    MOVIE_VIDEO_STAGE_NONE = 0,
    MOVIE_VIDEO_STAGE_OPEN_VALIDATE = 1,
    MOVIE_VIDEO_STAGE_OPEN_ALLOC = 2,
    MOVIE_VIDEO_STAGE_OPEN_STORE = 3,
    MOVIE_VIDEO_STAGE_OPEN_INFO = 4,
    MOVIE_VIDEO_STAGE_OPEN_RECORDS = 5,
    MOVIE_VIDEO_STAGE_OPEN_SORT = 6,
    MOVIE_VIDEO_STAGE_OPEN_STORE_CLOSE = 7,
    MOVIE_VIDEO_STAGE_OPEN_NATIVE = 8,
    MOVIE_VIDEO_STAGE_INFO = 9,
    MOVIE_VIDEO_STAGE_SUBMIT_LOOKUP = 10,
    MOVIE_VIDEO_STAGE_SUBMIT_DECODE = 11,
    MOVIE_VIDEO_STAGE_SUBMIT_RECORD = 12,
    MOVIE_VIDEO_STAGE_ACQUIRE = 13,
    MOVIE_VIDEO_STAGE_RELEASE = 14,
    MOVIE_VIDEO_STAGE_END_INPUT_CHECK = 15,
    MOVIE_VIDEO_STAGE_END_INPUT_DRAIN = 16,
    MOVIE_VIDEO_STAGE_END_INPUT_RECORD = 17,
    MOVIE_VIDEO_STAGE_EOS = 18,
    MOVIE_VIDEO_STAGE_CLOSE_RELEASE = 19,
    MOVIE_VIDEO_STAGE_CLOSE_NATIVE = 20,
    MOVIE_VIDEO_STAGE_CLOSE_STORE = 21,
    MOVIE_VIDEO_STAGE_CLOSE_FREE = 22
} MovieVideoStage;

typedef struct MovieVideoStatus {
    MovieVideoResult result;       /* root outcome of this call */
    MovieVideoStage stage;         /* root stage of this call */
    int cleanup_error;             /* real cleanup rc when one exists, else 0 */
    MovieVideoStage cleanup_stage; /* separate cleanup stage, or NONE */

    MovieStoreStatus store;        /* full store snapshot, never synthesized */
    NativeAvcStatus native;        /* full native snapshot, never synthesized */

    int ready;                     /* context complete/open, not cleanup-pending */
    int fatal;                     /* submit/reorder/lease failure, no more input */
    int input_ended;               /* explicit end_input accepted */
    int drained;                   /* a real Stop returned produced == 0 */
    uint32_t source_count;         /* all VIDEO records, DISCARD included */
    uint32_t accepted_count;       /* source AUs accepted by NativeAvc */
    uint32_t returned_count;       /* distinct source ranks with real frames */
    uint32_t queued_count;         /* QUEUED Native leases */
    uint32_t external_count;       /* EXTERNAL_ACQUIRED Native leases */
    uint32_t next_rank;            /* next display rank acquire would return */
} MovieVideoStatus;

/* Immutable successful-open facts.  visible_* are the accepted 960x540 stream
 * shape; max_au_bytes is the largest stored VIDEO record size. */
typedef struct MovieVideoInfo {
    uint32_t visible_width;
    uint32_t visible_height;
    uint32_t max_au_bytes;
    uint32_t video_count;
    int64_t clip_duration_us;
} MovieVideoInfo;

/* One acquired real output.  rank is source display rank, pts_us is the
 * original signed source PTS (including negative values), and native is the
 * complete real NativeAvcFrame lease including its slot/generation token. */
typedef struct MovieVideoFrame {
    uint32_t rank;
    int64_t pts_us;
    NativeAvcFrame native;
} MovieVideoFrame;

typedef struct MovieVideo MovieVideo;

/* out must be initialized to NULL.  A non-NULL *out returns STATE and is never
 * overwritten, so a retained owner awaiting close is not clobbered.  On OK
 * *out is a ready context.  On failure *out is NULL only when every acquired
 * store/native resource was released; if a real retention/cleanup failure
 * remains, *out is the actual context to pass to movie_video_close later. */
MovieVideoResult movie_video_open(const char *directory, MovieVideo **out,
                                  MovieVideoStatus *status);

/* Copy immutable info from a ready context.  out is cleared on entry. */
MovieVideoResult movie_video_info(MovieVideo *ctx, MovieVideoInfo *out,
                                  MovieVideoStatus *status);

/* Submit one exact source AU.  bytes must be the complete Annex B AU whose
 * source metadata is (guest_pts_us, bytes size); the first accepted input must
 * be rank 0.  Native OK accepts the AU; WOULD_BLOCK returns AGAIN without
 * accepting/consuming it.  A produced real frame is queued under its own
 * output tag, not necessarily this submit's rank. */
MovieVideoResult movie_video_submit(MovieVideo *ctx, const void *bytes,
                                    uint32_t size, int64_t guest_pts_us,
                                    MovieVideoStatus *status);

/* Acquire the real frame at next_rank.  out and remaining are cleared on
 * entry.  AGAIN leaves all state unchanged.  remaining counts only contiguous
 * queued ranks after the returned frame. */
MovieVideoResult movie_video_acquire(MovieVideo *ctx, MovieVideoFrame *out,
                                     uint32_t *remaining,
                                     MovieVideoStatus *status);

/* Release one exact external lease.  rank, pts_us and the complete native
 * token must match.  Duplicate/stale frames are rejected without calling the
 * native layer.  On success the caller frame is cleared. */
MovieVideoResult movie_video_release(MovieVideo *ctx, MovieVideoFrame *frame,
                                     MovieVideoStatus *status);

/* Explicit EOF step.  Requires every source record accepted, then locks
 * submit and performs exactly one native drain call.  Repeat after acquiring/
 * releasing frames or after AGAIN; only a real produced == 0 is drained. */
MovieVideoResult movie_video_end_input(MovieVideo *ctx,
                                       MovieVideoStatus *status);

/* Non-destructive readiness query.  *ready is set to 0 before validation and
 * to 1 only under the complete drained/no-lease/all-returned condition. */
MovieVideoResult movie_video_eos_ready(MovieVideo *ctx, int *ready,
                                       MovieVideoStatus *status);

/* Abort/cleanup.  With external leases held this returns STATE and retains the
 * context.  Otherwise releases internal/quarantine leases, closes NativeAvc,
 * closes a retained MovieStore, then frees the context; *ctx is NULL only
 * after complete success. */
MovieVideoResult movie_video_close(MovieVideo **ctx,
                                   MovieVideoStatus *status);

#endif /* MHGU_VITA_MOVIE_VIDEO_H */
