/* Real SceAudiodec AAC-LC ADTS decoder (native-only; see native_aac.h).
 *
 * Every named SDK symbol and field below comes from the installed headers
 * /usr/local/vitasdk/arm-vita-eabi/include/psp2/audiodec.h,
 * psp2/sysmodule.h and psp2/kernel/clib.h.
 * No SDK context layout, no invented error constant, no fake PCM and no
 * SceAudioOut path is used.  The stage-4 movie path still owns presentation;
 * this leaf only turns one original complete ADTS frame into the SDK's actual
 * output buffer for that frame.
 *
 * v12 device fact: v11 logged AUDIO aac-open result=5 stage=6 native=0x00000000
 * with init_error=0 create_error=0, so sceAudiodecInitLibrary and
 * sceAudiodecCreateDecoder both succeeded and only the old post-Create
 * SceAudiodecInfoAac echo check rejected the decoder.  psp2/audiodec.h:155-161
 * defines SceAudiodecInfoAac{size,isAdts,ch,samplingRate,isSbr} as stream
 * configuration, while SceAudiodecCtrl.maxEsSize/maxPcmSize/wordLength
 * (psp2/audiodec.h:163-174) are the create-time outputs this provider fills in
 * itself.  Create-time validation therefore keeps only those outputs; the five
 * info words are observed and logged (NativeAacStatus.info_at_create), and the
 * stream-consistency requirement moved to the post-Decode output validation.
 */
#include "native_aac.h"

#include <assert.h>
#include <malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/audiodec.h>
#include <psp2/kernel/clib.h>
#include <psp2/sysmodule.h>

static_assert((uint32_t)SCE_AUDIODEC_AAC_MAX_ES_SIZE == NATIVE_AAC_MAX_ES_BYTES,
              "AAC ES buffer must be the SDK's declared maximum");
static_assert((uint32_t)SCE_AUDIODEC_AAC_MAX_SAMPLES * NATIVE_AAC_CHANNELS * 2u ==
                  NATIVE_AAC_MAX_PCM_BYTES,
              "AAC PCM buffer must hold the SDK's maximum 16-bit stereo samples");
static_assert(SCE_AUDIODEC_ALIGNMENT_SIZE == 0x100u,
              "SceAudiodec buffers use the SDK's 256-byte alignment");
static_assert(sizeof(SceAudiodecInitStreamParam) == 8u,
              "SceAudiodecInitParam.aac is the SDK's 8-byte size/totalStreams pair");
static_assert(sizeof(SceAudiodecInfoAac) == 0x14u,
              "SceAudiodecInfoAac is the SDK's 0x14-byte structure");
static_assert(sizeof(SceAudiodecCtrl) == 0x28u,
              "SceAudiodecCtrl is the SDK's 0x28-byte public control structure");

struct NativeAac {
    SceAudiodecCtrl ctrl;
    SceAudiodecInfo info;
    uint8_t *es;
    uint8_t *pcm;
    int library_owner;
    int decoder_created;
    int ready;
    NativeAacModuleState module_state;
    int module_owner;
    uint32_t decode_calls;
    uint32_t decode_ok;
    uint32_t reset_calls;
};

/* The one instance and the process-lifetime module observation are process
 * state, protected by this real mutex for open/close.  decode/reset never take
 * it: the public contract keeps all calls on one context serial. */
static pthread_mutex_t g_api_mutex = PTHREAD_MUTEX_INITIALIZER;
static NativeAac *g_instance;
static NativeAacModuleState g_module_state = NATIVE_AAC_MODULE_UNKNOWN;

static void status_init(NativeAacStatus *status)
{
    if (status == NULL) {
        return;
    }
    memset(status, 0, sizeof *status);
    status->result = NATIVE_AAC_STATE;
    status->stage = NATIVE_AAC_STAGE_NONE;
}

