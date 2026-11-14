/* Native-only real AAC-LC ADTS decoder provider (SceAudiodec), no Guest ABI.
 *
 * SCOPE
 *   One real SceAudiodec AAC decoder for the movie audio path.  It accepts only
 *   an original complete ADTS frame that describes AAC-LC, 48000 Hz, stereo,
 *   isSbr=0, 16-bit PCM and exactly one raw_data_block.  The ADTS sync word,
 *   profile, frequency index, channel configuration, protection/header length,
 *   the 12-bit frame length versus the caller's real frame_bytes and the block
 *   count are checked BEFORE any SDK call.  A malformed frame returns FORMAT; a
 *   syntactically valid ADTS frame outside that one supported configuration
 *   returns UNSUPPORTED.  This provider never claims general AAC/HE-AAC/SBR,
 *   multichannel or multi-block support.
 *
 *   The real full ADTS bytes (7- or 9-byte header plus payload and any CRC) are
 *   copied into the decoder's elementary-stream buffer; the header is never
 *   reconstructed or replaced and no fake bytes are appended.  The whole ES
 *   buffer is zeroed first so decoder lookahead cannot see stale bytes.  The
 *   decoder is the only PCM producer: this module does not resample, render in
 *   software, output to SceAudioOut, create timestamps/PTS, or invent a flush /
 *   end-of-stream call.  Whether a frame yields PCM is the SDK's real result.
 *
 * CREATE-TIME CAPACITY VS DECODE-TIME INFO (v13)
 *   psp2/audiodec.h:155-161 defines SceAudiodecInfoAac{size,isAdts,ch,
 *   samplingRate,isSbr} as the stream configuration this provider fills in and
 *   hands to sceAudiodecCreateDecoder.  SceAudiodecCtrl.wordLength is an input
 *   request (16 means 16-bit PCM); maxEsSize/maxPcmSize are the decoder's
 *   post-Create requirement, not a caller-capacity limit: the fixed public
 *   client creates the decoder first and only then reads ctrl.maxEsSize and
 *   ctrl.maxPcmSize, allocates each 256-byte aligned and binds pEs/pPcm
 *   (docs/evidence/.../avc-public-drain-v1/wiliwili-ffmpeg.patch:517-532).
 *   v13 therefore keeps pEs/pPcm NULL and both maxima 0 before Create, reads
 *   the actual requirement back, applies an explicit local policy range
 *   (ES 7..64 KiB, PCM 4..8192 and 4-byte multiple, wordLength exactly 16),
 *   then allocates and binds.  A Create-time info echo is recorded
 *   (info_at_create) but not gated; the strict stream-consistency check runs
 *   after sceAudiodecDecode.  v12's claim that the five info words differed at
 *   Create was an echo misdiagnosis: the words are the declared configuration
 *   and are checked exactly at output, where zero is a conflict, not
 *   "unreported".
 *
 * SDK FACTS (local /usr/local/vitasdk/arm-vita-eabi/include/psp2/audiodec.h)
 *   SCE_AUDIODEC_TYPE_AAC = 0x1005, InitParam.aac is an 8-byte
 *   {size, totalStreams} pair, InfoAac is 0x14 bytes, Ctrl is 0x28 bytes,
 *   SCE_AUDIODEC_AAC_MAX_ES_SIZE=1536, AAC_MAX_SAMPLES=2048,
 *   word length 16 and alignment 0x100.  The ES and PCM buffers are obtained
 *   with the real newlib memalign() and released with its paired free(); no
 *   private SDK field or opaque context layout is touched.
 *
 * LIFETIME / OWNERSHIP
 *   - Only one NativeAac instance exists per process (single stream).  A global
 *     mutex serialises open/close; while an instance (including an open-failed
 *     pending cleanup owner) exists, a later open returns STATE.  The caller
 *     keeps all other calls serial and never calls across close/decode.
 *   - library_owner follows this context's sceAudiodecInitLibrary rc==0 and
 *     decoder_created follows sceAudiodecCreateDecoder rc==0, independently.
 *     SceAudiodecCtrl.handle 0 is a valid SDK handle and is never used as a
 *     failure sentinel.  ALREADY_INITIALIZED is never treated as our own
 *     library: this open fails without Create/Term of somebody else's library.
 *   - open success returns *out_aac non-NULL and ready.  An open failure whose
 *     required DeleteDecoder/TermLibrary cleanup fails returns *out_aac
 *     non-NULL but not ready; the caller must retain it and retry close.
 *     Otherwise open failure leaves *out_aac NULL after releasing everything.
 *   - close deletes the decoder then terminates the library it owns.  If a
 *     Delete or Term call is negative, the object, failed ownership and
 *     buffers are kept for a later close retry; a failure is never reported as
 *     a successful close.  Only after all owned SDK resources are released is
 *     the object zeroed, freed and *out_aac set NULL.
 *
 * SYSMODULE
 *   Public SCE_SYSMODULE_AUDIOCODEC (0x0037) only.  sceSysmoduleIsLoaded is
 *   called first: rc 0 borrows an already-loaded module without claiming its
 *   ownership; only SCE_SYSMODULE_ERROR_UNLOADED triggers
 *   sceSysmoduleLoadModule.  A successful load is a process-lifetime module
 *   reference and is never unloaded from NativeAac close (future video audio
 *   may share it).  Other negative rcs are reported unchanged, with no retry or
 *   fallback here.  The module state and owner are exposed in NativeAacStatus;
 *   module ownership is deliberately separate from Init/Term library ownership.
 *
 * STATUS
 *   native_error is always a real negative SDK return code (0 when the result
 *   is local or no SDK call failed).  stage says which real call produced it;
 *   init_error/create_error retain the open-time Init/Create rc and
 *   cleanup_error/cleanup_stage retain a cleanup failure even when the primary
 *   result is a different open root cause.  Counters count real calls/attempts.
 *   info_at_create records the five SceAudiodecInfoAac words immediately after
 *   a successful Create with valid=1.  ctrl_at_create records the actual
 *   post-Create wordLength/maxEsSize/maxPcmSize requirement and the real
 *   aligned allocation sizes.  Neither is an acceptance shortcut: the
 *   requirement range and the decoded-info consistency are checked at their
 *   own stages.  A zero decoded-info word is a real conflict now, not
 *   "unreported" (v12's Create echo was correct; its rejection narrative was a
 *   misdiagnosis).
 */
