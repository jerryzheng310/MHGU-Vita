/* Native-only real SceVideodec AVC decoder leaf (no Guest ABI).
 *
 * SCOPE
 *   One real hardware AVC decoder for the accepted movie stream shape:
 *   Annex B access units whose SPS describes 960x544 coded (visible 960x540)
 *   H.264 with four reference frames and one stream.  Two explicit SDK output
 *   profiles are offered: RGBA8888 through native_avc_open and NV12-style
 *   YUV420_PACKED_RASTER through native_avc_open_nv12.  Neither is an SPS
 *   field; the provider rejects any other caller capacity or SDK readback
 *   rather than silently reconfiguring it.  It does not claim scaling,
 *   cropping new streams, multi-stream, multi-slice policy, B-frame reordering,
 *   or general H.264 support, and the NV12 profile is not claimed as
 *   device-validated or guest-integrated here.
 *
 *   The provider owns the real SceVideodec/SceAvcdec calls:
 *   Init -> Query -> DPB allocation -> Create -> Decode/Stop -> Delete -> Term.
 *   It never calls sceSysmoduleIsLoaded as a precondition for AVCDEC, never
 *   guesses a private module id or private codec entry point, and never treats
 *   ALREADY_INITIALIZED/ALREADY_USED as this instance's success.  The real
 *   Init return code is authoritative.  The only non-header prototypes used
 *   are the already-preserved public-client/drain exports
 *   sceAvcdecDecodeStop(Ctrl *, ArrayPicture *) and
 *   sceAvcdecDecodeAvailableSize(Ctrl *); see the .c file.
 *
 * INPUT
 *   decode_annexb accepts one original complete Annex B access unit.  It
 *   performs only a minimal local structure check (3- or 4-byte start code at
 *   byte 0 followed by at least one NAL byte) plus a size check against the
 *   caller's max_au_bytes and the provider policy.  It copies those exact
 *   bytes unchanged to the decoder ES buffer and explicitly zeroes the same
 *   64-byte tail padding used by the accepted probe/public client.  It does
 *   not rebuild SPS/PPS, strip/insert start codes, reorder NAL units, add
 *   synthetic bytes, scan the whole AU, or zero the whole ES allocation per
 *   frame.
 *
 * TIMESTAMPS / ORDER / PIXELS
 *   opaque_tag is the caller's only time token.  It is split verbatim into the
 *   SDK au.pts upper/lower words; dts uses the all-ones unknown pair taken
 *   from the accepted probe, a local probe convention rather than an
 *   SDK-documented value.  The returned SDK info.pts words, numUnitsInTick,
 *   timeScale and
 *   fixedFrameRateFlag are exposed raw in NativeAvcFrame.  This provider does
 *   not create, rescale, convert or interpret PTS (no 90 kHz/us math), does
 *   not sort by any independent store rank, and does not drop, duplicate,
 *   interpolate or reorder frames.  The caller decides presentation order from
 *   evidence it owns.
 *
 * FOUR REAL OUTPUT SLOTS / LEASES
 *   Four 2 MiB PHYCONT_NC output blocks, each 4096-byte guard + 2,088,960-byte
 *   payload area + 4096-byte guard, are kept for the whole open.  RGBA uses
 *   the whole payload area; the NV12 profile uses the first 783,360 bytes (Y
 *   at 0, interleaved UV at 522,240) and leaves the remaining capacity
 *   unused.  Both guards stay at the real 2 MiB allocation boundaries.  Every
 *   Decode/Stop
 *   call declares numOfElm == 1 and points at exactly one real free slot.
 *   A successful SDK output is returned as a lease: NativeAvcFrame carries the
 *   opaque slot/generation token and the real payload address.  The provider
 *   never writes that payload again until release_frame returns the slot.  If
 *   all four slots are leased, decode/drain returns WOULD_BLOCK without any
 *   SDK call; decode does not consume its AU (drain has no AU).  A forged
 *   token, a double release, or a token from an earlier lease returns STATE and
 *   leaves all slots alone.
 *
 *   After each SDK call the provider checks the returned array (numOfElm == 1,
 *   original picture pointer, numOfOutput <= 1), the output picture's real
 *   public fields (size, pixelType, pitch, frameWidth/Height,
 *   horizontalSize/verticalSize, crop), the payload pointer and block
 *   boundary, and a bounded short canary check at both ends of both guards.
 *   It does not scan or copy a whole 2 MiB frame, and it never rewrites a
 *   leased image.  Any mismatch fails closed: no frame is returned and the
 *   context becomes fatal.  A real SDK rc==0 with numOfOutput==0 is a genuine
 *   empty result: OK, produced==0, and the AU was consumed by the SDK.
 *
 *   The output frame exposes the SDK's raw frameWidth/frameHeight (coded
 *   960x544) and separately computes visible_width/visible_height from
 *   horizontalSize/verticalSize minus the raw crop offsets (accepted stream:
 *   960x540).  It never calls the coded 544 a visible height.
 *
 * DRAIN
 *   drain performs exactly one real sceAvcdecDecodeStop per call and returns
 *   at most one real output lease.  It is complete (drain_done) only after a
 *   real Stop returns numOfOutput==0; the caller keeps calling while
 *   produced==1.  Once draining starts, decode is rejected.  The local safety
 *   budget is eight Stop calls (the accepted capture used five); exceeding it
 *   returns RANGE with stage DRAIN_BUDGET and makes the context fatal.  The
 *   budget is a local policy, not an SDK constant.  Calling drain after it is
 *   already done is an idempotent OK/produced==0 with no Stop call.
 *
 * LIFETIME / OWNERSHIP
 *   One instance per process (single stream).  open/close are serialised by a
 *   real pthread mutex; decode/drain/release_frame use the caller's serial
 *   contract and do not take that mutex.  While any instance exists -- ready,
 *   open-failed pending cleanup, or close-failed pending cleanup -- another
 *   open returns STATE.
 *
 *   library_owner is set only by this context's sceVideodecInitLibrary rc==0.
 *   decoder_created is set only by this context's sceAvcdecCreateDecoder
 *   rc==0.  ctrl.handle 0 and SceUID 0 are valid values; ownership flags, not
 *   those values, decide cleanup.  DPB/out block owners retain their real
 *   SceUID/base/bytes; ES is a real memalign allocation.  Cleanup order is
 *   DeleteDecoder -> TermLibrary -> Free out blocks -> Free DPB -> free ES.
 *   A Delete/Term failure stops before Free; a Free failure keeps that exact
 *   block owner.  The opaque context is freed only after every owned SDK
 *   resource and the ES allocation are released.
 *
 *   The caller must initialize *out_avc to NULL before open.  A non-NULL
 *   *out_avc returns STATE and is never written, so a live owner retained for
 *   a close retry is not clobbered.  On open success *out_avc is non-NULL and
 *   ready.  On an ordinary open failure *out_avc remains NULL and everything
 *   is released.  If a required
 *   cleanup call fails, *out_avc is non-NULL and not ready: it is a real
 *   opaque owner (real SceAvcdecCtrl, UIDs, bases, bytes, ES) that must be
 *   passed to native_avc_close later.  The open root-cause rc/stage stays in
 *   status; cleanup_error/cleanup_stage record the separate cleanup failure.
 *   close has the same rule: on cleanup failure *avc is unchanged and the
 *   context keeps the real failed owner for a retry.  close with any
 *   outstanding lease returns STATE and releases nothing.
 *
 * GPU / EXTERNAL MAPPINGS
 *   This provider never maps payloads with GXM and does not know whether the
 *   caller mapped one.  Before release_frame the caller must finish all GPU
 *   work that reads frame->data and remove/unmap every external GPU mapping of
 *   that exact payload.  Before close the caller must have removed all such
 *   mappings and released every lease.  The provider cannot detect foreign
 *   mappings, stale GPU references, or a caller that freed a mapping out of
 *   order; it only owns the four memblocks and the decoder.
 *
 * STATUS
 *   native_error is a real non-zero SDK rc for the reported stage, otherwise
 *   0.  Host object/ES allocation, format, range, state, would-block and
 *   unsupported outcomes keep native_error 0; a native memblock allocation or
 *   base lookup failure reports its real rc here.  init_error/query_error/
 *   create_error retain the open-time rc.  cleanup_error/cleanup_stage retain
 *   a separate cleanup failure.
 *   Owner flags describe what is really still owned.  Counters count real
 *   calls.  No log, file, graphics, audio, CPU decode or CSC is performed in
 *   this provider.
 */
