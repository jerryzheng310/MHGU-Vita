// nn::hid for the AOT slice: the game's only controller is the Vita's own builtin pad, read through the
// real SceCtrl SDK on port 0.  What GetNpadState returns is built from the last GENUINE SceCtrlData sample
// this runtime observed: a positive sceCtrlPeekBufferPositive count is a real sample (its timeStamp may
// legitimately be 0), a zero count preserves the last real cache, and a negative native code is recorded
// and fails closed instead of writing a zeroed "success" packet.  The SDK's own hid client (shared memory,
// applet resource) is never used, and no host keyboard, SDL gamepad, emsync/hp-scale/chat/presence tick or
// rumble bridge exists here.
//
// Only logical NpadId 0 with the FullKey style has a real mapping, so the other four styles report the same
// 0x28 layout with attributes 0 rather than pretending a device is connected, with ZL/ZR mapped to
// Select + shoulder chords. Touch, stick-click, motion and rumble are unavailable.
// The handheld pad is the only device, so no generic hot-plug claim is made either.  What the game REQUESTS
// and what this pad EFFECTIVELY offers are kept apart: an id or a style without a device gets an all-zero
// packet (sampling number included) and never another channel's buttons, axes or sequence.
#include <string.h>

#include <psp2/ctrl.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>

#include "aot_memory.h"
#include "hle.h"
#include "kernel.h"

#define NHID_STATE_SIZE 0x28u      // NpadFullKeyState and the four other styles share this 40-byte layout
#define NHID_KEYBOARD_SIZE 0x30u   // SDK client KeyboardState; 0x38 is the ring entry including its 8-byte guard
#define NHID_STYLE_FULLKEY 1u      // the bit the reference used for FullKey, the only style with a mapping
#define NHID_STICK_NEG 128         // raw 0 becomes exactly -32767
#define NHID_STICK_POS 127         // raw 255 becomes exactly +32767
#define NHID_STICK_DEADZONE 8      // raw delta around the 128 centre, an explicit adapter policy
#define NHID_DIR_THRESHOLD 16000   // the reference's own stick-direction threshold (bits 16-23)
#define NHID_MAX_IDS 32u           // this adapter's declared SetSupportedNpadIdType capacity; more is fatal
#define NHID_MAX_EVENTS 32         // bounded owner slots: the ids a game binds, plus room to rebind
#define NHID_HOLD_MAX 1u           // adapter-supported HoldType subset {0,1}; NOT a proven complete SDK enum
#define NHID_ACTIVATION_MAX 2u     // adapter-supported activation subset {0,1,2}; NOT a proven SDK enum
// The largest guest access the real SDK performs on a SystemEventType is the byte at +0x1c (the Attach
// wrapper and Destroy), so 0x1d bytes must be writable.  The 0x20 layout is NOT proven and is not used.
#define SYSTEM_EVENT_SPAN 0x1du
#define ATTACH_READABLE_SYMBOL "_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE"

static pthread_mutex_t g_input_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_sampling_ready;  // one real sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG) returned >= 0
static bool g_shutdown;        // terminal: a getter never restarts the provider
static int g_native_error;     // sticky raw VitaSDK code (< 0) of the last real sceCtrl* failure
static bool g_has_sample;
static pthread_t g_poll_thread;
static bool g_poll_started;
// One pending press per button. Discard stale edges across slow resource
// transitions so a tap during loading cannot accept the next dialog.
static SceCtrlData g_last;  // last raw sample, including keyboard input
static unsigned g_pending;
static unsigned g_game_buttons, g_shifted_shoulders;
static bool g_select_tap;

/* On the standard (non-Ext2) Vita path, L1/R1 are unused. Use these
 * bits internally for the shifted shoulders, never as raw input. Resolve
 * the chord before queuing edges, so a tap at low FPS cannot turn into
 * a page flip. Keep its meaning if Select is released first. */
static unsigned game_edges(unsigned raw) {
    const unsigned shoulders = SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER;
    unsigned b = raw & ~(SCE_CTRL_SELECT | SCE_CTRL_L1 | SCE_CTRL_R1);
    unsigned tap = 0;
    g_shifted_shoulders &= b;
    if (raw & SCE_CTRL_SELECT) {
        if (!(g_last.buttons & SCE_CTRL_SELECT)) g_select_tap = true;
        g_shifted_shoulders |= b & shoulders;
        if (g_shifted_shoulders) g_select_tap = false;
    } else if (g_select_tap) {
        tap = SCE_CTRL_SELECT;
        g_select_tap = false;
    }
    if (g_shifted_shoulders & SCE_CTRL_LTRIGGER) b |= SCE_CTRL_L1;
    if (g_shifted_shoulders & SCE_CTRL_RTRIGGER) b |= SCE_CTRL_R1;
    b &= ~g_shifted_shoulders;
    unsigned edges = b & ~g_game_buttons;
    g_game_buttons = b;
    return edges | tap;
}
static bool g_dialog, g_wait_release;
static unsigned g_dialog_edges;
unsigned vita_dialog_edges(void) {
    pthread_mutex_lock(&g_input_lock);
    unsigned edges=g_dialog_edges;
    g_dialog_edges=0;
    pthread_mutex_unlock(&g_input_lock);
    return edges;
}
void vita_pad_dialog(bool active) {
    pthread_mutex_lock(&g_input_lock);
    g_dialog=active;
    g_dialog_edges=0;
    g_wait_release=!active;
    g_select_tap=false;
    g_shifted_shoulders=g_game_buttons=0;
    g_pending=0;
    pthread_mutex_unlock(&g_input_lock);
}
static uint64_t g_pressed_at[32];
static void *poll_pad(void *unused);
static int64_t g_seq;          // the sampling number the game reads: it advances only on a real change

