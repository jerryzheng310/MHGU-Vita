/* MHGU Vita production opening-CG player.
 *
 * native_cg_play() plays the whole clip named by store_directory: every real
 * video access unit is decoded, frames are presented in display order paced by
 * the source PTS timeline (the same four-slot queue / guard / timed-presenter
 * state machine accepted on hardware in the v16 AVC probe), and the dedicated
 * audio worker is pumped through the clip end before the call returns.
 *
 * The clip can be cancelled early by holding L + R + Start together; that is a
 * normal user cancel, not an error, and returns NATIVE_CG_CANCELLED.
 *
 * Any failure (missing/unreadable store, a refused stream parameter, an SDK
 * error, a broken decoder guard, an incomplete display-order drain, or audio
 * that could not be played to the end) returns NATIVE_CG_UNAVAILABLE after
 * logging the real reason.  It is never fatal: the original game is still
 * running under the supervisor, so a caller must continue rather than exit.
 * Only NATIVE_CG_OK means the complete clip was presented and the audio worker
 * reached its normal end.
 */
#ifndef MHGU_NATIVE_CG_H
#define MHGU_NATIVE_CG_H

typedef enum NativeCgStatus {
    NATIVE_CG_OK = 0,
    NATIVE_CG_UNAVAILABLE = 1,
    NATIVE_CG_CANCELLED = 2
} NativeCgStatus;

/* store_directory holds clip.idx, video.h264 and audio.aac (the same store
 * format movie_store.h reads).  label is a short caller name used in the
 * begin/end log lines only; it is never used to build a path. */
NativeCgStatus native_cg_play(const char *store_directory, const char *label);

#endif /* MHGU_NATIVE_CG_H */