static NativeAacResult set_status(NativeAacStatus *status, NativeAacResult result,
                                  NativeAacStage stage, int native_error)
{
    if (status != NULL) {
        status->result = result;
        status->stage = stage;
        status->native_error = native_error;
    }
    return result;
}

/* Called under g_api_mutex only.  The module owner is deliberately one process
 * reference: AAC close never unloads the module because a later video audio
 * leaf may share it. */
static void status_module(NativeAacStatus *status)
{
    if (status == NULL) {
        return;
    }
    status->module_state = g_module_state;
    status->module_owner =
        (g_module_state == NATIVE_AAC_MODULE_OWNED_REFERENCE) ? 1 : 0;
}

static void status_context(NativeAacStatus *status, const NativeAac *aac)
{
    if (status == NULL) {
        return;
    }
    status->library_owner = aac->library_owner;
    status->decoder_created = aac->decoder_created;
    status->module_state = aac->module_state;
    status->module_owner = aac->module_owner;
    status->decode_calls = aac->decode_calls;
    status->decode_ok = aac->decode_ok;
    status->reset_calls = aac->reset_calls;
}

static void discard_locked(NativeAac *aac)
{
    if (aac == NULL) {
        return;
    }
    free(aac->es);
    free(aac->pcm);
    aac->es = NULL;
    aac->pcm = NULL;
    memset(aac, 0, sizeof *aac);
    if (g_instance == aac) {
        g_instance = NULL;
    }
    free(aac);
}

/* Delete and Term are paired with this context's own Init/Create rcs only.
 * A failed cleanup keeps the object and every remaining ownership flag alive
 * for an explicit close retry.  The caller already selected its root result;
 * this helper only adds cleanup_error/cleanup_stage on failure. */
static int release_locked(NativeAac *aac, NativeAacStatus *status)
{
    int rc;

    if (aac == NULL) {
        return 1;
    }
    aac->ready = 0;
    if (aac->decoder_created) {
        rc = sceAudiodecDeleteDecoder(&aac->ctrl);
        if (rc < 0) {
            if (status != NULL) {
                status->cleanup_error = rc;
                status->cleanup_stage = NATIVE_AAC_STAGE_DELETE_DECODER;
            }
            return 0;
        }
        aac->decoder_created = 0;
        aac->ctrl.handle = 0;
        aac->ctrl.inputEsSize = 0;
        aac->ctrl.outputPcmSize = 0;
        if (status != NULL) {
            status->decoder_created = 0;
        }
    }
    if (aac->library_owner) {
        rc = sceAudiodecTermLibrary(SCE_AUDIODEC_TYPE_AAC);
        if (rc < 0) {
            if (status != NULL) {
                status->cleanup_error = rc;
                status->cleanup_stage = NATIVE_AAC_STAGE_TERM_LIBRARY;
            }
            return 0;
        }
        aac->library_owner = 0;
        if (status != NULL) {
            status->library_owner = 0;
        }
    }
    discard_locked(aac);
    return 1;
}

/* Only the public AUDIOCODEC module id is used.  rc 0 is a borrow and exactly
 * UNLOADED is load-then-own.  v10 device fact: IsLoaded(0x0037) returned
 * 0x805A1000 SCE_SYSMODULE_ERROR_INVALID_VALUE, which the old MODULE_CHECK
 * rejection treated as fatal before sceAudiodecInitLibrary ever ran (the same
 * class as the v2 AVCDEC 0x54 INVALID_VALUE episode).  For any other negative
 * rc this attempts Load exactly once, logs both real rcs, and if Load also
 * fails lets InitLibrary be authoritative with no reference claimed.  It never
 * Unloads, never invents a different module id and never reports a reference
 * it did not acquire. */