// The game's own configuration, kept because its getters have to answer with it and not with a constant.
static uint32_t g_supported_ids = 1u;  // NpadId 0: the builtin pad is the only device that exists
static uint32_t g_supported_styles = NHID_STYLE_FULLKEY;  // REQUESTED mask (game's set ∩ FullKey), not a device
static uint32_t g_effective_style;  // the style NpadId 0 really offers right now (0 = no device); see refresh
static uint32_t g_hold_type = 1u;      // horizontal, as the reference reported
static uint32_t g_activation_mode;     // the reference's own default
static uint32_t g_joy_assignment;      // dual
static bool g_disconnected;            // the game's DisconnectNpad(NpadId 0)

// One native producer event per bound style-set update.  `readable` only means something while `pending`:
// after the Guest SDK attached it as a MANAGED handle the Guest owns and closes it, and this runtime keeps
// just the producer hold, so it must never close or re-look-up that number.
typedef struct InputEvent {
    KEvent *producer;  // the native producer hold, NULL when the slot is free
    uint32_t readable;  // the published guest handle, only until the Attach returned
    bool pending;       // the Attach has not completed: Native still owns the readable end
    uint32_t npad_id;   // which NpadId this event was bound for (debug/ownership record)
} InputEvent;

static InputEvent g_events[NHID_MAX_EVENTS];

typedef enum { SAMPLE_OK = 0, SAMPLE_NONE = 1, SAMPLE_FAILED = 2 } SampleResult;

// ---- native provider state ---------------------------------------------------------------------------
// Caller holds g_input_lock.  0 means the real sampling mode is ANALOG; a negative return is the raw
// VitaSDK code (also recorded in g_native_error) and a positive one is this provider's own terminal state,
// which deliberately does not touch the sticky native code.
static int input_init_locked(void) {
    int rc;
    if (g_shutdown) return (int)MHGU_AOT_ERR_PRECONDITION;
    if (g_sampling_ready) return 0;
    rc = sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);  // >= 0 is the PREVIOUS mode: success, not an error
    if (rc < 0) {
        g_native_error = rc;
        return rc;
    }
    pthread_attr_t attr;
    rc = pthread_attr_init(&attr);
    if (rc == 0) {
        rc = pthread_attr_setstacksize(&attr, 32768);
        if (rc == 0) rc = pthread_create(&g_poll_thread, &attr, poll_pad, NULL);
        pthread_attr_destroy(&attr);
    }
    g_poll_started = (rc == 0);
    if (!g_poll_started) LOG("[hid] background pad sampling unavailable (%d), polling on request\n", rc);
    g_sampling_ready = true;
    return 0;
}

// Caller holds g_input_lock.  false only after a real failure, whose code is handed back for the caller to
// report outside the lock (a Vita failure here is never turned into a zeroed success).
static bool input_ready_locked(int *native_error) {
    int r = input_init_locked();
    if (r == 0) return true;
    *native_error = r;
    return false;
}

// Caller holds g_input_lock.  A positive count is a genuine sample and the sampling number advances only
// for the first sample, a new frame or really different buttons/axes; a zero count preserves the last real
// cache (and is only a no-sample packet while no cache exists at all); a negative code is recorded here and
// reported by the caller, never written out as data.  The caller's status variable carries BOTH kinds: a
// NEGATIVE value is a real sceCtrl* code (also kept sticky in g_native_error), a POSITIVE one is this
// provider's own internal state (here MHGU_AOT_ERR_FULL) and never touches the sticky native code.
static SampleResult sample_locked(int *native_error, bool blocking) {
    SceCtrlData d;
    int rc = blocking ? sceCtrlReadBufferPositive(0, &d, 1) : sceCtrlPeekBufferPositive(0, &d, 1);
    if (rc < 0) {
        g_native_error = rc;
        *native_error = rc;
        return SAMPLE_FAILED;
    }
    if (rc == 0) return g_has_sample ? SAMPLE_OK : SAMPLE_NONE;
    if (!g_has_sample || d.timeStamp != g_last.timeStamp || d.buttons != g_last.buttons ||
        d.lx != g_last.lx || d.ly != g_last.ly || d.rx != g_last.rx || d.ry != g_last.ry) {
        // Only a REALLY new sample advances the number, so a repeated frame can never fail spuriously; and
        // an increment that would overflow the signed sampling number fails closed instead of being UB.  The
        // sticky native code stays untouched because this is no Native failure.
        if (g_seq == INT64_MAX) {
            *native_error = (int)MHGU_AOT_ERR_FULL;  // positive: this provider's own status, not sceCtrl's
            return SAMPLE_FAILED;
        }
        g_seq++;
    }
    unsigned edges = g_effective_style ? d.buttons & ~g_last.buttons : 0;
    if (g_dialog) g_dialog_edges |= edges;
    else if (!g_wait_release && g_effective_style && (edges = game_edges(d.buttons)) != 0) {
        uint64_t now = sceKernelGetProcessTimeWide();
        g_pending |= edges;
        for (; edges; edges &= edges - 1u)
            g_pressed_at[__builtin_ctz(edges)] = now;
    }
    g_last = d;
    g_has_sample = true;
    return SAMPLE_OK;
}