#ifndef MHGU_VITA_NATIVE_AVC_H
#define MHGU_VITA_NATIVE_AVC_H

#include <stdint.h>

/* Fixed accepted stream shape.  These are provider scope constants, not
 * claims about every SceAvcdec configuration. */
#define NATIVE_AVC_CODED_WIDTH 960u
#define NATIVE_AVC_CODED_HEIGHT 544u
#define NATIVE_AVC_VISIBLE_WIDTH 960u
#define NATIVE_AVC_VISIBLE_HEIGHT 540u
#define NATIVE_AVC_REF_FRAMES 4u
#define NATIVE_AVC_STREAMS 1u

/* Slot capacity: 4096 guard + 2,088,960-byte payload area + 4096 guard =
 * exactly 2 MiB.  This is the accepted probe layout, not an SDK-declared
 * block size.  The payload area and guard positions do not change with the
 * output profile. */
#define NATIVE_AVC_GUARD_BYTES 4096u
#define NATIVE_AVC_PIXEL_BYTES 4u
#define NATIVE_AVC_FRAME_BYTES \
    (NATIVE_AVC_CODED_WIDTH * NATIVE_AVC_CODED_HEIGHT * NATIVE_AVC_PIXEL_BYTES)
#define NATIVE_AVC_OUT_BLOCK_BYTES (2u * 1024u * 1024u)
#define NATIVE_AVC_OUT_SLOTS 4u

