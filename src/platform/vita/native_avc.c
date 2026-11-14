/* Real SceVideodec AVC hardware decoder leaf (native-only; see native_avc.h).
 *
 * Every named SDK field and function below is from the installed public
 * /usr/local/vitasdk/arm-vita-eabi/include/psp2/videodec.h and
 * psp2/kernel/sysmem.h.  The only two non-header declarations are the
 * already-preserved public-client/drain prototypes:
 *
 *   int sceAvcdecDecodeStop(SceAvcdecCtrl *, SceAvcdecArrayPicture *);
 *   int sceAvcdecDecodeAvailableSize(SceAvcdecCtrl *);
 *
 * They are the same public signatures used by the accepted probe and are
 * resolved by the real VitaSDK libSceVideodec_stub.a (SceVideodecUser).  No
 * IsLoaded(AVCDEC) gate, private module id, private entry point, CPU decode,
 * CSC, GXM map, file log, audio thread, MovieStore or full-frame copy/scan is
 * present.  The real Init return code decides whether this context owns the
 * library; ALREADY_INITIALIZED is a failure here, not a borrowed success.
 *
 * Four 2 MiB PHYCONT_NC output slots keep the accepted probe's layout:
 * 4096-byte canary guard + 2,088,960-byte payload area + 4096-byte canary
 * guard.  RGBA8888 uses the whole payload area; the explicit NV12-style
 * profile uses 783,360 bytes from the payload base and leaves the rest of the
 * capacity untouched.  Guards stay at the real 2 MiB allocation boundaries.
 * A slot is prepared with guard/canary and profile-selected public picture
 * metadata, but its payload is never cleared, copied or scanned.  Each Decode/Stop call declares
 * numOfElm == 1 and exactly one free slot.  After the SDK call the returned
 * array, picture pointers, payload boundary, public frame fields and a bounded
 * short guard window are checked.  Only a fully valid SDK output becomes a
 * generation-tagged lease; a leased payload is never written again until
 * native_avc_release_frame returns the slot.
 *
 * Cleanup keeps the real owners in the heap context: SceAvcdecCtrl (including
 * its real frameBuf), DPB SceUID/base/bytes, each out SceUID/base/bytes, and
 * the memalign ES buffer.  Delete -> Term -> Free out -> Free DPB -> free ES.
 * A Delete/Term failure stops before Free; a Free failure keeps that exact
 * block.  The context is freed only after every owned resource is released, so
 * an open/close cleanup failure leaves a real opaque owner for a later close,
 * never a dangling stack ctrl or a boolean-only claim.
 */
#include "native_avc.h"

#include <assert.h>
#include <malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/sysmem.h>
#include <psp2/videodec.h>

/* Public-client/drain exports; this local SDK header does not declare them.
 * They are not private/internal codec interfaces and no other unlisted symbol
 * is referenced. */
extern int sceAvcdecDecodeStop(SceAvcdecCtrl *decoder,
                               SceAvcdecArrayPicture *pictures);
extern int sceAvcdecDecodeAvailableSize(SceAvcdecCtrl *decoder);

#define NATIVE_AVC_CANARY_WORD 0x5A5A5A5Au
#define NATIVE_AVC_DTS_UNKNOWN 0xFFFFFFFFu

static_assert(NATIVE_AVC_FRAME_BYTES % 4u == 0u,
              "RGBA frame must be 32-bit word addressable");
static_assert((NATIVE_AVC_GUARD_BYTES * 2u + NATIVE_AVC_FRAME_BYTES) ==
                  NATIVE_AVC_OUT_BLOCK_BYTES,
              "one output block must be two guards plus the payload area");
static_assert(NATIVE_AVC_CODED_HEIGHT % 2u == 0u,
              "NV12 chroma rows require an even coded height");
static_assert(NATIVE_AVC_NV12_STRIDE % 16u == 0u,
              "public-client NV12 pitch alignment is 16 bytes");
static_assert(NATIVE_AVC_NV12_UV_OFFSET % 2u == 0u,
              "NV12 interleaved UV must start on a macro-pixel boundary");
static_assert(NATIVE_AVC_NV12_FRAME_BYTES <= NATIVE_AVC_FRAME_BYTES,
              "NV12 used bytes must fit the unchanged slot payload area");
static_assert(NATIVE_AVC_GUARD_CHECK_BYTES % 4u == 0u,
              "short guard window must be word sized");
static_assert(NATIVE_AVC_GUARD_CHECK_BYTES <= NATIVE_AVC_GUARD_BYTES,
              "short guard window must fit one guard");
static_assert(sizeof(SceAvcdecPicture) == 0x64u,
              "SceAvcdecPicture is the SDK's 0x64-byte public structure");
static_assert(sizeof(SceAvcdecCtrl) == 0x0Cu,
              "SceAvcdecCtrl is the SDK's 0x0C-byte public structure");
static_assert(sizeof(SceAvcdecAu) == 0x18u,
              "SceAvcdecAu is the SDK's 0x18-byte public structure");
static_assert(sizeof(SceAvcdecArrayPicture) == 0x0Cu,
              "SceAvcdecArrayPicture is the SDK's 0x0C-byte public structure");
static_assert(sizeof(SceVideodecQueryInitInfoHwAvcdec) == 0x14u,
              "SceVideodecQueryInitInfoHwAvcdec is a 0x14-byte structure");
static_assert(sizeof(SceAvcdecQueryDecoderInfo) == 0x0Cu,
              "SceAvcdecQueryDecoderInfo is a 0x0C-byte structure");
static_assert(sizeof(SceAvcdecDecoderInfo) == 0x04u,
              "SceAvcdecDecoderInfo is a 0x04-byte structure");

typedef struct NativeAvcBlock {
    SceUID uid;
    void *base;
    uint32_t bytes; /* real size passed to the successful allocation */
    int owned;      /* the truth; uid 0 is a valid descriptor */
} NativeAvcBlock;