static NativeAacResult ensure_audio_module(NativeAacStatus *status)
{
    int rc;

    if (g_module_state == NATIVE_AAC_MODULE_OWNED_REFERENCE) {
        status_module(status);
        return NATIVE_AAC_OK;
    }
    rc = sceSysmoduleIsLoaded(SCE_SYSMODULE_AUDIOCODEC);
    if (rc == 0) {
        if (g_module_state != NATIVE_AAC_MODULE_OWNED_REFERENCE) {
            g_module_state = NATIVE_AAC_MODULE_BORROWED;
        }
        status_module(status);
        return NATIVE_AAC_OK;
    }
    if ((uint32_t)rc == (uint32_t)SCE_SYSMODULE_ERROR_UNLOADED) {
        rc = sceSysmoduleLoadModule(SCE_SYSMODULE_AUDIOCODEC);
        if (rc == 0) {
            g_module_state = NATIVE_AAC_MODULE_OWNED_REFERENCE;
            status_module(status);
            return NATIVE_AAC_OK;
        }
        g_module_state = NATIVE_AAC_MODULE_UNKNOWN;
        status_module(status);
        if (rc < 0) {
            return set_status(status, NATIVE_AAC_NATIVE_ERROR,
                              NATIVE_AAC_STAGE_MODULE_LOAD, rc);
        }
        return set_status(status, NATIVE_AAC_STATE, NATIVE_AAC_STAGE_MODULE_LOAD, 0);
    }
    g_module_state = NATIVE_AAC_MODULE_UNKNOWN;
    status_module(status);
    if (rc < 0) {
        int load_rc;

        sceClibPrintf("native_aac module-check stage=MODULE_CHECK "
                      "isloaded_rc=0x%08X action=load_once\n",
                      (unsigned int)rc);
        load_rc = sceSysmoduleLoadModule(SCE_SYSMODULE_AUDIOCODEC);
        if (load_rc == 0) {
            g_module_state = NATIVE_AAC_MODULE_OWNED_REFERENCE;
            status_module(status);
            sceClibPrintf("native_aac module-load stage=MODULE_LOAD "
                          "isloaded_rc=0x%08X load_rc=0x%08X "
                          "module_ref_held=1 module_ref_unknown=0\n",
                          (unsigned int)rc, (unsigned int)load_rc);
            return NATIVE_AAC_OK;
        }
        sceClibPrintf("native_aac module-load stage=MODULE_LOAD "
                      "isloaded_rc=0x%08X load_rc=0x%08X "
                      "module_ref_held=0 module_ref_unknown=1 "
                      "continue=INIT_LIBRARY\n",
                      (unsigned int)rc, (unsigned int)load_rc);
        /* Load did not give this process a reference: claim none and Unload
         * nothing.  The real Init return code below is authoritative. */
        return NATIVE_AAC_OK;
    }
    return set_status(status, NATIVE_AAC_STATE, NATIVE_AAC_STAGE_MODULE_CHECK, 0);
}

/* Header-only validation: no SDK call and no output before this passes. */
static NativeAacResult validate_adts(const uint8_t *frame, uint32_t frame_bytes)
{
    uint32_t header_bytes;
    uint32_t frame_length;
    uint32_t profile;
    uint32_t frequency_index;
    uint32_t channels;

    if (frame_bytes < 7u) {
        return NATIVE_AAC_FORMAT;
    }
    if (frame[0] != 0xFFu || (frame[1] & 0xF6u) != 0xF0u) {
        return NATIVE_AAC_FORMAT;
    }
    header_bytes = ((frame[1] & 0x01u) != 0u) ? 7u : 9u;
    if (frame_bytes < header_bytes) {
        return NATIVE_AAC_FORMAT;
    }
    frame_length = ((uint32_t)(frame[3] & 0x03u) << 11) |
                   ((uint32_t)frame[4] << 3) |
                   ((uint32_t)frame[5] >> 5);
    if (frame_length != frame_bytes) {
        return NATIVE_AAC_FORMAT;
    }
    profile = ((uint32_t)frame[2] >> 6) & 0x03u;
    frequency_index = ((uint32_t)frame[2] >> 2) & 0x0Fu;
    channels = (((uint32_t)frame[2] & 0x01u) << 2) |
               ((uint32_t)frame[3] >> 6);
    if (profile != 1u || frequency_index != 3u || channels != 2u) {
        return NATIVE_AAC_UNSUPPORTED;
    }
    if ((frame[6] & 0x03u) != 0u) {
        return NATIVE_AAC_UNSUPPORTED;
    }
    return NATIVE_AAC_OK;
}