/* Explicit NV12-style profile (SCE_AVCDEC_PIXELFORMAT_YUV420_PACKED_RASTER):
 * 960-byte stride (16-aligned), Y plane 960x544 = 522,240 bytes at offset 0,
 * then interleaved U/V for 960x272 at offset 522,240 (U at offset 0, V at
 * offset 1, step 2).  Coded height 544 is the layout/pitch height; the visible
 * 960x540 comes only from the SDK crop readback.  Used payload is 783,360
 * bytes, not the 2,088,960-byte slot capacity. */
#define NATIVE_AVC_NV12_STRIDE NATIVE_AVC_CODED_WIDTH
#define NATIVE_AVC_NV12_Y_BYTES \
    (NATIVE_AVC_NV12_STRIDE * NATIVE_AVC_CODED_HEIGHT)
#define NATIVE_AVC_NV12_UV_OFFSET NATIVE_AVC_NV12_Y_BYTES
#define NATIVE_AVC_NV12_FRAME_BYTES \
    (NATIVE_AVC_NV12_Y_BYTES + \
     NATIVE_AVC_NV12_STRIDE * (NATIVE_AVC_CODED_HEIGHT / 2u))

/* Local bounded guard check: the first and last 64 bytes of each 4096-byte
 * guard.  It is deliberately not a claim that all 8 KiB of guard were read. */
#define NATIVE_AVC_GUARD_CHECK_BYTES 64u

/* Local AU policy: the accepted probe observed 379810 bytes as the maximum AU
 * over its ten real sources; this is a provider policy bound, not an SDK
 * constant.  The 64-byte tail is the accepted public-client/probe ES padding,
 * also a local copy convention.  A caller may pass any max_au_bytes in
 * [4, 379810]; the provider never silently clamps it. */
