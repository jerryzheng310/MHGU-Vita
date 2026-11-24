/* title_glyph_capture -- pure observation of the two glyph DrawElementsBaseVertex seams.
 *
 * The contract, the two LRs, the command-body register per LR and the IAGPUParticle rule are
 * stated in include/title_glyph_capture.h.  This unit owns no guest code and changes no original
 * behaviour:
 *   - no fnhook: the observation point is the existing
 *     nvnCommandBufferDrawElementsBaseVertex HLE entry, whose LR gate lives in nvn.c;
 *   - no guest write, no GXM call, no NVN or GXM object, no index decode, no primitive restart,
 *     no rasterization and no second frame writer;
 *   - the only mutable state is the counter block below, guarded by this unit's own mutex, and
 *     the log is emitted after that mutex is released -- never inside the NVN g_lock, which
 *     nvn.c has already dropped before calling in;
 *   - the classification counters (LR, mode, recording cleanliness, exact IAGPUParticle layout)
 *     are labels only.  Nothing here gates, refuses or drops a draw, and a mismatch never
 *     changes what the caller does.
 *
 * What the observation deliberately does not claim.  A recorded program guest pointer is the
 * value BindProgram left on the live command buffer, not a resolved SPK program index; the IA
 * words are the live packed attribute words, not a technique name; the VB receipt is the
 * command-body source chain resolved by nvn.c, not a GPU binding; and the sampler flag is the
 * optional registration receipt's own valid bit.  CB contents, the PS bank and the actual
 * primitive semantics are still open questions this seam only helps to answer.
 */
#include "title_glyph_capture.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "rt.h"

/* Rate limit: the first four observations and then every 64th.  Glyph batches are thousands of
 * draws per frame, so an unbounded line per draw would bury the boot log. */
#define TGY_LOG_FIRST 4u
#define TGY_LOG_EVERY 64u

/* Fixed primitive-mode histogram.  Bucket TGY_MODE_BUCKETS - 1 collects every mode at or above
 * it, so an unexpected value is still counted without an unbounded table. */
#define TGY_MODE_BUCKETS 33u
#define TGY_MODE_OTHER (TGY_MODE_BUCKETS - 1u)

/* The static IAGPUParticle rule (docs/formats/title-font-resident.md): the merged runtime
 * elements are R32G32B32_SFLOAT, R8G8B8A8_UNORM, R16G16B16A16_UINT, R16G16_SNORM and
 * R32_SFLOAT at byte offsets 0/12/16/24/28, i.e. these five packed words, with the other eleven
 * live attribute words zero and stream-0 stride 32. */
static const uint32_t tgy_ia_particle[TITLE_GLYPH_IA_PARTICLE_WORDS] = {
    0x22u, 0x18025u, 0x2002cu, 0x30013u, 0x3800au
};

typedef struct TgyCounters {
    uint32_t observed;                /* every observation the two LRs produced */
    uint32_t lr_flush;                /* LR 0xdbf738 */
    uint32_t lr_merged;               /* LR 0xdc03a0 */
    uint32_t lr_other;                /* an LR nvn.c should never forward: still counted */
    uint32_t mode_hist[TGY_MODE_BUCKETS];
    uint32_t recording_clean;         /* recording != 0 && recording_failed == 0 */
    uint32_t recording_unclean;       /* anything else, including an unreadable state */
    uint32_t ia_particle;             /* exact IAGPUParticle layout */
    uint32_t ia_other;                /* any other live IA layout */
} TgyCounters;

/* Written once by title_glyph_capture_install() on the boot thread before guest threads exist,
 * then read-only; the counter block is mutated only under tgy_lock. */
static bool tgy_installed;
static pthread_mutex_t tgy_lock = PTHREAD_MUTEX_INITIALIZER;
static TgyCounters tgy_counters;

bool title_glyph_capture_install(void) {
    /* Nothing to preflight: there is no instruction word to verify and no hook slot to claim,
     * because the observation point is an HLE entry this build already owns.  A repeated call
     * keeps the counters that the running observation already collected. */
    if (tgy_installed) return true;
    pthread_mutex_lock(&tgy_lock);
    memset(&tgy_counters, 0, sizeof tgy_counters);
    pthread_mutex_unlock(&tgy_lock);
    tgy_installed = true;
    return true;
}

