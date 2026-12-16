// audren:u (IAudioRendererManager / IAudioRenderer) REV4 renderer HLE for the original MHGU title.
//
// Derived from references/MHGURecomp/runtime/services/audio.c, the read-only reference tree at
// references/MHGURecomp (reviewed baseline c25f1c88f3acb1eb0d44b15aabf95c0833b20168; the file was read
// from the checked-out tree at 555f0677e92800714f7fd0c868a0365b32780b7a).  That file is MIT licensed,
// Copyright (c) 2026 Rokk; this adaptation keeps the same MIT terms.  Adapted for this project: no SDL,
// no G2H guest pointers, no WAV/trace/debug files, no nanosleep-paced renderer, no audout implementation,
// no MHGU_* environment switches, and no per-file-name sound simulation.  Guest memory is copied through
// mhgu_aot_read/write, output is one real SceAudioOut MAIN port, and the REV4 wire is validated strictly.
//
// WIRE (pinned from the normal SDK path and the original title's mode2 configuration)
//   audren:u cmd0 OpenAudioRenderer: a 0x48-byte guest payload.  Bytes +0x00..0x33 are thirteen u32
//   parameters (p0 sample rate, p1 sample count, p2 mix buffers, p3 submixes, p4 voices, p5 sinks, p6
//   effects, p7 performance frames, p8 flag/device bytes, p9 splitters, p10 splitter destinations, p11
//   reserved, p12 revision).  p12 must be REV4 '34564552'.  +0x38 is the u64 work size and +0x40 the u64
//   AppletResourceUserId.  Two copy handles accompany the payload (transfer memory and process); the TMEM
//   is looked up under g_klock and its span must really cover the work size.  cmd1 GetWorkBufferSize takes
//   at least the same 0x34 parameter bytes and returns u64 at response +0.
//
// UPDATE
//   The input is a complete 0x40-byte UpdateDataHeader whose +0x3c total equals the declared input size.
//   Sections are, in order: behavior (0x10), memory pools (n*0x20), voice channel resources (n*0x70),
//   voices (n*0x170), effects (n*0xC0), splitter SNDH block, mixes (n*0x930), sinks (n*0x140), performance.
//   REV4 has no CAFEBABE mix header and no render-info output; the strict reader rejects either.  Mix
//   records are positional (record i is slot i, id == slot), an unused slot defines only its +0xc flag,
//   and the SDK's +0x924 no-destination sentinel 0x7fffffff is normalized to the internal -1.  The
//   performance section is exactly one 0x10 frame (h[8] == 0x10) and the reply header advertises 0x10 at
//   +0x20; the supported p7=0 build has no raw performance out buffer, so the reply records zero written
//   performance bytes instead of inventing frames.  Output status sections are written in the SDK's
//   order: pools, voices, effects, sinks, performance, and the 0xB0 behavior/error block.  State is only
//   changed after the whole input and the output capacity have been validated; a failed guest write
//   marks the renderer failed rather than continuing on stale state.  The input total may be smaller than
//   the copy capacity (the SDK sends the real total); the output total must equal the declared output
//   size exactly.
//
// LIMITS / FAIL CLOSED
//   Only the three configuration tuples whose work size is independently pinned are accepted:
//   mode2 140/7/182/1/70 splitters182 dest1092 -> 0x1dd000, mode1 22/1/182/1/22 splitters182 dest1092 ->
//   0xac000, mode0 6/0/182/1/2 splitters0 -> 0x5a000.  The title's pinned path is mode2.  Other tuples,
//   revisions, formats, sink types and renderer commands are refused with a real result.  The memory pool
//   section is bounded by the SDK's effects + 4*voices nodes; splitter updates are the SDK's incremental,
//   16-byte-aligned records and only the nodes present in a frame are replaced.  Channel-resource and
//   active-voice ids are checked for range and duplicates before the live tables are rewritten.  Effect
//   types 1/2/3/4/5 are translated (type 3 is the REV4 Delay effect, DSP and parameter bounds taken from
//   the read-only references/SUYU-GURecomp delay references); type 0 and disabled slots are accepted
//   without touching type-specific fields.  An unknown type, or a Delay whose parameters are outside the
//   reference's bounds, is refused with a nonzero result and logged once per type before any live state
//   changes - this HLE does not invent DSP, and no offline PCM or silent success is substituted.
//   MEMORY POOLS: the n*0x20 input record is nn::audio::MemoryPoolInfo::InParameter (+0x00 u64 guest
//   address, +0x08 u64 size, +0x10 u32 state; the SDK client writes nothing past +0x13, so +0x14 is
//   undefined and unread).  The state must stay inside that enum, and a RequestAttach/RequestDetach
//   record must name a non-zero, 4KiB-aligned {address,size} inside the guest span - the service's own
//   precondition - or the update is refused with a real result before any state changes.  The 0x10
//   answer is unchanged: the SDK's 4 -> 5 / 2 -> 3 acknowledgement, echoed otherwise.  No mapping
//   layer is built here because none is needed: nn::audio::dsp::MapUserPointer returns the CPU address
//   it was handed, so MemoryPoolInfo::Translate and AddressInfo::GetReference are the identity, and
//   the pool-attached wave buffer and ADPCM loop context are read through the guest bridge at their
//   own addresses.  Evidence: ar_validate_pools and
//   build/native-title-v243/evidence/title-audio-pool-semantics-v1/.
//
// IAudioDevice
//   The sdk client proxies put the app-level volume API on the *Auto* commands: main's four
//   SetAudioDeviceOutputVolume call sites (0xdfd97c/0xdfd9a8/0xdfd9d4/0xdff49c) import
//   nn::audio::SetAudioDeviceOutputVolume(char const*, float), which calls interface slot +0x2c = cmd 7
//   (SetAudioDeviceOutputVolumeAuto); the getter calls slot +0x30 = cmd 8 (see ar_device_io).  Both carry
//   the device name in a 0x100-byte input buffer, so a missing or unreadable name buffer is a real error
//   result.  The stored volume is the one active-device value the reference keeps on its output sink, and
//   it scales the renderer's final output samples before they enter the FIFO (evidence:
//   build/native-title-v243/evidence/title-audio-hle-gaps-setcmd-proof-v1/).

#include <assert.h>
#include <malloc.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/audioout.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include "aot_memory.h"
#include "ipc.h"

#define AR_WB_COUNT 4u
#define AR_MIXBUF_MAX 24u
#define AR_MIX_DEST_NONE 0x7fffffffu  // SDK "no direct mix" sentinel
#define AR_HIST 4u
#define AR_MAX_VOICES 0x400u
#define AR_MAX_MIX_BUFFERS 0x100u
#define AR_MAX_SUBMIXES 0x100u
#define AR_MAX_SINKS 0x100u
#define AR_MAX_EFFECTS 0x100u
#define AR_MAX_SPLITTERS 0x100u
#define AR_MAX_SPLITTER_DESTS 0x444u
#define AR_MAX_SAMPLE_COUNT 4096u
#define AR_DELAY_MS_MAX 1000u  // allocation bound for one REV4 delay line, in milliseconds
#define AR_MAX_RATE 48000u
#define AR_MAX_UPDATE_BYTES (16u * 1024u * 1024u)
#define AR_MAX_WAVE_BYTES (64u * 1024u * 1024u)
#define AR_POOL_STATE_MAX 6u   // nn::audio::MemoryPoolInfo::State::Released: the wire +0x10 domain
#define AR_POOL_PAGE 0x1000u   // MemoryPoolType::AddressAlignment == SizeGranularity
#define AR_OUT_BLOCK 128u
#define AR_FIFO_MIN_FRAMES 4096u
#define AR_REV4 0x34564552u
#define AR_PI 3.14159265358979323846f

static_assert(AR_MIXBUF_MAX == 24u, "MixInfo has twenty-four buffers in the REV4 wire");
static_assert(AR_WB_COUNT == 4u, "VoiceInfo has four wave buffers");
static_assert(AR_OUT_BLOCK % 64u == 0u, "SceAudioOut length must be a multiple of 64 samples");
static_assert(sizeof(float) == 4u, "the REV4 parameter block stores f32");
static_assert(sizeof(int16_t) == 2u, "S16 output");

typedef struct {
    uint64_t addr, size, ctx;
    uint32_t start, end, loop_start, loop_end;
    int32_t loop_count;
    uint8_t loop, eos, sent;
} WaveBuf;

typedef struct {
    uint8_t valid[AR_WB_COUNT];
    uint32_t wb_index, consumed;
    uint64_t played;
    int32_t offset, loop_count;
    float fraction;
    int16_t hist[AR_HIST];
    int16_t pred_scale, h0, h1;
    float bq[2][2];
} ChanState;

typedef struct {
    float mix[AR_MIXBUF_MAX], prev[AR_MIXBUF_MAX];
    uint8_t used;
} ChanRes;

typedef struct {
    uint8_t in_use, is_new, play_state;
    uint8_t fmt, chans, drop;
    uint32_t rate, wb_count, flush;
    float pitch, volume, prev_volume;
    int32_t mix_id;
    uint32_t splitter_id;
    uint32_t chan_ids[6];
    uint64_t ds_addr;
    uint16_t behaviour;
    uint8_t bq_on[2], bq_reset[2];
    float bq[2][5];
    int16_t coefs[19];
    bool coefs_valid;
    WaveBuf wb[AR_WB_COUNT];
} Voice;

typedef struct {
    uint8_t used;
    float volume;
    uint32_t bufs;
    int32_t dest;
    uint32_t dest_splitter;
    float vol[AR_MIXBUF_MAX * AR_MIXBUF_MAX];
    float *buf;
} Mix;

typedef struct SplitInfo {
    uint32_t ndest;
    int32_t *dest;
} SplitInfo;

typedef struct {
    int32_t mix;
    uint8_t in_use;
    float vol[AR_MIXBUF_MAX], prev[AR_MIXBUF_MAX];
} SplitDest;

typedef struct {
    float *buf;
    uint32_t sr, cur, last, count, max;
} DelayLine;

typedef struct {
    uint8_t input[6], output[6];
    uint16_t ch_max, ch;
    int32_t sample_rate, early_mode, early_gain, pre_delay, late_mode, late_gain, decay_time,
        hf_decay_ratio, coloration, reverb_gain, out_gain, dry_gain;
} ReverbParam;

typedef struct {
    int ready;
    uint8_t raw[0x44];
    ReverbParam p;
    DelayLine fdn[4], pre, fc;
    struct { DelayLine dl; float rate; } decay[4];
    uint32_t early_time[10], pre_time;
    float early_gain[10], hf_direct[4], hf_prev[4], prev_fb[4];
} Reverb;

typedef struct {
    float *buf;
    uint32_t sr, cur, last, count, max;
} DelayLine3d;

typedef struct {
    uint8_t input[6], output[6];
    uint16_t ch_max, ch;
    uint32_t reserved, sample_rate;
    float room_hf, hf_reference, decay_time, hf_decay_ratio, room_gain, reflections_gain, reverb_gain,
        diffusion, reflection_delay, reverb_delay, density, dry_gain;
} I3dl2Param;

typedef struct {
    int ready;
    uint8_t raw[0x48];
    I3dl2Param p;
    DelayLine3d fdn[4], pre, fc;
    struct { DelayLine3d dl; float rate; } decay1[4], decay2[4];
    uint32_t early_time[20], refl_time;
    float dry_gain, prev_pre, prev_pre_gain, target_pre_gain, early_refl_gain, late_gain;
    float direct_fdn[4], cur_fdn[4], cur_out[4], prev_fb[4];
} I3dl2;

typedef struct {
    uint8_t input[6], output[6];
    uint16_t ch_max, ch;
    uint32_t delay_time_max, delay_time;
    int32_t sample_rate, in_gain, feedback_gain, wet_gain, dry_gain, channel_spread, lowpass_amount;
    int32_t state;
} DelayParam;

typedef struct {
    int ready;
    uint8_t raw[0x38];
    DelayParam p;
    DelayLine dl[6];
    float feedback, feedback_same, feedback_cross, lowpass, lowpass_feedback;
    float lowpass_z[6];
} DelayEffect;

typedef struct Effect {
    uint8_t type, enabled;
    int32_t mix_id;
    uint32_t order;
    Reverb rv;
    I3dl2 i3;
    DelayEffect de;
    struct { int8_t in[24], out[24]; float vol[24]; uint32_t n; } bm;
    struct { int8_t in[24], out[24]; uint32_t ch, count_max; uint32_t send, ret; } aux;
} Effect;

typedef struct Renderer {
    uint32_t sample_rate, sample_count, mix_buffers, submixes, voices, sinks, effects, splitters;
    uint32_t splitter_dests, perf_frames, revision;
    uint32_t nmix;
    uint64_t elapsed_frames;

    uint32_t state;  // 0 started, 1 stopped (the reference wire values)
    uint32_t time_limit;
    int port;
    bool port_open, port_submitted;
    KEvent *event;

    pthread_t render_thread, output_thread;
    bool render_thread_created, output_thread_created;
    bool render_joined, output_joined;
    pthread_mutex_t lock, req_lock;
    pthread_cond_t cond;
    bool lock_init, req_lock_init, cond_init;
    bool lock_destroyed, req_lock_destroyed, cond_destroyed;

    bool exit, failed, rendering, flush_out, out_primed;
    uint32_t fail_result;
    uint32_t effect_warned;  // bit per effect type, logged once (update lock: r->req_lock)
    bool perf_warned;        // nonzero performance out buffer, logged once (update lock: r->req_lock)
    int native_error;
    uint32_t pace_generation;

    Voice *voice;
    ChanRes *chres;
    ChanState *chst;
    Mix *mix;
    Effect *fx;
    SplitInfo *spl;
    SplitDest *sdest;
    int32_t *spl_dest_pool;   // fixed effects/destination spans, never reallocated after Open
    uint32_t spl_dest_stride; // destination slots per splitter (SDK: destination_count / splitter_count)
    int *mix_depth;
    uint8_t sink_used;
    uint32_t sink_inputs;
    uint8_t sink_input[6];

    int16_t *tmp;
    uint32_t tmp_cap;
    float *smp;
    uint32_t smp_cap;
    float *sink;
    uint32_t sink_cap;
    float *dev;
    uint32_t dev_cap;
    uint8_t *raw;
    uint32_t raw_cap;
    int32_t *aux_tmp;
    uint32_t aux_cap;
    uint8_t *in_copy;
    uint32_t in_cap;
    uint8_t *out_copy;
    uint32_t out_cap;

    int16_t *fifo;
    uint32_t fifo_cap_frames, fifo_head, fifo_frames;

    int16_t bounce[AR_OUT_BLOCK * 2u] __attribute__((aligned(64)));
    struct Renderer *pending_next;
} Renderer;

typedef struct {
    KEvent *event;
} AudioDevice;

static pthread_mutex_t g_ar_close_lock = PTHREAD_MUTEX_INITIALIZER;
static Renderer *g_ar_pending;
static void ar_retire(Renderer *r);

// ---- IAudioDevice output volume ---------------------------------------------------------------
// The reference keeps exactly one device volume, on the output sink that every renderer shares
// (references/SUYU-GURecomp/src/audio_core/renderer/audio_device.cpp:67 SetDeviceVolumes and :71
// GetDeviceVolume), and applies it when the finished s16 block reaches that sink
// (src/audio_core/sink/sink_stream.cpp:35 volume = system_volume * device_volume * yuzu_volume, clamped
// into s16 at :66-70).  This HLE owns one Vita AudioOut MAIN port, so the same single value lives here,
// guarded on its own because the IPC thread writes it while the render thread reads it every frame.
static const char ar_device_active[] = "AudioTvOutput";  // the only active device this HLE reports
static pthread_mutex_t g_ar_device_lock = PTHREAD_MUTEX_INITIALIZER;
static float g_ar_device_volume = 1.0f;

static void ar_device_volume_set(float v) {
    pthread_mutex_lock(&g_ar_device_lock);
    g_ar_device_volume = v;
    pthread_mutex_unlock(&g_ar_device_lock);
}

static float ar_device_volume_get(void) {
    float v;
    pthread_mutex_lock(&g_ar_device_lock);
    v = g_ar_device_volume;
    pthread_mutex_unlock(&g_ar_device_lock);
    return v;
}

// ---- guest copies -------------------------------------------------------------------------------
static bool ar_span(const IpcBuf *b) {
    if (b == NULL) return false;
    if (b->size == 0u || b->size > UINT32_MAX) return false;
    if (b->addr > UINT32_MAX || b->addr >= MHGU_AOT_GUEST_LIMIT) return false;
    if (b->size > MHGU_AOT_GUEST_LIMIT - b->addr) return false;
    return true;
}

static bool ar_guest_read(uint64_t addr, uint32_t size, void *dst) {
    mhgu_aot_result r;
    if (size == 0u || dst == NULL) return false;
    if (addr > UINT32_MAX || addr >= MHGU_AOT_GUEST_LIMIT) return false;
    if ((uint64_t)size > MHGU_AOT_GUEST_LIMIT - addr) return false;
    r = mhgu_aot_read((uint32_t)addr, size, dst);
    return r.status == MHGU_AOT_OK && r.bytes_completed == size;
}

static bool ar_guest_write(uint64_t addr, uint32_t size, const void *src) {
    mhgu_aot_result r;
    if (size == 0u || src == NULL) return false;
    if (addr > UINT32_MAX || addr >= MHGU_AOT_GUEST_LIMIT) return false;
    if ((uint64_t)size > MHGU_AOT_GUEST_LIMIT - addr) return false;
    r = mhgu_aot_write((uint32_t)addr, size, src);
    return r.status == MHGU_AOT_OK && r.bytes_completed == size;
}

static bool ar_reserve(uint8_t **buf, uint32_t *cap, uint32_t need) {
    uint8_t *p;
    if (need <= *cap) return true;
    if (need > AR_MAX_UPDATE_BYTES) return false;
    p = (uint8_t *)realloc(*buf, need);
    if (p == NULL) return false;
    *buf = p;
    *cap = need;
    return true;
}

// A guest span is usable only when every live view it crosses really grants R|W.  The address range
// alone is not proof that the bytes are mapped, so this walks mhgu_aot_query view by view and never
// creates or replaces a view (the transfer memory only names an existing loader-owned mapping).
static bool ar_guest_rw_span(uint32_t guest, uint32_t size) {
    uint64_t need = (uint64_t)guest + (uint64_t)size;
    uint64_t cur = guest;
    if (size == 0u || need > MHGU_AOT_GUEST_LIMIT) return false;
    while (cur < need) {
        mhgu_aot_region_info info;
        if (mhgu_aot_query((uint32_t)cur, &info).status != MHGU_AOT_OK) return false;
        if ((info.perm & (MHGU_AOT_PERM_R | MHGU_AOT_PERM_W)) !=
            (MHGU_AOT_PERM_R | MHGU_AOT_PERM_W))
            return false;
        if ((uint64_t)info.guest + (uint64_t)info.size <= cur) return false;
        cur = (uint64_t)info.guest + (uint64_t)info.size;
    }
    return true;
}

static float ar_clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// ---- REV4 parameters and work size --------------------------------------------------------------
static bool ar_parse_params(const uint8_t *data, uint32_t data_size, uint32_t p[13]) {
    if (data == NULL || data_size < 0x34u) return false;
    memcpy(p, data, 0x34u);
    return p[12] == AR_REV4;
}