/* v12: record the raw five SceAudiodecInfoAac words as they stand after a
 * successful Create.  This is an observation, not an acceptance decision; the
 * provider itself pre-filled the declared stream configuration before Create,
 * so a matching value does not prove the SDK echoed anything. */
static void snapshot_info_at_create(NativeAacStatus *status,
                                    const NativeAac *aac)
{
    if (status == NULL) {
        return;
    }
    status->info_at_create.size = aac->info.aac.size;
    status->info_at_create.is_adts = aac->info.aac.isAdts;
    status->info_at_create.channels = aac->info.aac.ch;
    status->info_at_create.sampling_rate = aac->info.aac.samplingRate;
    status->info_at_create.is_sbr = aac->info.aac.isSbr;
    status->info_at_create.valid = 1;
}

/* The SDK is allowed to report a larger requirement from CreateDecoder than
 * this provider allocated.  Such a decoder is never used: release_locked really
 * deletes/terminates it and open returns UNSUPPORTED.
 *
 * v12: only the create-time outputs this provider may legitimately assert are
 * checked here -- wordLength still 16, and the reported maxima not larger than
 * the buffers this provider declared and allocated (psp2/audiodec.h:163-174).
 * SceAudiodecInfoAac is stream configuration (psp2/audiodec.h:155-161); its
 * post-Create echo is observed in NativeAacStatus.info_at_create and logged,
 * but it never rejects the decoder at Create time.  v11 device fact: Create
 * returned 0 while that echo differed from the declared configuration, so the
 * old create-time info gate rejected a working decoder at stage 6. */
static int created_decoder_supported(const NativeAac *aac)
{
    if (aac->ctrl.maxEsSize > NATIVE_AAC_MAX_ES_BYTES) {
        return 0;
    }
    if (aac->ctrl.maxPcmSize > NATIVE_AAC_MAX_PCM_BYTES) {
        return 0;
    }
    if (aac->ctrl.wordLength != (SceUInt32)NATIVE_AAC_WORD_LENGTH) {
        return 0;
    }
    return 1;
}

/* v12: after Decode the SDK reports the decoded stream in the same
 * SceAudiodecInfoAac (psp2/audiodec.h:155-161).  Only a reported value that is
 * both nonzero and different from the one configuration this provider declared
 * is a real contradiction; zero means "not reported here" and never fails.
 * Declared stream: isAdts=1, ch=2, samplingRate=48000, isSbr=0.  isSbr has a
 * single supported value, so any nonzero report of it is a conflict. */
static int decoded_info_conflicts(const SceAudiodecInfoAac *info)
{
    if (info->isAdts != 0u && info->isAdts != 1u) {
        return 1;
    }
    if (info->ch != 0u && info->ch != NATIVE_AAC_CHANNELS) {
        return 1;
    }
    if (info->samplingRate != 0u &&
        info->samplingRate != NATIVE_AAC_SAMPLING_RATE) {
        return 1;
    }
    if (info->isSbr != 0u) {
        return 1;
    }
    return 0;
}

static int decode_output_supported(const NativeAac *aac, uint32_t bytes)
{
    if (bytes == 0u || bytes > NATIVE_AAC_MAX_PCM_BYTES) {
        return 0;
    }
    if ((bytes % (NATIVE_AAC_CHANNELS * 2u)) != 0u) {
        return 0;
    }
    if (aac->ctrl.wordLength != (SceUInt32)NATIVE_AAC_WORD_LENGTH) {
        return 0;
    }
    if (decoded_info_conflicts(&aac->info.aac)) {
        return 0;
    }
    return 1;
}