static void *poll_pad(void *unused) {
    (void)unused;
    for (;;) {
        sceKernelDelayThread(12000);
        pthread_mutex_lock(&g_input_lock);
        if (g_shutdown) {
            pthread_mutex_unlock(&g_input_lock);
            return NULL;
        }
        int error = 0;
        if (g_effective_style) (void)sample_locked(&error, false);
        pthread_mutex_unlock(&g_input_lock);
    }
}

// ---- the adapter's own stated policy ----------------------------------------------------------------
// The raw u8 axis becomes a signed i32 with the exact endpoints -32767 / +32767: a negative delta is
// divided by 128 and a positive one by 127, so raw 0 and raw 255 land on the endpoints instead of -33025.
// The y axis is inverted so the game sees y up, and a small band around the centre reads as 0.  The VitaSDK
// header states no axis direction, no centre and no deadzone, so all three are adapter choices, and the
// SDK header also states that the L1/R1 bits bind only in the *Ext2 calls (psp2common/ctrl.h), which is why
// the STANDARD Peek reads here take the shoulder keys from the real LTRIGGER/RTRIGGER bits.
static int32_t stick_axis(uint8_t raw, bool invert) {
    int32_t d = (int32_t)raw - 128;
    int32_t v;
    if (d > -NHID_STICK_DEADZONE && d < NHID_STICK_DEADZONE) return 0;
    v = d < 0 ? (d * 32767) / NHID_STICK_NEG : (d * 32767) / NHID_STICK_POS;
    return invert ? -v : v;
}

// A is the Vita's right face button, B the bottom one, X the top one and Y the left one: physical position,
// not the letter.  L/R are the shoulder triggers, Plus/Minus are Start/Select and the D-pad is real.  The
// modifier is resolved by game_edges. A plain Select tap emits Minus on release.
static uint64_t npad_buttons(unsigned int b) {
    uint64_t n = 0;
    if (b & SCE_CTRL_CIRCLE) n |= 1ull << 0;
    if (b & SCE_CTRL_CROSS) n |= 1ull << 1;
    if (b & SCE_CTRL_TRIANGLE) n |= 1ull << 2;
    if (b & SCE_CTRL_SQUARE) n |= 1ull << 3;
    if (b & SCE_CTRL_LTRIGGER) n |= 1ull << 6;
    if (b & SCE_CTRL_RTRIGGER) n |= 1ull << 7;
    if (b & SCE_CTRL_L1) n |= 1ull << 8;
    if (b & SCE_CTRL_R1) n |= 1ull << 9;
    if (b & SCE_CTRL_START) n |= 1ull << 10;
    if (b & SCE_CTRL_SELECT) n |= 1ull << 11;
    if (b & SCE_CTRL_LEFT) n |= 1ull << 12;
    if (b & SCE_CTRL_UP) n |= 1ull << 13;
    if (b & SCE_CTRL_RIGHT) n |= 1ull << 14;
    if (b & SCE_CTRL_DOWN) n |= 1ull << 15;
    return n;
}

// Bits 16-23 are the stick-direction bits the reference derived from the stick axes; here the same bits,
// with the reference's own threshold, come from the scaled axes of the real Vita pad.
static uint64_t npad_stick_bits(int32_t lx, int32_t ly, int32_t rx, int32_t ry) {
    uint64_t n = 0;
    if (lx < -NHID_DIR_THRESHOLD) n |= 1ull << 16;
    if (ly > NHID_DIR_THRESHOLD) n |= 1ull << 17;
    if (lx > NHID_DIR_THRESHOLD) n |= 1ull << 18;
    if (ly < -NHID_DIR_THRESHOLD) n |= 1ull << 19;
    if (rx < -NHID_DIR_THRESHOLD) n |= 1ull << 20;
    if (ry > NHID_DIR_THRESHOLD) n |= 1ull << 21;
    if (rx > NHID_DIR_THRESHOLD) n |= 1ull << 22;
    if (ry < -NHID_DIR_THRESHOLD) n |= 1ull << 23;
    return n;
}

// Caller holds g_input_lock.  true only while the cached EFFECTIVE style really backs this id.  Every id
// other than 0 has no device at all, so it is never present no matter what the game declared for it.
static bool npad_present_locked(uint32_t id) { return id == 0u && g_effective_style != 0u; }

// ---- the style-set update events ---------------------------------------------------------------------
// Caller holds g_input_lock.  kernel_release_native_event() clears the passed pointer ONLY when the producer
// hold really went away, so a non-NULL pointer after the call means this runtime still owns that producer:
// the slot is then left exactly as it was and false is returned, instead of dropping the real owner.  The
// release takes g_klock internally; input mutex -> kernel lock is the only order this file ever uses.
static bool event_retire_locked(int slot) {
    KEvent *ev = g_events[slot].producer;
    if (ev == NULL) return true;
    if (kernel_release_native_event(&ev) != R_OK_ || ev != NULL) return false;  // still owned: keep the slot
    g_events[slot].producer = NULL;
    g_events[slot].readable = 0;
    g_events[slot].pending = false;
    g_events[slot].npad_id = 0;
    return true;
}