#ifndef MHGU_VITA_NATIVE_AAC_H
#define MHGU_VITA_NATIVE_AAC_H

#include <stdint.h>

/* 1536 is the logical maximum for one original ADTS frame, not a claim about
 * the SDK's post-Create requirement.  The real requirement is read back from
 * SceAudiodecCtrl and must fit the local ES allocation safety policy below. */
#define NATIVE_AAC_MAX_ES_BYTES 1536u
#define NATIVE_AAC_MAX_PCM_BYTES 8192u /* 2048 samples * 2 ch * 2 bytes */
/* Local allocation safety policy, deliberately not named as an SDK constant:
 * no real decoder requirement above this is accepted or allocated. */
#define NATIVE_AAC_ES_ALLOC_MAX_BYTES (64u * 1024u)
#define NATIVE_AAC_SAMPLING_RATE 48000u
#define NATIVE_AAC_CHANNELS 2u
#define NATIVE_AAC_WORD_LENGTH 16u

typedef struct NativeAac NativeAac;

typedef enum NativeAacResult {
    NATIVE_AAC_OK = 0,
    NATIVE_AAC_FORMAT = 1,       /* malformed/short/non-matching ADTS frame */
    NATIVE_AAC_RANGE = 2,        /* frame larger than the declared ES buffer */
    NATIVE_AAC_ALLOC = 3,        /* host object/ES/PCM allocation failure */
    NATIVE_AAC_STATE = 4,        /* wrong lifetime/instance/caller state */
    NATIVE_AAC_UNSUPPORTED = 5,  /* valid ADTS outside AAC-LC 48k stereo 1-block */
    NATIVE_AAC_NATIVE_ERROR = 6  /* real negative SDK rc, see status.stage */
} NativeAacResult;

typedef enum NativeAacStage {
    NATIVE_AAC_STAGE_NONE = 0,
    NATIVE_AAC_STAGE_ALLOC = 1,
    NATIVE_AAC_STAGE_MODULE_CHECK = 2,
    NATIVE_AAC_STAGE_MODULE_LOAD = 3,
    NATIVE_AAC_STAGE_INIT_LIBRARY = 4,
    NATIVE_AAC_STAGE_CREATE_DECODER = 5,
    NATIVE_AAC_STAGE_VALIDATE_DECODER = 6,
    NATIVE_AAC_STAGE_VALIDATE_FRAME = 7,
    NATIVE_AAC_STAGE_DECODE = 8,
    NATIVE_AAC_STAGE_VALIDATE_OUTPUT = 9,
    NATIVE_AAC_STAGE_CLEAR_CONTEXT = 10,
    NATIVE_AAC_STAGE_DELETE_DECODER = 11,
    NATIVE_AAC_STAGE_TERM_LIBRARY = 12
} NativeAacStage;

typedef enum NativeAacModuleState {
    NATIVE_AAC_MODULE_UNKNOWN = 0,
    NATIVE_AAC_MODULE_BORROWED = 1,        /* IsLoaded rc0; not our reference */
    NATIVE_AAC_MODULE_OWNED_REFERENCE = 2  /* LoadModule rc0; process lifetime */
} NativeAacModuleState;

/* The five SceAudiodecInfoAac words as they stood after Create returned 0.
 *
 * v12's device log showed these words correct; the earlier "mismatch" reading
 * was a parent echo misdiagnosis.  They are still recorded as evidence, and
 * the post-Decode consistency check below requires exactly the one declared
 * stream (isAdts=1, ch=2, samplingRate=48000, isSbr=0); a zero word no longer
 * means "not reported". */