typedef struct NativeAvcSlot {
    NativeAvcBlock block;
    uint8_t *payload;
    SceAvcdecPicture pic;
    uint64_t generation; /* 0 means never leased; process-lifetime lease id */
    int leased;
} NativeAvcSlot;

struct NativeAvc {
    SceAvcdecCtrl ctrl; /* the real public control block, never a stack copy */
    NativeAvcBlock dpb;
    NativeAvcSlot slots[NATIVE_AVC_OUT_SLOTS];
    SceAvcdecPicture *call_pics[1];
    SceAvcdecArrayPicture call_array;
    uint8_t *es;
    uint32_t es_capacity;
    uint32_t max_au_bytes;
    uint32_t output_pixel_type; /* selected SDK output profile */
    uint32_t used_frame_bytes;  /* profile payload bytes, not slot capacity */
    uint32_t free_mask;
    int library_owner;
    int decoder_created;
    int es_owned;
    int ready;
    int fatal;
    int draining;
    int drain_done;
    uint32_t decode_calls;
    uint32_t decode_ok;
    uint32_t stop_calls;
};

static const char *const g_out_block_names[NATIVE_AVC_OUT_SLOTS] = {
    "mhgu_native_avc_out0", "mhgu_native_avc_out1",
    "mhgu_native_avc_out2", "mhgu_native_avc_out3"
};

/* One instance and one real mutex for open/close.  decode/drain/release use the
 * caller's serial contract and never take this mutex. */
static pthread_mutex_t g_api_mutex = PTHREAD_MUTEX_INITIALIZER;
static NativeAvc *g_instance;

/* Process-lifetime lease id counter.  It is never reset by open/close and is
 * advanced only by slot_publish; decode/drain/release/close follow the caller's
 * serial contract and only one instance can exist, so no atomics are needed.
 * slot_acquire fails closed at UINT64_MAX, so a published id never wraps and
 * is never 0.  A released token from an earlier open therefore cannot match a
 * new lease after the same physical out block is reused. */
static uint64_t g_lease_generation;

static void status_init(NativeAvcStatus *status)
{
    if (status == NULL) {
        return;
    }
    memset(status, 0, sizeof *status);
    status->result = NATIVE_AVC_STATE;
    status->stage = NATIVE_AVC_STAGE_NONE;
}

static NativeAvcResult set_status(NativeAvcStatus *status, NativeAvcResult result,
                                  NativeAvcStage stage, int native_error)
{
    if (status != NULL) {
        status->result = result;
        status->stage = stage;
        status->native_error = native_error;
    }
    return result;
}

static uint32_t leased_mask(const NativeAvc *avc)
{
    uint32_t i;
    uint32_t mask = 0u;

    for (i = 0u; i < NATIVE_AVC_OUT_SLOTS; i++) {
        if (avc->slots[i].leased) {
            mask |= 1u << i;
        }
    }
    return mask;
}

/* Copy only live context state; result/stage/native_error/cleanup_* belong to
 * the current API call and are deliberately not overwritten here. */
static void status_context(NativeAvcStatus *status, const NativeAvc *avc)
{
    uint32_t i;
    uint32_t out_mask = 0u;

    if (status == NULL || avc == NULL) {
        return;
    }
    for (i = 0u; i < NATIVE_AVC_OUT_SLOTS; i++) {
        if (avc->slots[i].block.owned) {
            out_mask |= 1u << i;
        }
    }
    status->library_owner = avc->library_owner;
    status->decoder_created = avc->decoder_created;
    status->dpb_owned = avc->dpb.owned ? 1 : 0;
    status->out_owned_mask = out_mask;
    status->es_owned = avc->es_owned;
    status->ready = avc->ready;
    status->fatal = avc->fatal;
    status->draining = avc->draining;
    status->drain_done = avc->drain_done;
    status->leased_mask = leased_mask(avc);
    status->decoder_handle = avc->ctrl.handle;
    status->max_au_bytes = avc->max_au_bytes;
    status->es_capacity = avc->es_capacity;
    status->decode_calls = avc->decode_calls;
    status->decode_ok = avc->decode_ok;
    status->stop_calls = avc->stop_calls;
}

static void record_cleanup(NativeAvcStatus *status, NativeAvcStage stage, int rc)
{
    if (status != NULL && status->cleanup_error == 0) {
        status->cleanup_error = rc;
        status->cleanup_stage = stage;
    }
}

static void block_clear(NativeAvcBlock *block)
{
    block->uid = -1;
    block->base = NULL;
    block->bytes = 0u;
    block->owned = 0;
}

/* On failure the block keeps its owned UID so the caller can free it later.
 * native_rc is the real non-zero SDK/SceKernel rc, or 0 for a local null-base
 * failure. */
static int block_alloc(NativeAvcBlock *block, const char *name, uint32_t bytes,
                       int *native_rc)
{
    SceUID uid;
    int rc;

    block_clear(block);
    *native_rc = 0;
    uid = sceKernelAllocMemBlock(name,
                                 SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW,
                                 (SceSize)bytes, NULL);
    if (uid < 0) {
        *native_rc = (int)uid;
        return -1;
    }
    block->uid = uid;
    block->bytes = bytes;
    block->owned = 1;
    rc = sceKernelGetMemBlockBase(uid, &block->base);
    if (rc != 0 || block->base == NULL) {
        *native_rc = rc;
        return -1;
    }
    return 0;
}

static int block_free(NativeAvcBlock *block)
{
    int rc;

    if (!block->owned) {
        return 0;
    }
    rc = sceKernelFreeMemBlock(block->uid);
    if (rc != 0) {
        return rc; /* keep the real UID/base/bytes owner */
    }
    block_clear(block);
    return 0;
}

/* Fill one 4096-byte canary guard with plain word stores.  This is guard
 * initialization, not sensitive-data erasure; the explicit loop avoids a
 * misleading secure-erase transformation while still touching only the guard. */
static void guard_fill(void *addr)
{
    uint32_t *words = (uint32_t *)addr;
    uint32_t i;

    for (i = 0u; i < NATIVE_AVC_GUARD_BYTES / 4u; i++) {
        words[i] = NATIVE_AVC_CANARY_WORD;
    }
}