// Caller holds g_input_lock.  A slot whose producer object has no guest handle left is retired, so a reused
// numeric guest handle can never make an old slot look alive again.  A pending slot is skipped: its Attach
// has not returned, so Native still owns that readable end and must not lose it.  The return value is the
// first slot whose hold could not be released (-1 when none), so the CALLER reports it after unlocking.
static int events_prune_locked(void) {
    for (int i = 0; i < NHID_MAX_EVENTS; i++) {
        bool dead;
        if (g_events[i].producer == NULL || g_events[i].pending) continue;
        pthread_mutex_lock(&g_klock);
        dead = g_events[i].producer->refs == 0;  // the producer object, never the old handle number
        pthread_mutex_unlock(&g_klock);
        if (!dead) continue;
        if (!event_retire_locked(i)) return i;  // an unconsumed hold is never swallowed
    }
    return -1;
}

// Caller holds g_input_lock.  NpadId 0 is the only pad that can ever change its effective style, so only
// the DELIVERED events bound for that id are signalled; signalling another id would be a fabricated
// notification for a pad that does not exist.  A pending slot is skipped: its own Bind decided the baseline
// it started from.  kernel_signal needs g_klock and no input state is touched under it.
static void events_signal_locked(void) {
    for (int i = 0; i < NHID_MAX_EVENTS; i++) {
        KEvent *ev = g_events[i].producer;
        if (ev == NULL || g_events[i].pending || g_events[i].npad_id != 0u) continue;
        pthread_mutex_lock(&g_klock);
        kernel_signal(ev);
        pthread_mutex_unlock(&g_klock);
    }
}

// Caller holds g_input_lock.  The EFFECTIVE style is the one style NpadId 0 really offers right now: a live
// provider, a genuine sample observed, that id still declared, the FullKey style still requested and no
// game-requested disconnect.  Everything else, every other id and every no-sample moment is 0 = no device.
// Only a real old->new transition is announced, so a pure button change, or a Hold/Activation change that
// leaves the FullKey style alone, never fakes a style-set event.
static void refresh_effective_locked(void) {
    uint32_t now = 0;
    if (g_sampling_ready && g_has_sample && !g_disconnected && (g_supported_ids & 1u) != 0u &&
        (g_supported_styles & NHID_STYLE_FULLKEY) != 0u)
        now = NHID_STYLE_FULLKEY;
    if (now == g_effective_style) return;
    g_pending = g_game_buttons = g_shifted_shoulders = 0;
    g_select_tap = false;
    g_effective_style = now;
    events_signal_locked();
}

// The guest SystemEventType must really be writable for the whole span the Guest SDK touches.  Adjacent
// views are walked instead of requiring one view to cover the span, so a legal span that happens to cross a
// view boundary is not rejected; the endpoints are computed in 64-bit and nothing is snapshotted or written
// back as a "pre-check".
static bool event_span_writable(uint32_t guest) {
    uint64_t need = (uint64_t)guest + (uint64_t)SYSTEM_EVENT_SPAN;
    uint64_t cur = guest;
    if (need > MHGU_AOT_GUEST_LIMIT) return false;
    while (cur < need) {
        mhgu_aot_region_info info;
        if (mhgu_aot_query((uint32_t)cur, &info).status != MHGU_AOT_OK) return false;
        if ((info.perm & MHGU_AOT_PERM_W) == 0u) return false;
        if ((uint64_t)info.guest + (uint64_t)info.size <= cur) return false;  // no progress: refuse
        cur = (uint64_t)info.guest + (uint64_t)info.size;
    }
    return true;
}

static void guest_write(uint32_t dst, const void *src, uint32_t size) {
    mhgu_aot_result w = mhgu_aot_write(dst, size, src);  // one checked copy, never a cast of a guest address
    if (w.status != MHGU_AOT_OK)
        FATAL("hid: guest write %08x+%x failed: status %d platform %d\n", dst, size, (int)w.status,
              w.platform_error);
}

static void unissued(const char *what) {
    FATAL("hid: %s was called with a handle this runtime never issued\n", what);
}