NativeAacResult native_aac_open(NativeAac **out_aac, NativeAacStatus *status)
{
    NativeAac *aac = NULL;
    SceAudiodecInitParam init;
    NativeAacResult result;
    int lock_rc;
    int rc;

    status_init(status);
    if (out_aac == NULL) {
        return set_status(status, NATIVE_AAC_STATE, NATIVE_AAC_STAGE_NONE, 0);
    }
    *out_aac = NULL;

    lock_rc = pthread_mutex_lock(&g_api_mutex);
    if (lock_rc != 0) {
        return set_status(status, NATIVE_AAC_STATE, NATIVE_AAC_STAGE_NONE, 0);
    }
    status_module(status);
    if (g_instance != NULL) {
        (void)pthread_mutex_unlock(&g_api_mutex);
        return set_status(status, NATIVE_AAC_STATE, NATIVE_AAC_STAGE_NONE, 0);
    }

    aac = (NativeAac *)calloc(1u, sizeof *aac);
    if (aac == NULL) {
        (void)pthread_mutex_unlock(&g_api_mutex);
        return set_status(status, NATIVE_AAC_ALLOC, NATIVE_AAC_STAGE_ALLOC, 0);
    }
    g_instance = aac;

    result = ensure_audio_module(status);
    if (result != NATIVE_AAC_OK) {
        discard_locked(aac);
        (void)pthread_mutex_unlock(&g_api_mutex);
        return result;
    }
    aac->module_state = g_module_state;
    aac->module_owner =
        (g_module_state == NATIVE_AAC_MODULE_OWNED_REFERENCE) ? 1 : 0;

    /* Real newlib memalign/free pairing; both buffers are exactly the SDK
     * maxima and checked for the SDK's 256-byte alignment. */
    aac->es = (uint8_t *)memalign(SCE_AUDIODEC_ALIGNMENT_SIZE,
                                  (size_t)NATIVE_AAC_MAX_ES_BYTES);
    aac->pcm = (uint8_t *)memalign(SCE_AUDIODEC_ALIGNMENT_SIZE,
                                   (size_t)NATIVE_AAC_MAX_PCM_BYTES);
    if (aac->es == NULL || aac->pcm == NULL ||
        ((uintptr_t)aac->es % (uintptr_t)SCE_AUDIODEC_ALIGNMENT_SIZE) != 0u ||
        ((uintptr_t)aac->pcm % (uintptr_t)SCE_AUDIODEC_ALIGNMENT_SIZE) != 0u) {
        discard_locked(aac);
        (void)pthread_mutex_unlock(&g_api_mutex);
        return set_status(status, NATIVE_AAC_ALLOC, NATIVE_AAC_STAGE_ALLOC, 0);
    }

    memset(&init, 0, sizeof init);
    init.aac.size = (SceUInt32)sizeof init.aac;
    init.aac.totalStreams = 1u;
    rc = sceAudiodecInitLibrary(SCE_AUDIODEC_TYPE_AAC, &init);
    if (status != NULL) {
        status->init_error = (rc < 0) ? rc : 0;
    }
    if (rc < 0) {
        /* ALREADY_INITIALIZED is included here on purpose: this provider never
         * claims another owner's library, never calls CreateDecoder or Term. */
        (void)set_status(status, NATIVE_AAC_NATIVE_ERROR,
                         NATIVE_AAC_STAGE_INIT_LIBRARY, rc);
        discard_locked(aac);
        (void)pthread_mutex_unlock(&g_api_mutex);
        return NATIVE_AAC_NATIVE_ERROR;
    }
    aac->library_owner = 1;
    if (status != NULL) {
        status->library_owner = 1;
    }

    memset(&aac->info, 0, sizeof aac->info);
    aac->info.aac.size = (SceUInt32)sizeof aac->info.aac;
    aac->info.aac.isAdts = 1u;
    aac->info.aac.ch = NATIVE_AAC_CHANNELS;
    aac->info.aac.samplingRate = NATIVE_AAC_SAMPLING_RATE;
    aac->info.aac.isSbr = 0u;

    memset(&aac->ctrl, 0, sizeof aac->ctrl);
    aac->ctrl.size = (SceUInt32)sizeof aac->ctrl;
    aac->ctrl.handle = 0;
    aac->ctrl.pEs = aac->es;
    aac->ctrl.inputEsSize = 0u;
    aac->ctrl.maxEsSize = NATIVE_AAC_MAX_ES_BYTES;
    aac->ctrl.pPcm = aac->pcm;
    aac->ctrl.outputPcmSize = 0u;
    aac->ctrl.maxPcmSize = NATIVE_AAC_MAX_PCM_BYTES;
    aac->ctrl.wordLength = (SceUInt32)NATIVE_AAC_WORD_LENGTH;
    aac->ctrl.pInfo = &aac->info;

    rc = sceAudiodecCreateDecoder(&aac->ctrl, SCE_AUDIODEC_TYPE_AAC);
    if (status != NULL) {
        status->create_error = (rc < 0) ? rc : 0;
    }
    if (rc < 0) {
        (void)set_status(status, NATIVE_AAC_NATIVE_ERROR,
                         NATIVE_AAC_STAGE_CREATE_DECODER, rc);
        if (!release_locked(aac, status)) {
            *out_aac = aac;
        }
        (void)pthread_mutex_unlock(&g_api_mutex);
        return NATIVE_AAC_NATIVE_ERROR;
    }
    aac->decoder_created = 1;
    if (status != NULL) {
        status->decoder_created = 1;
    }

    /* v12: observe, record and log the post-Create SceAudiodecInfoAac words.
     * Non-fatal by construction: see created_decoder_supported() above.  The
     * line prints both the raw words and the declared stream configuration so
     * a differing echo is visible without turning it into a decoder rejection. */
    snapshot_info_at_create(status, aac);
    sceClibPrintf("native_aac create-info stage=CREATE_DECODER fatal=0 "
                  "role=observed_post_create create_error=0 "
                  "post_create_size=0x%08X post_create_isAdts=%u "
                  "post_create_ch=%u post_create_samplingRate=%u "
                  "post_create_isSbr=%u declared_size=0x%08X "
                  "declared_isAdts=1 declared_ch=%u declared_samplingRate=%u "
                  "declared_isSbr=0\n",
                  (unsigned int)aac->info.aac.size,
                  (unsigned int)aac->info.aac.isAdts,
                  (unsigned int)aac->info.aac.ch,
                  (unsigned int)aac->info.aac.samplingRate,
                  (unsigned int)aac->info.aac.isSbr,
                  (unsigned int)sizeof aac->info.aac,
                  (unsigned int)NATIVE_AAC_CHANNELS,
                  (unsigned int)NATIVE_AAC_SAMPLING_RATE);

    if (!created_decoder_supported(aac)) {
        result = set_status(status, NATIVE_AAC_UNSUPPORTED,
                            NATIVE_AAC_STAGE_VALIDATE_DECODER, 0);
        if (!release_locked(aac, status)) {
            *out_aac = aac;
        }
        (void)pthread_mutex_unlock(&g_api_mutex);
        return result;
    }

    aac->ready = 1;
    *out_aac = aac;
    result = set_status(status, NATIVE_AAC_OK, NATIVE_AAC_STAGE_NONE, 0);
    (void)pthread_mutex_unlock(&g_api_mutex);
    return result;
}