/* Only the two explicit profiles are accepted.  The result is the used
 * payload byte count, never the unchanged 2 MiB slot capacity. */
static uint32_t profile_frame_bytes(uint32_t pixel_type)
{
    if (pixel_type == (uint32_t)SCE_AVCDEC_PIXELFORMAT_RGBA8888) {
        return NATIVE_AVC_FRAME_BYTES;
    }
    if (pixel_type ==
        (uint32_t)SCE_AVCDEC_PIXELFORMAT_YUV420_PACKED_RASTER) {
        return NATIVE_AVC_NV12_FRAME_BYTES;
    }
    return 0u;
}

static int slot_memory_ok(const NativeAvcSlot *slot)
{
    const uint8_t *base;

    if (!slot->block.owned || slot->block.base == NULL ||
        slot->payload == NULL ||
        slot->block.bytes != NATIVE_AVC_OUT_BLOCK_BYTES) {
        return 0;
    }
    base = (const uint8_t *)slot->block.base;
    if (slot->payload != base + NATIVE_AVC_GUARD_BYTES) {
        return 0;
    }
    if (slot->payload + NATIVE_AVC_FRAME_BYTES + NATIVE_AVC_GUARD_BYTES !=
        base + slot->block.bytes) {
        return 0;
    }
    return 1;
}

/* Reset guards and public picture metadata for a free slot.  The payload is
 * deliberately untouched: no 2 MiB memset/copy/scan is part of a decode. */
static int slot_prepare(NativeAvc *avc, NativeAvcSlot *slot)
{
    uint32_t pixel_type = avc->output_pixel_type;

    if (slot->leased || !slot_memory_ok(slot)) {
        return 0;
    }
    if (pixel_type != (uint32_t)SCE_AVCDEC_PIXELFORMAT_RGBA8888 &&
        pixel_type !=
            (uint32_t)SCE_AVCDEC_PIXELFORMAT_YUV420_PACKED_RASTER) {
        return 0;
    }
    if (avc->used_frame_bytes != profile_frame_bytes(pixel_type)) {
        return 0;
    }
    guard_fill(slot->block.base);
    /* The second guard is at the unchanged 2 MiB block boundary; only the
     * used prefix of the payload area differs by profile. */
    guard_fill(slot->payload + NATIVE_AVC_FRAME_BYTES);
    memset(&slot->pic, 0, sizeof slot->pic);
    slot->pic.size = (uint32_t)sizeof(SceAvcdecPicture);
    slot->pic.frame.pixelType = pixel_type;
    slot->pic.frame.framePitch = NATIVE_AVC_CODED_WIDTH;
    slot->pic.frame.frameWidth = NATIVE_AVC_CODED_WIDTH;
    slot->pic.frame.frameHeight = NATIVE_AVC_CODED_HEIGHT;
    slot->pic.frame.pPicture[0] = slot->payload;
    slot->pic.frame.pPicture[1] = NULL;
    return 1;
}

/* 1: acquired, 0: all slots leased, -1: layout inconsistency or lease-id
 * exhaustion (fail closed before any SDK call). */
static int slot_acquire(NativeAvc *avc, uint32_t *index)
{
    uint32_t i;

    /* The lease id is assigned only after a successful SDK output.  At
     * UINT64_MAX no further id can be issued without wrapping or reusing 0,
     * so refuse before any SDK call; both callers fail closed on -1. */
    if (g_lease_generation == UINT64_MAX) {
        return -1;
    }
    for (i = 0u; i < NATIVE_AVC_OUT_SLOTS; i++) {
        uint32_t bit = 1u << i;

        if ((avc->free_mask & bit) == 0u) {
            continue;
        }
        if (!slot_prepare(avc, &avc->slots[i])) {
            return -1;
        }
        avc->free_mask &= ~bit;
        *index = i;
        return 1;
    }
    return 0;
}

static void slot_unreserve(NativeAvc *avc, uint32_t index)
{
    if (index < NATIVE_AVC_OUT_SLOTS) {
        avc->free_mask |= 1u << index;
    }
}

static void slot_publish(NativeAvc *avc, uint32_t index, NativeAvcFrame *out)
{
    NativeAvcSlot *slot = &avc->slots[index];

    g_lease_generation++;
    slot->generation = g_lease_generation;
    slot->leased = 1;
    out->slot = index;
    out->generation = slot->generation;
}

static int guard_window_ok(const void *addr)
{
    const volatile uint32_t *words =
        (const volatile uint32_t *)(const void *)addr;
    uint32_t i;

    for (i = 0u; i < NATIVE_AVC_GUARD_CHECK_BYTES / 4u; i++) {
        if (words[i] != NATIVE_AVC_CANARY_WORD) {
            return 0;
        }
    }
    return 1;
}

/* Bounded guard check: first and last 64 bytes of both 4096-byte guards.  It
 * is not a full 8 KiB scan and does not claim one. */
static int slot_guard_ok(const NativeAvcSlot *slot)
{
    const uint8_t *base;

    if (!slot_memory_ok(slot)) {
        return 0;
    }
    base = (const uint8_t *)slot->block.base;
    if (!guard_window_ok(base) ||
        !guard_window_ok(base + NATIVE_AVC_GUARD_BYTES -
                         NATIVE_AVC_GUARD_CHECK_BYTES) ||
        !guard_window_ok(slot->payload + NATIVE_AVC_FRAME_BYTES) ||
        !guard_window_ok(slot->payload + NATIVE_AVC_FRAME_BYTES +
                         NATIVE_AVC_GUARD_BYTES -
                         NATIVE_AVC_GUARD_CHECK_BYTES)) {
        return 0;
    }
    return 1;
}

/* Validate the real SDK readback and fill the raw public fields.  slot and
 * generation are filled only after this succeeds. */