// ---- Npad state --------------------------------------------------------------------------------------
// GetNpadState for one style, written as ONE checked copy (no ARGP/G2H, no unaligned cast).  Only a FullKey
// read of an id the EFFECTIVE style really backs copies the genuine sample; every other style, every other
// id and every read with no sample gets the all-zero packet, sampling number included, because a real
// no-device packet must not leak another channel's buttons, axes or sequence.
static void fill_state(Cpu *c, bool fullkey) {
    uint8_t st[NHID_STATE_SIZE];
    uint32_t id = LD32(ARG(1));
    uint64_t buttons = 0;
    uint64_t seq = 0;
    uint32_t attr = 0;
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
    SampleResult s;
    int native_error = 0;

    memset(st, 0, sizeof st);
    pthread_mutex_lock(&g_input_lock);
    if (!input_ready_locked(&native_error)) {
        pthread_mutex_unlock(&g_input_lock);
        FATAL("hid: GetNpadState has no usable SceCtrl provider (%d)\n", native_error);
    }
    {  // under the input mutex, before polling: a guest handle the game already closed must not keep its
        // producer hold alive until the next Bind happens to prune it
        int stuck = events_prune_locked();
        if (stuck >= 0) {
            pthread_mutex_unlock(&g_input_lock);  // the unconsumed root stays recorded in that slot
            FATAL("hid: GetNpadState could not retire the owner of slot %d\n", stuck);
        }
    }
    s = sample_locked(&native_error, false);
    if (s == SAMPLE_FAILED) {  // status: negative is the Native code, positive is this provider's own state
        pthread_mutex_unlock(&g_input_lock);
        FATAL("hid: GetNpadState sample failed (status %d)\n", native_error);
    }
    refresh_effective_locked();  // a genuine sample can turn "no device" into the real style, and back
    if (s == SAMPLE_OK && fullkey && npad_present_locked(id)) {  // SAMPLE_NONE keeps every field at zero
        lx = stick_axis(g_last.lx, false);
        ly = stick_axis(g_last.ly, true);  // y up: an explicit inversion, not an SDK-documented direction
        rx = stick_axis(g_last.rx, false);
        ry = stick_axis(g_last.ry, true);
        unsigned pressed = g_game_buttons;
        if (g_pending) {
            uint64_t now = sceKernelGetProcessTimeWide();
            for (; g_pending; g_pending &= g_pending - 1u) {
                unsigned bit = __builtin_ctz(g_pending);
                if (now - g_pressed_at[bit] < 500000u) pressed |= 1u << bit;
            }
        }
        if (g_dialog || g_wait_release) {
            if (!g_dialog && !g_last.buttons) g_wait_release=false;
            lx=ly=rx=ry=0;
        } else buttons = npad_buttons(pressed) | npad_stick_bits(lx, ly, rx, ry);
        seq = g_seq;
        attr = 1u;  // attributes bit 0 (IsConnected), only for the pad that really answers this read
    }
    memcpy(st, &seq, 8);  // 0 while there is no device or no sample: the legal no-sample packet
    memcpy(st + 8, &buttons, 8);
    memcpy(st + 16, &lx, 4);
    memcpy(st + 20, &ly, 4);
    memcpy(st + 24, &rx, 4);
    memcpy(st + 28, &ry, 4);
    memcpy(st + 32, &attr, 4);
    pthread_mutex_unlock(&g_input_lock);
    guest_write(ARG(0), st, NHID_STATE_SIZE);
}
HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj", hid_state_fullkey) { fill_state(c, true); }
HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyDualStateERKj", hid_state_dual) { fill_state(c, false); }
HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyLeftStateERKj", hid_state_left) { fill_state(c, false); }
HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_17NpadHandheldStateERKj", hid_state_handheld) { fill_state(c, false); }
HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_17NpadJoyRightStateERKj", hid_state_right) { fill_state(c, false); }

// The style set of one id, answered from the EFFECTIVE style.  The query really samples (a non-blocking
// Peek) so the first genuine sample and any later transition become visible here instead of the answer
// sticking at zero; a zero count keeps the last real cache, no sample at all is honestly no device, and a
// negative native code is recorded and fails closed instead of being swallowed into "0 styles".
HLE_FUNC("_ZN2nn3hid15GetNpadStyleSetERKj", hid_style_set) {
    uint32_t id = LD32(ARG(0));
    uint32_t styles = 0;
    int native_error = 0;

    pthread_mutex_lock(&g_input_lock);
    if (!input_ready_locked(&native_error)) {
        pthread_mutex_unlock(&g_input_lock);
        FATAL("hid: GetNpadStyleSet has no usable SceCtrl provider (%d)\n", native_error);
    }
    {  // same pruning discipline as GetNpadState: every query may release a dead producer hold, not just Bind
        int stuck = events_prune_locked();
        if (stuck >= 0) {
            pthread_mutex_unlock(&g_input_lock);  // the slot keeps the owner this release could not consume
            FATAL("hid: GetNpadStyleSet could not retire the owner of slot %d\n", stuck);
        }
    }
    if (sample_locked(&native_error, false) == SAMPLE_FAILED) {  // generic status, never a fabricated Native code
        pthread_mutex_unlock(&g_input_lock);
        FATAL("hid: GetNpadStyleSet sample failed (status %d)\n", native_error);
    }
    refresh_effective_locked();
    if (npad_present_locked(id)) styles = g_effective_style;  // any other id has no device: zero styles
    pthread_mutex_unlock(&g_input_lock);
    RET(styles);
}