// The three work sizes are the SDK CPU-renderer sizing for the exact configurations this HLE supports;
// they are not a backend service measurement.  The title's pinned path is mode2.
static uint32_t ar_work_size(const uint32_t p[13]) {
    if (p[0] != 48000u || p[1] != 240u || p[4] != 182u || p[5] != 1u || p[7] != 0u) return 0u;
    if (p[2] == 140u && p[3] == 7u && p[6] == 70u && p[9] == 182u && p[10] == 0x444u) return 0x1dd000u;
    if (p[2] == 22u && p[3] == 1u && p[6] == 22u && p[9] == 182u && p[10] == 0x444u) return 0xac000u;
    if (p[2] == 6u && p[3] == 0u && p[6] == 2u && p[9] == 0u && p[10] == 0u) return 0x5a000u;
    return 0u;
}

static bool ar_valid_config(const uint32_t p[13], uint32_t work_size) {
    if (p[0] != 48000u) return false;
    if (p[1] == 0u || p[1] > AR_MAX_SAMPLE_COUNT) return false;
    if (p[2] == 0u || p[2] > AR_MAX_MIX_BUFFERS) return false;
    if (p[3] > AR_MAX_SUBMIXES) return false;
    if (p[4] == 0u || p[4] > AR_MAX_VOICES) return false;
    if (p[5] == 0u || p[5] > AR_MAX_SINKS) return false;
    if (p[6] > AR_MAX_EFFECTS) return false;
    if (p[7] > 0x1000u) return false;
    if (p[9] > AR_MAX_SPLITTERS) return false;
    if (p[10] > AR_MAX_SPLITTER_DESTS) return false;
    if ((p[9] != 0u) != (p[10] != 0u)) return false;
    return work_size != 0u;
}

// ---- DSP: ADPCM / voice decode ------------------------------------------------------------------
static int16_t ar_adpcm_next(const uint8_t *data, uint32_t size, uint32_t s, const int16_t *coefs,
                             ChanState *cs) {
    uint32_t frame = s / 14u, n = s % 14u;
    uint64_t hdr = (uint64_t)frame * 8u;
    int scale, ci, pred, v, nib;
    uint8_t ps, b;

    if (hdr + 1u + n / 2u >= size) return 0;
    ps = data[hdr];
    scale = ps & 15;
    ci = (ps >> 4) & 7;
    b = data[hdr + 1u + n / 2u];
    nib = (n & 1u) ? (int)(int8_t)(b << 4) >> 4 : (int)(int8_t)b >> 4;
    pred = coefs[ci * 2] * cs->h0 + coefs[ci * 2 + 1] * cs->h1;
    v = ((nib * (2048 << scale)) + pred + 1024) >> 11;
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    cs->h1 = cs->h0;
    cs->h0 = (int16_t)v;
    return (int16_t)v;
}

static int ar_adpcm_decode(const uint8_t *data, uint32_t size, uint32_t n0, int want,
                           const int16_t *coefs, ChanState *cs) {
    int i;
    for (i = 0; i < want; i++) {
        uint32_t s = n0 + (uint32_t)i;
        uint32_t frame = s / 14u, n = s % 14u;
        uint64_t hdr = (uint64_t)frame * 8u;
        if (hdr + 1u + n / 2u >= size) break;
        (void)ar_adpcm_next(data, size, s, coefs, cs);
    }
    return i;
}

static void ar_mark_end(ChanState *cs, WaveBuf *wb, uint32_t *idx) {
    cs->valid[*idx] = 0;
    *idx = (*idx + 1u) % AR_WB_COUNT;
    cs->loop_count = 0;
    cs->consumed++;
    if (wb->eos) cs->played = 0;
}

// Decode up to `need` samples of one channel.  Every guest byte comes through a bounded bridge read;
// no G2H pointer and no raw guest dereference is used.  -1 means the declared guest span was unreadable.
static int ar_decode_voice(Renderer *r, Voice *v, int ch, ChanState *cs, int16_t *out, int need) {
    int y = 0;
    uint32_t idx = cs->wb_index;

    while (y < need) {
        WaveBuf *wb;
        uint32_t start, end, total;
        int avail, want, n = 0;

        if (!cs->valid[idx]) break;
        wb = &v->wb[idx];
        if (cs->offset == 0 && v->fmt == 6 && wb->ctx != 0u) {
            int16_t c[3];
            if (!ar_guest_read(wb->ctx, 6u, c)) return -1;
            cs->pred_scale = c[0];
            cs->h0 = c[1];
            cs->h1 = c[2];
        }

        start = wb->start;
        end = wb->end;
        if (cs->loop_count > 0 && wb->loop_start != 0u && wb->loop_end != 0u &&
            wb->loop_start <= wb->loop_end) {
            start = wb->loop_start;
            end = wb->loop_end;
        }
        if (end < start) {
            ar_mark_end(cs, wb, &idx);
            continue;
        }
        total = end - start;
        avail = cs->offset >= 0 && (uint32_t)cs->offset < total ? (int)(total - (uint32_t)cs->offset) : 0;
        want = need - y < avail ? need - y : avail;

        if (want > 0) {
            if (v->fmt == 2) {  // PCM16 interleaved
                uint64_t first = (uint64_t)start + (uint32_t)cs->offset;
                uint64_t nsamp = wb->size / (2u * (uint64_t)v->chans);
                if (first >= nsamp) {
                    want = 0;
                } else {
                    uint32_t bytes;
                    const int16_t *pcm;
                    if ((uint64_t)want > nsamp - first) want = (int)(nsamp - first);
                    bytes = (uint32_t)want * (uint32_t)v->chans * 2u;
                    if (bytes > r->raw_cap) return -1;
                    if (!ar_guest_read(wb->addr + first * (uint64_t)v->chans * 2u, bytes, r->raw))
                        return -1;
                    pcm = (const int16_t *)r->raw;
                    for (n = 0; n < want; n++) out[y + n] = pcm[(size_t)n * v->chans + (size_t)ch];
                }
            } else if (v->fmt == 3) {  // PCM float
                uint64_t first = (uint64_t)start + (uint32_t)cs->offset;
                uint64_t nsamp = wb->size / (4u * (uint64_t)v->chans);
                if (first >= nsamp) {
                    want = 0;
                } else {
                    uint32_t bytes;
                    const float *pcm;
                    if ((uint64_t)want > nsamp - first) want = (int)(nsamp - first);
                    bytes = (uint32_t)want * (uint32_t)v->chans * 4u;
                    if (bytes > r->raw_cap) return -1;
                    if (!ar_guest_read(wb->addr + first * (uint64_t)v->chans * 4u, bytes, r->raw))
                        return -1;
                    pcm = (const float *)r->raw;
                    for (n = 0; n < want; n++)
                        out[y + n] = (int16_t)ar_clampf(pcm[(size_t)n * v->chans + (size_t)ch] * 32767.0f,
                                                      -32768.0f, 32767.0f);
                }
            } else if (v->fmt == 6) {  // DSP ADPCM
                uint64_t s0, frame, byte0, bytes64, frames;
                uint32_t n0;
                if (!v->coefs_valid) return -1;
                s0 = (uint64_t)start + (uint32_t)cs->offset;
                frame = s0 / 14u;
                n0 = (uint32_t)(s0 % 14u);
                byte0 = frame * 8u;
                if (byte0 >= wb->size) {
                    want = 0;
                } else {
                    frames = ((uint64_t)n0 + (uint64_t)want + 13u) / 14u;
                    bytes64 = frames * 8u;
                    if (byte0 + bytes64 > wb->size) bytes64 = wb->size - byte0;
                    if (bytes64 > r->raw_cap) return -1;
                    if (!ar_guest_read(wb->addr + byte0, (uint32_t)bytes64, r->raw)) return -1;
                    n = ar_adpcm_decode(r->raw, (uint32_t)bytes64, n0, want, v->coefs, cs);
                    if (n < 0) return -1;
                }
            } else {
                return -1;
            }
        }

        y += n;
        cs->offset += n;
        if (cs->offset >= (int32_t)total || n == 0) {
            cs->offset = 0;
            if (wb->loop) {
                cs->loop_count++;
                if (wb->loop_count >= 0 && (n == 0 || cs->loop_count > wb->loop_count))
                    ar_mark_end(cs, wb, &idx);
                if (n == 0) break;
                if ((v->behaviour & 1u) != 0u) cs->played = 0;
            } else {
                ar_mark_end(cs, wb, &idx);
            }
        }
    }
    cs->wb_index = idx;
    return y;
}

static int ar_voice_prepare(Renderer *r, Voice *v) {
    int nch = v->chans > 6u ? 6 : (int)v->chans;

    if (v->is_new) {
        for (int c = 0; c < nch; c++) {
            uint32_t rid = v->chan_ids[c];
            if (rid >= r->voices) return -1;
            memset(&r->chst[rid], 0, sizeof(ChanState));
        }
        v->prev_volume = v->volume;
        v->is_new = 0;
    }
    if (v->flush != 0u) {
        uint32_t wi = 0;
        for (uint32_t i = 0; i < v->flush; i++) {
            for (int c = 0; c < nch; c++) {
                uint32_t rid = v->chan_ids[c];
                ChanState *cs;
                if (rid >= r->voices) return -1;
                cs = &r->chst[rid];
                if (i == 0u) wi = cs->wb_index;
                cs->valid[(wi + i) % AR_WB_COUNT] = 0;
                cs->wb_index = (cs->wb_index + 1u) % AR_WB_COUNT;
                cs->consumed++;
            }
            v->wb[(wi + i) % AR_WB_COUNT].sent = 1;
        }
        v->flush = 0;
    }
    if (v->play_state == 0) {
        for (uint32_t i = 0; i < AR_WB_COUNT; i++) {
            if (v->wb[i].sent) continue;
            for (int c = 0; c < nch; c++) {
                uint32_t rid = v->chan_ids[c];
                if (rid >= r->voices) return -1;
                r->chst[rid].valid[i] = 1;
            }
            v->wb[i].sent = 1;
        }
        {
            uint32_t rid = v->chan_ids[0];
            if (rid >= r->voices) return -1;
            for (uint32_t i = 0; i < AR_WB_COUNT; i++)
                if (r->chst[rid].valid[i]) return 1;
        }
        return 0;
    }
    if (v->play_state == 2) {  // stopping: drop everything queued
        for (uint32_t i = 0; i < AR_WB_COUNT; i++) {
            v->wb[i].sent = 1;
            for (int c = 0; c < nch; c++) {
                uint32_t rid = v->chan_ids[c];
                ChanState *cs;
                if (rid >= r->voices) return -1;
                cs = &r->chst[rid];
                if (cs->valid[i]) {
                    cs->wb_index = (cs->wb_index + 1u) % AR_WB_COUNT;
                    cs->consumed++;
                }
                cs->valid[i] = 0;
            }
        }
        for (int c = 0; c < nch; c++) {
            uint32_t rid = v->chan_ids[c];
            ChanState *cs;
            if (rid >= r->voices) return -1;
            cs = &r->chst[rid];
            cs->offset = 0;
            cs->played = 0;
            cs->fraction = 0;
            cs->loop_count = 0;
            memset(cs->hist, 0, sizeof cs->hist);
            cs->pred_scale = cs->h0 = cs->h1 = 0;
        }
        v->play_state = 1;
    }
    return 0;
}

static Mix *ar_find_mix(Renderer *r, int32_t id) {
    return id >= 0 && (uint32_t)id < r->nmix && r->mix[id].used ? &r->mix[id] : NULL;
}

static SplitDest *ar_split_dest(Renderer *r, uint32_t id, uint32_t k) {
    int32_t d;
    if (r->spl == NULL || id >= r->splitters || k >= r->spl[id].ndest) return NULL;
    d = r->spl[id].dest[k];
    if (d < 0 || (uint32_t)d >= r->splitter_dests || !r->sdest[d].in_use) return NULL;
    return &r->sdest[d];
}

static void ar_mix_into(Mix *t, uint32_t n, const float *smp, const float *g0, const float *g1, float k0,
                        float k1) {
    for (uint32_t b = 0; b < t->bufs && b < AR_MIXBUF_MAX; b++) {
        float a = k0 * g0[b], z = k1 * g1[b];
        if (a == 0.0f && z == 0.0f) continue;
        float *o = t->buf + b * n, dg = (z - a) / (float)n;
        for (uint32_t i = 0; i < n; i++) o[i] += smp[i] * (a + dg * (float)i);
    }
}

// ---- DSP: standard reverb -----------------------------------------------------------------------
static void ar_dl_set(DelayLine *d, float ms) {
    uint32_t n = (uint32_t)roundf((float)d->sr * ms);
    d->count = n < d->max ? n : d->max;
    d->cur = 0;
    d->last = d->count ? d->count - 1u : 0u;
}

static bool ar_dl_init(DelayLine *d, uint32_t sr, float ms_max) {
    float *nb;
    uint32_t max = (uint32_t)roundf((float)sr * ms_max);
    nb = (float *)calloc((size_t)max + 1u, sizeof(float));
    if (nb == NULL) return false;
    free(d->buf);
    d->buf = nb;
    d->sr = sr;
    d->max = max;
    ar_dl_set(d, ms_max);
    return true;
}

static void ar_dl_free(DelayLine *d) {
    free(d->buf);
    d->buf = NULL;
    d->sr = d->cur = d->last = d->count = d->max = 0;
}

static float ar_dl_read(DelayLine *d) { return d->buf[d->cur]; }

static float ar_dl_update(DelayLine *d, float v) {
    float o = d->buf[d->cur];
    d->buf[d->cur++] = v;
    if (d->cur >= d->last) d->cur = 0;
    return o;
}

// The delay effect reads every channel's current sample before writing any of them, so read and write
// need to be separable; ar_dl_update() is the fused form the reverb paths use.
static void ar_dl_write(DelayLine *d, float v) {
    d->buf[d->cur++] = v;
    if (d->cur >= d->last) d->cur = 0;
}

static float ar_dl_tap_unsafe(DelayLine *d, uint32_t idx, int off) {
    int t = (int)d->cur - ((int)idx + off);
    if (t < 0) t += (int)d->count;
    if (t < 0 || (uint32_t)t > d->max) return 0;
    return d->buf[t];
}

static float ar_dl_tap(DelayLine *d, uint32_t idx) {
    if (idx >= d->count) idx = d->count ? d->count - 1u : 0u;
    return ar_dl_tap_unsafe(d, idx, -1);
}

static float ar_dd_update(DelayLine *d, float rate, float v) {
    float p = v - rate * ar_dl_read(d);
    return ar_dl_update(d, p) + p * rate;
}

static const float ar_rv_fdn_times[20] = {53.953247f, 79.192566f, 116.238770f, 130.615295f, 53.953247f,
    79.192566f, 116.238770f, 170.615295f, 5, 10, 5, 10, 47.03f, 71, 103, 170, 53.953247f, 79.192566f,
    116.238770f, 170.615295f};
static const float ar_rv_decay_times[20] = {7, 9, 13, 17, 7, 9, 13, 17, 1, 1, 1, 1, 7, 7, 13, 9, 7, 9,
    13, 17};