static int picture_meta_ok(const NativeAvc *avc, const NativeAvcSlot *slot,
                           NativeAvcFrame *out)
{
    const SceAvcdecPicture *pic = &slot->pic;
    uint32_t expected_pixel_type;
    uint32_t expected_bytes;
    uint32_t left;
    uint32_t right;
    uint32_t top;
    uint32_t bottom;
    uint32_t visible_width;
    uint32_t visible_height;

    if (!slot_memory_ok(slot)) {
        return 0;
    }
    expected_pixel_type = avc->output_pixel_type;
    expected_bytes = avc->used_frame_bytes;
    if (expected_bytes == 0u ||
        expected_bytes != profile_frame_bytes(expected_pixel_type) ||
        expected_bytes > NATIVE_AVC_FRAME_BYTES) {
        return 0;
    }
    if (pic->frame.pPicture[0] != (void *)slot->payload ||
        pic->frame.pPicture[1] != NULL) {
        return 0;
    }
    if (!slot_guard_ok(slot)) {
        return 0;
    }
    if (pic->size != (uint32_t)sizeof(SceAvcdecPicture) ||
        pic->frame.pixelType != expected_pixel_type ||
        pic->frame.framePitch != NATIVE_AVC_CODED_WIDTH ||
        pic->frame.frameWidth != NATIVE_AVC_CODED_WIDTH ||
        pic->frame.frameHeight != NATIVE_AVC_CODED_HEIGHT ||
        pic->frame.horizontalSize != NATIVE_AVC_CODED_WIDTH ||
        pic->frame.verticalSize != NATIVE_AVC_CODED_HEIGHT) {
        return 0;
    }

    left = pic->frame.frameCropLeftOffset;
    right = pic->frame.frameCropRightOffset;
    top = pic->frame.frameCropTopOffset;
    bottom = pic->frame.frameCropBottomOffset;
    if (left > NATIVE_AVC_CODED_WIDTH ||
        right > NATIVE_AVC_CODED_WIDTH - left) {
        return 0;
    }
    visible_width = NATIVE_AVC_CODED_WIDTH - left - right;
    if (top > NATIVE_AVC_CODED_HEIGHT ||
        bottom > NATIVE_AVC_CODED_HEIGHT - top) {
        return 0;
    }
    visible_height = NATIVE_AVC_CODED_HEIGHT - top - bottom;
    if (visible_width != NATIVE_AVC_VISIBLE_WIDTH ||
        visible_height != NATIVE_AVC_VISIBLE_HEIGHT) {
        return 0;
    }

    out->data = slot->payload;
    out->data_bytes = expected_bytes;
    out->pixel_type = pic->frame.pixelType;
    out->frame_pitch = pic->frame.framePitch;
    out->frame_width = pic->frame.frameWidth;
    out->frame_height = pic->frame.frameHeight;
    out->horizontal_size = pic->frame.horizontalSize;
    out->vertical_size = pic->frame.verticalSize;
    out->crop_left = left;
    out->crop_right = right;
    out->crop_top = top;
    out->crop_bottom = bottom;
    out->visible_width = visible_width;
    out->visible_height = visible_height;
    out->pts_upper = pic->info.pts.upper;
    out->pts_lower = pic->info.pts.lower;
    out->num_units_in_tick = pic->info.numUnitsInTick;
    out->time_scale = pic->info.timeScale;
    out->fixed_frame_rate_flag = (uint32_t)pic->info.fixedFrameRateFlag;
    return 1;
}

static void call_begin(NativeAvc *avc, uint32_t index)
{
    avc->call_pics[0] = &avc->slots[index].pic;
    avc->call_array.numOfOutput = 0u;
    avc->call_array.numOfElm = 1u;
    avc->call_array.pPicture = avc->call_pics;
}

static int call_array_ok(NativeAvc *avc, uint32_t index)
{
    return avc->call_array.numOfElm == 1u &&
           avc->call_array.pPicture == avc->call_pics &&
           avc->call_pics[0] == &avc->slots[index].pic &&
           avc->call_array.numOfOutput <= 1u;
}

/* Shared post-SDK handling for Decode and Stop.  A real empty result returns
 * OK/produced 0; a real output becomes a lease.  Any array/pointer/guard/
 * metadata anomaly is fatal, returns no frame, and returns the slot only for
 * cleanup (fatal prevents any later overwrite). */
static NativeAvcResult call_finish_frame(NativeAvc *avc, uint32_t index,
                                         NativeAvcFrame *out,
                                         uint32_t *produced,
                                         NativeAvcStatus *status)
{
    if (!call_array_ok(avc, index)) {
        avc->fatal = 1;
        slot_unreserve(avc, index);
        *produced = 0u;
        memset(out, 0, sizeof *out);
        return set_status(status, NATIVE_AVC_UNSUPPORTED,
                          NATIVE_AVC_STAGE_VALIDATE_OUTPUT, 0);
    }
    if (avc->call_array.numOfOutput == 0u) {
        /* Probe rule: even a real zero-output call must leave both guards
         * intact.  Check them before returning the slot to the free list. */
        if (!slot_guard_ok(&avc->slots[index])) {
            avc->fatal = 1;
            slot_unreserve(avc, index);
            *produced = 0u;
            memset(out, 0, sizeof *out);
            return set_status(status, NATIVE_AVC_UNSUPPORTED,
                              NATIVE_AVC_STAGE_VALIDATE_OUTPUT, 0);
        }
        slot_unreserve(avc, index);
        *produced = 0u;
        return set_status(status, NATIVE_AVC_OK, NATIVE_AVC_STAGE_NONE, 0);
    }
    if (!picture_meta_ok(avc, &avc->slots[index], out)) {
        avc->fatal = 1;
        slot_unreserve(avc, index);
        *produced = 0u;
        memset(out, 0, sizeof *out);
        return set_status(status, NATIVE_AVC_UNSUPPORTED,
                          NATIVE_AVC_STAGE_VALIDATE_OUTPUT, 0);
    }
    slot_publish(avc, index, out);
    *produced = 1u;
    if (status != NULL) {
        status->returned_tag_upper = out->pts_upper;
        status->returned_tag_lower = out->pts_lower;
    }
    return set_status(status, NATIVE_AVC_OK, NATIVE_AVC_STAGE_NONE, 0);
}