// BindNpadStyleSetUpdateEvent(id, SystemEventType *, EventClearMode): the readable end is published to the
// guest and handed over as a MANAGED handle (the bool argument is true), because the real SDK stores it and
// its DestroySystemEvent closes it again (the ownership bool at +0xa gates that close).  This runtime keeps
// only the producer hold and never closes a delivered handle.  The public SDK Bind aborts on any inner
// failure (its own f_26570a8 tests the inner Result and reaches rt_udf), so nothing here is reported as a
// recoverable Result: a bad destination, an unsupported clear mode, a missing symbol, an exhausted slot or
// a failed event is FATAL after the lock is released, never a RET over an uninitialised SystemEventType.
// Everything that can fail is checked BEFORE the event exists, so no resource is left pending on a failure.
HLE_FUNC("_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE", hid_bind_style_event) {
    uint32_t id = LD32(ARG(0));
    uint32_t event = ARG(1);
    uint32_t clear_mode = ARG(2);  // saved first: r[3] is about to be reused, the guest value must survive
    uint32_t target = guest_sym(ATTACH_READABLE_SYMBOL);
    KEvent *ev = NULL;
    uint32_t readable = 0;
    int native_error = 0;
    int slot = -1;
    int stuck;

    // The Guest SDK's own Attach distinguishes only 0 and 1 (its +0x8 flag is set for == 1), and anything
    // else is not a value this adapter claims to support, so it fails closed instead of being normalised.
    if (clear_mode > 1u)
        FATAL("hid: BindNpadStyleSetUpdateEvent got EventClearMode %u (only 0 and 1)\n", clear_mode);
    if (event == 0u || !event_span_writable(event))
        FATAL("hid: BindNpadStyleSetUpdateEvent got SystemEventType %08x (needs %u writable bytes)\n", event,
              (unsigned)SYSTEM_EVENT_SPAN);
    if (target == 0u)
        FATAL("hid: %s is unavailable for BindNpadStyleSetUpdateEvent\n", ATTACH_READABLE_SYMBOL);
    pthread_mutex_lock(&g_input_lock);
    if (!input_ready_locked(&native_error)) {
        pthread_mutex_unlock(&g_input_lock);
        FATAL("hid: BindNpadStyleSetUpdateEvent has no usable SceCtrl provider (%d)\n", native_error);
    }
    if (!g_has_sample && sample_locked(&native_error, true) == SAMPLE_FAILED) {
        pthread_mutex_unlock(&g_input_lock);  // one real Read for a first Bind, and its failure is not ignored
        FATAL("hid: BindNpadStyleSetUpdateEvent sample failed (status %d)\n", native_error);
    }
    refresh_effective_locked();
    stuck = events_prune_locked();
    if (stuck >= 0) {
        pthread_mutex_unlock(&g_input_lock);
        FATAL("hid: BindNpadStyleSetUpdateEvent could not retire the owner of slot %d\n", stuck);
    }
    for (int i = 0; i < NHID_MAX_EVENTS; i++) {
        if (g_events[i].producer == NULL) { slot = i; break; }
    }
    if (slot < 0) {
        pthread_mutex_unlock(&g_input_lock);
        FATAL("hid: no event slot left for BindNpadStyleSetUpdateEvent (%u held)\n", (unsigned)NHID_MAX_EVENTS);
    }
    {  // the kernel's own uint32 Result is captured and reported verbatim: the stale provider status is 0
        // here and would print a success code as the cause of a real failure
        uint32_t created = kernel_create_native_event(&ev, &readable);
        if (created != R_OK_) {
            pthread_mutex_unlock(&g_input_lock);  // the helper left both out-parameters NULL/0: no fake owner
            FATAL("hid: could not create the style-set update event (Result 0x%08x)\n", created);
        }
    }
    g_events[slot].producer = ev;  // the reservation is visible before anything else is attempted
    g_events[slot].readable = readable;
    g_events[slot].pending = true;
    g_events[slot].npad_id = id;
    // An id with no device gets a real, simply never-signalled event; only the pad whose effective style
    // really exists may signal its CURRENT style, so the game is neither faked nor left waiting forever.
    if (npad_present_locked(id)) {
        pthread_mutex_lock(&g_klock);
        kernel_signal(ev);
        pthread_mutex_unlock(&g_klock);
    }
    pthread_mutex_unlock(&g_input_lock);
    c->r[0] = event;
    c->r[1] = readable;
    c->r[2] = 1u;          // managed: the Guest owns and closes its readable handle
    c->r[3] = clear_mode;  // the guest's own EventClearMode, saved before r[3] was reused
    guest_call(c, target);
    // The Attach is void, so its register 0 is never read as a Result and nothing is inferred from it.  Only
    // a normal, unwound return means the Guest took the handle; an unwound one leaves the real pending owner
    // reachable in this slot and this runtime never claims a cleanliness it did not observe.
    rt_unwind_point();
    pthread_mutex_lock(&g_input_lock);
    g_events[slot].pending = false;
    g_events[slot].readable = 0;  // delivered: Native may no longer close or look up that handle number
    // A shutdown that ran during the Attach returned BUSY and kept this root; now that delivery is proven,
    // retire the producer hold here rather than leaving the slot dangling.
    if (g_shutdown && !event_retire_locked(slot))
        LOG("[hid] BindNpadStyleSetUpdateEvent slot %d keeps its producer hold for a later shutdown\n", slot);
    pthread_mutex_unlock(&g_input_lock);
}

// InitializeNpad really switches the native sampling mode to ANALOG.  The call returns the PREVIOUS mode,
// so a non-negative return is a success; a negative one is recorded and fails closed, never a silent init.
HLE_FUNC("_ZN2nn3hid14InitializeNpadEv", hid_init_npad) {
    int r;
    (void)c;
    pthread_mutex_lock(&g_input_lock);
    r = input_init_locked();
    pthread_mutex_unlock(&g_input_lock);
    if (r != 0) FATAL("hid: sceCtrlSetSamplingMode(ANALOG) failed (%d)\n", r);
}

// No hardware keyboard is attached: return exactly the SDK's 0x30-byte client state, not its 0x38-byte
// shared-memory ring entry.  SDK detail::GetKeyboardState (0x2642c34) copies two 24-byte halves.  The game's
// 0xda36d4 reserves [sp+0x100, sp+0x130) for that output; eight extra bytes zero its saved r4/r5 and make
// the caller 0xda3b60 dereference a null this+0x120.  No sample progress, key or connected device is invented.
// InitializeKeyboard needs no native service of its own; this is separate from the optional inline IME.
HLE_FUNC("_ZN2nn3hid18InitializeKeyboardEv", hid_init_keyboard) { (void)c; }
HLE_FUNC("_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE", hid_keyboard_state) {
    uint8_t st[NHID_KEYBOARD_SIZE];
    memset(st, 0, sizeof st);
    guest_write(ARG(0), st, NHID_KEYBOARD_SIZE);
}