#define NATIVE_AVC_MIN_AU_BYTES 4u
#define NATIVE_AVC_MAX_AU_BYTES 379810u
#define NATIVE_AVC_ES_PADDING 64u
/* Local ES alignment matching the accepted probe's aligned host buffer; not an
 * SDK-declared alignment requirement. */
#define NATIVE_AVC_ES_ALIGNMENT 64u

/* Local drain safety budget from the accepted capture (five real Stop calls);
 * not an SDK constant. */
#define NATIVE_AVC_STOP_BUDGET 8u

/* DPB allocation rounding used by the accepted probe; a local allocation
 * policy, not an SDK declaration. */
#define NATIVE_AVC_DPB_ROUND (1024u * 1024u)

typedef struct NativeAvc NativeAvc;

typedef enum NativeAvcResult {
    NATIVE_AVC_OK = 0,
    NATIVE_AVC_FORMAT = 1,       /* not a minimal Annex B access unit */
    NATIVE_AVC_RANGE = 2,        /* AU/config/drain budget outside local policy */
    NATIVE_AVC_ALLOC = 3,        /* host object/ES or native memblock failure */
    NATIVE_AVC_STATE = 4,        /* wrong lifetime/instance/lease/caller state */
    NATIVE_AVC_WOULD_BLOCK = 5,  /* no free slot or SDK ES space; no AU consumed */
    NATIVE_AVC_UNSUPPORTED = 6,  /* SDK readback outside the accepted shape */
    NATIVE_AVC_NATIVE_ERROR = 7  /* real non-zero SDK rc, see status.stage */
} NativeAvcResult;

typedef enum NativeAvcStage {
    NATIVE_AVC_STAGE_NONE = 0,
    NATIVE_AVC_STAGE_VALIDATE_CONFIG = 1,
    NATIVE_AVC_STAGE_ALLOC = 2,
    NATIVE_AVC_STAGE_INIT_LIBRARY = 3,
    NATIVE_AVC_STAGE_QUERY = 4,
    NATIVE_AVC_STAGE_DPB_ALLOC = 5,
    NATIVE_AVC_STAGE_CREATE_DECODER = 6,
    NATIVE_AVC_STAGE_OUT_ALLOC = 7,
    NATIVE_AVC_STAGE_SLOT_ACQUIRE = 8,
    NATIVE_AVC_STAGE_VALIDATE_FRAME = 9,
    NATIVE_AVC_STAGE_AVAILABLE_SIZE = 10,
    NATIVE_AVC_STAGE_DECODE = 11,
    NATIVE_AVC_STAGE_VALIDATE_OUTPUT = 12,
    NATIVE_AVC_STAGE_DRAIN = 13,
    NATIVE_AVC_STAGE_DRAIN_BUDGET = 14,
    NATIVE_AVC_STAGE_RELEASE_FRAME = 15,
    NATIVE_AVC_STAGE_LEASE_CHECK = 16,
    NATIVE_AVC_STAGE_DELETE_DECODER = 17,
    NATIVE_AVC_STAGE_TERM_LIBRARY = 18,
    NATIVE_AVC_STAGE_FREE_OUT = 19,
    NATIVE_AVC_STAGE_FREE_DPB = 20
} NativeAvcStage;

/* One real leased output.  slot/generation are opaque anti-forgery tokens and
 * must be passed back unchanged to release_frame.  generation is a
 * process-lifetime monotonic lease id: it is never reset by open/close and
 * never wraps, so a token stays unique across all opens in the process.
 * data points at the payload base.  data_bytes is the used payload for this
 * context's profile, not the slot capacity: RGBA8888 2,088,960 bytes;
 * YUV420_PACKED_RASTER 783,360 bytes (Y 960x544 at data+0, interleaved U/V
 * 960x272 at data+522,240 with U at offset 0 and V at offset 1, step 2).  For
 * RGBA8888, data_bytes (2,088,960) is already 4096-byte aligned.  For this NV12
 * profile only, an external GPU owner maps round_up(data_bytes, 4096) =
 * 786,432 bytes; that extent stays inside the 2,088,960-byte payload area
 * (NATIVE_AVC_FRAME_BYTES) and never covers either 4096-byte guard.  Mapping
 * ownership, Finish and unmap remain the caller's responsibility, and this
 * provider still performs no GXM mapping.  The caller must treat
 * data as read-only; the provider never writes a leased payload.  frame_width/
 * height are the SDK's coded readback (960x544); visible_width/height are
 * computed from horizontalSize/verticalSize and crop and are 960x540 for the
 * accepted stream, never the coded 544.  frame_pitch is the SDK pixel stride
 * (960 for both profiles).  All other fields are raw SDK readback.  No PTS
 * conversion is done. */