/* Delete -> Term -> Free out -> Free DPB -> free ES.  A Delete/Term failure
 * stops before Free; a Free failure keeps that block owner.  The context is
 * freed only when every owner is released.  Called with g_api_mutex held. */
static int release_owned_locked(NativeAvc *avc, NativeAvcStatus *status)
{
    uint32_t i;
    int failed = 0;
    int rc;

    if (avc == NULL) {
        return 1;
    }
    status_context(status, avc);
    avc->ready = 0;
    if (status != NULL) {
        status->ready = 0;
    }

    if (avc->decoder_created) {
        rc = sceAvcdecDeleteDecoder(&avc->ctrl);
        if (rc != 0) {
            record_cleanup(status, NATIVE_AVC_STAGE_DELETE_DECODER, rc);
            return 0;
        }
        avc->decoder_created = 0;
        avc->ctrl.handle = 0;
        if (status != NULL) {
            status->decoder_created = 0;
            status->decoder_handle = 0;
        }
    }
    if (avc->library_owner) {
        rc = sceVideodecTermLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC);
        if (rc != 0) {
            record_cleanup(status, NATIVE_AVC_STAGE_TERM_LIBRARY, rc);
            return 0;
        }
        avc->library_owner = 0;
        if (status != NULL) {
            status->library_owner = 0;
        }
    }

    for (i = 0u; i < NATIVE_AVC_OUT_SLOTS; i++) {
        if (!avc->slots[i].block.owned) {
            continue;
        }
        rc = block_free(&avc->slots[i].block);
        if (rc != 0) {
            record_cleanup(status, NATIVE_AVC_STAGE_FREE_OUT, rc);
            failed = 1;
        } else {
            if (status != NULL) {
                status->out_owned_mask &= ~(1u << i);
            }
            avc->slots[i].payload = NULL;
        }
    }
    if (avc->dpb.owned) {
        rc = block_free(&avc->dpb);
        if (rc != 0) {
            record_cleanup(status, NATIVE_AVC_STAGE_FREE_DPB, rc);
            failed = 1;
        } else if (status != NULL) {
            status->dpb_owned = 0;
        }
    }
    if (failed) {
        return 0;
    }

    if (avc->es_owned) {
        free(avc->es);
        avc->es = NULL;
        avc->es_owned = 0;
        if (status != NULL) {
            status->es_owned = 0;
        }
    }
    if (g_instance == avc) {
        g_instance = NULL;
    }
    memset(avc, 0, sizeof *avc);
    free(avc);
    return 1;
}

/* Open failure keeps *out_avc non-NULL only when a real cleanup call failed;
 * the returned context is the actual owner, not a boolean or stack copy. */
static NativeAvcResult open_failure(NativeAvc *avc, NativeAvcResult result,
                                    NativeAvc **out_avc,
                                    NativeAvcStatus *status)
{
    if (!release_owned_locked(avc, status)) {
        *out_avc = avc;
    }
    (void)pthread_mutex_unlock(&g_api_mutex);
    return result;
}

static uint32_t annexb_prefix_len(const uint8_t *bytes, uint32_t size)
{
    if (size >= 4u && bytes[0] == 0u && bytes[1] == 0u &&
        bytes[2] == 0u && bytes[3] == 1u) {
        return 4u;
    }
    if (size >= 3u && bytes[0] == 0u && bytes[1] == 0u &&
        bytes[2] == 1u) {
        return 3u;
    }
    return 0u;
}