// ---- the game's own configuration --------------------------------------------------------------------
// SetSupportedNpadIdType stores the ids the game declares.  This adapter's list capacity is NHID_MAX_IDS,
// so a longer list fails closed BEFORE any mutation instead of silently truncating, and a list the bridge
// cannot read is fatal for the same reason: keeping the previous ids and returning void-success would claim
// a configuration the game never asked for.  A count of 0 is a legal empty list (no declared id).  Only
// NpadId 0 has a device, so declaring more ids never pretends that more pads exist.
HLE_FUNC("_ZN2nn3hid22SetSupportedNpadIdTypeEPKjj", hid_set_ids) {
    uint32_t ids[NHID_MAX_IDS];
    uint32_t list = ARG(0);
    uint32_t count = ARG(1);
    uint64_t bytes = (uint64_t)count * 4ull;
    uint32_t bits = 0;

    if (count > NHID_MAX_IDS)
        FATAL("hid: SetSupportedNpadIdType listed %u ids; this adapter holds %u\n", count,
              (unsigned)NHID_MAX_IDS);
    if (count != 0u) {
        mhgu_aot_result r;
        if (list == 0u || (uint64_t)list + bytes > (uint64_t)MHGU_AOT_GUEST_LIMIT)
            FATAL("hid: SetSupportedNpadIdType list %08x+%llu is outside the guest\n", list,
                  (unsigned long long)bytes);
        r = mhgu_aot_read(list, (uint32_t)bytes, ids);  // the bridge checks the real permissions
        if (r.status != MHGU_AOT_OK)
            FATAL("hid: SetSupportedNpadIdType could not read %08x+%llu: status %d platform %d\n", list,
                  (unsigned long long)bytes, (int)r.status, r.platform_error);
    }
    for (uint32_t i = 0; i < count; i++)
        if (ids[i] < NHID_MAX_IDS) bits |= 1u << ids[i];  // an id >= 32 is declared but has no device
    pthread_mutex_lock(&g_input_lock);
    g_supported_ids = bits;  // read and checked in full before this single mutation
    refresh_effective_locked();
    pthread_mutex_unlock(&g_input_lock);
}

// The style set is stored as the REQUESTED mask, intersected with what has a real mapping (FullKey only);
// the effective style is recomputed from it, so a request for nothing but other styles really results in no
// device, and only a real transition is announced.
HLE_FUNC("_ZN2nn3hid24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", hid_set_styles) {
    uint32_t want = ARG(0) & NHID_STYLE_FULLKEY;
    pthread_mutex_lock(&g_input_lock);
    g_supported_styles = want;
    refresh_effective_locked();
    pthread_mutex_unlock(&g_input_lock);
}

// The hold type is the game's own declaration; it is stored only inside the subset this adapter states it
// supports ({0,1}), which is an explicit adapter policy and NOT a claim about the complete SDK enum.  It
// changes no style of the built-in pad, so nothing is announced unless the effective style really moved.
HLE_FUNC("_ZN2nn3hid18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE", hid_set_hold) {
    uint32_t hold = ARG(0);
    if (hold > NHID_HOLD_MAX) FATAL("hid: SetNpadJoyHoldType got unsupported %u\n", hold);
    pthread_mutex_lock(&g_input_lock);
    g_hold_type = hold;
    refresh_effective_locked();
    pthread_mutex_unlock(&g_input_lock);
}
HLE_FUNC("_ZN2nn3hid18GetNpadJoyHoldTypeEv", hid_get_hold) {
    uint32_t hold;
    pthread_mutex_lock(&g_input_lock);
    hold = g_hold_type;
    pthread_mutex_unlock(&g_input_lock);
    RET(hold);
}

// The handheld activation mode is stored only inside the subset this adapter states it supports ({0,1,2}),
// again an explicit adapter policy rather than a proven SDK enum, and it never pretends a second device.
HLE_FUNC("_ZN2nn3hid29SetNpadHandheldActivationModeENS0_26NpadHandheldActivationModeE", hid_set_handheld_mode) {
    uint32_t mode = ARG(0);
    if (mode > NHID_ACTIVATION_MAX) FATAL("hid: SetNpadHandheldActivationMode got unsupported %u\n", mode);
    pthread_mutex_lock(&g_input_lock);
    g_activation_mode = mode;
    refresh_effective_locked();
    pthread_mutex_unlock(&g_input_lock);
}
HLE_FUNC("_ZN2nn3hid29GetNpadHandheldActivationModeEv", hid_get_handheld_mode) {
    uint32_t mode;
    pthread_mutex_lock(&g_input_lock);
    mode = g_activation_mode;
    pthread_mutex_unlock(&g_input_lock);
    RET(mode);
}

// The assignment of the only pad that exists (dual): answered for any id the game asks about, because no
// second device could have a different one.
HLE_FUNC("_ZN2nn3hid20GetNpadJoyAssignmentERKj", hid_joy_assignment) {
    uint32_t mode;
    pthread_mutex_lock(&g_input_lock);
    mode = g_joy_assignment;
    pthread_mutex_unlock(&g_input_lock);
    RET(mode);
}

// The game's own disconnect of the builtin pad is stored and the effective style recomputed: from then on
// the style set is empty and the state attributes stop claiming a connected device, and that transition is
// the real one that gets announced.  Nothing reconnects it, because no API of these thirty does, and no
// external controller hot-plug is claimed.
HLE_FUNC("_ZN2nn3hid14DisconnectNpadERKj", hid_disconnect) {
    uint32_t id = LD32(ARG(0));
    pthread_mutex_lock(&g_input_lock);
    if (id == 0u) g_disconnected = true;  // any other id already has no device, so it changes nothing
    refresh_effective_locked();
    pthread_mutex_unlock(&g_input_lock);
}