NativeAacResult native_aac_decode_adts(NativeAac *aac, const void *frame,
                                       uint32_t frame_bytes, NativeAacPcm *out_pcm,
                                       NativeAacStatus *status)
{
    NativeAacResult validation;
    uint32_t pcm_bytes;
    int rc;

    status_init(status);
    if (out_pcm != NULL) {
        out_pcm->data = NULL;
        out_pcm->bytes = 0;
        out_pcm->frames = 0;
        out_pcm->sampling_rate = 0;
        out_pcm->channels = 0;
    }
    if (aac == NULL || !aac->ready || frame == NULL || out_pcm == NULL) {
        return set_status(status, NATIVE_AAC_STATE, NATIVE_AAC_STAGE_NONE, 0);
    }
    status_context(status, aac);
    if (status != NULL) {
        status->frame_bytes = frame_bytes;
    }
    if (frame_bytes > NATIVE_AAC_MAX_ES_BYTES) {
        return set_status(status, NATIVE_AAC_RANGE,
                          NATIVE_AAC_STAGE_VALIDATE_FRAME, 0);
    }
    validation = validate_adts((const uint8_t *)frame, frame_bytes);
    if (validation != NATIVE_AAC_OK) {
        return set_status(status, validation, NATIVE_AAC_STAGE_VALIDATE_FRAME, 0);
    }

    /* The complete original ADTS frame goes to the SDK; only the unused tail is
     * zeroed so lookahead cannot read a previous frame's bytes. */
    memcpy(aac->es, frame, (size_t)frame_bytes);
    memset(aac->es + frame_bytes, 0,
           (size_t)(NATIVE_AAC_MAX_ES_BYTES - frame_bytes));

    aac->ctrl.pEs = aac->es;
    aac->ctrl.inputEsSize = frame_bytes;
    aac->ctrl.maxEsSize = NATIVE_AAC_MAX_ES_BYTES;
    aac->ctrl.pPcm = aac->pcm;
    aac->ctrl.outputPcmSize = 0u;
    aac->ctrl.maxPcmSize = NATIVE_AAC_MAX_PCM_BYTES;
    aac->ctrl.wordLength = (SceUInt32)NATIVE_AAC_WORD_LENGTH;
    aac->ctrl.pInfo = &aac->info;

    aac->decode_calls++;
    rc = sceAudiodecDecode(&aac->ctrl);
    pcm_bytes = aac->ctrl.outputPcmSize;
    if (status != NULL) {
        /* Raw readback only: the header does not fully document whether
         * inputEsSize means consumed bytes or the submitted size, so it is not
         * reinterpreted as a precise consumption claim. */
        status->input_es_size = aac->ctrl.inputEsSize;
        status->output_pcm_size = pcm_bytes;
        status->decode_calls = aac->decode_calls;
    }
    if (rc < 0) {
        return set_status(status, NATIVE_AAC_NATIVE_ERROR,
                          NATIVE_AAC_STAGE_DECODE, rc);
    }
    aac->decode_ok++;
    if (status != NULL) {
        status->decode_ok = aac->decode_ok;
    }
    if (pcm_bytes == 0u) {
        /* A successful SDK call with no PCM is a genuine empty result: keep
         * pcm NULL and bytes 0 rather than fabricating silence. */
        if (status != NULL) {
            status->pcm_frames = 0u;
        }
        return set_status(status, NATIVE_AAC_OK, NATIVE_AAC_STAGE_NONE, 0);
    }
    if (!decode_output_supported(aac, pcm_bytes)) {
        /* v12: this is the real decoded-stream report point.  Log the raw five
         * words only when a nonzero reported value conflicts with the declared
         * configuration; a zero word is "not reported here", never a conflict. */
        if (decoded_info_conflicts(&aac->info.aac)) {
            sceClibPrintf("native_aac decode-info-conflict "
                          "stage=VALIDATE_OUTPUT size=0x%08X isAdts=%u "
                          "ch=%u samplingRate=%u isSbr=%u "
                          "declared_isAdts=1 declared_ch=%u "
                          "declared_samplingRate=%u declared_isSbr=0 "
                          "zero_means_not_reported=1 fatal=1\n",
                          (unsigned int)aac->info.aac.size,
                          (unsigned int)aac->info.aac.isAdts,
                          (unsigned int)aac->info.aac.ch,
                          (unsigned int)aac->info.aac.samplingRate,
                          (unsigned int)aac->info.aac.isSbr,
                          (unsigned int)NATIVE_AAC_CHANNELS,
                          (unsigned int)NATIVE_AAC_SAMPLING_RATE);
        }
        return set_status(status, NATIVE_AAC_UNSUPPORTED,
                          NATIVE_AAC_STAGE_VALIDATE_OUTPUT, 0);
    }
    out_pcm->data = aac->pcm;
    out_pcm->bytes = pcm_bytes;
    out_pcm->frames = pcm_bytes / (NATIVE_AAC_CHANNELS * 2u);
    out_pcm->sampling_rate = NATIVE_AAC_SAMPLING_RATE;
    out_pcm->channels = NATIVE_AAC_CHANNELS;
    if (status != NULL) {
        status->pcm_frames = out_pcm->frames;
    }
    return set_status(status, NATIVE_AAC_OK, NATIVE_AAC_STAGE_NONE, 0);
}