static NativeAvcResult open_common(NativeAvc **out_avc, uint32_t max_au_bytes,
                                   uint32_t pixel_type,
                                   NativeAvcStatus *status)
{
    NativeAvc *avc;
    SceVideodecQueryInitInfoHwAvcdec init;
    SceAvcdecQueryDecoderInfo query;
    SceAvcdecDecoderInfo decoder_info;
    uint64_t rounded;
    uint32_t es_capacity;
    uint32_t dpb_bytes;
    uint32_t i;
    int lock_rc;
    int rc;
    int native_rc = 0;
    NativeAvcResult result;

    status_init(status);
    if (out_avc == NULL) {
        return set_status(status, NATIVE_AVC_STATE, NATIVE_AVC_STAGE_NONE, 0);
    }
    /* The caller must pass *out_avc initialized to NULL.  A non-NULL value may
     * be a live owner retained by an earlier cleanup failure, so it is rejected
     * without being overwritten. */
    if (*out_avc != NULL) {
        return set_status(status, NATIVE_AVC_STATE, NATIVE_AVC_STAGE_NONE, 0);
    }
    if (status != NULL) {
        status->max_au_bytes = max_au_bytes;
    }
    if (max_au_bytes < NATIVE_AVC_MIN_AU_BYTES ||
        max_au_bytes > NATIVE_AVC_MAX_AU_BYTES) {
        return set_status(status, NATIVE_AVC_RANGE,
                          NATIVE_AVC_STAGE_VALIDATE_CONFIG, 0);
    }
    if (profile_frame_bytes(pixel_type) == 0u) {
        return set_status(status, NATIVE_AVC_STATE,
                          NATIVE_AVC_STAGE_VALIDATE_CONFIG, 0);
    }

    lock_rc = pthread_mutex_lock(&g_api_mutex);
    if (lock_rc != 0) {
        return set_status(status, NATIVE_AVC_STATE, NATIVE_AVC_STAGE_NONE, 0);
    }
    if (g_instance != NULL) {
        (void)pthread_mutex_unlock(&g_api_mutex);
        return set_status(status, NATIVE_AVC_STATE, NATIVE_AVC_STAGE_NONE, 0);
    }

    avc = (NativeAvc *)calloc(1u, sizeof *avc);
    if (avc == NULL) {
        (void)pthread_mutex_unlock(&g_api_mutex);
        return set_status(status, NATIVE_AVC_ALLOC, NATIVE_AVC_STAGE_ALLOC, 0);
    }
    g_instance = avc;
    avc->max_au_bytes = max_au_bytes;
    avc->output_pixel_type = pixel_type;
    avc->used_frame_bytes = profile_frame_bytes(pixel_type);
    avc->dpb.uid = -1;
    for (i = 0u; i < NATIVE_AVC_OUT_SLOTS; i++) {
        avc->slots[i].block.uid = -1;
    }
    avc->free_mask = (1u << NATIVE_AVC_OUT_SLOTS) - 1u;

    es_capacity = max_au_bytes + NATIVE_AVC_ES_PADDING;
    avc->es = (uint8_t *)memalign(NATIVE_AVC_ES_ALIGNMENT,
                                  (size_t)es_capacity);
    if (avc->es != NULL) {
        avc->es_owned = 1;
    }
    if (avc->es == NULL ||
        ((uintptr_t)avc->es % (uintptr_t)NATIVE_AVC_ES_ALIGNMENT) != 0u) {
        result = set_status(status, NATIVE_AVC_ALLOC,
                            NATIVE_AVC_STAGE_ALLOC, 0);
        return open_failure(avc, result, out_avc, status);
    }
    avc->es_capacity = es_capacity;

    memset(&init, 0, sizeof init);
    init.size = (uint32_t)sizeof init;
    init.horizontal = NATIVE_AVC_CODED_WIDTH;
    init.vertical = NATIVE_AVC_CODED_HEIGHT;
    init.numOfRefFrames = NATIVE_AVC_REF_FRAMES;
    init.numOfStreams = NATIVE_AVC_STREAMS;
    rc = sceVideodecInitLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC, &init);
    if (status != NULL) {
        status->init_error = (rc != 0) ? rc : 0;
    }
    if (rc != 0) {
        /* ALREADY_INITIALIZED/ALREADY_USED is included on purpose: this
         * context never claims another owner's library or calls Term for it. */
        result = set_status(status, NATIVE_AVC_NATIVE_ERROR,
                            NATIVE_AVC_STAGE_INIT_LIBRARY, rc);
        return open_failure(avc, result, out_avc, status);
    }
    avc->library_owner = 1;
    if (status != NULL) {
        status->library_owner = 1;
    }

    memset(&query, 0, sizeof query);
    query.horizontal = NATIVE_AVC_CODED_WIDTH;
    query.vertical = NATIVE_AVC_CODED_HEIGHT;
    query.numOfRefFrames = NATIVE_AVC_REF_FRAMES;
    memset(&decoder_info, 0, sizeof decoder_info);
    rc = sceAvcdecQueryDecoderMemSize(SCE_VIDEODEC_TYPE_HW_AVCDEC, &query,
                                      &decoder_info);
    if (status != NULL) {
        status->query_error = (rc != 0) ? rc : 0;
    }
    if (rc != 0) {
        result = set_status(status, NATIVE_AVC_NATIVE_ERROR,
                            NATIVE_AVC_STAGE_QUERY, rc);
        return open_failure(avc, result, out_avc, status);
    }
    if (decoder_info.frameMemSize == 0u) {
        result = set_status(status, NATIVE_AVC_UNSUPPORTED,
                            NATIVE_AVC_STAGE_QUERY, 0);
        return open_failure(avc, result, out_avc, status);
    }

    rounded = ((uint64_t)decoder_info.frameMemSize +
               (uint64_t)(NATIVE_AVC_DPB_ROUND - 1u)) &
              ~((uint64_t)NATIVE_AVC_DPB_ROUND - 1u);
    if (rounded == 0u || rounded > (uint64_t)UINT32_MAX) {
        result = set_status(status, NATIVE_AVC_RANGE,
                            NATIVE_AVC_STAGE_QUERY, 0);
        return open_failure(avc, result, out_avc, status);
    }
    dpb_bytes = (uint32_t)rounded;
    rc = block_alloc(&avc->dpb, "mhgu_native_avc_dpb", dpb_bytes, &native_rc);
    if (rc != 0) {
        result = set_status(status, NATIVE_AVC_ALLOC,
                            NATIVE_AVC_STAGE_DPB_ALLOC, native_rc);
        return open_failure(avc, result, out_avc, status);
    }

    memset(&avc->ctrl, 0, sizeof avc->ctrl);
    avc->ctrl.frameBuf.pBuf = avc->dpb.base;
    avc->ctrl.frameBuf.size = dpb_bytes;
    rc = sceAvcdecCreateDecoder(SCE_VIDEODEC_TYPE_HW_AVCDEC, &avc->ctrl,
                                &query);
    if (status != NULL) {
        status->create_error = (rc != 0) ? rc : 0;
    }
    if (rc != 0) {
        result = set_status(status, NATIVE_AVC_NATIVE_ERROR,
                            NATIVE_AVC_STAGE_CREATE_DECODER, rc);
        return open_failure(avc, result, out_avc, status);
    }
    avc->decoder_created = 1;
    if (status != NULL) {
        status->decoder_created = 1;
        status->decoder_handle = avc->ctrl.handle;
    }

    for (i = 0u; i < NATIVE_AVC_OUT_SLOTS; i++) {
        rc = block_alloc(&avc->slots[i].block, g_out_block_names[i],
                         NATIVE_AVC_OUT_BLOCK_BYTES, &native_rc);
        if (rc != 0) {
            result = set_status(status, NATIVE_AVC_ALLOC,
                                NATIVE_AVC_STAGE_OUT_ALLOC, native_rc);
            return open_failure(avc, result, out_avc, status);
        }
        avc->slots[i].payload =
            (uint8_t *)avc->slots[i].block.base + NATIVE_AVC_GUARD_BYTES;
        if (!slot_memory_ok(&avc->slots[i])) {
            result = set_status(status, NATIVE_AVC_ALLOC,
                                NATIVE_AVC_STAGE_OUT_ALLOC, 0);
            return open_failure(avc, result, out_avc, status);
        }
        if (status != NULL) {
            status->out_owned_mask |= 1u << i;
        }
    }

    avc->ready = 1;
    *out_avc = avc;
    result = set_status(status, NATIVE_AVC_OK, NATIVE_AVC_STAGE_NONE, 0);
    status_context(status, avc);
    (void)pthread_mutex_unlock(&g_api_mutex);
    return result;
}