typedef struct NativeAvcFrame {
    uint32_t slot;
    uint64_t generation;
    uint8_t *data;
    uint32_t data_bytes;

    uint32_t pixel_type;
    uint32_t frame_pitch;   /* SDK framePitch, in pixels for RGBA8888 */
    uint32_t frame_width;   /* SDK frameWidth (coded) */
    uint32_t frame_height;  /* SDK frameHeight (coded) */
    uint32_t horizontal_size;
    uint32_t vertical_size;
    uint32_t crop_left;
    uint32_t crop_right;
    uint32_t crop_top;
    uint32_t crop_bottom;
    uint32_t visible_width;
    uint32_t visible_height;

    uint32_t pts_upper;     /* SDK info.pts.upper, raw */
    uint32_t pts_lower;     /* SDK info.pts.lower, raw */
    uint32_t num_units_in_tick;
    uint32_t time_scale;
    uint32_t fixed_frame_rate_flag;
} NativeAvcFrame;

/* Owner/state report.  status may be NULL; when supplied it is fully
 * initialised on every return.  Owner flags and masks are the truth, not UID
 * or ctrl.handle values (both zero are legal). */
typedef struct NativeAvcStatus {
    NativeAvcResult result;
    int native_error;              /* real non-zero SDK rc for stage, else 0 */
    NativeAvcStage stage;

    int init_error;                /* open-time Init rc, else 0 */
    int query_error;               /* open-time Query rc, else 0 */
    int create_error;              /* open-time Create rc, else 0 */
    int cleanup_error;             /* separate Delete/Term/Free rc, else 0 */
    NativeAvcStage cleanup_stage;  /* which cleanup call failed */

    int library_owner;             /* this ctx owns a successful Init */
    int decoder_created;           /* this ctx owns a successful Create */
    int dpb_owned;
    uint32_t out_owned_mask;       /* bits 0..3: out block still owned */
    int es_owned;                  /* host ES allocation still owned */
    int ready;                     /* complete owner; fatal may still gate use */
    int fatal;                     /* no further decode/drain; release/close ok */
    int draining;                  /* drain requested; decode is rejected */
    int drain_done;                /* a real Stop returned numOfOutput==0 */
    uint32_t leased_mask;          /* bits 0..3: outstanding frame leases */
    uint32_t decoder_handle;       /* raw ctrl.handle; 0 is valid */

    uint32_t max_au_bytes;         /* caller capacity accepted by open */
    uint32_t es_capacity;          /* real ES allocation incl. 64-byte tail */

    uint32_t decode_calls;         /* sceAvcdecDecode calls attempted */
    uint32_t decode_ok;            /* Decode calls with rc==0 */
    uint32_t stop_calls;           /* sceAvcdecDecodeStop calls attempted */
    uint32_t available_size;       /* last non-negative AvailableSize, else 0 */
    uint32_t submitted_bytes;      /* last AU size passed to Decode, else 0 */
    uint32_t requested_tag_upper;  /* opaque_tag words sent as pts */
    uint32_t requested_tag_lower;
    uint32_t returned_tag_upper;   /* raw SDK info.pts from last output */
    uint32_t returned_tag_lower;
} NativeAvcStatus;