bool title_glyph_capture_installed(void) {
    return tgy_installed;
}

/* Exact-label test only; never a gate.  A state nvn.c could not read has valid = 0 and every
 * field zero, so it is classified as ia_other rather than being mistaken for the particle
 * layout. */
static bool tgy_ia_is_particle(const TitleGuiLiveState *state) {
    uint32_t i;

    if (state == NULL || state->valid == 0u) return false;
    for (i = 0u; i < TITLE_GLYPH_IA_PARTICLE_WORDS; i++)
        if (state->attrib_words[i] != tgy_ia_particle[i]) return false;
    for (i = TITLE_GLYPH_IA_PARTICLE_WORDS; i < TITLE_GUI_ATTRIB_COUNT; i++)
        if (state->attrib_words[i] != 0u) return false;
    return state->stream_stride[0] == TITLE_GLYPH_IA_STRIDE0;
}

void title_glyph_capture_observe_draw_elements(uint32_t cmd_buffer, uint32_t mode, uint32_t type,
                                               int32_t count, uint64_t index_buffer,
                                               int32_t base_vertex, uint32_t lr,
                                               const TitleGuiLiveState *state) {
    TitleGuiLiveState unread;
    TgyCounters now;
    uint32_t bucket;
    bool particle;

    if (!tgy_installed) return;
    if (state == NULL) {
        memset(&unread, 0, sizeof unread);
        state = &unread;
    }
    bucket = (mode < TGY_MODE_OTHER) ? mode : TGY_MODE_OTHER;
    particle = tgy_ia_is_particle(state);

    pthread_mutex_lock(&tgy_lock);
    {
        tgy_counters.observed++;
        if (lr == TITLE_GLYPH_LR_FLUSH) tgy_counters.lr_flush++;
        else if (lr == TITLE_GLYPH_LR_MERGED) tgy_counters.lr_merged++;
        else tgy_counters.lr_other++;
        tgy_counters.mode_hist[bucket]++;
        if (state->recording != 0u && state->recording_failed == 0u) tgy_counters.recording_clean++;
        else tgy_counters.recording_unclean++;
        if (particle) tgy_counters.ia_particle++;
        else tgy_counters.ia_other++;
        now = tgy_counters;
    }
    pthread_mutex_unlock(&tgy_lock);

    if (now.observed > TGY_LOG_FIRST && (now.observed % TGY_LOG_EVERY) != 0u) return;

    /* One record line, emitted with no lock held: the raw consumed call, the live-state flags
     * nvn.c copied, the stream-0 source receipt, the sampler validity, then the counters. */
    LOG("[glyph] observe %u lr %08x cmd %08x mode %u type %u count %d baseVertex %d ib %016llx | "
        "state valid %u recording %u failed %u program %08x attribs %u ia %08x %08x %08x %08x %08x "
        "s0 stride %u divisor %u vb base %llu size %llu resolved %u sampler %u | "
        "counters total %u flush %u merged %u other %u mode %u clean %u unclean %u particleIa %u "
        "otherIa %u\n",
        (unsigned)now.observed, (unsigned)lr, (unsigned)cmd_buffer, (unsigned)mode, (unsigned)type,
        (int)count, (int)base_vertex, (unsigned long long)index_buffer,
        (unsigned)state->valid, (unsigned)state->recording, (unsigned)state->recording_failed,
        (unsigned)state->program, (unsigned)state->attrib_count,
        (unsigned)state->attrib_words[0], (unsigned)state->attrib_words[1],
        (unsigned)state->attrib_words[2], (unsigned)state->attrib_words[3],
        (unsigned)state->attrib_words[4],
        (unsigned)state->stream_stride[0], (unsigned)state->stream_divisor[0],
        (unsigned long long)state->vb_base, (unsigned long long)state->vb_source_size,
        (unsigned)state->vb_resolved[0], (unsigned)state->sampler.valid,
        (unsigned)now.observed, (unsigned)now.lr_flush, (unsigned)now.lr_merged,
        (unsigned)now.lr_other, (unsigned)now.mode_hist[bucket],
        (unsigned)now.recording_clean, (unsigned)now.recording_unclean,
        (unsigned)now.ia_particle, (unsigned)now.ia_other);
}