NativeAvcResult native_avc_open(NativeAvc **out_avc, uint32_t max_au_bytes,
                                NativeAvcStatus *status)
{
    return open_common(out_avc, max_au_bytes,
                       (uint32_t)SCE_AVCDEC_PIXELFORMAT_RGBA8888, status);
}

NativeAvcResult native_avc_open_nv12(NativeAvc **out_avc,
                                     uint32_t max_au_bytes,
                                     NativeAvcStatus *status)
{
    return open_common(
        out_avc, max_au_bytes,
        (uint32_t)SCE_AVCDEC_PIXELFORMAT_YUV420_PACKED_RASTER, status);
}

NativeAvcResult native_avc_decode_annexb(NativeAvc *avc, const void *bytes,
                                         uint32_t size, uint64_t opaque_tag,
                                         NativeAvcFrame *out_frame,
                                         uint32_t *produced,
                                         NativeAvcStatus *status)
{
    SceAvcdecAu au;
    uint32_t prefix;
    uint32_t slot_index = 0u;
    uint32_t available_size;
    int available;
    int acquired;
    int rc;
    NativeAvcResult result;

    status_init(status);
    if (out_frame != NULL) {
        memset(out_frame, 0, sizeof *out_frame);
    }
    if (produced != NULL) {
        *produced = 0u;
    }
    if (avc == NULL || bytes == NULL || out_frame == NULL || produced == NULL) {
        return set_status(status, NATIVE_AVC_STATE, NATIVE_AVC_STAGE_NONE, 0);
    }
    status_context(status, avc);
    if (!avc->ready || !avc->es_owned || avc->es == NULL) {
        return set_status(status, NATIVE_AVC_STATE, NATIVE_AVC_STAGE_NONE, 0);
    }
    if (avc->fatal || avc->draining || avc->drain_done) {
        return set_status(status, NATIVE_AVC_STATE, NATIVE_AVC_STAGE_NONE, 0);
    }
    if (size == 0u) {
        return set_status(status, NATIVE_AVC_FORMAT,
                          NATIVE_AVC_STAGE_VALIDATE_FRAME, 0);
    }
    if (size > avc->max_au_bytes) {
        return set_status(status, NATIVE_AVC_RANGE,
                          NATIVE_AVC_STAGE_VALIDATE_FRAME, 0);
    }
    prefix = annexb_prefix_len((const uint8_t *)bytes, size);
    if (prefix == 0u || size <= prefix) {
        return set_status(status, NATIVE_AVC_FORMAT,
                          NATIVE_AVC_STAGE_VALIDATE_FRAME, 0);
    }

    acquired = slot_acquire(avc, &slot_index);
    if (acquired == 0) {
        return set_status(status, NATIVE_AVC_WOULD_BLOCK,
                          NATIVE_AVC_STAGE_SLOT_ACQUIRE, 0);
    }
    if (acquired < 0) {
        avc->fatal = 1;
        return set_status(status, NATIVE_AVC_STATE,
                          NATIVE_AVC_STAGE_SLOT_ACQUIRE, 0);
    }

    /* Real ES-space check before copying or calling Decode.  A short result is
     * backpressure: the AU was not consumed and no SDK call is made. */
    available = sceAvcdecDecodeAvailableSize(&avc->ctrl);
    available_size = (available > 0) ? (uint32_t)available : 0u;
    if (status != NULL) {
        status->available_size = available_size;
    }
    if (available < 0) {
        avc->fatal = 1;
        slot_unreserve(avc, slot_index);
        result = set_status(status, NATIVE_AVC_NATIVE_ERROR,
                            NATIVE_AVC_STAGE_AVAILABLE_SIZE, available);
        status_context(status, avc);
        return result;
    }
    if (available_size < size) {
        slot_unreserve(avc, slot_index);
        result = set_status(status, NATIVE_AVC_WOULD_BLOCK,
                            NATIVE_AVC_STAGE_AVAILABLE_SIZE, 0);
        status_context(status, avc);
        return result;
    }

    memcpy(avc->es, bytes, (size_t)size);
    memset(avc->es + size, 0, NATIVE_AVC_ES_PADDING);

    memset(&au, 0, sizeof au);
    au.pts.upper = (uint32_t)(opaque_tag >> 32);
    au.pts.lower = (uint32_t)opaque_tag;
    au.dts.upper = NATIVE_AVC_DTS_UNKNOWN;
    au.dts.lower = NATIVE_AVC_DTS_UNKNOWN;
    au.es.pBuf = avc->es;
    au.es.size = size;

    call_begin(avc, slot_index);
    avc->decode_calls++;
    if (status != NULL) {
        status->decode_calls = avc->decode_calls;
        status->submitted_bytes = size;
        status->requested_tag_upper = au.pts.upper;
        status->requested_tag_lower = au.pts.lower;
    }

    rc = sceAvcdecDecode(&avc->ctrl, &au, &avc->call_array);
    if (rc != 0) {
        avc->fatal = 1;
        slot_unreserve(avc, slot_index);
        result = set_status(status, NATIVE_AVC_NATIVE_ERROR,
                            NATIVE_AVC_STAGE_DECODE, rc);
        status_context(status, avc);
        return result;
    }
    avc->decode_ok++;
    if (status != NULL) {
        status->decode_ok = avc->decode_ok;
    }

    result = call_finish_frame(avc, slot_index, out_frame, produced, status);
    status_context(status, avc);
    return result;
}

