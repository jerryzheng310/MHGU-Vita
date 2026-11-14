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
 * v13 capacity semantics: SceAudiodecCtrl.maxEsSize/maxPcmSize are the
 * decoder's post-Create requirement.  The fixed public client creates the
 * decoder first, reads those two fields back, allocates each aligned and only
 * then binds pEs/pPcm (wiliwili ffmpeg.patch:517-532).  This provider does the
 * same: before Create pEs/pPcm are NULL and both maxima are 0; after a
 * successful Create it snapshots and logs wordLength/maxEsSize/maxPcmSize,
 * applies the local requirement policy in created_ctrl_conflict(), allocates
 * each requirement rounded up to the SDK's 256-byte alignment and binds the
 * buffers.  wordLength is an input request (16 = 16-bit PCM); a real post-Create
 * value other than 16 is logged and rejected rather than ignored.  Decode never
 * rewrites the returned maxima.  SceAudiodecInfoAac is stream configuration;
 * the five words are recorded at Create and checked strictly after Decode
 * (isAdts=1, ch=2, samplingRate=48000, isSbr=0, zero is a conflict).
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
    uint32_t es_capacity;
    uint32_t pcm_capacity;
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

/* Record the five SceAudiodecInfoAac words as they stand after a successful
 * Create.  v12's device log showed them correct; this remains evidence, never
 * an acceptance shortcut. */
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

/* Snapshot the real post-Create requirement.  Allocation bytes stay 0 until
 * the corresponding memalign really succeeded. */
static void snapshot_ctrl_at_create(NativeAacStatus *status,
                                    const NativeAac *aac)
{
    if (status == NULL) {
        return;
    }
    status->ctrl_at_create.max_es_size = (uint32_t)aac->ctrl.maxEsSize;
    status->ctrl_at_create.max_pcm_size = (uint32_t)aac->ctrl.maxPcmSize;
    status->ctrl_at_create.word_length = (uint32_t)aac->ctrl.wordLength;
    status->ctrl_at_create.es_alloc_bytes = 0u;
    status->ctrl_at_create.pcm_alloc_bytes = 0u;
    status->ctrl_at_create.valid = 1;
}

static uint32_t align_up_alloc(uint32_t value)
{
    return (value + (uint32_t)SCE_AUDIODEC_ALIGNMENT_SIZE - 1u) &
           ~((uint32_t)SCE_AUDIODEC_ALIGNMENT_SIZE - 1u);
}

/* The decoder's own post-Create requirement must fit an explicit local policy:
 * ES 7 bytes..64 KiB (the lower bound is the smallest possible ADTS frame, the
 * upper bound is this probe's policy, not an SDK constant), PCM 4..8192 bytes
 * and a whole 4-byte stereo frame.  wordLength is a real post-Create value and
 * must stay the 16-bit request; a different true value means a real PCM format
 * conflict and is rejected, never ignored.  Returns the conflicted field name
 * or NULL when acceptable. */
static const char *created_ctrl_conflict(const SceAudiodecCtrl *ctrl)
{
    if (ctrl->wordLength != (SceUInt32)NATIVE_AAC_WORD_LENGTH) {
        return "wordLength";
    }
    if (ctrl->maxEsSize < 7u ||
        ctrl->maxEsSize > NATIVE_AAC_ES_ALLOC_MAX_BYTES) {
        return "maxEsSize";
    }
    if (ctrl->maxPcmSize < 4u ||
        ctrl->maxPcmSize > NATIVE_AAC_MAX_PCM_BYTES ||
        (ctrl->maxPcmSize % (NATIVE_AAC_CHANNELS * 2u)) != 0u) {
        return "maxPcmSize";
    }
    return NULL;
}

/* v13 strict output check: after Decode the SDK reports the decoded stream in
 * the same SceAudiodecInfoAac (psp2/audiodec.h:155-161).  The only supported
 * stream is exactly isAdts=1, ch=2, samplingRate=48000, isSbr=0.  A zero word
 * is a real conflict, not "not reported": v12's Create echo already showed the
 * five words correct, so no zero-at-output allowance is kept. */
