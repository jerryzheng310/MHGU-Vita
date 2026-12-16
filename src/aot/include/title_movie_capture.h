/* Capture of the original uMovie-selected NV12 frame and YUV draw quad.
 *
 * The bridge hooks the original update (0xb59ac0), its two NV12 upload
 * memcpys, the texture-lock pair, the original draw (0xb5af5c), the vertex
 * reservation and state submission around the reviewed YUV quad, and the
 * original uMovie constructor/destructor/player-creation actions.  Every hook
 * still calls the original function; the sink is observational and its return
 * value cannot change the guest-visible result.
 *
 * A published frame is host-CPU tight NV12 copied from the exact source planes
 * the original update uploaded into the selected slot.  It is keyed by the
 * uMovie object, its +0x54 player identity, slot 0..2 and a generation that the
 * constructor/destructor/player-creation hooks advance.  No stale slot is ever
 * presented when identity, slot, dimensions or selected Y/UV textures cannot be
 * verified.
 *
 * Only one live uMovie object is tracked.  Three slot buffers of at most
 * 960x544 NV12 are allocated once at installation; captures and sink borrows
 * are bounded and protected by a host mutex.  No guest call runs under that
 * mutex.  The sink pointer/bytes are valid only for the duration of the
 * callback.  This file contains no GXM, audio, decoder or display submission.
 */
#ifndef MHGU_VITA_TITLE_MOVIE_CAPTURE_H
#define MHGU_VITA_TITLE_MOVIE_CAPTURE_H

#include <stdbool.h>
#include <stdint.h>

/* One verified original uMovie frame at the original draw call.  guest_movie,
 * guest_player and guest_context are guest addresses (never host pointers).
 * y/uv point into the capture-owned host NV12 buffer and are borrowed only for
 * the callback; y_bytes + uv_bytes is the tight NV12 size.  vertex_xyuv is the
 * four original float4 vertices (16 floats) written at the address returned by
 * the reviewed f_a83f74 call. */
typedef struct TitleMovieSnapshot {
    uint32_t guest_movie;
    uint32_t guest_player;
    uint32_t guest_context;
    uint32_t slot; /* 0..2, the original object's +0xc4 slot */
    uint32_t width;
    uint32_t height;
    const uint8_t *y;
    uint32_t y_bytes;
    const uint8_t *uv;
    uint32_t uv_bytes;
    float vertex_xyuv[16];
    uint64_t sequence;   /* increases once per published frame */
    uint64_t generation; /* identity generation of the capture object */
} TitleMovieSnapshot;

/* Called on the host thread that ran the original uMovie draw, after the
 * original f_a82760 returned.  It must not write guest memory or assume the
 * capture mutex is held. */
typedef void (*TitleMovieCaptureSink)(void *user, const TitleMovieSnapshot *snapshot);

/* One-shot installation.  Preflights every original entry, registers every
 * detour with hle_register, then installs all fnhook_set hooks or rolls back
 * every hook it installed.  It returns false when any entry/detour/preflight
 * step fails.  sink may be NULL: capture still runs and
 * a later set_sink can attach the GPU consumer without reinstalling hooks. */
bool title_movie_capture_install(TitleMovieCaptureSink sink, void *user);

/* Replace the sink.  Callable before or after installation; no guest effect. */
void title_movie_capture_set_sink(TitleMovieCaptureSink sink, void *user);

/* True only after all hooks were installed successfully. */
bool title_movie_capture_installed(void);

/* Round-3 bounded diagnostic (observation only): detour-entry counters and the bind
 * flag.  No state change.  Called from title_gui_present's frame-loss dump. */
void title_movie_capture_dump_stats(void);

#endif /* MHGU_VITA_TITLE_MOVIE_CAPTURE_H */