NativeAvcResult native_avc_drain(NativeAvc *avc, NativeAvcFrame *out_frame,
                                 uint32_t *produced, NativeAvcStatus *status)
{
    uint32_t slot_index = 0u;
    int acquired;
    int rc;
    NativeAvcResult result;

    status_init(status);
    if (out_frame != NULL) {
        memset(out_frame, 0, sizeof *out_frame);
    }
    if (produced != NULL) {
        *produced = 0u;
    }
    if (avc == NULL || out_frame == NULL || produced == NULL) {
        return set_status(status, NATIVE_AVC_STATE, NATIVE_AVC_STAGE_NONE, 0);
    }
    status_context(status, avc);
    if (!avc->ready || !avc->es_owned || avc->es == NULL) {
        return set_status(status, NATIVE_AVC_STATE, NATIVE_AVC_STAGE_NONE, 0);
    }
    if (avc->fatal) {
        return set_status(status, NATIVE_AVC_STATE, NATIVE_AVC_STAGE_NONE, 0);
    }
    if (avc->drain_done) {
        return set_status(status, NATIVE_AVC_OK, NATIVE_AVC_STAGE_NONE, 0);
    }

    /* A drain request permanently closes the decode side, even if the first
     * Stop cannot run because all slots are currently leased. */
    avc->draining = 1;
    if (status != NULL) {
        status->draining = 1;
    }
    if (avc->stop_calls >= NATIVE_AVC_STOP_BUDGET) {
        avc->fatal = 1;
        result = set_status(status, NATIVE_AVC_RANGE,
                            NATIVE_AVC_STAGE_DRAIN_BUDGET, 0);
        status_context(status, avc);
        return result;
    }

    acquired = slot_acquire(avc, &slot_index);
    if (acquired == 0) {
        result = set_status(status, NATIVE_AVC_WOULD_BLOCK,
                            NATIVE_AVC_STAGE_SLOT_ACQUIRE, 0);
        status_context(status, avc);
        return result;
    }
    if (acquired < 0) {
        avc->fatal = 1;
        result = set_status(status, NATIVE_AVC_STATE,
                            NATIVE_AVC_STAGE_SLOT_ACQUIRE, 0);
        status_context(status, avc);
        return result;
    }

    call_begin(avc, slot_index);
    avc->stop_calls++;
    if (status != NULL) {
        status->stop_calls = avc->stop_calls;
    }
    rc = sceAvcdecDecodeStop(&avc->ctrl, &avc->call_array);
    if (rc != 0) {
        avc->fatal = 1;
        slot_unreserve(avc, slot_index);
        result = set_status(status, NATIVE_AVC_NATIVE_ERROR,
                            NATIVE_AVC_STAGE_DRAIN, rc);
        status_context(status, avc);
        return result;
    }

    result = call_finish_frame(avc, slot_index, out_frame, produced, status);
    if (result == NATIVE_AVC_OK && *produced == 0u) {
        avc->drain_done = 1;
        if (status != NULL) {
            status->drain_done = 1;
        }
    }
    status_context(status, avc);
    return result;
}

NativeAvcResult native_avc_release_frame(NativeAvc *avc, NativeAvcFrame *frame,
                                         NativeAvcStatus *status)
{
    NativeAvcSlot *slot;

    status_init(status);
    if (avc == NULL || frame == NULL) {
        return set_status(status, NATIVE_AVC_STATE,
                          NATIVE_AVC_STAGE_RELEASE_FRAME, 0);
    }
    status_context(status, avc);
    if (frame->slot >= NATIVE_AVC_OUT_SLOTS) {
        return set_status(status, NATIVE_AVC_STATE,
                          NATIVE_AVC_STAGE_RELEASE_FRAME, 0);
    }
    slot = &avc->slots[frame->slot];
    if (!slot->leased || slot->generation != frame->generation ||
        frame->data != slot->payload ||
        frame->data_bytes != avc->used_frame_bytes) {
        return set_status(status, NATIVE_AVC_STATE,
                          NATIVE_AVC_STAGE_RELEASE_FRAME, 0);
    }

    slot->leased = 0;
    avc->free_mask |= 1u << frame->slot;
    memset(frame, 0, sizeof *frame);
    status_context(status, avc);
    return set_status(status, NATIVE_AVC_OK, NATIVE_AVC_STAGE_NONE, 0);
}

NativeAvcResult native_avc_close(NativeAvc **avc, NativeAvcStatus *status)
{
    NativeAvc *current;
    NativeAvcResult result;
    int lock_rc;

    status_init(status);
    if (avc == NULL || *avc == NULL) {
        return set_status(status, NATIVE_AVC_STATE, NATIVE_AVC_STAGE_NONE, 0);
    }

    lock_rc = pthread_mutex_lock(&g_api_mutex);
    if (lock_rc != 0) {
        return set_status(status, NATIVE_AVC_STATE, NATIVE_AVC_STAGE_NONE, 0);
    }
    current = *avc;
    if (g_instance != current) {
        (void)pthread_mutex_unlock(&g_api_mutex);
        return set_status(status, NATIVE_AVC_STATE, NATIVE_AVC_STAGE_NONE, 0);
    }
    status_context(status, current);
    if (leased_mask(current) != 0u) {
        result = set_status(status, NATIVE_AVC_STATE,
                            NATIVE_AVC_STAGE_LEASE_CHECK, 0);
        (void)pthread_mutex_unlock(&g_api_mutex);
        return result;
    }

    if (release_owned_locked(current, status)) {
        *avc = NULL;
        result = set_status(status, NATIVE_AVC_OK, NATIVE_AVC_STAGE_NONE, 0);
    } else {
        /* Exact ctrl/UID/base/bytes/ES remain in *avc; only cleanup_error and
         * cleanup_stage are reported as the close result. */
        NativeAvcStage cleanup_stage = NATIVE_AVC_STAGE_NONE;
        int cleanup_error = 0;

        if (status != NULL) {
            cleanup_stage = status->cleanup_stage;
            cleanup_error = status->cleanup_error;
        }
        result = set_status(status, NATIVE_AVC_NATIVE_ERROR,
                            cleanup_stage, cleanup_error);
    }
    (void)pthread_mutex_unlock(&g_api_mutex);
    return result;
}