/* Open the one real AVC decoder.  The caller must initialize *out_avc to NULL
 * before the call; a non-NULL *out_avc returns STATE and is never written.
 * max_au_bytes must be in [NATIVE_AVC_MIN_AU_BYTES, NATIVE_AVC_MAX_AU_BYTES].
 * On OK *out_avc is non-NULL and ready.  On an ordinary failure *out_avc
 * remains NULL.  If a required cleanup call fails, *out_avc is non-NULL but
 * not ready and must be closed later; the open root cause and the separate
 * cleanup failure are both kept in status. */
NativeAvcResult native_avc_open(NativeAvc **out_avc, uint32_t max_au_bytes,
                                NativeAvcStatus *status);

/* Open the same single real decoder with the explicit NV12-style SDK output
 * profile (SCE_AVCDEC_PIXELFORMAT_YUV420_PACKED_RASTER).  Lifetime, caller
 * capacity, four slots/guards, ownership, failure and retry rules are exactly
 * those of native_avc_open; only the output metadata and used payload bytes
 * differ (see NativeAvcFrame).  No CPU CSC and no full-frame copy are done.
 * This profile is not claimed as device-validated or guest-integrated. */
NativeAvcResult native_avc_open_nv12(NativeAvc **out_avc,
                                     uint32_t max_au_bytes,
                                     NativeAvcStatus *status);

/* Submit one original complete Annex B AU.  On OK, *produced is 1 and
 * out_frame is one real lease, or *produced is 0 when the SDK returned rc==0
 * with numOfOutput==0 (the AU was consumed).  WOULD_BLOCK means no SDK call was
 * made and the AU was not consumed (all four slots leased, or AvailableSize <
 * size).  A non-zero SDK result is NATIVE_ERROR and makes the context fatal; no
 * retry, fake frame, or fallback is done here.  Any output readback/pointer/
 * boundary/guard mismatch (including a zero-output call's guards) is
 * UNSUPPORTED, fatal, and returns no frame. */
NativeAvcResult native_avc_decode_annexb(NativeAvc *avc, const void *bytes,
                                         uint32_t size, uint64_t opaque_tag,
                                         NativeAvcFrame *out_frame,
                                         uint32_t *produced,
                                         NativeAvcStatus *status);

/* Perform one real sceAvcdecDecodeStop and return at most one real lease.
 * produced==1: call again after releasing/using the lease.  produced==0 with
 * OK: the last real Stop returned numOfOutput==0, drain_done is set, and later
 * decode calls are rejected.  Calling drain after done returns OK/produced==0
 * without another SDK call.  All slots leased returns WOULD_BLOCK; draining is
 * still latched so decode cannot slip in afterwards.  Eight Stop attempts is
 * the local budget (RANGE/DRAIN_BUDGET/fatal when exceeded). */
NativeAvcResult native_avc_drain(NativeAvc *avc, NativeAvcFrame *out_frame,
                                 uint32_t *produced, NativeAvcStatus *status);

/* Release one exact lease.  The caller must have finished GPU work and removed
 * every external mapping of frame->data first.  A forged slot/generation/data
 * token or a double release returns STATE and changes nothing.  Success returns
 * the slot to the free list and clears the caller's frame struct; it does not
 * free the underlying memblock.  close with an outstanding lease is STATE. */
NativeAvcResult native_avc_release_frame(NativeAvc *avc, NativeAvcFrame *frame,
                                         NativeAvcStatus *status);

/* Close/retry one context.  DeleteDecoder -> TermLibrary -> Free out blocks ->
 * Free DPB -> free ES.  A Delete/Term failure stops before Free; a Free failure
 * keeps that exact block owner.  On any cleanup failure *avc is unchanged and
 * the context keeps the real ctrl/UID/base/bytes/ES for a later retry.  Only a
 * fully successful close frees the object and sets *avc=NULL.  With any
 * outstanding lease this returns STATE and releases nothing. */
NativeAvcResult native_avc_close(NativeAvc **avc, NativeAvcStatus *status);

#endif /* MHGU_VITA_NATIVE_AVC_H */