static int decoded_info_conflicts(const SceAudiodecInfoAac *info)
{
    if (info->isAdts != 1u) {
        return 1;
    }
    if (info->ch != NATIVE_AAC_CHANNELS) {
        return 1;
    }
    if (info->samplingRate != NATIVE_AAC_SAMPLING_RATE) {
        return 1;
    }
    if (info->isSbr != 0u) {
        return 1;
    }
    return 0;
}

static int decode_output_supported(const NativeAac *aac, uint32_t bytes)
{
    if (bytes == 0u || bytes > NATIVE_AAC_MAX_PCM_BYTES ||
        bytes > aac->pcm_capacity) {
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
    const char *conflict;
    uint32_t es_alloc;
    uint32_t pcm_alloc;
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

    /* v13: no ES/PCM allocation before Create.  The public fixed client
     * creates first and allocates from the returned ctrl.maxEsSize/maxPcmSize
     * (wiliwili ffmpeg.patch:517-532), so pEs/pPcm stay NULL and both maxima 0
     * until the real requirement is known below. */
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
    aac->ctrl.pEs = NULL;
    aac->ctrl.inputEsSize = 0u;
    aac->ctrl.maxEsSize = 0u;
    aac->ctrl.pPcm = NULL;
    aac->ctrl.outputPcmSize = 0u;
    aac->ctrl.maxPcmSize = 0u;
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

    /* v13: record and log the real post-Create requirement.  The five info
     * words are echoed correctly on this device; they are recorded here and
     * checked strictly after Decode, not used as a capacity shortcut. */
    snapshot_info_at_create(status, aac);
    snapshot_ctrl_at_create(status, aac);
    sceClibPrintf("native_aac create-ctrl stage=CREATE_DECODER "
                  "role=observed_post_create wordLength=%u "
                  "maxEsSize=%u maxPcmSize=%u info_size=0x%08X "
                  "info_isAdts=%u info_ch=%u info_samplingRate=%u "
                  "info_isSbr=%u declared_isAdts=1 declared_ch=%u "
                  "declared_samplingRate=%u declared_isSbr=0\n",
                  (unsigned int)aac->ctrl.wordLength,
                  (unsigned int)aac->ctrl.maxEsSize,
                  (unsigned int)aac->ctrl.maxPcmSize,
                  (unsigned int)aac->info.aac.size,
                  (unsigned int)aac->info.aac.isAdts,
                  (unsigned int)aac->info.aac.ch,
                  (unsigned int)aac->info.aac.samplingRate,
                  (unsigned int)aac->info.aac.isSbr,
                  (unsigned int)NATIVE_AAC_CHANNELS,
                  (unsigned int)NATIVE_AAC_SAMPLING_RATE);

    conflict = created_ctrl_conflict(&aac->ctrl);
    if (conflict != NULL) {
        sceClibPrintf("native_aac create-ctrl-reject stage=VALIDATE_DECODER "
                      "reason=%s wordLength=%u maxEsSize=%u maxPcmSize=%u "
                      "es_policy_min=7 es_policy_max=%u pcm_policy_min=4 "
                      "pcm_policy_max=%u pcm_multiple=4\n",
                      conflict,
                      (unsigned int)aac->ctrl.wordLength,
                      (unsigned int)aac->ctrl.maxEsSize,
                      (unsigned int)aac->ctrl.maxPcmSize,
                      (unsigned int)NATIVE_AAC_ES_ALLOC_MAX_BYTES,
                      (unsigned int)NATIVE_AAC_MAX_PCM_BYTES);
        result = set_status(status, NATIVE_AAC_UNSUPPORTED,
                            NATIVE_AAC_STAGE_VALIDATE_DECODER, 0);
        if (!release_locked(aac, status)) {
            *out_aac = aac;
        }
        (void)pthread_mutex_unlock(&g_api_mutex);
        return result;
    }

    es_alloc = align_up_alloc((uint32_t)aac->ctrl.maxEsSize);
    pcm_alloc = align_up_alloc((uint32_t)aac->ctrl.maxPcmSize);
    aac->es = (uint8_t *)memalign(SCE_AUDIODEC_ALIGNMENT_SIZE,
                                  (size_t)es_alloc);
    aac->pcm = (uint8_t *)memalign(SCE_AUDIODEC_ALIGNMENT_SIZE,
                                   (size_t)pcm_alloc);
    if (aac->es == NULL || aac->pcm == NULL ||
        ((uintptr_t)aac->es % (uintptr_t)SCE_AUDIODEC_ALIGNMENT_SIZE) != 0u ||
        ((uintptr_t)aac->pcm % (uintptr_t)SCE_AUDIODEC_ALIGNMENT_SIZE) != 0u) {
        result = set_status(status, NATIVE_AAC_ALLOC, NATIVE_AAC_STAGE_ALLOC, 0);
        sceClibPrintf("native_aac create-alloc-fail stage=ALLOC "
                      "es_alloc=%u pcm_alloc=%u es_nonnull=%d pcm_nonnull=%d "
                      "owner_retained=%d\n",
                      (unsigned int)es_alloc, (unsigned int)pcm_alloc,
                      aac->es != NULL, aac->pcm != NULL,
                      aac->decoder_created);
        if (!release_locked(aac, status)) {
            *out_aac = aac;
        }
        (void)pthread_mutex_unlock(&g_api_mutex);
        return result;
    }
    aac->es_capacity = es_alloc;
    aac->pcm_capacity = pcm_alloc;
    aac->ctrl.pEs = aac->es;
    aac->ctrl.pPcm = aac->pcm;
    if (status != NULL && status->ctrl_at_create.valid) {
        status->ctrl_at_create.es_alloc_bytes = es_alloc;
        status->ctrl_at_create.pcm_alloc_bytes = pcm_alloc;
    }
    sceClibPrintf("native_aac create-alloc stage=ALLOC wordLength=%u "
                  "maxEsSize=%u maxPcmSize=%u es_alloc=%u pcm_alloc=%u "
                  "alignment=256\n",
                  (unsigned int)aac->ctrl.wordLength,
                  (unsigned int)aac->ctrl.maxEsSize,
                  (unsigned int)aac->ctrl.maxPcmSize,
                  (unsigned int)es_alloc, (unsigned int)pcm_alloc);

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
    if (frame_bytes > NATIVE_AAC_MAX_ES_BYTES ||
        frame_bytes > aac->es_capacity) {
        return set_status(status, NATIVE_AAC_RANGE,
                          NATIVE_AAC_STAGE_VALIDATE_FRAME, 0);
    }
    validation = validate_adts((const uint8_t *)frame, frame_bytes);
    if (validation != NATIVE_AAC_OK) {
        return set_status(status, validation, NATIVE_AAC_STAGE_VALIDATE_FRAME, 0);
    }

    /* The complete original ADTS frame goes to the SDK; the whole remaining
     * allocated ES area (requirement plus 256-byte padding) is zeroed so
     * lookahead cannot read a previous frame's bytes. */
    memcpy(aac->es, frame, (size_t)frame_bytes);
    memset(aac->es + frame_bytes, 0,
           (size_t)(aac->es_capacity - frame_bytes));

    /* v13: bind only the live pointers/sizes.  The post-Create maxima and
     * wordLength stay exactly as the SDK returned them; Decode never rewrites
     * maxEsSize/maxPcmSize. */
    aac->ctrl.pEs = aac->es;
    aac->ctrl.inputEsSize = frame_bytes;
    aac->ctrl.pPcm = aac->pcm;
    aac->ctrl.outputPcmSize = 0u;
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
        /* v13 strict output check: log the raw five words on any conflict with
         * the declared configuration.  A zero word is a conflict here, not
         * "not reported". */
        if (decoded_info_conflicts(&aac->info.aac)) {
            sceClibPrintf("native_aac decode-info-conflict "
                          "stage=VALIDATE_OUTPUT size=0x%08X isAdts=%u "
                          "ch=%u samplingRate=%u isSbr=%u "
                          "declared_isAdts=1 declared_ch=%u "
                          "declared_samplingRate=%u declared_isSbr=0 "
                          "strict_zero_is_conflict=1 fatal=1\n",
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
    memset(aac->pcm, 0, (size_t)aac->pcm_capacity);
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