static const float ar_rv_early_times[50] = {0.0f, 3.5f, 2.8f, 3.9f, 2.7f, 13.4f, 7.9f, 8.4f, 9.9f, 12.0f,
    0.0f, 11.8f, 5.5f, 11.2f, 10.4f, 38.1f, 22.2f, 29.6f, 21.2f, 24.8f, 0.0f, 41.5f, 20.5f, 41.3f, 0.0f,
    29.5f, 33.8f, 45.2f, 46.8f, 0.0f, 33.1f, 43.3f, 22.8f, 37.9f, 14.9f, 35.3f, 17.9f, 34.2f, 0.0f,
    43.3f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static const float ar_rv_early_gain[50] = {0.70f, 0.68f, 0.70f, 0.68f, 0.70f, 0.68f, 0.70f, 0.68f, 0.68f,
    0.68f, 0.70f, 0.68f, 0.70f, 0.68f, 0.70f, 0.68f, 0.68f, 0.68f, 0.68f, 0.68f, 0.50f, 0.70f, 0.70f,
    0.68f, 0.50f, 0.68f, 0.68f, 0.70f, 0.68f, 0.00f, 0.93f, 0.92f, 0.87f, 0.86f, 0.94f, 0.81f, 0.80f,
    0.77f, 0.76f, 0.65f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static const float ar_rv_pre_times[5] = {12.5f, 40.0f, 50.0f, 50.0f, 0.0f};

static float ar_q14(int32_t v) { return (float)v / 16384.0f; }

static uint32_t ar_rv_rate(const ReverbParam *p) {
    uint32_t sr = (uint32_t)ar_q14(p->sample_rate);
    return sr && sr <= 192u ? sr : 48u;
}

static void ar_reverb_update(Reverb *rv) {
    ReverbParam *p = &rv->p;
    uint32_t sr = ar_rv_rate(p);
    float pre_ms = ar_q14(p->pre_delay), early_gain = ar_q14(p->early_gain);
    float coloration = ar_q14(p->coloration);
    float decay_time = ar_q14(p->decay_time);
    int em = p->early_mode >= 0 && p->early_mode < 5 ? p->early_mode : 4;
    int lm = p->late_mode >= 0 && p->late_mode < 5 ? p->late_mode : 0;

    for (int i = 0; i < 10; i++) {
        uint32_t t = (uint32_t)roundf((float)sr * (ar_rv_early_times[i] + pre_ms));
        rv->early_time[i] = (t < rv->pre.max ? t : rv->pre.max) + 1u;
        rv->early_gain[i] = ar_rv_early_gain[i] * early_gain;
    }
    if (p->ch == 2u) {
        rv->early_gain[4] *= 0.5f;
        rv->early_gain[5] *= 0.5f;
    }
    {
        uint32_t pt = (uint32_t)roundf((float)sr * (ar_rv_pre_times[em] + pre_ms));
        rv->pre_time = pt < rv->pre.max ? pt : rv->pre.max;
    }
    {
        float hf_ratio = ar_q14(p->hf_decay_ratio), hf_cos = cosf(1280.0f / (float)sr);
        for (int i = 0; i < 4; i++) {
            float a, b, c, d;
            ar_dl_set(&rv->fdn[i], ar_rv_fdn_times[lm * 4 + i]);
            ar_dl_set(&rv->decay[i].dl, ar_rv_decay_times[lm * 4 + i]);
            a = -3.0f * (float)(rv->decay[i].dl.count + rv->fdn[i].count);
            b = decay_time > 0.0f ? a / (decay_time * (float)sr) : -1000.0f;
            if (hf_ratio < 0.995f && hf_ratio > 0.0f) {
                float e = powf(10.0f, (((1.0f / hf_ratio) - 1.0f) * 2.0f) / 100.0f * (b / 10.0f));
                float f = 1.0f - e, g = 2.0f - (e * 2.0f * hf_cos);
                float h = sqrtf(fmaxf(0.0f, g * g - f * f * 4.0f));
                c = f != 0.0f ? (g - h) / (f * 2.0f) : 0.0f;
                d = 1.0f - c;
            } else {
                c = 0.0f;
                d = 1.0f;
            }
            rv->hf_direct[i] = powf(10.0f, b / 1000.0f) * d * 0.7071f;
            rv->hf_prev[i] = c;
            rv->prev_fb[i] = 0.0f;
            rv->decay[i].rate = 0.6f * (1.0f - coloration);
        }
    }
}

static bool ar_reverb_init(Reverb *rv) {
    uint32_t sr = ar_rv_rate(&rv->p);
    for (int i = 0; i < 4; i++) {
        if (!ar_dl_init(&rv->fdn[i], sr, ar_rv_fdn_times[16 + i])) return false;
        if (!ar_dl_init(&rv->decay[i].dl, sr, ar_rv_decay_times[16 + i])) return false;
    }
    if (!ar_dl_init(&rv->pre, sr, 150.0f)) return false;
    if (!ar_dl_init(&rv->fc, sr, 5.0f)) return false;
    ar_reverb_update(rv);
    rv->ready = 1;
    return true;
}

static void ar_reverb_free(Reverb *rv) {
    for (int i = 0; i < 4; i++) {
        ar_dl_free(&rv->fdn[i]);
        ar_dl_free(&rv->decay[i].dl);
    }
    ar_dl_free(&rv->pre);
    ar_dl_free(&rv->fc);
    rv->ready = 0;
}

static void ar_reverb_process(Reverb *rv, float *const *in, float *const *out, uint32_t n) {
    static const int8_t oe1[10] = {0}, te[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    static const int8_t o1[4] = {0}, tf1[4] = {0, 1, 2, 3};
    static const int8_t oe2[10] = {0, 0, 1, 1, 0, 1, 0, 0, 1, 1}, o2[4] = {0, 0, 1, 1};
    static const int8_t tf2[4] = {2, 0, 3, 1};
    static const int8_t oe4[10] = {0, 0, 1, 1, 0, 1, 2, 2, 3, 3}, o4[4] = {0, 1, 2, 3};
    static const int8_t tf4[4] = {0, 1, 2, 3};
    static const int8_t oe6[20] = {0, 5, 0, 5, 1, 5, 1, 5, 4, 5, 4, 5, 2, 5, 2, 5, 3, 5, 3, 5};
    static const int8_t te6[20] = {0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9};
    static const int8_t o6[6] = {0, 1, 2, 3, 4, 5}, tf6[6] = {0, 1, 2, 3, -1, 3};
    int ch = rv->p.ch;
    const int8_t *oe, *tel, *o, *tf;
    int ne, nf;
    float reverb_gain, late_gain, out_gain, dry_gain;

    switch (ch) {
    case 1: oe = oe1; tel = te; o = o1; tf = tf1; ne = 10; nf = 4; break;
    case 2: oe = oe2; tel = te; o = o2; tf = tf2; ne = 10; nf = 4; break;
    case 4: oe = oe4; tel = te; o = o4; tf = tf4; ne = 10; nf = 4; break;
    case 6: oe = oe6; tel = te6; o = o6; tf = tf6; ne = 20; nf = 6; break;
    default: return;
    }
    reverb_gain = ar_q14(rv->p.reverb_gain);
    late_gain = ar_q14(rv->p.late_gain);
    out_gain = ar_q14(rv->p.out_gain);
    dry_gain = ar_q14(rv->p.dry_gain);
    for (uint32_t s = 0; s < n; s++) {
        float ov[6] = {0}, fb[4], fo[4], cin[6];
        for (int i = 0; i < ne; i++)
            ov[oe[i]] += ar_dl_tap_unsafe(&rv->pre, rv->early_time[tel[i]], 0) * rv->early_gain[tel[i]];
        if (ch == 6) ov[5] *= 0.2f;
        {
            float pre = 0;
            for (int c = 0; c < ch; c++) {
                cin[c] = in[c][s] * 64.0f;
                pre += cin[c] * reverb_gain;
            }
            ar_dl_update(&rv->pre, pre);
        }
        {
            float late = ar_dl_tap(&rv->pre, rv->pre_time) * late_gain;
            for (int i = 0; i < 4; i++) {
                fo[i] = ar_dl_read(&rv->fdn[i]) * rv->hf_direct[i] + rv->prev_fb[i] * rv->hf_prev[i];
                rv->prev_fb[i] = fo[i];
            }
            fb[0] = fo[2] + fo[1];
            fb[1] = -fo[0] - fo[3];
            fb[2] = fo[0] - fo[3];
            fb[3] = fo[1] - fo[2];
            for (int i = 0; i < 4; i++) {
                fo[i] = ar_dd_update(&rv->decay[i].dl, rv->decay[i].rate, fb[i] + late);
                ar_dl_update(&rv->fdn[i], fo[i]);
            }
        }
        for (int i = 0; i < nf; i++)
            if (tf[i] >= 0) ov[o[i]] += fo[tf[i]];
        if (ch == 6) ov[4] += ar_dl_update(&rv->fc, (fo[2] - fo[3]) * 0.5f);
        for (int c = 0; c < ch; c++) out[c][s] = (ov[c] * out_gain + cin[c] * dry_gain) / 64.0f;
    }
}

// ---- DSP: I3DL2 reverb --------------------------------------------------------------------------
static void ar_dl3_set(DelayLine3d *d, float ms) {
    uint32_t n = (uint32_t)roundf((float)d->sr * ms);
    if (n <= d->max) {
        d->count = n;
        d->last = (d->cur + n) % (d->max + 1u);
    }
}

static bool ar_dl3_init(DelayLine3d *d, uint32_t sr, float ms_max) {
    float *nb;
    uint32_t max = (uint32_t)roundf((float)sr * ms_max);
    nb = (float *)calloc((size_t)max + 1u, sizeof(float));
    if (nb == NULL) return false;
    free(d->buf);
    d->buf = nb;
    d->sr = sr;
    d->max = max;
    d->cur = d->last = 0;
    ar_dl3_set(d, ms_max);
    return true;
}

static void ar_dl3_free(DelayLine3d *d) {
    free(d->buf);
    d->buf = NULL;
    d->sr = d->cur = d->last = d->count = d->max = 0;
}

static float ar_dl3_read(DelayLine3d *d) { return d->buf[d->cur]; }

static float ar_dl3_update(DelayLine3d *d, float v) {
    float o = d->buf[d->cur++];
    d->buf[d->last++] = v;
    if (d->cur > d->max) d->cur = 0;
    if (d->last > d->max) d->last = 0;
    return o;
}

static float ar_dl3_tap(DelayLine3d *d, uint32_t idx, int off) {
    int t = (int)d->last - ((int)idx + off);
    if (t < 0) t += (int)d->max + 1;
    return t >= 0 && (uint32_t)t <= d->max ? d->buf[t] : 0;
}

static float ar_dd3_update(DelayLine3d *d, float rate, float v) {
    float p = v - rate * ar_dl3_read(d);
    return ar_dl3_update(d, p) + p * rate;
}

static const float ar_i3_fdn_min[4] = {5.0f, 6.0f, 13.0f, 14.0f};
static const float ar_i3_fdn_max[4] = {45.704f, 82.782f, 149.94f, 271.58f};
static const float ar_i3_decay_max1[4] = {17.0f, 13.0f, 9.0f, 7.0f};
static const float ar_i3_decay_max2[4] = {19.0f, 11.0f, 10.0f, 6.0f};
static const float ar_i3_early_times[20] = {0.017136f, 0.059154f, 0.16173f, 0.39019f, 0.42526f,
    0.45541f, 0.68974f, 0.74591f, 0.83384f, 0.8595f, 0.0f, 0.075024f, 0.16879f, 0.2999f, 0.33744f,
    0.3719f, 0.59901f, 0.71674f, 0.81786f, 0.85166f};
static const float ar_i3_early_gain[20] = {0.67096f, 0.61027f, 1.0f, 0.35680f, 0.68361f, 0.65978f,
    0.51939f, 0.24712f, 0.45945f, 0.45021f, 0.64196f, 0.54879f, 0.92925f, 0.38270f, 0.72867f, 0.69794f,
    0.5464f, 0.24563f, 0.45214f, 0.44042f};

static float ar_i3_pow10(float x) {
    return x >= 0.0f ? 1.0f : x <= -5.3f ? 0.0f : powf(10.0f, x);
}
static float ar_i3_cos(float deg) { return cosf(deg * AR_PI / 180.0f); }
static float ar_i3_sin(float deg) { return sinf(deg * AR_PI / 180.0f); }
static uint32_t ar_i3_rate(const I3dl2Param *p) {
    uint32_t sr = p->sample_rate / 1000u;
    return sr && sr <= 192u ? sr : 48u;
}

static void ar_i3dl2_update(I3dl2 *rv) {
    I3dl2Param *p = &rv->p;
    uint32_t sr = ar_i3_rate(p);
    float fs = (float)sr * 1000.0f;
    float decay_time = fmaxf(p->decay_time, 0.1f), hf_ratio = fmaxf(p->hf_decay_ratio, 0.1f);
    float hf_ref = ar_clampf(p->hf_reference, 20.0f, 20000.0f);
    float hf_gain, echo;

    rv->dry_gain = p->dry_gain;
    memset(rv->prev_fb, 0, sizeof rv->prev_fb);
    rv->prev_pre = 0;
    rv->early_refl_gain = ar_i3_pow10(fminf(p->room_gain + p->reflections_gain, 5000.0f) / 2000.0f);
    rv->late_gain = ar_i3_pow10(fminf(p->room_gain + p->reverb_gain, 5000.0f) / 2000.0f);
    hf_gain = ar_i3_pow10(p->room_hf / 2000.0f);
    if (hf_gain < 1.0f) {
        float a = 1.0f - hf_gain, b = 2.0f - 2.0f * hf_gain * ar_i3_cos(256.0f * hf_ref / fs);
        float c = sqrtf(fmaxf(0.0f, b * b - 4.0f * a * a));
        rv->prev_pre_gain = (b - c) / (2.0f * a);
        rv->target_pre_gain = 1.0f - rv->prev_pre_gain;
    } else {
        rv->prev_pre_gain = 0;
        rv->target_pre_gain = 1;
    }
    {
        uint32_t rt = (uint32_t)roundf((float)sr * 1000.0f * (p->reflection_delay + p->reverb_delay));
        rv->refl_time = rt < rv->pre.max ? rt : rv->pre.max;
    }
    echo = 0.6f * p->diffusion * 0.01f;
    for (int i = 0; i < 4; i++) {
        uint32_t n;
        float a, b, c, d, e;
        ar_dl3_set(&rv->fdn[i], ar_i3_fdn_min[i] + p->density / 100.0f * (ar_i3_fdn_max[i] - ar_i3_fdn_min[i]));
        n = rv->fdn[i].count + rv->decay1[i].dl.count + rv->decay2[i].dl.count;
        a = (-60.0f * (float)n) / (decay_time * fs);
        b = a / hf_ratio;
        c = ar_i3_cos(64.0f * hf_ref / fs) / ar_i3_sin(64.0f * hf_ref / fs);
        d = ar_i3_pow10((b - a) / 40.0f);
        e = ar_i3_pow10((b + a) / 40.0f) * 0.7071f;
        rv->direct_fdn[i] = e * (d * c + 1.0f) / (c + d);
        rv->cur_fdn[i] = e * (1.0f - d * c) / (c + d);
        rv->cur_out[i] = (c - d) / (c + d);
        rv->decay1[i].rate = echo;
        rv->decay2[i].rate = echo * -0.9f;
    }
    for (int i = 0; i < 20; i++) {
        uint32_t t = (uint32_t)roundf((float)sr * (p->reflection_delay * 1000.0f +
            ar_i3_early_times[i] * 1000.0f * (p->reverb_delay * 0.9998f + 0.02f)));
        rv->early_time[i] = t < rv->pre.max ? t : rv->pre.max;
    }
}

static bool ar_i3dl2_init(I3dl2 *rv) {
    uint32_t sr = ar_i3_rate(&rv->p);
    for (int i = 0; i < 4; i++) {
        if (!ar_dl3_init(&rv->fdn[i], sr, ar_i3_fdn_max[i])) return false;
        if (!ar_dl3_init(&rv->decay1[i].dl, sr, ar_i3_decay_max1[i])) return false;
        if (!ar_dl3_init(&rv->decay2[i].dl, sr, ar_i3_decay_max2[i])) return false;
    }
    if (!ar_dl3_init(&rv->pre, sr, 400.0f)) return false;
    if (!ar_dl3_init(&rv->fc, sr, 5.0f)) return false;
    ar_i3dl2_update(rv);
    rv->ready = 1;
    return true;
}

static void ar_i3dl2_free(I3dl2 *rv) {
    for (int i = 0; i < 4; i++) {
        ar_dl3_free(&rv->fdn[i]);
        ar_dl3_free(&rv->decay1[i].dl);
        ar_dl3_free(&rv->decay2[i].dl);
    }
    ar_dl3_free(&rv->pre);
    ar_dl3_free(&rv->fc);
    rv->ready = 0;
}

static void ar_i3dl2_process(I3dl2 *rv, float *const *in, float *const *out, uint32_t n) {
    static const int8_t te[20] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19};
    static const int8_t oe1[20] = {0}, tf1[1] = {0};
    static const int8_t oe2[20] = {0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1}, tf2[2] = {0, 1};
    static const int8_t oe4[20] = {0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 0, 0, 0, 0, 3, 3, 3};
    static const int8_t tf4[4] = {0, 1, 2, 3};
    static const int8_t oe6[20] = {4, 5, 0, 5, 0, 5, 1, 5, 1, 5, 1, 5, 1, 5, 2, 5, 2, 5, 2, 5};
    static const int8_t te6[40] = {0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10,
        11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 16, 16, 17, 17, 18, 18, 19, 19};
    static const int8_t tf6[6] = {0, 1, 2, 3, -1, 3};
    int ch = rv->p.ch;
    const int8_t *oe, *tel, *tf;
    int ne, nf;

    switch (ch) {
    case 1: oe = oe1; tel = te; tf = tf1; ne = 20; nf = 1; break;
    case 2: oe = oe2; tel = te; tf = tf2; ne = 20; nf = 2; break;
    case 4: oe = oe4; tel = te; tf = tf4; ne = 20; nf = 4; break;
    case 6: oe = oe6; tel = te6; tf = tf6; ne = 40; nf = 6; break;
    default: return;
    }
    for (uint32_t s = 0; s < n; s++) {
        float ov[6] = {0}, cin[6], fo[4], fb[4], val[4];
        float tap = ar_dl3_tap(&rv->pre, rv->refl_time, 1);
        for (int i = 0; i < ne; i++) {
            int k = tel[i];
            ov[oe[k]] += ar_dl3_tap(&rv->pre, rv->early_time[k], 1) * ar_i3_early_gain[k];
        }
        {
            float pre = 0;
            for (int c = 0; c < ch; c++) {
                cin[c] = in[c][s];
                pre += cin[c];
            }
            for (int c = 0; c < ch; c++) ov[c] *= rv->early_refl_gain;
            rv->prev_pre = pre * rv->target_pre_gain + rv->prev_pre * rv->prev_pre_gain;
            ar_dl3_update(&rv->pre, rv->prev_pre);
        }
        for (int i = 0; i < 4; i++) {
            float v = ar_dl3_read(&rv->fdn[i]);
            fo[i] = v * rv->direct_fdn[i] + rv->prev_fb[i];
            rv->prev_fb[i] = v * rv->cur_fdn[i] + fo[i] * rv->cur_out[i];
        }
        fb[0] = fo[2] + fo[1];
        fb[1] = -fo[0] - fo[3];
        fb[2] = fo[0] - fo[3];
        fb[3] = fo[1] - fo[2];
        for (int i = 0; i < 4; i++) {
            val[i] = ar_dd3_update(&rv->decay2[i].dl, rv->decay2[i].rate,
                                   ar_dd3_update(&rv->decay1[i].dl, rv->decay1[i].rate,
                                                 tap * rv->late_gain + fb[i]));
            ar_dl3_update(&rv->fdn[i], val[i]);
        }
        for (int c = 0; c < nf; c++)
            if (tf[c] >= 0) out[c][s] = ov[c] + val[(int)tf[c]] + cin[c] * rv->dry_gain;
        if (ch == 1) out[0][s] += val[1];
        if (ch == 6)
            out[4][s] += ov[4] + ar_dl3_update(&rv->fc, (val[2] - val[3]) * 0.5f) + cin[4] * rv->dry_gain;
    }
}

// ---- DSP: delay (REV4 effect type 3) ------------------------------------------------------------
// Parameters are the reference's DelayInfo::ParameterVersion1 (effect record +0x20): inputs[6],
// outputs[6], channel_count_max +0x0c, channel_count +0x0e, delay_time_max +0x10, delay_time +0x14, then
// Q14 sample_rate, in_gain, feedback_gain, wet_gain, dry_gain, channel_spread, lowpass_amount and state.
// The gains are the same FixedPoint<18,14> values the reverb path reads with ar_q14(); the sample-rate
// field is read exactly like ar_rv_rate() so both a kHz-sized and a Hz-sized value land on 48.
static uint32_t ar_delay_rate(const DelayParam *p) {
    uint32_t sr = (uint32_t)ar_q14(p->sample_rate);
    return sr && sr <= 192u ? sr : 48u;
}

// SetDelayEffectParameter in references/SUYU-GURecomp/src/audio_core/renderer/command/effect/delay.cpp.
static void ar_delay_update(DelayEffect *dy) {
    float spread = ar_q14(dy->p.channel_spread);
    dy->feedback = ar_q14(dy->p.feedback_gain) * 0.97998046875f;
    dy->feedback_same = dy->feedback * (1.0f - spread);
    if (dy->p.ch == 4u || dy->p.ch == 6u) spread *= 0.5f;
    dy->feedback_cross = spread * dy->feedback;
    dy->lowpass_feedback = ar_q14(dy->p.lowpass_amount) * 0.949951171875f;
    dy->lowpass = 1.0f - dy->lowpass_feedback;
}

// InitializeDelayEffect in the same reference.  The reference caps the line at
// 0.064*sample_rate*delay_time_max samples, which never binds in the kHz units this file uses, so the
// declared maximum is the cap here: ar_dl_init() allocates delay_time_max and ar_dl_set() clamps the
// requested delay_time to it, which is the same intent (delay_time is documented as <= delay_time_max).
static bool ar_delay_init(DelayEffect *dy) {
    uint32_t sr = ar_delay_rate(&dy->p);
    uint32_t ms_max = dy->p.delay_time_max > AR_DELAY_MS_MAX ? AR_DELAY_MS_MAX : dy->p.delay_time_max;
    for (uint32_t c = 0; c < 6u; c++) {
        ar_dl_free(&dy->dl[c]);
        if (c >= dy->p.ch) continue;
        if (!ar_dl_init(&dy->dl[c], sr, (float)ms_max)) return false;
        ar_dl_set(&dy->dl[c], (float)fmin((double)dy->p.delay_time, (double)AR_DELAY_MS_MAX));
    }
    memset(dy->lowpass_z, 0, sizeof dy->lowpass_z);
    ar_delay_update(dy);
    dy->ready = 1;
    return true;
}

static void ar_delay_free(DelayEffect *dy) {
    for (int i = 0; i < 6; i++) ar_dl_free(&dy->dl[i]);
    dy->ready = 0;
}

// ApplyDelay in the same reference: one sample at a time, a channel-count feedback matrix over the
// samples read from the lines, a one-pole lowpass in the feedback path, and a dry/wet output mix.
// Matrix rows are the source delay line, columns the target channel, exactly as the reference writes
// matrix[j][channel].
static void ar_delay_process(DelayEffect *dy, float *const *in, float *const *out, uint32_t n) {
    const int ch = dy->p.ch;
    const float in_gain = ar_q14(dy->p.in_gain);
    const float dry = ar_q14(dy->p.dry_gain), wet = ar_q14(dy->p.wet_gain);
    float mtx[6][6];

    if (ch < 1 || ch > 6) return;
    memset(mtx, 0, sizeof mtx);
    switch (ch) {
    case 1:
        mtx[0][0] = dy->feedback;
        break;
    case 2:
        mtx[0][0] = mtx[1][1] = dy->feedback_same;
        mtx[0][1] = mtx[1][0] = dy->feedback_cross;
        break;
    case 4:
        mtx[0][0] = mtx[1][1] = mtx[2][2] = mtx[3][3] = dy->feedback_same;
        mtx[0][1] = mtx[0][2] = mtx[1][0] = mtx[1][3] = dy->feedback_cross;
        mtx[2][0] = mtx[2][3] = mtx[3][1] = mtx[3][2] = dy->feedback_cross;
        break;
    case 6:
        mtx[0][0] = mtx[1][1] = mtx[2][2] = mtx[4][4] = mtx[5][5] = dy->feedback_same;
        mtx[3][3] = ar_q14(dy->p.feedback_gain);  // the reference feeds L back on the raw gain
        mtx[0][2] = mtx[0][4] = mtx[1][2] = mtx[1][5] = dy->feedback_cross;
        mtx[2][0] = mtx[2][1] = mtx[4][0] = mtx[4][5] = dy->feedback_cross;
        mtx[5][1] = mtx[5][4] = dy->feedback_cross;
        break;
    default:
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        float ins[6], dly[6];
        for (int c = 0; c < ch; c++) ins[c] = in[c][i];
        for (int c = 0; c < ch; c++) dly[c] = ar_dl_read(&dy->dl[c]);
        for (int c = 0; c < ch; c++) {
            float acc = 0.0f;
            for (int j = 0; j < ch; j++) acc += dly[j] * mtx[j][c];
            dy->lowpass_z[c] = (ins[c] * in_gain + acc) * dy->lowpass +
                               dy->lowpass_z[c] * dy->lowpass_feedback;
        }
        for (int c = 0; c < ch; c++) ar_dl_write(&dy->dl[c], dy->lowpass_z[c]);
        for (int c = 0; c < ch; c++) out[c][i] = ins[c] * dry + dly[c] * wet;
    }
}

// ---- DSP: aux (the game runs the effect on its CPU) ----------------------------------------------
static bool ar_aux_ring(uint32_t info, uint32_t base, uint32_t count_max, int32_t *smp, uint32_t n,
                        uint32_t off, uint32_t update, int write) {
    uint32_t hdr[2];
    uint32_t pos;
    uint32_t done = 0;

    if (count_max == 0u || info == 0u) return false;
    if (!ar_guest_read(info, 8u, hdr)) return false;
    if (hdr[write] > UINT32_MAX - off) return false;
    pos = off + hdr[write];
    if (pos > count_max) return false;
    while (done < n) {
        uint32_t k = count_max - pos < n - done ? count_max - pos : n - done;
        uint64_t addr = (uint64_t)base + (uint64_t)pos * 4u;
        if (k == 0u) return false;
        if (write) {
            if (!ar_guest_write(addr, k * 4u, smp + done)) return false;
        } else {
            if (!ar_guest_read(addr, k * 4u, smp + done)) return false;
        }
        pos = (pos + k) % count_max;
        done += k;
    }
    if (update != 0u) {
        hdr[write] = (hdr[write] + update) % count_max;
        if (!ar_guest_write((uint64_t)info + (uint64_t)write * 4u, 4u, &hdr[write])) return false;
    }
    return true;
}

static bool ar_aux_process(Renderer *r, Effect *fx, Mix *m, uint32_t n) {
    uint32_t send_info = fx->aux.send + 0x40u, ret_info = fx->aux.ret + 0x40u;
    uint32_t send_base = fx->aux.send + 0x80u, ret_base = fx->aux.ret + 0x80u;
    uint32_t wo = 0;

    if (fx->aux.send == 0u || fx->aux.ret == 0u || n > AR_MAX_SAMPLE_COUNT) return false;
    for (uint32_t c = 0; c < fx->aux.ch && c < 24u; c++, wo += n) {
        int a = fx->aux.in[c], b = fx->aux.out[c];
        float *src, *dst;
        uint32_t update = c + 1u == fx->aux.ch ? wo + n : 0u;
        if (a < 0 || b < 0 || (uint32_t)a >= m->bufs || (uint32_t)b >= m->bufs) return false;
        src = m->buf + (uint32_t)a * n;
        dst = m->buf + (uint32_t)b * n;
        if (!fx->enabled) {
            uint32_t zero[3] = {0, 0, 0};
            if (!ar_guest_write(send_info, 4u, &zero[0]) || !ar_guest_write(send_info + 4u, 4u, &zero[1]) ||
                !ar_guest_write(send_info + 12u, 4u, &zero[2]) ||
                !ar_guest_write(ret_info, 4u, &zero[0]) || !ar_guest_write(ret_info + 4u, 4u, &zero[1]) ||
                !ar_guest_write(ret_info + 12u, 4u, &zero[2]))
                return false;
            if (src != dst) memcpy(dst, src, (size_t)n * sizeof(float));
            continue;
        }
        for (uint32_t i = 0; i < n; i++)
            r->aux_tmp[i] = (int32_t)lrintf(ar_clampf(src[i], -2147483648.0f, 2147483520.0f));
        if (!ar_aux_ring(send_info, send_base, fx->aux.count_max, r->aux_tmp, n, wo, update, 1))
            return false;
        if (!ar_aux_ring(ret_info, ret_base, fx->aux.count_max, r->aux_tmp, n, wo, update, 0))
            return false;
        for (uint32_t i = 0; i < n; i++) dst[i] = (float)r->aux_tmp[i];
    }
    return true;
}

static bool ar_effect_update(Effect *fx, const uint8_t *e) {
    uint8_t type = e[0];

    // Only the type is defined for a type-0 slot, and a disabled slot has no defined mix, order or
    // payload.  Clear the previous routing metadata before reading anything else so neither this
    // update nor ar_apply_effects can consume stale or uninitialised bytes from such a record.
    fx->enabled = 0;
    fx->mix_id = -1;
    fx->order = 0;
    if (fx->type != type) {
        ar_reverb_free(&fx->rv);
        ar_i3dl2_free(&fx->i3);
        ar_delay_free(&fx->de);
        memset(&fx->rv.p, 0, sizeof fx->rv.p);
        memset(&fx->i3.p, 0, sizeof fx->i3.p);
        memset(&fx->de.p, 0, sizeof fx->de.p);
    }
    fx->type = type;
    if (type == 0u) return true;
    if (e[2] == 0u) return true;
    if (type != 1u && type != 2u && type != 3u && type != 4u && type != 5u) {
        // Unknown types are refused by ar_parse_update before mutation.  Never report a successful
        // pass-through if an invariant-breaking call still reaches apply.
        return false;
    }
    memcpy(&fx->mix_id, e + 4u, 4u);
    // An enabled effect on the unused mix sentinel is accepted by ar_validate_effect as unbound;
    // it has no render path, so keep it stopped/disabled instead of reading payload or noting it
    // enabled.
    if (fx->mix_id == -1) return true;
    fx->enabled = 1;
    memcpy(&fx->order, e + 0x18u, 4u);
    if (type == 1u) {
        memcpy(fx->bm.in, e + 0x20u, 24u);
        memcpy(fx->bm.out, e + 0x38u, 24u);
        memcpy(fx->bm.vol, e + 0x50u, 96u);
        memcpy(&fx->bm.n, e + 0xB0u, 4u);
        return true;
    }
    if (type == 2u) {
        uint64_t send, ret;
        memcpy(fx->aux.in, e + 0x20u, 24u);
        memcpy(fx->aux.out, e + 0x38u, 24u);
        memcpy(&fx->aux.ch, e + 0x50u, 4u);
        memcpy(&fx->aux.count_max, e + 0x58u, 4u);
        memcpy(&send, e + 0x60u, 8u);
        memcpy(&ret, e + 0x70u, 8u);
        fx->aux.send = (uint32_t)send;
        fx->aux.ret = (uint32_t)ret;
        return true;
    }
    if (type == 3u) {
        const uint8_t *d = e + 0x20u;
        if (e[1] || !fx->de.ready) {
            memcpy(fx->de.raw, d, sizeof fx->de.raw);
            memcpy(&fx->de.p, d, sizeof fx->de.p);
            return ar_delay_init(&fx->de);
        }
        if (memcmp(fx->de.raw, d, sizeof fx->de.raw) != 0) {
            memcpy(fx->de.raw, d, sizeof fx->de.raw);
            memcpy(&fx->de.p, d, sizeof fx->de.p);
            ar_delay_update(&fx->de);
        }
        return true;
    }
    {
        const uint8_t *d = e + 0x20u;
        if (type == 5u) {
            if (e[1] || !fx->i3.ready) {
                memcpy(fx->i3.raw, d, sizeof fx->i3.raw);
                memcpy(&fx->i3.p, d, sizeof fx->i3.p);
                return ar_i3dl2_init(&fx->i3);
            }
            if (memcmp(fx->i3.raw, d, sizeof fx->i3.raw) != 0) {
                memcpy(fx->i3.raw, d, sizeof fx->i3.raw);
                memcpy(&fx->i3.p, d, sizeof fx->i3.p);
                ar_i3dl2_update(&fx->i3);
            }
            return true;
        }
        if (e[1] || !fx->rv.ready) {
            memcpy(fx->rv.raw, d, sizeof fx->rv.raw);
            memcpy(&fx->rv.p, d, sizeof fx->rv.p);
            return ar_reverb_init(&fx->rv);
        }
        if (memcmp(fx->rv.raw, d, 0x40u) != 0) {
            memcpy(fx->rv.raw, d, sizeof fx->rv.raw);
            memcpy(&fx->rv.p, d, sizeof fx->rv.p);
            ar_reverb_update(&fx->rv);
        }
        return true;
    }
}

static bool ar_apply_effects(Renderer *r, int32_t mix_id, Mix *m) {
    uint32_t n = r->sample_count;
    for (uint32_t order = 0; order < r->effects; order++) {
        for (uint32_t i = 0; i < r->effects; i++) {
            Effect *fx = &r->fx[i];
            if (fx->mix_id != mix_id || fx->order != order) continue;
            if (fx->type == 1u) {
                if (!fx->enabled) continue;
                for (uint32_t k = 0; k < fx->bm.n; k++) {
                    int a = fx->bm.in[k], b = fx->bm.out[k];
                    float *src, *dst, g;
                    if (a < 0 || b < 0 || (uint32_t)a >= m->bufs || (uint32_t)b >= m->bufs ||
                        fx->bm.vol[k] == 0.0f)
                        continue;
                    src = m->buf + (uint32_t)a * n;
                    dst = m->buf + (uint32_t)b * n;
                    g = fx->bm.vol[k];
                    for (uint32_t s = 0; s < n; s++) dst[s] += src[s] * g;
                }
                continue;
            }
            if (fx->type == 2u) {
                if (fx->aux.send == 0u || fx->aux.ret == 0u) continue;
                if (!ar_aux_process(r, fx, m, n)) return false;
                continue;
            }
            if (fx->type == 3u) {
                float *in[6], *out[6];
                int ch = fx->de.p.ch > 6 ? 6 : (int)fx->de.p.ch;
                bool ok = true;
                if (!fx->de.ready) continue;
                for (int c = 0; c < ch; c++) {
                    if (fx->de.p.input[c] >= m->bufs || fx->de.p.output[c] >= m->bufs) ok = false;
                    in[c] = m->buf + ((uint32_t)fx->de.p.input[c] % AR_MIXBUF_MAX) * n;
                    out[c] = m->buf + ((uint32_t)fx->de.p.output[c] % AR_MIXBUF_MAX) * n;
                }
                if (!ok) return false;
                if (fx->enabled) ar_delay_process(&fx->de, in, out, n);
                else
                    for (int c = 0; c < ch; c++)
                        if (in[c] != out[c]) memcpy(out[c], in[c], (size_t)n * sizeof(float));
                continue;
            }
            if (fx->type != 4u && fx->type != 5u) continue;
            if ((fx->type == 4u && !fx->rv.ready) || (fx->type == 5u && !fx->i3.ready)) continue;
            {
                const uint8_t *pin = fx->type == 4u ? fx->rv.p.input : fx->i3.p.input;
                const uint8_t *pout = fx->type == 4u ? fx->rv.p.output : fx->i3.p.output;
                int ch = fx->type == 4u ? fx->rv.p.ch : fx->i3.p.ch;
                float *in[6], *out[6];
                bool ok = true;
                for (int c = 0; c < ch; c++) {
                    if (pin[c] >= m->bufs || pout[c] >= m->bufs) ok = false;
                    in[c] = m->buf + ((uint32_t)pin[c] % AR_MIXBUF_MAX) * n;
                    out[c] = m->buf + ((uint32_t)pout[c] % AR_MIXBUF_MAX) * n;
                }
                if (!ok) return false;
                if (fx->enabled && fx->type == 5u) ar_i3dl2_process(&fx->i3, in, out, n);
                else if (fx->enabled) ar_reverb_process(&fx->rv, in, out, n);
                else
                    for (int c = 0; c < ch; c++)
                        if (in[c] != out[c]) memcpy(out[c], in[c], (size_t)n * sizeof(float));
            }
        }
    }
    return true;
}

// ---- DSP: frame render --------------------------------------------------------------------------
// The last stage before the FIFO and the AudioOut blocks built from it, so this is where the reference
// applies its device volume: sink_stream.cpp:35 multiplies the finished samples by device_volume and
// clamps them into s16 at :66-70.  gain is the active IAudioDevice volume (1.0f until Set arrives).
static void ar_to_stereo(const float *sink, float *out, uint32_t n, float gain) {
    for (uint32_t i = 0; i < n; i++, sink += 6) {
        float c = 0.707f * sink[2] + 0.251f * sink[3];
        out[i * 2u] = ar_clampf((sink[0] + c + 0.707f * sink[4]) * gain, -1.0f, 1.0f);
        out[i * 2u + 1u] = ar_clampf((sink[1] + c + 0.707f * sink[5]) * gain, -1.0f, 1.0f);
    }
}

static bool ar_render_frame_locked(Renderer *r) {
    uint32_t n = r->sample_count;
    int16_t *tmp = r->tmp;
    float *smp = r->smp;

    for (uint32_t m = 0; m < r->nmix; m++)
        if (r->mix[m].buf != NULL) memset(r->mix[m].buf, 0, sizeof(float) * AR_MIXBUF_MAX * n);

    for (uint32_t vi = 0; vi < r->voices; vi++) {
        Voice *v = &r->voice[vi];
        int nch, play;
        Mix *dst;
        float ratio;
        if (!v->in_use) continue;
        play = ar_voice_prepare(r, v);
        if (play < 0) return false;
        if (!play || v->wb_count == 0u || v->drop) continue;
        dst = ar_find_mix(r, v->mix_id);
        ratio = (float)v->rate / (float)r->sample_rate * v->pitch;
        if (!(ratio > 0.0f) || ratio > 8.0f || !isfinite(ratio)) return false;
        nch = v->chans > 6u ? 6 : (int)v->chans;
        for (int c = 0; c < nch; c++) {
            uint32_t rid = v->chan_ids[c];
            ChanState *cs;
            ChanRes *cr;
            int need, got, routed;
            float pos;
            if (rid >= r->voices) return false;
            cs = &r->chst[rid];
            cr = &r->chres[rid];
            need = (int)(cs->fraction + ratio * (float)n);
            if (need < 0 || (uint32_t)need > r->tmp_cap - AR_HIST || (uint32_t)need > r->smp_cap)
                return false;
            memcpy(tmp, cs->hist, sizeof cs->hist);
            got = ar_decode_voice(r, v, c, cs, tmp + AR_HIST, need);
            if (got < 0) return false;
            if (got < need) memset(tmp + AR_HIST + got, 0, (size_t)(need - got) * sizeof(int16_t));
            routed = dst != NULL;
            pos = cs->fraction;
            for (uint32_t i = 0; i < n; i++, pos += ratio) {
                int k = (int)pos;
                float f = pos - (float)k;
                float y0, y1, y2, y3;
                if (k + 3 > need + (int)AR_HIST - 1) k = need + (int)AR_HIST - 4;
                if (k < 0) k = 0;
                y0 = tmp[k];
                y1 = tmp[k + 1];
                y2 = tmp[k + 2];
                y3 = tmp[k + 3];
                if (ratio == 1.0f && f == 0.0f) {
                    smp[i] = y1;
                    continue;
                }
                {
                    float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
                    float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
                    smp[i] = ((c3 * f + c2) * f + c1) * f + y1;
                }
            }
            for (int fi = 0; fi < 2; fi++) {
                float *st, *k;
                if (!v->bq_on[fi]) continue;
                st = cs->bq[fi];
                k = v->bq[fi];
                if (v->bq_reset[fi]) st[0] = st[1] = 0;
                for (uint32_t i = 0; i < n; i++) {
                    float in = smp[i], o = in * k[0] + st[0];
                    st[0] = in * k[1] + o * k[3] + st[1];
                    st[1] = in * k[2] + o * k[4];
                    smp[i] = o;
                }
            }
            cs->fraction = cs->fraction + ratio * (float)n - (float)need;
            if (cs->fraction < 0.0f || cs->fraction >= 1.0f) cs->fraction = 0;
            memcpy(cs->hist, tmp + need, sizeof cs->hist);
            if (dst == NULL && v->splitter_id != 0xFFFFFFFFu) {
                for (uint32_t k = (uint32_t)c;; k += (uint32_t)nch) {
                    SplitDest *sd = ar_split_dest(r, v->splitter_id, k);
                    Mix *t;
                    if (sd == NULL) {
                        if (r->spl == NULL || v->splitter_id >= r->splitters ||
                            k >= r->spl[v->splitter_id].ndest)
                            break;
                        continue;
                    }
                    t = ar_find_mix(r, sd->mix);
                    if (t != NULL) {
                        ar_mix_into(t, n, smp, sd->prev, sd->vol, v->prev_volume, v->volume);
                        routed = 1;
                    }
                }
                (void)routed;
                continue;
            }
            if (dst == NULL) continue;
            for (uint32_t b = 0; b < dst->bufs && b < AR_MIXBUF_MAX; b++) {
                float g0 = v->prev_volume * cr->prev[b], g1 = v->volume * cr->mix[b];
                float *o;
                float dg;
                if (g0 == 0.0f && g1 == 0.0f) continue;
                o = dst->buf + b * n;
                dg = (g1 - g0) / (float)n;
                for (uint32_t i = 0; i < n; i++) o[i] += smp[i] * (g0 + dg * (float)i);
            }
        }
        for (int c = 0; c < nch; c++) {
            uint32_t rid = v->chan_ids[c];
            ChanRes *cr;
            if (rid >= r->voices) return false;
            cr = &r->chres[rid];
            memcpy(cr->prev, cr->mix, sizeof cr->prev);
        }
        v->bq_reset[0] = v->bq_reset[1] = 0;
        v->prev_volume = v->volume;
    }
    for (uint32_t d = 0; d < r->splitter_dests; d++)
        memcpy(r->sdest[d].prev, r->sdest[d].vol, sizeof r->sdest[d].prev);

    for (uint32_t m = 1; m < r->nmix; m++) {
        Mix *s = &r->mix[m];
        int depth = 0;
        int32_t cur;
        if (!s->used) {
            r->mix_depth[m] = 0;
            continue;
        }
        cur = (int32_t)m;
        for (;;) {
            Mix *x;
            if (depth >= (int)r->nmix) return false;
            x = ar_find_mix(r, cur);
            if (x == NULL) break;
            if (x == &r->mix[0]) break;
            cur = x->dest;
            depth++;
            if (cur < 0) break;
        }
        r->mix_depth[m] = depth;
    }
    for (int d = (int)r->nmix - 1; d >= 1; d--) {
        for (uint32_t m = 1; m < r->nmix; m++) {
            Mix *s = &r->mix[m];
            Mix *t;
            if (!s->used || r->mix_depth[m] != d) continue;
            if (!ar_apply_effects(r, (int32_t)m, s)) return false;
            t = ar_find_mix(r, s->dest);
            if (t == NULL && s->dest_splitter != 0xFFFFFFFFu) {
                for (uint32_t i = 0; i < s->bufs; i++)
                    for (uint32_t k = i;; k += s->bufs) {
                        SplitDest *sd;
                        Mix *tt;
                        if (r->spl == NULL || s->dest_splitter >= r->splitters ||
                            k >= r->spl[s->dest_splitter].ndest)
                            break;
                        sd = ar_split_dest(r, s->dest_splitter, k);
                        tt = sd != NULL ? ar_find_mix(r, sd->mix) : NULL;
                        if (tt != NULL && tt != s)
                            ar_mix_into(tt, n, s->buf + i * n, sd->vol, sd->vol, s->volume, s->volume);
                    }
                continue;
            }
            if (t == NULL || t == s) continue;
            for (uint32_t i = 0; i < s->bufs; i++)
                for (uint32_t j = 0; j < t->bufs; j++) {
                    float g = s->volume * s->vol[i * AR_MIXBUF_MAX + j];
                    float *src, *o;
                    if (g == 0.0f) continue;
                    src = s->buf + i * n;
                    o = t->buf + j * n;
                    for (uint32_t k = 0; k < n; k++) o[k] += src[k] * g;
                }
        }
    }
    {
        Mix *f = ar_find_mix(r, 0);
        if (f != NULL && !ar_apply_effects(r, 0, f)) return false;
        for (uint32_t i = 0; i < n; i++) {
            float *ch = r->sink + i * 6u;
            memset(ch, 0, 6u * sizeof(float));
            if (f != NULL && r->sink_used)
                for (uint32_t c = 0; c < r->sink_inputs && c < 6u; c++)
                    if (r->sink_input[c] < f->bufs)
                        ch[c] = f->buf[(uint32_t)r->sink_input[c] * n + i] * f->volume / 32768.0f;
        }
    }
    ar_to_stereo(r->sink, r->dev, n, ar_device_volume_get());
    return true;
}

// ---- threads ------------------------------------------------------------------------------------
static void ar_signal(Renderer *r) {
    KEvent *ev = r->event;
    if (ev == NULL) return;
    pthread_mutex_lock(&g_klock);
    kernel_signal(ev);
    pthread_mutex_unlock(&g_klock);
}

static void ar_fail_locked(Renderer *r, uint32_t result, const char *what) {
    r->failed = true;
    r->fail_result = result;
    r->state = 1;
    r->flush_out = true;
    pthread_cond_broadcast(&r->cond);
    LOG("[audren] renderer failure (%s): result 0x%08x\n", what, result);
}

static uint32_t ar_fifo_free(const Renderer *r) {
    return r->fifo_cap_frames - r->fifo_frames;
}

static void ar_fifo_push_locked(Renderer *r, const float *stereo, uint32_t frames) {
    uint32_t tail = (r->fifo_head + r->fifo_frames) % r->fifo_cap_frames;
    for (uint32_t i = 0; i < frames; i++) {
        float l = ar_clampf(stereo[i * 2u], -1.0f, 1.0f);
        float rr = ar_clampf(stereo[i * 2u + 1u], -1.0f, 1.0f);
        r->fifo[(tail + i) % r->fifo_cap_frames * 2u] = (int16_t)lrintf(l * 32767.0f);
        r->fifo[(tail + i) % r->fifo_cap_frames * 2u + 1u] = (int16_t)lrintf(rr * 32767.0f);
    }
    r->fifo_frames += frames;
}

static void *ar_render_thread(void *arg) {
    Renderer *r = arg;
    uint64_t period_us = (uint64_t)r->sample_count * 1000000ull / (uint64_t)r->sample_rate;
    uint64_t next = sceKernelGetProcessTimeWide();
    if (period_us == 0u) period_us = 1u;
    uint32_t generation = 0;

    for (;;) {
        bool ok;

        pthread_mutex_lock(&r->lock);
        if (r->exit || r->failed) {
            pthread_mutex_unlock(&r->lock);
            break;
        }
        if (generation != r->pace_generation) {
            generation = r->pace_generation;
            next = sceKernelGetProcessTimeWide();
        }
        while (!r->exit && !r->failed && r->state == 0 && ar_fifo_free(r) < r->sample_count)
            pthread_cond_wait(&r->cond, &r->lock);
        if (r->exit || r->failed) {
            pthread_mutex_unlock(&r->lock);
            break;
        }
        // MHGURecomp renderer_tick signals the system event even before Start.
        // The original audio worker waits on it after RequestUpdate. Keep the
        // service clock running while stopped, without consuming any voices.
        ok = true;
        if (r->state == 0) {
            r->rendering = true;
            ok = ar_render_frame_locked(r);
            if (ok) {
                ar_fifo_push_locked(r, r->dev, r->sample_count);
                r->elapsed_frames++;
            } else {
                ar_fail_locked(r, R_INVALID_ADDRESS, "render frame");
            }
            r->rendering = false;
            pthread_cond_broadcast(&r->cond);
        }
        pthread_mutex_unlock(&r->lock);

        if (!ok) {
            ar_signal(r);
            break;
        }
        ar_signal(r);

        next += period_us;
        {
            uint64_t now = sceKernelGetProcessTimeWide();
            if (now > next + period_us) next = now;
            while (now < next) {
                uint64_t us = next - now;
                if (us > 1000u) us = 1000u;
                (void)sceKernelDelayThread((SceUInt)us);
                now = sceKernelGetProcessTimeWide();
            }
        }
    }
    pthread_mutex_lock(&r->lock);
    r->rendering = false;
    pthread_cond_broadcast(&r->cond);
    pthread_mutex_unlock(&r->lock);
    return NULL;
}

static void *ar_output_thread(void *arg) {
    Renderer *r = arg;

    for (;;) {
        uint32_t frames = 0;
        bool stop_flush = false;
        int rc;

        pthread_mutex_lock(&r->lock);
        for (;;) {
            if (r->exit) break;
            if (r->failed) break;
            if (r->flush_out) {
                stop_flush = true;
                break;
            }
            if (r->fifo_frames >= AR_OUT_BLOCK) {
                if (!r->out_primed) {
                    if (r->fifo_frames >= AR_OUT_BLOCK * 2u) r->out_primed = true;
                    else {
                        pthread_cond_wait(&r->cond, &r->lock);
                        continue;
                    }
                }
                stop_flush = false;
                break;
            }
            pthread_cond_wait(&r->cond, &r->lock);
        }
        if (r->exit || r->failed) {
            pthread_mutex_unlock(&r->lock);
            break;
        }
        if (stop_flush) {
            frames = r->fifo_frames < AR_OUT_BLOCK ? r->fifo_frames : AR_OUT_BLOCK;
            if (frames == 0u) {
                r->flush_out = false;
                pthread_cond_broadcast(&r->cond);
                pthread_mutex_unlock(&r->lock);
                continue;
            }
            memset(r->bounce, 0, sizeof r->bounce);
            for (uint32_t i = 0; i < frames; i++) {
                uint32_t at = (r->fifo_head + i) % r->fifo_cap_frames;
                r->bounce[i * 2u] = r->fifo[at * 2u];
                r->bounce[i * 2u + 1u] = r->fifo[at * 2u + 1u];
            }
            r->fifo_head = (r->fifo_head + frames) % r->fifo_cap_frames;
            r->fifo_frames -= frames;
            pthread_cond_broadcast(&r->cond);
        } else {
            frames = AR_OUT_BLOCK;
            for (uint32_t i = 0; i < frames; i++) {
                uint32_t at = (r->fifo_head + i) % r->fifo_cap_frames;
                r->bounce[i * 2u] = r->fifo[at * 2u];
                r->bounce[i * 2u + 1u] = r->fifo[at * 2u + 1u];
            }
            r->fifo_head = (r->fifo_head + frames) % r->fifo_cap_frames;
            r->fifo_frames -= frames;
            pthread_cond_broadcast(&r->cond);
        }
        pthread_mutex_unlock(&r->lock);

        rc = sceAudioOutOutput(r->port, r->bounce);
        if (rc < 0) {
            pthread_mutex_lock(&r->lock);
            r->native_error = rc;
            ar_fail_locked(r, R_INVALID_STATE, "sceAudioOutOutput");
            pthread_mutex_unlock(&r->lock);
            ar_signal(r);
            break;
        }
        pthread_mutex_lock(&r->lock);
        r->port_submitted = true;
        if (stop_flush && r->fifo_frames == 0u) r->flush_out = false;
        pthread_cond_broadcast(&r->cond);
        pthread_mutex_unlock(&r->lock);
    }
    pthread_mutex_lock(&r->lock);
    pthread_cond_broadcast(&r->cond);
    pthread_mutex_unlock(&r->lock);
    return NULL;
}

// ---- close / independent pending owners ---------------------------------------------------------
static bool ar_close_attempt(Renderer *r) {
    if (r == NULL) return true;

    if (r->lock_init && !r->lock_destroyed) {
        pthread_mutex_lock(&r->lock);
        r->exit = true;
        if (r->cond_init && !r->cond_destroyed) pthread_cond_broadcast(&r->cond);
        pthread_mutex_unlock(&r->lock);
    } else {
        r->exit = true;
    }

    if (r->render_thread_created && !r->render_joined) {
        int rc = pthread_join(r->render_thread, NULL);
        if (rc != 0) {
            LOG("[audren] close: render thread join failed (%d); context retained\n", rc);
            return false;
        }
        r->render_joined = true;
    }
    if (r->output_thread_created && !r->output_joined) {
        int rc = pthread_join(r->output_thread, NULL);
        if (rc != 0) {
            LOG("[audren] close: output thread join failed (%d); context retained\n", rc);
            return false;
        }
        r->output_joined = true;
    }

    if (r->port_open) {
        if (r->port_submitted) {
            int rc = sceAudioOutOutput(r->port, NULL);
            if (rc < 0) {
                LOG("[audren] close: final drain failed rc=%d; port retained\n", rc);
                return false;
            }
        }
        {
            int rc = sceAudioOutReleasePort(r->port);
            if (rc != 0) {
                LOG("[audren] close: sceAudioOutReleasePort(%d) failed rc=%d; port retained\n",
                    r->port, rc);
                return false;
            }
        }
        r->port_open = false;
    }

    if (r->event != NULL) {
        uint32_t rr = kernel_release_native_event(&r->event);
        if (rr != R_OK_ || r->event != NULL) {
            LOG("[audren] close: native event release failed (0x%08x); event retained\n", rr);
            return false;
        }
    }

    if (r->cond_init && !r->cond_destroyed) {
        int rc = pthread_cond_destroy(&r->cond);
        if (rc != 0) {
            LOG("[audren] close: cond destroy failed (%d); context retained\n", rc);
            return false;
        }
        r->cond_destroyed = true;
    }
    if (r->req_lock_init && !r->req_lock_destroyed) {
        int rc = pthread_mutex_destroy(&r->req_lock);
        if (rc != 0) {
            LOG("[audren] close: request mutex destroy failed (%d); context retained\n", rc);
            return false;
        }
        r->req_lock_destroyed = true;
    }
    if (r->lock_init && !r->lock_destroyed) {
        int rc = pthread_mutex_destroy(&r->lock);
        if (rc != 0) {
            LOG("[audren] close: mutex destroy failed (%d); context retained\n", rc);
            return false;
        }
        r->lock_destroyed = true;
    }

    if (r->voice != NULL) free(r->voice);
    if (r->chres != NULL) free(r->chres);
    if (r->chst != NULL) free(r->chst);
    if (r->mix != NULL) {
        for (uint32_t i = 0; i < r->nmix; i++) free(r->mix[i].buf);
        free(r->mix);
    }
    if (r->fx != NULL) {
        for (uint32_t i = 0; i < r->effects; i++) {
            ar_reverb_free(&r->fx[i].rv);
            ar_i3dl2_free(&r->fx[i].i3);
            ar_delay_free(&r->fx[i].de);
        }
        free(r->fx);
    }
    if (r->spl_dest_pool != NULL) free(r->spl_dest_pool);
    if (r->spl != NULL) free(r->spl);
    if (r->sdest != NULL) free(r->sdest);
    if (r->mix_depth != NULL) free(r->mix_depth);
    if (r->tmp != NULL) free(r->tmp);
    if (r->smp != NULL) free(r->smp);
    if (r->sink != NULL) free(r->sink);
    if (r->dev != NULL) free(r->dev);
    if (r->raw != NULL) free(r->raw);
    if (r->aux_tmp != NULL) free(r->aux_tmp);
    if (r->in_copy != NULL) free(r->in_copy);
    if (r->out_copy != NULL) free(r->out_copy);
    if (r->fifo != NULL) free(r->fifo);
    free(r);
    return true;
}

static void ar_retire(Renderer *r) {
    bool closed;
    if (r == NULL) return;

    pthread_mutex_lock(&g_ar_close_lock);
    closed = ar_close_attempt(r);
    if (!closed) {
        r->pending_next = g_ar_pending;
        g_ar_pending = r;
    }
    pthread_mutex_unlock(&g_ar_close_lock);
}

static void ar_retry_pending(void) {
    Renderer **link = &g_ar_pending;
    pthread_mutex_lock(&g_ar_close_lock);
    while (*link != NULL) {
        Renderer *r = *link;
        if (ar_close_attempt(r)) {
            *link = r->pending_next;
            r->pending_next = NULL;
        } else {
            link = &r->pending_next;
        }
    }
    pthread_mutex_unlock(&g_ar_close_lock);
}

static void ar_io_close(Service *s) {
    Renderer *r = s->state;
    s->state = NULL;
    ar_retire(r);
}

// ---- update parsing / validation ----------------------------------------------------------------
typedef struct {
    const uint8_t *behavior;
    const uint8_t *pools;
    const uint8_t *chans;
    const uint8_t *voices;
    const uint8_t *effects;
    const uint8_t *splitters;
    const uint8_t *mixes;
    const uint8_t *sinks;
    const uint8_t *perf;
    uint32_t npools;
    uint32_t nsinks;
    uint32_t perf_bytes;
    uint32_t splitter_bytes;
    uint32_t total;
} UpdateView;

static bool ar_validate_wave(const uint8_t *w, bool *is_new) {
    uint64_t addr, size, ctx;
    uint32_t start, end, loop_start, loop_end;
    memcpy(&addr, w, 8u);
    memcpy(&size, w + 8u, 8u);
    memcpy(&start, w + 16u, 4u);
    memcpy(&end, w + 20u, 4u);
    memcpy(&loop_start, w + 48u, 4u);
    memcpy(&loop_end, w + 52u, 4u);
    memcpy(&ctx, w + 32u, 8u);
    *is_new = w[26] == 0u;
    if (!*is_new) return true;
    if (addr > UINT32_MAX || size > AR_MAX_WAVE_BYTES) return false;
    if ((uint64_t)addr + size > MHGU_AOT_GUEST_LIMIT) return false;
    if (start > end || end > 0x7fffffffu) return false;
    if (loop_start != 0u || loop_end != 0u) {
        if (loop_start > loop_end || loop_end > end) return false;
    }
    if (ctx > UINT32_MAX) return false;
    if (ctx != 0u) {
        int16_t c[3];
        if (!ar_guest_read(ctx, 6u, c)) return false;
    }
    return true;
}

// REV4 writes INT32_MAX for an unbound direct mix, including a voice
// routed through a splitter. Decode it identically on validation and use.
static int32_t ar_mix_id(const uint8_t *field) {
    uint32_t raw;
    memcpy(&raw, field, sizeof raw);
    return raw == AR_MIX_DEST_NONE ? -1 : (int32_t)raw;
}

static bool ar_validate_voice(const Renderer *r, const uint8_t *p) {
    uint32_t id, rate, wb_count, chans;
    int32_t mix_id;
    uint32_t splitter_id;
    float pitch, volume;

    // An inactive slot carries only the flag byte (SDK writer: p[9]=0); its id and the rest of the
    // record are undefined on the first frame.  Check the flag before touching any other field.
    if (p[9] > 1u) return false;
    if (p[9] == 0u) return true;
    memcpy(&id, p, 4u);
    if (id >= r->voices) return false;
    if (p[8] > 1u || p[10] > 3u) return false;
    if (p[11] != 2u && p[11] != 3u && p[11] != 6u) return false;
    memcpy(&rate, p + 12u, 4u);
    memcpy(&chans, p + 24u, 4u);
    memcpy(&pitch, p + 28u, 4u);
    memcpy(&volume, p + 32u, 4u);
    memcpy(&wb_count, p + 60u, 4u);
    mix_id = ar_mix_id(p + 88u);
    memcpy(&splitter_id, p + 92u, 4u);
    if (rate == 0u || rate > 192000u) return false;
    if (chans == 0u || chans > 6u) return false;
    if (!(pitch > 0.0f) || !isfinite(pitch)) return false;
    if ((float)rate / 48000.0f * pitch > 8.0f) return false;
    if (!isfinite(volume)) return false;
    if (wb_count > AR_WB_COUNT) return false;
    if (mix_id != -1 && (mix_id < 0 || (uint32_t)mix_id >= r->nmix)) return false;
    if (splitter_id != 0xFFFFFFFFu && splitter_id >= r->splitters) return false;
    if (p[345] > AR_WB_COUNT) return false;
    for (uint32_t c = 0; c < chans; c++) {
        uint32_t cid;
        memcpy(&cid, p + 320u + c * 4u, 4u);
        if (cid >= r->voices) return false;
    }
    {
        uint64_t ds;
        memcpy(&ds, p + 72u, 8u);
        if (ds > UINT32_MAX) return false;
        if (p[11] == 6u && ds != 0u) {
            int16_t coefs[19];
            if (!ar_guest_read(ds, 38u, coefs)) return false;
        }
    }
    for (uint32_t i = 0; i < AR_WB_COUNT; i++) {
        bool is_new;
        if (!ar_validate_wave(p + 96u + i * 0x38u, &is_new)) return false;
    }
    return true;
}

// The SDK writes the mix array positionally: record i describes slot i, and only a live record carries an
// id (AddMix 25a419c stores the slot index).  An unused slot has just +0xc cleared (25a3fbc), so its id,
// volume, matrix and destination are undefined and must not be read.
static int32_t ar_mix_dest(const uint8_t *m) {
    return ar_mix_id(m + 0x924u);
}

static bool ar_validate_mix(const Renderer *r, const uint8_t *m, uint32_t slot) {
    uint32_t bufs;
    int32_t id, dest;
    uint32_t dest_splitter;

    if (m[0xcu] > 1u) return false;
    if (m[0xcu] == 0u) return true;  // inactive: only the flag byte is defined
    memcpy(&id, m + 0x10u, 4u);
    if (id < 0 || (uint32_t)id != slot) return false;
    {
        float vol;
        memcpy(&vol, m, 4u);
        if (!isfinite(vol)) return false;
    }
    memcpy(&bufs, m + 8u, 4u);
    if (bufs == 0u || bufs > AR_MIXBUF_MAX) return false;
    dest = ar_mix_dest(m);
    memcpy(&dest_splitter, m + 0x928u, 4u);
    if (dest != -1 && (dest < 0 || (uint32_t)dest >= r->nmix)) return false;
    if (dest_splitter != 0xFFFFFFFFu && dest_splitter >= r->splitters) return false;
    return true;
}

// The mixer reads a matrix cell only for a live direct link: source buffer < source bufs and destination
// buffer < the destination's bufs, with the SDK's row stride 24.  An unbound destination or an inactive
// destination slot never reaches that loop, so its row/columns may stay undefined; the SDK writes neither
// the padding lanes nor an unused slot's matrix.
static bool ar_validate_mix_matrix(const Renderer *r, const uint8_t *mixes, uint32_t slot) {
    const uint8_t *src = mixes + slot * 0x930u, *dst;
    int32_t dest;
    uint32_t sbufs, dbufs;

    if (src[0xcu] == 0u) return true;
    dest = ar_mix_dest(src);
    if (dest < 0 || (uint32_t)dest >= r->nmix) return true;
    dst = mixes + (uint32_t)dest * 0x930u;
    if (dst[0xcu] == 0u) return true;
    memcpy(&sbufs, src + 8u, 4u);
    memcpy(&dbufs, dst + 8u, 4u);
    for (uint32_t i = 0; i < sbufs; i++)
        for (uint32_t j = 0; j < dbufs; j++) {
            float f;
            memcpy(&f, src + 0x24u + (i * AR_MIXBUF_MAX + j) * 4u, 4u);
            if (!isfinite(f)) return false;
        }
    return true;
}

static bool ar_validate_sink(const Renderer *r, const uint8_t *s) {
    uint32_t n;
    (void)r;
    if (s[0] > 1u) return false;
    if (s[0] == 0u) return true;
    memcpy(&n, s + 0x120u, 4u);
    if (n > 6u) return false;
    for (uint32_t i = 0; i < n; i++)
        if (s[0x124u + i] >= AR_MIXBUF_MAX) return false;
    return true;
}

// ar_parse_update runs with r->req_lock held, so this bitmap is serialized with every update and is
// touched only before ar_apply_update.  Log once per unsupported type instead of once per frame.
static void ar_warn_unsupported_effect_locked(Renderer *r, uint8_t type) {
    uint32_t bit = 1u << (type & 31u);
    if ((r->effect_warned & bit) != 0u) return;
    r->effect_warned |= bit;
    LOG("[audren] effect type %u is not implemented; update refused\n", (unsigned)type);
}

static uint32_t ar_validate_effect(Renderer *r, const uint8_t *e) {
    uint8_t type = e[0];
    int32_t mix_id;
    uint32_t order;

    // An inactive type-0 slot has no defined payload: do not read e[2] or any other field.  A disabled
    // nonzero slot may carry uninitialised type-specific bytes, so it has no active contract either.
    if (type == 0u) return 0u;
    if (e[2] == 0u) return 0u;
    if (type != 1u && type != 2u && type != 3u && type != 4u && type != 5u) {
        // Unknown effect types have no reference DSP here.  Refuse before mutation and log once per
        // type, never report a successful pass-through.
        ar_warn_unsupported_effect_locked(r, type);
        return R_INVALID_ENUM;
    }
    memcpy(&mix_id, e + 4u, 4u);
    if (mix_id != -1 && (mix_id < 0 || (uint32_t)mix_id >= r->nmix)) return R_INVALID_ENUM;
    if (mix_id == -1) {
        // ar_apply_effects dispatches only real mix ids; an enabled effect bound to the empty sentinel
        // has no render path, so its payload is not validated as an active renderable.
        return 0u;
    }
    memcpy(&order, e + 0x18u, 4u);
    if (order >= r->effects) return R_INVALID_ENUM;
    if (type == 1u) {
        uint32_t n;
        memcpy(&n, e + 0xB0u, 4u);
        if (n > 24u) return R_INVALID_ENUM;
        for (uint32_t i = 0; i < n; i++) {
            float f;
            int a = (int)(int8_t)e[0x20u + i], b = (int)(int8_t)e[0x38u + i];
            memcpy(&f, e + 0x50u + i * 4u, 4u);
            if (a < 0 || b < 0 || a >= (int)AR_MIXBUF_MAX || b >= (int)AR_MIXBUF_MAX)
                return R_INVALID_ENUM;
            if (!isfinite(f)) return R_INVALID_ENUM;
        }
        return 0u;
    }
    if (type == 2u) {
        uint32_t ch, count_max;
        uint64_t send, ret;
        memcpy(&ch, e + 0x50u, 4u);
        memcpy(&count_max, e + 0x58u, 4u);
        memcpy(&send, e + 0x60u, 8u);
        memcpy(&ret, e + 0x70u, 8u);
        if (ch > 24u || count_max == 0u) return R_INVALID_ENUM;
        if (send > UINT32_MAX || ret > UINT32_MAX) return R_INVALID_ENUM;
        if (send == 0u || ret == 0u) return R_INVALID_ENUM;
        {
            uint32_t hdr[2];
            if (send > MHGU_AOT_GUEST_LIMIT - 0x80u || ret > MHGU_AOT_GUEST_LIMIT - 0x80u)
                return R_INVALID_ENUM;
            if ((uint64_t)count_max * 4u > MHGU_AOT_GUEST_LIMIT - send - 0x80u ||
                (uint64_t)count_max * 4u > MHGU_AOT_GUEST_LIMIT - ret - 0x80u)
                return R_INVALID_ENUM;
            if (!ar_guest_read(send + 0x40u, 8u, hdr) || !ar_guest_read(ret + 0x40u, 8u, hdr))
                return R_INVALID_ENUM;
            if (count_max < ch * r->sample_count) return R_INVALID_ENUM;
            for (uint32_t c = 0; c < ch; c++) {
                int a = (int)(int8_t)e[0x20u + c], b = (int)(int8_t)e[0x38u + c];
                if (a < 0 || b < 0 || a >= (int)AR_MIXBUF_MAX || b >= (int)AR_MIXBUF_MAX)
                    return R_INVALID_ENUM;
            }
        }
        return 0u;
    }
    if (type == 3u) {
        // The reference checks IsChannelCountValid on both channel fields before it touches anything
        // (references/SUYU-GURecomp/src/audio_core/renderer/effect/delay.cpp:20-40), and its buffer
        // indices are mix-buffer offsets like the reverb effect's.  delay_time_max drives the delay-line
        // allocation, so both times stay inside AR_DELAY_MS_MAX; delay_time > delay_time_max is not a
        // rejection because the reference clamps it during initialization instead.
        const uint8_t *d = e + 0x20u;
        uint16_t ch_max, ch;
        uint32_t dt_max, dt;
        memcpy(&ch_max, d + 12u, 2u);
        memcpy(&ch, d + 14u, 2u);
        memcpy(&dt_max, d + 0x10u, 4u);
        memcpy(&dt, d + 0x14u, 4u);
        if ((ch_max != 1u && ch_max != 2u && ch_max != 4u && ch_max != 6u) ||
            (ch != 1u && ch != 2u && ch != 4u && ch != 6u) || ch > ch_max)
            return R_INVALID_ENUM;
        for (uint32_t c = 0; c < ch; c++)
            if (d[c] >= AR_MIXBUF_MAX || d[6u + c] >= AR_MIXBUF_MAX) return R_INVALID_ENUM;
        if (dt_max > AR_DELAY_MS_MAX || dt > AR_DELAY_MS_MAX) return R_INVALID_ENUM;
        return 0u;
    }
    {
        const uint8_t *d = e + 0x20u;
        uint16_t ch_max, ch;
        memcpy(&ch_max, d + 12u, 2u);
        memcpy(&ch, d + 14u, 2u);
        if ((ch_max != 1u && ch_max != 2u && ch_max != 4u && ch_max != 6u) ||
            (ch != 1u && ch != 2u && ch != 4u && ch != 6u) || ch > ch_max)
            return R_INVALID_ENUM;
        for (uint32_t c = 0; c < ch; c++)
            if (d[c] >= AR_MIXBUF_MAX || d[6u + c] >= AR_MIXBUF_MAX) return R_INVALID_ENUM;
        return 0u;
    }
}

// Voice channel resources: the SDK writer (f_25a73c4) writes only +0x64 for an inactive entry, so its
// id is not read.  Every active entry must have a boolean flag and a unique in-range channel id before
// ar_apply_update clears and rewrites the live table.
static bool ar_validate_channels(const Renderer *r, const UpdateView *v) {
    uint8_t seen[(AR_MAX_VOICES + 7u) / 8u];
    memset(seen, 0, sizeof seen);
    for (uint32_t i = 0; i < r->voices; i++) {
        const uint8_t *c = v->chans + i * 0x70u;
        uint8_t active = c[0x64u];
        uint32_t id;
        if (active > 1u) return false;
        if (active == 0u) continue;
        memcpy(&id, c, 4u);
        if (id >= r->voices) return false;
        if ((seen[id >> 3] & (uint8_t)(1u << (id & 7u))) != 0u) return false;
        seen[id >> 3] |= (uint8_t)(1u << (id & 7u));
    }
    return true;
}

// Splitter input is incremental and 16-byte aligned as the SDK writes it (f_25a5d4c): SNDH counts the
// whole splitter slots and the dirty destinations actually written, not the number of records.  A dirty
// record is emitted as SNDI followed by `n` destination ids; only records present are applied, so a
// frame that dirties a few nodes keeps every other node's routing.  The SDK returns align16(0x20+
// records) and a zero size when its writer is disabled, so the tail may be any exact roundup below 16
// bytes and a zero section is legal.  Destination ids are signed with -1 as the empty sentinel.
static uint32_t ar_validate_splitters(const Renderer *r, const uint8_t *s, uint32_t size) {
    uint32_t off, ninfo, ndata, stride;
    uint8_t seen_info[(AR_MAX_SPLITTERS + 7u) / 8u];
    uint8_t seen_data[(AR_MAX_SPLITTER_DESTS + 7u) / 8u];

    if (r->splitters == 0u) return size == 0u ? 0u : R_INVALID_ENUM;
    if (size == 0u) return 0u;  // the SDK writer is disabled for this frame
    if (size < 0x20u) return R_INVALID_ENUM;
    if (memcmp(s, "SNDH", 4u) != 0) return R_INVALID_ENUM;
    memcpy(&ninfo, s + 4u, 4u);
    memcpy(&ndata, s + 8u, 4u);
    if (ninfo > r->splitters || ndata > r->splitter_dests) return R_INVALID_ENUM;
    stride = r->splitter_dests / r->splitters;
    memset(seen_info, 0, sizeof seen_info);
    memset(seen_data, 0, sizeof seen_data);
    off = 0x20u;
    // ninfo is an upper bound (all configured slots), not a record count: stop at the first non-SNDI
    // magic, which is either the first SNDD record or the padding.  Iterating ninfo records blindly
    // rejected every partially dirty frame.
    for (uint32_t i = 0; i < ninfo; i++) {
        uint32_t id, n, need;
        if (off + 16u > size) break;
        if (memcmp(s + off, "SNDI", 4u) != 0) break;
        memcpy(&id, s + off + 4u, 4u);
        memcpy(&n, s + off + 12u, 4u);
        if (id >= r->splitters || n > stride || n > r->splitter_dests) return R_INVALID_ENUM;
        if ((seen_info[id >> 3] & (uint8_t)(1u << (id & 7u))) != 0u) return R_INVALID_ENUM;
        seen_info[id >> 3] |= (uint8_t)(1u << (id & 7u));
        need = 16u + n * 4u + 12u;
        if (need > size - off) return R_INVALID_ENUM;
        for (uint32_t k = 0; k < n; k++) {
            int32_t d;
            memcpy(&d, s + off + 16u + k * 4u, 4u);
            if (d != -1 && (d < 0 || (uint32_t)d >= r->splitter_dests)) return R_INVALID_ENUM;
        }
        off += need;
    }
    for (uint32_t i = 0; i < ndata; i++) {
        uint32_t id;
        if (off + 0x70u > size) return R_INVALID_ENUM;
        if (memcmp(s + off, "SNDD", 4u) != 0) return R_INVALID_ENUM;
        memcpy(&id, s + off + 4u, 4u);
        if (id >= r->splitter_dests) return R_INVALID_ENUM;
        if ((seen_data[id >> 3] & (uint8_t)(1u << (id & 7u))) != 0u) return R_INVALID_ENUM;
        seen_data[id >> 3] |= (uint8_t)(1u << (id & 7u));
        if (s[off + 0x6cu] > 1u) return R_INVALID_ENUM;
        {
            int32_t mix = ar_mix_id(s + off + 0x68u);
            if (mix != -1 && (mix < 0 || (uint32_t)mix >= r->nmix)) return R_INVALID_ENUM;
            for (uint32_t k = 0; k < AR_MIXBUF_MAX; k++) {
                float f;
                memcpy(&f, s + off + 8u + k * 4u, 4u);
                if (!isfinite(f)) return R_INVALID_ENUM;
            }
        }
        off += 0x70u;
    }
    // Only the exact align16 roundup the SDK emits is padding; a larger or smaller tail is malformed.
    if (off > size || ((off + 15u) & ~15u) != size) return R_INVALID_ENUM;
    return 0u;
}

// A pool record is nn::audio::MemoryPoolInfo::InParameter: +0x00 u64 guest address, +0x08 u64 size,
// +0x10 u32 state, and nothing past +0x13 - the SDK client writes exactly 0x14 bytes per record
// (MemoryPoolInfo::Prepare 0x1a3c48, then returns the 0x20 stride), so +0x14..0x1f is undefined and
// is never read here.  The section carries no mapping this HLE has to resolve: the SDK's attach is
// nn::audio::dsp::MapUserPointer (sdk 0x1c698c), whose whole body is `mov r0, r2` - it hands the CPU
// address back - so MemoryPoolInfo::Translate (0x1be9c8) and AddressInfo::GetReference (0x1bf328)
// are the identity, and every pool-attached buffer (wave data, ADPCM loop context: both reach the
// server through PoolMapper::TryAttachBuffer) is read through ar_guest_read at its own address.
// What the record does have to satisfy is the service's own precondition (PoolMapper::Update
// 0x1bf0cc): the state stays inside MemoryPoolInfo::State, and only RequestAttach (4) /
// RequestDetach (2) make the service look at the range at all, where a zero or non-4KiB-aligned
// {address,size} is a real error.  The range must also lie inside the guest span, because that is
// the only memory this HLE can reach at all.  The title's own pool is allocated with a 0x1000
// alignment and a page-rounded size (main 0xdf87d8/0xdf879c, registered at 0xdf8814), so these
// checks cannot refuse a frame the original service accepted.
static uint32_t ar_validate_pools(const UpdateView *v) {
    for (uint32_t i = 0; i < v->npools; i++) {
        const uint8_t *p = v->pools + i * 0x20u;
        uint64_t addr, size;
        uint32_t st;
        memcpy(&addr, p, 8u);
        memcpy(&size, p + 8u, 8u);
        memcpy(&st, p + 0x10u, 4u);
        if (st > AR_POOL_STATE_MAX) return R_INVALID_ENUM;
        if (st != 4u && st != 2u) continue;  // any other state inspects nothing but the state
        if (addr == 0u || size == 0u) return R_INVALID_ADDRESS;
        if (((addr | size) & (AR_POOL_PAGE - 1u)) != 0u) return R_INVALID_ADDRESS;
        if (addr > UINT32_MAX || size > MHGU_AOT_GUEST_LIMIT) return R_INVALID_ADDRESS;
        if (addr + size > MHGU_AOT_GUEST_LIMIT) return R_INVALID_ADDRESS;
    }
    return 0u;
}

static uint32_t ar_parse_update(Renderer *r, const uint8_t *in, uint32_t in_size, UpdateView *v,
                                uint32_t *out_total) {
    uint32_t h[16];
    uint32_t pools_bytes, chans_bytes, voices_bytes, effects_bytes, mixes_bytes, sinks_bytes;
    uint32_t perf_bytes, splitter_bytes, total;

    memset(v, 0, sizeof *v);
    if (in == NULL || in_size < 0x40u || in_size > AR_MAX_UPDATE_BYTES) return R_INVALID_ADDRESS;
    memcpy(h, in, sizeof h);
    if (h[1] != 0x10u) return R_INVALID_ENUM;
    if ((h[2] % 0x20u) != 0u) return R_INVALID_ENUM;
    if ((h[3] % 0x170u) != 0u || (h[4] % 0x70u) != 0u) return R_INVALID_ENUM;
    if ((h[5] % 0xC0u) != 0u || (h[6] % 0x930u) != 0u) return R_INVALID_ENUM;
    if ((h[7] % 0x140u) != 0u) return R_INVALID_ENUM;
    // The SDK's PerformanceManager always contributes exactly one 0x10 frame (25a4634/25a467c); the
    // supported p7=0 tuple has no other size, and the reply must advertise this same 0x10 at +0x20.
    if (h[8] != 0x10u) return R_INVALID_ENUM;
    if (h[10] != 0u || h[11] != 0u || h[12] != 0u || h[13] != 0u || h[14] != 0u) return R_INVALID_ENUM;
    pools_bytes = h[2];
    chans_bytes = h[4];
    voices_bytes = h[3];
    effects_bytes = h[5];
    mixes_bytes = h[6];
    sinks_bytes = h[7];
    perf_bytes = h[8];
    splitter_bytes = h[9];
    total = h[15];
    // The SDK checks only total > caller capacity and then hands the service the real total
    // (f_25ab660: 0x25ab834/0x25ab848); it does not require the buffer capacity to equal the total.
    if (total < 0x40u || total > in_size) return R_INVALID_ENUM;
    if ((uint64_t)r->effects + 4u * (uint64_t)r->voices > AR_MAX_UPDATE_BYTES / 0x20u)
        return R_INVALID_ENUM;
    if ((uint64_t)pools_bytes > ((uint64_t)r->effects + 4u * (uint64_t)r->voices) * 0x20u)
        return R_INVALID_ENUM;
    if (voices_bytes != r->voices * 0x170u) return R_INVALID_ENUM;
    if (chans_bytes != r->voices * 0x70u) return R_INVALID_ENUM;
    if (effects_bytes != r->effects * 0xC0u) return R_INVALID_ENUM;
    if (mixes_bytes != r->nmix * 0x930u) return R_INVALID_ENUM;
    if (sinks_bytes != r->sinks * 0x140u) return R_INVALID_ENUM;
    if ((uint64_t)0x40u + h[1] + h[2] + h[4] + h[3] + h[5] + h[9] + h[6] + h[7] + h[8] !=
        (uint64_t)total)
        return R_INVALID_ENUM;

    v->behavior = in + 0x40u;
    v->pools = v->behavior + h[1];
    v->chans = v->pools + h[2];
    v->voices = v->chans + h[4];
    v->effects = v->voices + h[3];
    v->splitters = v->effects + h[5];
    v->mixes = v->splitters + h[9];
    v->sinks = v->mixes + h[6];
    v->perf = v->sinks + h[7];
    v->npools = pools_bytes / 0x20u;
    v->nsinks = sinks_bytes / 0x140u;
    v->perf_bytes = perf_bytes;
    v->splitter_bytes = splitter_bytes;
    v->total = total;

    if (v->nsinks != r->sinks) return R_INVALID_ENUM;
    {
        uint32_t sr = ar_validate_splitters(r, v->splitters, splitter_bytes);
        if (sr != 0u) return sr;
    }
    {
        uint32_t pr = ar_validate_pools(v);
        if (pr != 0u) return pr;
    }
    if (!ar_validate_channels(r, v)) return R_INVALID_ENUM;
    {
        uint8_t seen[(AR_MAX_VOICES + 7u) / 8u];
        memset(seen, 0, sizeof seen);
        for (uint32_t i = 0; i < r->voices; i++) {
            const uint8_t *p = v->voices + i * 0x170u;
            uint32_t id;
            if (!ar_validate_voice(r, p)) return R_INVALID_ENUM;
            if (p[9] == 0u) continue;  // inactive: its id was not read and is outside the namespace
            memcpy(&id, p, 4u);
            if ((seen[id >> 3] & (uint8_t)(1u << (id & 7u))) != 0u) return R_INVALID_ENUM;
            seen[id >> 3] |= (uint8_t)(1u << (id & 7u));
        }
    }
    for (uint32_t i = 0; i < r->effects; i++) {
        uint32_t er = ar_validate_effect(r, v->effects + i * 0xC0u);
        if (er != 0u) return er;
    }
    for (uint32_t i = 0; i < r->nmix; i++)
        if (!ar_validate_mix(r, v->mixes + i * 0x930u, i)) return R_INVALID_ENUM;
    for (uint32_t i = 0; i < r->nmix; i++)
        if (!ar_validate_mix_matrix(r, v->mixes, i)) return R_INVALID_ENUM;
    for (uint32_t i = 0; i < v->nsinks; i++)
        if (!ar_validate_sink(r, v->sinks + i * 0x140u)) return R_INVALID_ENUM;

    // Mix destination cycles would make the depth loop unbounded; refuse them before changing state.
    // Only live direct links participate: an inactive record or an unbound/sentinel destination ends the
    // walk, and an inactive record's undefined destination field is never read.
    {
        uint8_t seen[AR_MAX_SUBMIXES + 1u];
        for (uint32_t m = 1; m < r->nmix; m++) {
            int32_t cur;
            uint32_t steps = 0;
            memset(seen, 0, sizeof seen);
            if (v->mixes[m * 0x930u + 0xcu] == 0u) continue;
            cur = (int32_t)m;
            while (cur != 0) {
                int32_t dest;
                if (seen[cur]) return R_INVALID_ENUM;
                seen[cur] = 1;
                dest = ar_mix_dest(v->mixes + (uint32_t)cur * 0x930u);
                if (dest < 0 || (uint32_t)dest >= r->nmix) break;
                if (v->mixes[(uint32_t)dest * 0x930u + 0xcu] == 0u) break;
                cur = dest;
                if (++steps > r->nmix) return R_INVALID_ENUM;
            }
        }
    }
    *out_total = 0x40u + v->npools * 0x10u + r->voices * 0x10u + r->effects * 0x10u +
                 r->sinks * 0x20u + 0x10u + 0xB0u;
    if (*out_total > AR_MAX_UPDATE_BYTES) return R_OUT_OF_RESOURCE;
    return 0u;
}

static bool ar_update_voice(Renderer *r, Voice *v, const uint8_t *p) {
    uint8_t is_new = p[8];
    memcpy(&v->rate, p + 12u, 4u);
    memcpy(&v->pitch, p + 28u, 4u);
    memcpy(&v->volume, p + 32u, 4u);
    v->fmt = p[11];
    memcpy(&v->wb_count, p + 60u, 4u);
    memcpy(&v->ds_addr, p + 72u, 8u);
    v->mix_id = ar_mix_id(p + 88u);
    memcpy(&v->splitter_id, p + 92u, 4u);
    memcpy(v->chan_ids, p + 320u, 24u);
    v->flush += p[345];
    memcpy(&v->behaviour, p + 348u, 2u);
    v->drop = p[344] != 0u ? 0u : v->drop;
    {
        uint32_t ch;
        memcpy(&ch, p + 24u, 4u);
        v->chans = (uint8_t)ch;
    }
    if (is_new) {
        memset(v, 0, sizeof *v);
        v->play_state = 1;
        v->mix_id = -1;
        v->splitter_id = 0xFFFFFFFFu;
        for (uint32_t i = 0; i < AR_WB_COUNT; i++) v->wb[i].sent = 1;
        v->is_new = 1;
        memcpy(&v->rate, p + 12u, 4u);
        memcpy(&v->pitch, p + 28u, 4u);
        memcpy(&v->volume, p + 32u, 4u);
        v->fmt = p[11];
        memcpy(&v->wb_count, p + 60u, 4u);
        memcpy(&v->ds_addr, p + 72u, 8u);
        v->mix_id = ar_mix_id(p + 88u);
        memcpy(&v->splitter_id, p + 92u, 4u);
        memcpy(v->chan_ids, p + 320u, 24u);
        v->flush = p[345];
        memcpy(&v->behaviour, p + 348u, 2u);
        {
            uint32_t ch;
            memcpy(&ch, p + 24u, 4u);
            v->chans = (uint8_t)ch;
        }
    }
    v->in_use = 1;
    {
        uint8_t ps = p[10];
        if (ps == 0u) v->play_state = 0;
        else if (ps == 1u) {
            if (v->play_state != 1u) v->play_state = 2;
        } else if (ps == 2u) {
            v->play_state = 3;
        }
    }
    for (int f = 0; f < 2; f++) {
        const uint8_t *b = p + 36u + f * 12u;
        if (b[0] != 0u && !v->bq_on[f]) v->bq_reset[f] = 1;
        v->bq_on[f] = b[0];
        {
            int16_t c[5];
            memcpy(c, b + 2u, 10u);
            for (int k = 0; k < 5; k++) v->bq[f][k] = (float)c[k] / 16384.0f;
        }
    }
    if (v->fmt == 6u && v->ds_addr != 0u) {
        if (!ar_guest_read(v->ds_addr, 38u, v->coefs)) return false;
        v->coefs_valid = true;
    } else {
        v->coefs_valid = false;
    }
    if (is_new) {
        for (uint32_t c = 0; c < v->chans && c < 6u; c++) {
            uint32_t rid = v->chan_ids[c];
            if (rid >= r->voices) return false;
            memset(r->chst[rid].valid, 0, AR_WB_COUNT);
        }
    }
    for (uint32_t i = 0; i < AR_WB_COUNT; i++) {
        const uint8_t *w = p + 96u + i * 0x38u;
        WaveBuf *wb = &v->wb[i];
        uint32_t rid = v->chan_ids[0];
        if (rid >= r->voices) return false;
        if (!r->chst[rid].valid[i] && wb->sent != 0u) wb->addr = 0;
        if (w[26] != 0u) continue;
        memcpy(&wb->addr, w, 8u);
        memcpy(&wb->size, w + 8u, 8u);
        memcpy(&wb->start, w + 16u, 4u);
        memcpy(&wb->end, w + 20u, 4u);
        wb->loop = w[24];
        wb->eos = w[25];
        memcpy(&wb->loop_count, w + 28u, 4u);
        memcpy(&wb->ctx, w + 32u, 8u);
        memcpy(&wb->loop_start, w + 48u, 4u);
        memcpy(&wb->loop_end, w + 52u, 4u);
        wb->loop_count = -1;
        wb->loop_start = wb->loop_end = 0;
        wb->sent = 0;
    }
    return true;
}

static void ar_update_mix(Renderer *r, const uint8_t *p, uint32_t slot) {
    Mix *m = &r->mix[slot];

    if (p[0xcu] == 0u) {
        // Positional clear: an unused record's id is undefined, so index by slot and only drop the live
        // flag; never apply its fields to another mix (in particular never overwrite final mix 0).
        m->used = 0;
        return;
    }
    m->used = 1;
    memcpy(&m->volume, p, 4u);
    memcpy(&m->bufs, p + 8u, 4u);
    m->dest = ar_mix_dest(p);
    memcpy(&m->dest_splitter, p + 0x928u, 4u);
    memcpy(m->vol, p + 0x24u, sizeof m->vol);
}

static void ar_apply_splitters(Renderer *r, const UpdateView *v) {
    uint32_t off = 0x20u, ninfo, ndata, size = v->splitter_bytes;
    if (r->splitters == 0u || v->splitters == NULL || size == 0u) return;
    memcpy(&ninfo, v->splitters + 4u, 4u);
    memcpy(&ndata, v->splitters + 8u, 4u);
    // Never clear another node or destination: the update is incremental, and applying only the
    // records that are present preserves the routing of every slot this frame did not dirty.
    for (uint32_t i = 0; i < ninfo; i++) {
        uint32_t id, n, need;
        if (off + 16u > size || memcmp(v->splitters + off, "SNDI", 4u) != 0) break;
        memcpy(&id, v->splitters + off + 4u, 4u);
        memcpy(&n, v->splitters + off + 12u, 4u);
        if (id >= r->splitters || n > r->spl_dest_stride) return;
        need = 16u + n * 4u + 12u;
        if (need > size - off) return;
        r->spl[id].ndest = n;
        for (uint32_t k = 0; k < n; k++)
            memcpy(&r->spl[id].dest[k], v->splitters + off + 16u + k * 4u, 4u);
        off += need;
    }
    for (uint32_t i = 0; i < ndata; i++) {
        uint32_t id;
        SplitDest *d;
        if (off + 0x70u > size || memcmp(v->splitters + off, "SNDD", 4u) != 0) return;
        memcpy(&id, v->splitters + off + 4u, 4u);
        if (id >= r->splitter_dests) return;
        d = &r->sdest[id];
        if (!d->in_use) {
            // A destination that becomes live starts at its new volume; fading from calloc zero would
            // make the first frame of every fresh route silent.
            memcpy(d->prev, v->splitters + off + 8u, sizeof d->prev);
        }
        memcpy(d->vol, v->splitters + off + 8u, sizeof d->vol);
        d->mix = ar_mix_id(v->splitters + off + 0x68u);
        d->in_use = v->splitters[off + 8u + 96u + 4u];
        off += 0x70u;
    }
}

static bool ar_apply_update(Renderer *r, const UpdateView *v, uint8_t *out, uint32_t out_total) {
    uint32_t pools_base = 0x40u;
    uint32_t voices_base = pools_base + v->npools * 0x10u;
    uint32_t effects_base = voices_base + r->voices * 0x10u;
    uint32_t sinks_base = effects_base + r->effects * 0x10u;
    uint32_t perf_base = sinks_base + r->sinks * 0x20u;
    uint32_t err_base = perf_base + 0x10u;
    uint32_t total = err_base + 0xB0u;

    if (total != out_total) return false;
    memset(out, 0, out_total);
    memcpy(out, v->behavior - 0x40u, 4u);  // REV4 UpdateDataHeader revision

    // Memory pool attach/detach acknowledgements: PoolMapper::Update answers RequestAttach (4) with
    // Attached (5) and RequestDetach (2) with Detached (3) and leaves OutStatus untouched for every
    // other state (sdk 0x1bf1dc/0x1bf238 write 5/3 at [OutStatus]; the client state machine in
    // MemoryPoolInfo::Store 0x1a3c70 only advances on exactly those pairs).
    for (uint32_t i = 0; i < v->npools; i++) {
        uint32_t st;
        memcpy(&st, v->pools + i * 0x20u + 0x10u, 4u);
        st = st == 4u ? 5u : st == 2u ? 3u : st;
        memcpy(out + pools_base + i * 0x10u, &st, 4u);
    }
    // voice channel resources: the SDK writes only +0x64 for an inactive entry (f_25a73c4), so the id
    // is undefined there.  Clear every used flag first, then apply only entries whose flag is set; a
    // cleared slot must not erase an active id 0 that appears later in the same section.
    for (uint32_t i = 0; i < r->voices; i++) r->chres[i].used = 0;
    for (uint32_t i = 0; i < r->voices; i++) {
        const uint8_t *c = v->chans + i * 0x70u;
        uint32_t id;
        if (c[0x64u] == 0u) continue;
        memcpy(&id, c, 4u);
        if (id >= r->voices) return false;
        r->chres[id].used = c[0x64u];
        memcpy(r->chres[id].mix, c + 4u, sizeof r->chres[id].mix);
    }
    // voices: same rule, p[9]=0 means the rest of the record is undefined; only a real active entry
    // may name an id.
    for (uint32_t i = 0; i < r->voices; i++) r->voice[i].in_use = 0;
    for (uint32_t i = 0; i < r->voices; i++) {
        const uint8_t *p = v->voices + i * 0x170u;
        uint32_t id;
        if (p[9] == 0u) continue;
        memcpy(&id, p, 4u);
        if (id >= r->voices) return false;
        if (!ar_update_voice(r, &r->voice[id], p)) return false;
    }
    // effects
    for (uint32_t i = 0; i < r->effects; i++) {
        if (!ar_effect_update(&r->fx[i], v->effects + i * 0xC0u)) return false;
        // Ack only the state actually applied: type-0, disabled and unbound effects are not
        // renderable, so they keep the established disabled (4) status instead of an enabled one.
        out[effects_base + i * 0x10u] = r->fx[i].enabled ? 3u : 4u;
    }
    // splitters / mixes / sinks
    ar_apply_splitters(r, v);
    for (uint32_t i = 0; i < r->nmix; i++) ar_update_mix(r, v->mixes + i * 0x930u, i);
    r->sink_used = 0;
    r->sink_inputs = 0;
    memset(r->sink_input, 0, sizeof r->sink_input);
    for (uint32_t i = 0; i < r->sinks; i++) {
        const uint8_t *s = v->sinks + i * 0x140u;
        if (s[0] == 1u) {
            uint32_t n;
            r->sink_used = s[1];
            memcpy(&n, s + 0x120u, 4u);
            r->sink_inputs = n > 6u ? 6u : n;
            memcpy(r->sink_input, s + 0x124u, 6u);
        }
    }

    // voice status (indexed by voice id; output size is the configured voice count)
    for (uint32_t i = 0; i < r->voices; i++) {
        Voice *vv = &r->voice[i];
        uint8_t *st = out + voices_base + i * 0x10u;
        uint32_t rid;
        ChanState *cs;
        if (!vv->in_use || vv->is_new) continue;
        rid = vv->chan_ids[0];
        if (rid >= r->voices) return false;
        cs = &r->chst[rid];
        memcpy(st, &cs->played, 8u);
        memcpy(st + 8u, &cs->consumed, 4u);
        st[12] = vv->drop;
    }

    {
        uint32_t pools_out = v->npools * 0x10u;
        uint32_t voices_out = r->voices * 0x10u;
        uint32_t effects_out = r->effects * 0x10u;
        uint32_t sinks_out = r->sinks * 0x20u;
        uint32_t perf_out = 0x10u;
        uint32_t err_out = 0xB0u;
        uint32_t perf_written = 0u;
        memcpy(out + 8u, &pools_out, 4u);
        memcpy(out + 0xcu, &voices_out, 4u);
        memcpy(out + 0x14u, &effects_out, 4u);
        memcpy(out + 0x1cu, &sinks_out, 4u);
        memcpy(out + 0x20u, &perf_out, 4u);
        // No raw performance record is emitted for the supported p7=0 build; the one 0x10 input frame is
        // never echoed as fabricated data.  A present nonzero out[1] is refused in ar_request_update.
        memcpy(out + perf_base, &perf_written, 4u);
        memcpy(out + 4u, &err_out, 4u);
        memcpy(out + 0x3cu, &total, 4u);
    }
    return true;
}

// ---- IAudioRenderer ---------------------------------------------------------------
static uint32_t ar_renderer_start(Renderer *r) {
    uint32_t result = R_OK_;
    pthread_mutex_lock(&r->lock);
    if (r->failed || r->exit || !r->render_thread_created || !r->port_open) {
        result = R_INVALID_STATE;
    } else if (r->state == 0u) {
        // Already started: Start is idempotent and must not wait for the audio FIFO to drain; that wait
        // is only needed to finish a Stop flush before resuming.
    } else {
        while (!r->failed && !r->exit && (r->fifo_frames != 0u || r->flush_out))
            pthread_cond_wait(&r->cond, &r->lock);
        if (r->failed || r->exit) {
            result = R_INVALID_STATE;
        } else {
            r->state = 0;
            r->out_primed = false;
            r->pace_generation++;
            pthread_cond_broadcast(&r->cond);
        }
    }
    pthread_mutex_unlock(&r->lock);
    return result;
}

static uint32_t ar_renderer_stop(Renderer *r) {
    uint32_t result = R_OK_;
    pthread_mutex_lock(&r->lock);
    if (r->failed || r->exit) {
        result = R_INVALID_STATE;
    } else {
        bool was_running = r->state != 1u;
        r->state = 1;
        // A frame already in flight may still touch renderer state, so wait for it in every Stop.
        // The flush itself is started once; a duplicate Stop neither restarts it nor waits for the
        // output thread to drain the FIFO (that wait belongs to Start/Close).
        while (r->rendering && !r->failed && !r->exit) pthread_cond_wait(&r->cond, &r->lock);
        if (r->failed || r->exit) {
            result = R_INVALID_STATE;
        } else if (was_running) {
            r->flush_out = true;
            r->out_primed = false;
            pthread_cond_broadcast(&r->cond);
        }
    }
    pthread_mutex_unlock(&r->lock);
    return result;
}

static uint32_t ar_request_update(Renderer *r, IpcReq *req) {
    IpcBuf *in = in_buf(req, 0);
    IpcBuf *out = out_buf(req, 0);
    IpcBuf *perf = out_buf(req, 1);
    UpdateView view;
    uint32_t out_total = 0, sr;

    if (!ar_span(in) || !ar_span(out)) return R_INVALID_ADDRESS;
    if (in->size < 0x40u) return R_INVALID_ADDRESS;

    pthread_mutex_lock(&r->req_lock);
    pthread_mutex_lock(&r->lock);
    if (r->failed || r->exit) {
        pthread_mutex_unlock(&r->lock);
        pthread_mutex_unlock(&r->req_lock);
        return R_INVALID_STATE;
    }
    pthread_mutex_unlock(&r->lock);
    // The SDK RequestUpdate/RequestUpdateAuto templates take two OutBuffers in fixed order (25af7b8 /
    // 25af758: Out/Out/In), out[0] the status reply and out[1] the raw performance buffer.  This
    // supported p7=0 build has no performance frame buffer, so an absent/empty out[1] is the expected
    // shape; a nonzero one is refused before any state change and logged once, never filled with fake
    // performance data.
    if (perf != NULL && perf->size != 0u) {
        if (!r->perf_warned) {
            r->perf_warned = true;
            LOG("[audren] RequestUpdate: nonzero performance out buffer (%u bytes) is unsupported\n",
                (unsigned)perf->size);
        }
        pthread_mutex_unlock(&r->req_lock);
        return R_INVALID_ENUM;
    }
    if (!ar_reserve(&r->in_copy, &r->in_cap, (uint32_t)in->size)) {
        pthread_mutex_unlock(&r->req_lock);
        return R_OUT_OF_RESOURCE;
    }
    if (!ar_guest_read(in->addr, (uint32_t)in->size, r->in_copy)) {
        pthread_mutex_unlock(&r->req_lock);
        return R_INVALID_ADDRESS;
    }
    sr = ar_parse_update(r, r->in_copy, (uint32_t)in->size, &view, &out_total);
    if (sr != 0u) {
        pthread_mutex_unlock(&r->req_lock);
        return sr;
    }
    if (out->size != out_total) {
        // The SDK requires the output header sum to equal the caller's output size exactly
        // (f_25ab660: 0x25ab990/0x25ab998); a short or oversized reply must fail, never succeed
        // with a truncated write.
        pthread_mutex_unlock(&r->req_lock);
        return R_INVALID_ADDRESS;
    }
    if (!ar_reserve(&r->out_copy, &r->out_cap, out_total)) {
        pthread_mutex_unlock(&r->req_lock);
        return R_OUT_OF_RESOURCE;
    }

    pthread_mutex_lock(&r->lock);
    if (r->failed || r->exit) {
        pthread_mutex_unlock(&r->lock);
        pthread_mutex_unlock(&r->req_lock);
        return R_INVALID_STATE;
    }
    if (!ar_apply_update(r, &view, r->out_copy, out_total)) {
        ar_fail_locked(r, R_INVALID_ENUM, "update state");
        pthread_mutex_unlock(&r->lock);
        pthread_mutex_unlock(&r->req_lock);
        ar_signal(r);
        return R_INVALID_ENUM;
    }
    pthread_mutex_unlock(&r->lock);

    if (!ar_guest_write(out->addr, out_total, r->out_copy)) {
        pthread_mutex_lock(&r->lock);
        ar_fail_locked(r, R_INVALID_ADDRESS, "update output");
        pthread_mutex_unlock(&r->lock);
        pthread_mutex_unlock(&r->req_lock);
        ar_signal(r);
        return R_INVALID_ADDRESS;
    }
    pthread_mutex_unlock(&r->req_lock);
    return R_OK_;
}

static void ar_renderer_io(Service *s, IpcReq *req, IpcResp *resp) {
    Renderer *r = s->state;

    if (r == NULL) {
        resp->result = R_INVALID_STATE;
        resp_size(resp, 4);
        return;
    }
    switch (req->cmd) {
    case 0:  // GetSampleRate
        OUT(uint32_t, 0) = r->sample_rate;
        resp_size(resp, 4);
        break;
    case 1:  // GetSampleCount
        OUT(uint32_t, 0) = r->sample_count;
        resp_size(resp, 4);
        break;
    case 2:  // GetMixBufferCount
        OUT(uint32_t, 0) = r->mix_buffers;
        resp_size(resp, 4);
        break;
    case 3:  // GetState
        pthread_mutex_lock(&r->lock);
        OUT(uint32_t, 0) = r->state;
        pthread_mutex_unlock(&r->lock);
        resp_size(resp, 4);
        break;
    case 4:  // RequestUpdate
    case 10:  // RequestUpdateAuto
        resp->result = ar_request_update(r, req);
        if (resp->result != R_OK_) {
            LOG("[audren] RequestUpdate cmd %u failed 0x%08x\n", (unsigned)req->cmd,
                (unsigned)resp->result);
            resp_size(resp, 4);
        }
        break;
    case 5:  // Start
        resp->result = ar_renderer_start(r);
        LOG("[audren] Start result 0x%08x\n", (unsigned)resp->result);
        if (resp->result != R_OK_) resp_size(resp, 4);
        break;
    case 6:  // Stop
        resp->result = ar_renderer_stop(r);
        if (resp->result != R_OK_) resp_size(resp, 4);
        break;
    case 7:  // QuerySystemEvent
        if (!ipc_return_native_event(resp, r->event)) {
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
        }
        break;
    case 8:  // SetRenderingTimeLimit
        if (req->data_size < 4u) {
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
        } else {
            uint32_t v;
            memcpy(&v, req->data, 4u);
            pthread_mutex_lock(&r->lock);
            r->time_limit = v;
            pthread_mutex_unlock(&r->lock);
        }
        break;
    case 9:  // GetRenderingTimeLimit
        pthread_mutex_lock(&r->lock);
        OUT(uint32_t, 0) = r->time_limit;
        pthread_mutex_unlock(&r->lock);
        resp_size(resp, 4);
        break;
    default:
        LOG("[audren] IAudioRenderer cmd %u is unsupported\n", (unsigned)req->cmd);
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        break;
    }
}

// ---- IAudioDevice ---------------------------------------------------------------
static void ar_device_close(Service *s) {
    AudioDevice *d = s->state;
    s->state = NULL;
    if (d == NULL) return;
    if (d->event != NULL) {
        uint32_t rr = kernel_release_native_event(&d->event);
        if (rr != R_OK_ || d->event != NULL)
            LOG("[audren] IAudioDevice event release failed (0x%08x)\n", rr);
    }
    free(d);
}

static void ar_device_name(IpcReq *req, IpcResp *resp, bool with_count) {
    IpcBuf *b = out_buf(req, 0);
    if (!ar_span(b) || b->size < 0x100u) {
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return;
    }
    {
        uint8_t buf[0x100];
        memset(buf, 0, sizeof buf);
        memcpy(buf, ar_device_active, sizeof ar_device_active);  // includes the terminator
        if (!ar_guest_write(b->addr, 0x100u, buf)) {
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            return;
        }
    }
    if (with_count) {
        OUT(uint32_t, 0) = 1u;
        resp_size(resp, 4);
    }
}

// Reads the request's 0x100-byte device-name input buffer.  false: no usable buffer, which is a real
// error result (the reference returns ResultInsufficientBuffer for an empty name span, and this file
// answers a bad buffer with R_INVALID_ADDRESS as ar_device_name already does).  true with *active set
// when the name is this HLE's active output device; any other well-formed name is simply not active.
static bool ar_device_in_name(IpcReq *req, bool *active) {
    IpcBuf *b = in_buf(req, 0);
    uint8_t raw[0x100];
    uint32_t len = 0;
    *active = false;
    if (!ar_span(b) || b->size < 0x100u) return false;
    if (!ar_guest_read(b->addr, 0x100u, raw)) return false;
    while (len < sizeof raw && raw[len] != 0u) len++;
    *active = len == (uint32_t)(sizeof ar_device_active - 1u) &&
              memcmp(raw, ar_device_active, len) == 0;
    return true;
}

static void ar_device_io(Service *s, IpcReq *req, IpcResp *resp) {
    AudioDevice *d = s->state;
    switch (req->cmd) {
    case 0:  // ListAudioDeviceName
    case 6:  // ListAudioDeviceNameAuto
        ar_device_name(req, resp, true);
        break;
    case 3:  // GetActiveAudioDeviceName
    case 10:  // GetActiveAudioDeviceNameAuto
        ar_device_name(req, resp, false);
        break;
    case 5:  // GetActiveChannelCount
        OUT(uint32_t, 0) = 2u;
        resp_size(resp, 4);
        break;
    case 7: {  // SetAudioDeviceOutputVolumeAuto
        bool active;
        float v;
        if (req->data_size < 4u || !ar_device_in_name(req, &active)) {
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            break;
        }
        memcpy(&v, req->data, 4u);
        if (!isfinite(v)) {
            resp->result = R_INVALID_ENUM;
            resp_size(resp, 4);
            break;
        }
        // audio_device.cpp:67 / audio_device.cpp:92-101: only the active output device owns the sink
        // volume; another well-formed device name succeeds and changes nothing.
        if (active) ar_device_volume_set(v);
        break;
    }
    case 8: {  // GetAudioDeviceOutputVolumeAuto
        bool active;
        if (!ar_device_in_name(req, &active)) {
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            break;
        }
        OUT(float, 0) = active ? ar_device_volume_get() : 1.0f;
        resp_size(resp, 4);
        break;
    }
    case 4:   // QueryAudioDeviceSystemEvent
    case 11:  // QueryAudioDeviceInputEvent
    case 12:  // QueryAudioDeviceOutputEvent
        // One readable event copy and no payload for 4/11/12 (MGURecomp
        // references/MHGURecomp/runtime/services/audio.c:1617-1637; SUYU
        // references/SUYU-GURecomp/src/core/hle/service/audio/audio_device.cpp:129-145 maps all
        // three to the same IAudioDevice KReadableEvent).  ipc_return_native_event takes the
        // response hold on this session's real native event and the encoder publishes the fresh
        // Guest readable handle, so this writes no handle number and creates no template.  The
        // fixed Vita AudioTvOutput path has no system/input/output device change to report: no
        // signal, no extra event or thread, and the owner hold / ar_device_close lifecycle stay
        // unchanged.
        if (d == NULL || d->event == NULL) {
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        if (!ipc_return_native_event(resp, d->event)) {
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
        }
        break;
    default:
        LOG("[audren] IAudioDevice cmd %u is unsupported\n", (unsigned)req->cmd);
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        break;
    }
}

// ---- audren:u manager ---------------------------------------------------------------
static uint32_t ar_work_size_request(IpcReq *req, IpcResp *resp) {
    uint32_t p[13];
    uint32_t ws;
    if (!ar_parse_params(req->data, req->data_size, p)) {
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        return 0u;
    }
    ws = ar_work_size(p);
    if (ws == 0u) {
        LOG("[audren] GetWorkBufferSize: unsupported REV4 configuration\n");
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        return 0u;
    }
    {
        uint64_t value = (uint64_t)ws;
        memcpy(resp->data, &value, 8u);
    }
    resp_size(resp, 8);
    return ws;
}

static Renderer *ar_renderer_new(const uint32_t p[13], uint32_t work_size, const IpcBuf *unused) {
    uint32_t n = p[1], max_need;
    Renderer *r;
    (void)unused;

    r = (Renderer *)memalign(64u, sizeof *r);
    if (r == NULL) return NULL;
    memset(r, 0, sizeof *r);
    r->sample_rate = p[0];
    r->sample_count = n;
    r->mix_buffers = p[2];
    r->submixes = p[3];
    r->voices = p[4];
    r->sinks = p[5];
    r->effects = p[6];
    r->perf_frames = p[7];
    r->splitters = p[9];
    r->splitter_dests = p[10];
    r->revision = p[12];
    r->nmix = r->submixes + 1u;
    r->state = 1;
    r->time_limit = 100;
    r->port = -1;
    (void)work_size;

    if (pthread_mutex_init(&r->lock, NULL) != 0) {
        free(r);
        return NULL;
    }
    r->lock_init = true;
    if (pthread_mutex_init(&r->req_lock, NULL) != 0) {
        ar_retire(r);
        return NULL;
    }
    r->req_lock_init = true;
    if (pthread_cond_init(&r->cond, NULL) != 0) {
        ar_retire(r);
        return NULL;
    }
    r->cond_init = true;

    r->voice = (Voice *)calloc(r->voices, sizeof(Voice));
    r->chres = (ChanRes *)calloc(r->voices, sizeof(ChanRes));
    r->chst = (ChanState *)calloc(r->voices, sizeof(ChanState));
    r->mix = (Mix *)calloc(r->nmix, sizeof(Mix));
    r->fx = (Effect *)calloc(r->effects ? r->effects : 1u, sizeof(Effect));
    r->spl = (SplitInfo *)calloc(r->splitters ? r->splitters : 1u, sizeof(SplitInfo));
    r->sdest = (SplitDest *)calloc(r->splitter_dests ? r->splitter_dests : 1u, sizeof(SplitDest));
    r->spl_dest_stride = r->splitters ? r->splitter_dests / r->splitters : 0u;
    r->spl_dest_pool = (int32_t *)calloc(r->splitter_dests ? r->splitter_dests : 1u, sizeof(int32_t));
    for (uint32_t i = 0; i < r->splitters; i++)
        r->spl[i].dest = r->spl_dest_pool + (size_t)i * r->spl_dest_stride;
    r->mix_depth = (int *)calloc(r->nmix, sizeof(int));
    max_need = n * 8u + 8u;
    r->tmp_cap = max_need + AR_HIST;
    r->smp_cap = max_need;
    r->sink_cap = n * 6u;
    r->dev_cap = n * 2u;
    r->raw_cap = max_need * 6u * 4u;
    r->aux_cap = n;
    r->fifo_cap_frames = n * 16u + 256u;
    if (r->fifo_cap_frames < AR_FIFO_MIN_FRAMES) r->fifo_cap_frames = AR_FIFO_MIN_FRAMES;
    r->tmp = (int16_t *)calloc(r->tmp_cap, sizeof(int16_t));
    r->smp = (float *)calloc(r->smp_cap, sizeof(float));
    r->sink = (float *)calloc(r->sink_cap, sizeof(float));
    r->dev = (float *)calloc(r->dev_cap, sizeof(float));
    r->raw = (uint8_t *)calloc(r->raw_cap, 1u);
    r->aux_tmp = (int32_t *)calloc(r->aux_cap, sizeof(int32_t));
    r->fifo = (int16_t *)calloc((size_t)r->fifo_cap_frames * 2u, sizeof(int16_t));
    if (r->voice == NULL || r->chres == NULL || r->chst == NULL || r->mix == NULL || r->fx == NULL ||
        r->spl == NULL || r->sdest == NULL || r->spl_dest_pool == NULL || r->mix_depth == NULL ||
        r->tmp == NULL || r->smp == NULL ||
        r->sink == NULL || r->dev == NULL || r->raw == NULL || r->aux_tmp == NULL || r->fifo == NULL) {
        ar_retire(r);
        return NULL;
    }
    for (uint32_t i = 0; i < r->nmix; i++) {
        r->mix[i].buf = (float *)calloc((size_t)AR_MIXBUF_MAX * n, sizeof(float));
        if (r->mix[i].buf == NULL) {
            ar_retire(r);
            return NULL;
        }
    }
    return r;
}

static uint32_t ar_open_renderer(IpcReq *req, IpcResp *resp) {
    uint32_t p[13];
    uint32_t work_size, expected, tmem_perm = 0;
    uint64_t tmem_addr = 0, tmem_size = 0;
    bool tmem_found = false;
    Renderer *r;
    Service *svc;
    uint32_t er;

    if (req->data_size < 0x48u) {
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return 0u;
    }
    if (!ar_parse_params(req->data, req->data_size, p)) {
        LOG("[audren] OpenAudioRenderer: not REV4\n");
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        return 0u;
    }
    expected = ar_work_size(p);
    if (expected == 0u || !ar_valid_config(p, expected)) {
        LOG("[audren] OpenAudioRenderer: unsupported REV4 configuration\n");
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        return 0u;
    }
    memcpy(&work_size, req->data + 0x38u, 4u);
    {
        uint32_t hi;
        memcpy(&hi, req->data + 0x3cu, 4u);
        if (hi != 0u || work_size != expected) {
            LOG("[audren] OpenAudioRenderer: work size %u does not match 0x%x\n", work_size, expected);
            resp->result = R_INVALID_ENUM;
            resp_size(resp, 4);
            return 0u;
        }
    }
    // The SDK's Open sends exactly two copy descriptors: the transfer memory it just created with
    // perm 0 (f_25ab660: 0x25ab104 CreateTransferMemory(..., 0)) and the current-process pseudo
    // handle 0xffff8001 (f_249e304).  Scanning for any TMEM accepted a reordered or extra pair,
    // so validate the real order and the object fields while holding the kernel lock.
    if (req->ncopy != 2) {
        LOG("[audren] OpenAudioRenderer: expected exactly two copy handles, got %d\n", req->ncopy);
        resp->result = R_INVALID_HANDLE;
        resp_size(resp, 4);
        return 0u;
    }
    if (req->copy_handles[1] != 0xffff8001u) {
        LOG("[audren] OpenAudioRenderer: second copy handle is not the current process\n");
        resp->result = R_INVALID_HANDLE;
        resp_size(resp, 4);
        return 0u;
    }
    pthread_mutex_lock(&g_klock);
    {
        KObject *o = handle_get(req->copy_handles[0]);
        if (o != NULL && o->type == KOBJ_TMEM) {
            KTransferMem *t = (KTransferMem *)o;
            tmem_found = true;
            tmem_addr = t->addr;
            tmem_size = t->size;
            tmem_perm = t->perm;
        }
    }
    pthread_mutex_unlock(&g_klock);
    if (!tmem_found) {
        LOG("[audren] OpenAudioRenderer: first copy handle is not a transfer memory\n");
        resp->result = R_INVALID_HANDLE;
        resp_size(resp, 4);
        return 0u;
    }
    if (tmem_perm != 0u) {
        LOG("[audren] OpenAudioRenderer: transfer memory perm 0x%x, expected 0\n", tmem_perm);
        resp->result = R_INVALID_HANDLE;
        resp_size(resp, 4);
        return 0u;
    }
    if ((tmem_addr & (MHGU_AOT_PAGE_SIZE - 1u)) != 0u ||
        (tmem_size & (MHGU_AOT_PAGE_SIZE - 1u)) != 0u) {
        LOG("[audren] OpenAudioRenderer: transfer memory 0x%llx+0x%llx is not page aligned\n",
            (unsigned long long)tmem_addr, (unsigned long long)tmem_size);
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return 0u;
    }
    if (tmem_size < work_size ||
        (uint64_t)tmem_addr + (uint64_t)work_size > MHGU_AOT_GUEST_LIMIT) {
        LOG("[audren] OpenAudioRenderer: transfer memory is shorter than the work size\n");
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return 0u;
    }
    // The address range alone is not a mapping: require the whole work span to be live R|W views.
    // No second allocation or alias is created; a hole or a read-only view is a real failure.
    if (!ar_guest_rw_span((uint32_t)tmem_addr, work_size)) {
        LOG("[audren] OpenAudioRenderer: work buffer 0x%llx+0x%x is not a real R|W mapping\n",
            (unsigned long long)tmem_addr, work_size);
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return 0u;
    }

    ar_retry_pending();
    r = ar_renderer_new(p, work_size, NULL);
    if (r == NULL) {
        resp->result = R_OUT_OF_RESOURCE;
        resp_size(resp, 4);
        return 0u;
    }
    r->port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, (int)AR_OUT_BLOCK,
                                  (int)r->sample_rate, SCE_AUDIO_OUT_MODE_STEREO);
    if (r->port < 0) {
        LOG("[audren] OpenAudioRenderer: sceAudioOutOpenPort rc=%d\n", r->port);
        r->port = -1;
        ar_retire(r);
        resp->result = R_OUT_OF_RESOURCE;
        resp_size(resp, 4);
        return 0u;
    }
    r->port_open = true;

    er = kernel_create_native_event(&r->event, NULL);
    if (er != R_OK_ || r->event == NULL) {
        LOG("[audren] OpenAudioRenderer: native event creation failed (0x%08x)\n", er);
        ar_retire(r);
        resp->result = er == R_OK_ ? R_OUT_OF_RESOURCE : er;
        resp_size(resp, 4);
        return 0u;
    }
    if (pthread_create(&r->render_thread, NULL, ar_render_thread, r) != 0) {
        LOG("[audren] OpenAudioRenderer: render thread creation failed\n");
        ar_retire(r);
        resp->result = R_OUT_OF_RESOURCE;
        resp_size(resp, 4);
        return 0u;
    }
    r->render_thread_created = true;
    if (pthread_create(&r->output_thread, NULL, ar_output_thread, r) != 0) {
        LOG("[audren] OpenAudioRenderer: output thread creation failed\n");
        ar_retire(r);
        resp->result = R_OUT_OF_RESOURCE;
        resp_size(resp, 4);
        return 0u;
    }
    r->output_thread_created = true;

    svc = service_new("IAudioRenderer", ar_renderer_io, r);
    if (svc == NULL) {
        ar_retire(r);
        resp->result = R_OUT_OF_RESOURCE;
        resp_size(resp, 4);
        return 0u;
    }
    svc->state = r;
    svc->on_close = ar_io_close;
    ipc_return_object(resp, svc);
    if (resp->failed) {
        LOG("[audren] OpenAudioRenderer: response could not hold IAudioRenderer\n");
        // Never leave a truncated object reply looking like success at the handler boundary.
        resp->result = R_OUT_OF_RESOURCE;
        resp_size(resp, 4);
    } else {
        LOG("[audren] renderer REV4 %u Hz, %u samples/frame, %u voices, %u mixes, %u effects, %u splitters, "
            "work 0x%x\n", r->sample_rate, r->sample_count, r->voices, r->nmix, r->effects, r->splitters,
            work_size);
    }
    return 0u;
}

SERVICE("audren:u", audren_u) {
    (void)s;
    switch (req->cmd) {
    case 0:  // OpenAudioRenderer
        ar_open_renderer(req, resp);
        break;
    case 1:  // GetWorkBufferSize
        ar_work_size_request(req, resp);
        break;
    case 2:  // GetAudioDeviceService
    case 4: {  // GetAudioDeviceServiceWithRevisionInfo
        AudioDevice *d = (AudioDevice *)calloc(1u, sizeof *d);
        Service *svc;
        uint32_t er;
        if (d == NULL) {
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
            break;
        }
        er = kernel_create_native_event(&d->event, NULL);
        if (er != R_OK_ || d->event == NULL) {
            free(d);
            resp->result = er == R_OK_ ? R_OUT_OF_RESOURCE : er;
            resp_size(resp, 4);
            break;
        }
        svc = service_new("IAudioDevice", ar_device_io, d);
        if (svc == NULL) {
            (void)kernel_release_native_event(&d->event);
            free(d);
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
            break;
        }
        svc->state = d;
        svc->on_close = ar_device_close;
        ipc_return_object(resp, svc);
        if (resp->failed) {
            LOG("[audren] GetAudioDeviceService: response could not hold IAudioDevice\n");
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
        }
        break;
    }
    default:
        LOG("[audren] audren:u cmd %u is unsupported\n", (unsigned)req->cmd);
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        break;
    }
}