// Neither controller-colour overload has a real Vita source for a Switch controller colour (the VitaSDK
// light-bar call drives a paired DS4's LED, which is not this pad), so both report the existing
// R_INVALID_STATE and write nothing; no colour is invented.
HLE_FUNC("_ZN2nn3hid22GetNpadControllerColorEPNS0_19NpadControllerColorERKj", hid_color) { RET(R_INVALID_STATE); }
HLE_FUNC("_ZN2nn3hid22GetNpadControllerColorEPNS0_19NpadControllerColorES2_RKj", hid_color2) { RET(R_INVALID_STATE); }

// ShowControllerSupport needs the controller-support UI, which does not exist here: the existing
// R_INVALID_STATE is returned and the result info stays untouched, so no player count or selected id is
// invented either.
HLE_FUNC("_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE", hid_show_support) {
    RET(R_INVALID_STATE);
}

// ---- six-axis sensors and vibration ------------------------------------------------------------------
// No sensor and no actuator is implemented in this slice, so both handle producers hand out ZERO handles
// and write nothing, and every consumer of a handle rejects one that nobody issued -- as an explicit fatal
// failure, not a zeroed 0x60 state, an identity orientation, a constant "at rest" or a plausible device
// info.  This is a handheld-only statement: no外接 rumble and no Motion is claimed for port 0.
HLE_FUNC("_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", hid_sixaxis_handles) {
    RET(0);  // zero handles: the caller's array keeps whatever the game put in it
}
HLE_FUNC("_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE", hid_sixaxis_start) {
    (void)c;
    unissued("StartSixAxisSensor");
}
HLE_FUNC("_ZN2nn3hid17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE", hid_sixaxis_stop) {
    (void)c;
    unissued("StopSixAxisSensor");
}
HLE_FUNC("_ZN2nn3hid21IsSixAxisSensorAtRestERKNS0_19SixAxisSensorHandleE", hid_sixaxis_rest) {
    (void)c;
    unissued("IsSixAxisSensorAtRest");
}
HLE_FUNC("_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE", hid_sixaxis_state) {
    (void)c;
    unissued("GetSixAxisSensorState");
}

HLE_FUNC("_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", hid_init_vibration) {
    (void)c;
    unissued("InitializeVibrationDevice");
}
HLE_FUNC("_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", hid_vibration_handles) {
    RET(0);  // no actuator exists for the builtin pad: zero handles, nothing written
}
HLE_FUNC("_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE", hid_vibration_info) {
    (void)c;
    unissued("GetVibrationDeviceInfo");
}
HLE_FUNC("_ZN2nn3hid23GetActualVibrationValueEPNS0_14VibrationValueERKNS0_21VibrationDeviceHandleE", hid_vibration_actual) {
    (void)c;
    unissued("GetActualVibrationValue");
}

// ---- the provider's public lifetime ------------------------------------------------------------------
// Deliberately minimal and with no boot caller of its own: InitializeNpad (or any first HLE read) may reach
// the real sampling-mode call lazily, and rt_input_init() is the explicit form of exactly that.  The
// return values are the real ones: 0 for a ready provider, the raw VitaSDK code (< 0) of a failed
// sceCtrlSetSamplingMode, or this provider's own terminal state after shutdown.
int rt_input_init(void) {
    int r;
    pthread_mutex_lock(&g_input_lock);
    r = input_init_locked();
    pthread_mutex_unlock(&g_input_lock);
    return r;
}

bool rt_input_ready(void) {
    bool ready;
    pthread_mutex_lock(&g_input_lock);
    ready = g_sampling_ready;
    pthread_mutex_unlock(&g_input_lock);
    return ready;
}

// Only a real sceCtrl* failure writes the sticky code, and only while the lock is held; a later success
// never clears it, guest-side validation and internal states never write it, and 0 means none happened.
int rt_input_last_error(void) {
    int e;
    pthread_mutex_lock(&g_input_lock);
    e = g_native_error;
    pthread_mutex_unlock(&g_input_lock);
    return e;
}

// Terminal.  A delivered slot releases only its producer hold (the kernel frees an orphan outside its own
// lock) and never closes a guest handle, because the Guest SDK owns and closes it.  A slot whose Attach is
// still pending keeps BOTH the slot and its readable/producer record: shutdown may not guess whether the
// Guest took the handle and may not raw-close a guest number, so it stays terminal, reports the existing
// MHGU_AOT_ERR_BUSY and leaves the real owner reachable instead of returning a false "all clean".  After
// shutdown no getter restarts the provider: it fails closed instead.
int rt_input_shutdown(void) {
    int retained = 0;
    pthread_mutex_lock(&g_input_lock);
    g_shutdown = true;
    bool join = g_poll_started;
    g_poll_started = false;
    g_sampling_ready = false;
    refresh_effective_locked();  // with no live provider the effective style really is 0 now
    for (int i = 0; i < NHID_MAX_EVENTS; i++) {
        if (g_events[i].producer == NULL) continue;
        if (g_events[i].pending) {  // partially or fully attached: the pending root stays reachable
            retained++;
            continue;
        }
        if (!event_retire_locked(i)) retained++;  // unconsumed hold: the slot keeps its real owner
    }
    pthread_mutex_unlock(&g_input_lock);
    if (join && pthread_join(g_poll_thread, NULL) != 0) retained++;
    return retained != 0 ? (int)MHGU_AOT_ERR_BUSY : 0;
}