NativeAacResult native_aac_reset(NativeAac *aac, NativeAacStatus *status)
{
    int rc;

    status_init(status);
    if (aac == NULL || !aac->ready) {
        return set_status(status, NATIVE_AAC_STATE, NATIVE_AAC_STAGE_NONE, 0);
    }
    status_context(status, aac);
    aac->reset_calls++;
    if (status != NULL) {
        status->reset_calls = aac->reset_calls;
    }
    rc = sceAudiodecClearContext(&aac->ctrl);
    if (rc < 0) {
        return set_status(status, NATIVE_AAC_NATIVE_ERROR,
                          NATIVE_AAC_STAGE_CLEAR_CONTEXT, rc);
    }
    /* Only an SDK rc==0 authorises clearing the host's output state. */
    aac->ctrl.inputEsSize = 0u;
    aac->ctrl.outputPcmSize = 0u;
    memset(aac->pcm, 0, (size_t)NATIVE_AAC_MAX_PCM_BYTES);
    if (status != NULL) {
        status->input_es_size = 0u;
        status->output_pcm_size = 0u;
        status->pcm_frames = 0u;
    }
    return set_status(status, NATIVE_AAC_OK, NATIVE_AAC_STAGE_NONE, 0);
}

NativeAacResult native_aac_close(NativeAac **aac, NativeAacStatus *status)
{
    NativeAac *current;
    NativeAacResult result;
    int lock_rc;

    status_init(status);
    if (aac == NULL || *aac == NULL) {
        return set_status(status, NATIVE_AAC_STATE, NATIVE_AAC_STAGE_NONE, 0);
    }
    lock_rc = pthread_mutex_lock(&g_api_mutex);
    if (lock_rc != 0) {
        return set_status(status, NATIVE_AAC_STATE, NATIVE_AAC_STAGE_NONE, 0);
    }
    current = *aac;
    if (g_instance != current) {
        (void)pthread_mutex_unlock(&g_api_mutex);
        return set_status(status, NATIVE_AAC_STATE, NATIVE_AAC_STAGE_NONE, 0);
    }
    status_context(status, current);
    if (release_locked(current, status)) {
        *aac = NULL;
        result = set_status(status, NATIVE_AAC_OK, NATIVE_AAC_STAGE_NONE, 0);
    } else {
        /* Keep the exact cleanup rc and the pending object; this is not a
         * successful close and the caller must retry. */
        if (status != NULL) {
            status->result = NATIVE_AAC_NATIVE_ERROR;
            status->native_error = status->cleanup_error;
            status->stage = status->cleanup_stage;
        }
        result = NATIVE_AAC_NATIVE_ERROR;
    }
    (void)pthread_mutex_unlock(&g_api_mutex);
    return result;
}