typedef struct NativeAacInfoSnapshot {
    uint32_t size;
    uint32_t is_adts;
    uint32_t channels;
    uint32_t sampling_rate;
    uint32_t is_sbr;
    int valid; /* 1 only when Create returned 0 and the words were read back */
} NativeAacInfoSnapshot;

/* Post-Create SceAudiodecCtrl requirement snapshot plus the real aligned
 * allocation this provider made from it.  es_alloc_bytes/pcm_alloc_bytes are
 * 0 until the corresponding memalign succeeded. */
typedef struct NativeAacCtrlSnapshot {
    uint32_t max_es_size;
    uint32_t max_pcm_size;
    uint32_t word_length;
    uint32_t es_alloc_bytes;
    uint32_t pcm_alloc_bytes;
    int valid;
} NativeAacCtrlSnapshot;

typedef struct NativeAacStatus {
    NativeAacResult result;
    int native_error;              /* real negative SDK rc for stage, else 0 */
    NativeAacStage stage;
    int init_error;                /* open-time InitLibrary rc<0, else 0 */
    int create_error;              /* open-time CreateDecoder rc<0, else 0 */
    int cleanup_error;             /* forced open cleanup rc<0, else 0 */
    NativeAacStage cleanup_stage;  /* DELETE_DECODER or TERM_LIBRARY */
    int library_owner;             /* this ctx owns a successful Init */
    int decoder_created;           /* this ctx owns a successful Create */
    NativeAacModuleState module_state;
    int module_owner;              /* process-lifetime LoadModule reference */
    uint32_t frame_bytes;          /* caller frame length accepted for decode */
    uint32_t input_es_size;        /* raw ctrl.inputEsSize read back after Decode */
    uint32_t output_pcm_size;      /* raw ctrl.outputPcmSize read back after Decode */
    uint32_t pcm_frames;           /* output_pcm_size / 4 when PCM is returned */
    uint32_t decode_calls;         /* sceAudiodecDecode calls attempted */
    uint32_t decode_ok;            /* Decode calls that returned rc >= 0 */
    uint32_t reset_calls;          /* sceAudiodecClearContext calls attempted */
    NativeAacInfoSnapshot info_at_create; /* post-Create observation */
    NativeAacCtrlSnapshot ctrl_at_create; /* post-Create requirement+alloc */
} NativeAacStatus;

/* One decode result.  data points into the decoder's internal 256-byte-aligned
 * PCM buffer and is read-only; it stays valid only until the next decode,
 * reset or close on the same context.  bytes/frames are exactly the raw
 * ctrl.outputPcmSize that the SDK returned and its 4-byte stereo frame count;
 * they are 0 and data is NULL when the SDK produced no PCM this call.  No PTS
 * is created. */
typedef struct NativeAacPcm {
    const void *data;
    uint32_t bytes;
    uint32_t frames;
    uint32_t sampling_rate;
    uint32_t channels;
} NativeAacPcm;

/* Open the one real AAC decoder.  On OK, *out_aac is non-NULL/ready.  On every
 * failure *out_aac is NULL except when a required cleanup call itself failed;
 * then it is non-NULL/not-ready and must be passed to native_aac_close later.
 * status may be NULL; when supplied it is always fully initialised. */
NativeAacResult native_aac_open(NativeAac **out_aac, NativeAacStatus *status);

/* Decode exactly one original complete ADTS frame.  frame_bytes must equal the
 * ADTS frame length and must fit both the 1536-byte logical frame bound and
 * the real aligned ES allocation.  If the SDK reports outputPcmSize==0,
 * out_pcm is {NULL,0,0,0,0}; a non-zero size must be <= the real aligned PCM
 * allocation, <= 8192 and a multiple of 4 or this returns UNSUPPORTED without
 * exposing PCM.  The post-Decode SceAudiodecInfoAac must be exactly the
 * declared stream (isAdts=1, ch=2, samplingRate=48000, isSbr=0).  Decode never
 * rewrites the post-Create maxEsSize/maxPcmSize.  The status raw input_es_size
 * is read back from the SDK and does not assert how many bytes were consumed. */
NativeAacResult native_aac_decode_adts(NativeAac *aac, const void *frame,
                                       uint32_t frame_bytes, NativeAacPcm *out_pcm,
                                       NativeAacStatus *status);

/* sceAudiodecClearContext only.  Host output state is cleared only after the
 * SDK returns rc==0; a negative rc keeps the context/library intact (no fake
 * reset).  No seek/flush semantics beyond the documented ClearContext call. */
NativeAacResult native_aac_reset(NativeAac *aac, NativeAacStatus *status);

/* Close/retry one context.  On a Delete/Term negative rc the context stays
 * owned (not ready) for a later retry; only a fully successful close frees the
 * buffers/object and sets *aac=NULL.  close(NULL) is STATE. */
NativeAacResult native_aac_close(NativeAac **aac, NativeAacStatus *status);

#endif /* MHGU_VITA_NATIVE_AAC_H */
