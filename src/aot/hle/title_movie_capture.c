/* Original uMovie NV12 capture + reviewed YUV draw bridge.
 *
 * Evidence (MHGU 1.4.0 main, raw guest addresses):
 *   - update 0xb59ac0 uploads the original CPU staging planes at this+0x8c /
 *     this+0x90 to the textures selected at this+0x74[slot] / this+0x80[slot]
 *     with the two f_15efe30 calls whose return addresses are 0xb59c10 (Y,
 *     w*h) and 0xb59c28 (UV, w*h/2).  The slot is this+0xc4 (0..2), the
 *     dimensions are this+0x58/0x5c, and this+0xc8 becomes 1 only on that
 *     upload path.
 *   - draw 0xb5af5c selects the same low Y/UV textures into ctx+0x206c,
 *     ctx+0x2074 and ctx+0x207c.  Its reviewed YUV quad reserves 4*16 bytes
 *     through f_a83f74 (r1=4, r2=16, return address 0xb5b89c), the game writes
 *     four xyuv vertices at the returned address, and f_a82760 is entered with
 *     return address 0xb5b8f4. The alternate branch at 0xb5b13c uses
 *     the same four vertices (0xb5bf20..0xb5bf6c), restores SP/LR
 *     and tail-calls the same submit function at 0xb5bf74.
 *   - uMovie constructor 0xb58c00, player creation 0xb596bc and the
 *     non-deleting destructor 0xb58ffc (the deleting destructor 0xb59128 calls
 *     it) establish/invalidate the identity.  0xb58ffc writes this+0x54 = 0 and
 *     releases the player; the constructor and player creation replace it.
 *
 * The bridge never creates a frame from a decoder queue and never fakes an
 * original call.  Every detour runs fnhook_call_original.  The captured bytes
 * are only published after the original update returned and the original
 * object/player/slot/dimensions/selected textures and this+0xc8 still match the
 * two-plane capture.  A draw snapshot is handed to the sink only when the
 * original context still names the same selected Y/UV textures and the original
 * first YUV vertex call is the reviewed one.
 */

/* Production keeps error reports and the actual capture/submit path.
 * Define MHGU_VERBOSE_PROBES=1 to collect per-call diagnostics. */
#ifndef MHGU_VERBOSE_PROBES
#define MHGU_VERBOSE_PROBES 0
#endif

#include "title_movie_capture.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "aot_memory.h"
#include "rt.h"

/* Original entry points, all MHGU 1.4.0 main guest addresses. */
#define TMC_UPDATE_GUEST 0xB59AC0u
#define TMC_MEMCPY_GUEST 0x15EFE30u
#define TMC_LOCK_GUEST 0xD0A87Cu
#define TMC_DRAW_GUEST 0xB5AF5Cu
#define TMC_VERTEX_GUEST 0xA83F74u
#define TMC_SUBMIT_GUEST 0xA82760u
#define TMC_CTOR_GUEST 0xB58C00u
#define TMC_PLAYER_CREATE_GUEST 0xB596BCu
#define TMC_DTOR_GUEST 0xB58FFCu

/* Reviewed return addresses inside the original update/draw. */
#define TMC_LR_UPDATE_Y 0xB59C10u
#define TMC_LR_UPDATE_UV 0xB59C28u
#define TMC_LR_LOCK_Y 0xB59BD0u
#define TMC_LR_LOCK_UV 0xB59BF0u
#define TMC_LR_VERTEX 0xB5B89Cu
#define TMC_LR_VERTEX_TAIL 0xB5BF20u
#define TMC_LR_SUBMIT 0xB5B8F4u

/* uMovie fields used by the reviewed paths. */
#define TMC_OFF_PLAYER 0x54u
#define TMC_OFF_WIDTH 0x58u
#define TMC_OFF_HEIGHT 0x5Cu
#define TMC_OFF_Y_TEX 0x74u
#define TMC_OFF_UV_TEX 0x80u
#define TMC_OFF_Y_SRC 0x8Cu
#define TMC_OFF_UV_SRC 0x90u
#define TMC_OFF_SLOT 0xC4u
#define TMC_OFF_READY 0xC8u

/* Original draw context texture slots. */
#define TMC_OFF_CTX_Y 0x206Cu
#define TMC_OFF_CTX_UV0 0x2074u
#define TMC_OFF_CTX_UV1 0x207Cu

#define TMC_MAX_WIDTH 960u
#define TMC_MAX_HEIGHT 544u
#define TMC_MAX_Y_BYTES (TMC_MAX_WIDTH * TMC_MAX_HEIGHT)
#define TMC_MAX_NV12_BYTES (TMC_MAX_Y_BYTES + TMC_MAX_Y_BYTES / 2u)
#define TMC_SLOT_COUNT 3u
#define TMC_SCOPE_MAX 4u

typedef enum TmcScopeKind {
    TMC_SCOPE_UPDATE = 1,
    TMC_SCOPE_DRAW = 2
} TmcScopeKind;

typedef struct TmcScope {
    struct TmcScope *prev;
    uint32_t kind;
    uint32_t object;
    uint32_t player;
    bool player_valid;
    bool foreign; /* another object owns the one active identity */
    uint64_t generation;

    /* Update capture. */
    uint32_t slot;
    uint32_t width;
    uint32_t height;
    uint32_t y_tex;
    uint32_t uv_tex;
    uint32_t y_dst;
    uint32_t uv_dst;
    uint32_t y_bytes;
    uint32_t uv_bytes;
    uint32_t y_src;
    uint32_t uv_src;
    bool y_locked;
    bool uv_locked;
    bool lock_seen;
    bool lock_bad;
    bool y_seen;
    bool uv_seen;
    bool owns_writing;
    bool owns_updating;
    bool capture_failed;

    /* Draw capture. */
    uint32_t context;
    uint32_t vertex;
    uint32_t draw_lr;
    uint32_t draw_sp;
    bool tail_quad;
    bool vertex_seen;
    bool quad_done;
} TmcScope;

typedef struct TmcSlot {
    bool valid;
    bool writing;
    bool updating;
    uint32_t readers;
    uint32_t width;
    uint32_t height;
    uint32_t y_bytes;
    uint32_t uv_bytes;
    uint32_t y_tex;
    uint32_t uv_tex;
    uint64_t sequence;
    uint8_t *nv12;
} TmcSlot;

typedef struct TmcState {
    uint32_t player;
    uint32_t slot;
    uint32_t width;
    uint32_t height;
    uint32_t y_tex;
    uint32_t uv_tex;
    uint32_t y_src;
    uint32_t uv_src;
    uint8_t ready;
} TmcState;

typedef struct TmcHook {
    uint32_t guest;
    const char *name;
    void (*detour)(Cpu *c);
} TmcHook;

static pthread_mutex_t g_tmc_lock = PTHREAD_MUTEX_INITIALIZER;
static TmcSlot g_tmc_slots[TMC_SLOT_COUNT];
static uint8_t *g_tmc_pool;
static bool g_tmc_installed;
static bool g_tmc_bound;
/* Round-3 bounded detour-entry observation counters.  Counted even when the candidate
 * proof is false, so "the entry was never reached" and "the entry was reached but the
 * proof failed" stay distinguishable.  Observation only: nothing here feeds a predicate,
 * takes a lock or reads guest memory.  Read without the lock on purpose -- a diagnostic
 * counter must never become a lock-ordering risk on the frame-loss path. */
static uint32_t g_tmc_enter_update;
static uint32_t g_tmc_enter_draw;
static uint32_t g_tmc_enter_vertex;
static uint32_t g_tmc_enter_vertex_cand;
static uint32_t g_tmc_object;
static uint32_t g_tmc_player;
static uint64_t g_tmc_generation = 1u;
static uint64_t g_tmc_sequence;
static TitleMovieCaptureSink g_tmc_sink;
static void *g_tmc_sink_user;

static __thread TmcScope g_tmc_scopes[TMC_SCOPE_MAX];
static __thread TmcScope *g_tmc_top;
static __thread uint32_t g_tmc_depth;

static void tmc_scope_pop(TmcScope *scope);
static void tmc_update_finish(TmcScope *scope, uint32_t object);

static void tmc_lock(void) {
    int rc = pthread_mutex_lock(&g_tmc_lock);
    if (rc != 0) FATAL("title_movie_capture: mutex lock failed (%d)\n", rc);
}

static void tmc_unlock(void) {
    int rc = pthread_mutex_unlock(&g_tmc_lock);
    if (rc != 0) FATAL("title_movie_capture: mutex unlock failed (%d)\n", rc);
}

static bool tmc_add_u32(uint32_t base, uint32_t offset, uint32_t *out) {
    uint64_t sum = (uint64_t)base + (uint64_t)offset;
    if (sum > 0xFFFFFFFFull) return false;
    *out = (uint32_t)sum;
    return true;
}

static bool tmc_rd8(uint32_t guest, uint8_t *out) {
    mhgu_aot_result r = mhgu_aot_read(guest, 1u, out);
    return r.status == MHGU_AOT_OK && r.bytes_completed == 1u;
}

static bool tmc_rd32(uint32_t guest, uint32_t *out) {
    mhgu_aot_result r = mhgu_aot_read(guest, 4u, out);
    return r.status == MHGU_AOT_OK && r.bytes_completed == 4u;
}

static bool tmc_rd32_off(uint32_t base, uint32_t offset, uint32_t *out) {
    uint32_t addr;
    if (!tmc_add_u32(base, offset, &addr)) return false;
    return tmc_rd32(addr, out);
}

static bool tmc_rd8_off(uint32_t base, uint32_t offset, uint8_t *out) {
    uint32_t addr;
    if (!tmc_add_u32(base, offset, &addr)) return false;
    return tmc_rd8(addr, out);
}

static bool tmc_dims_ok(uint32_t width, uint32_t height) {
    uint64_t pixels;
    if (width < 2u || height < 2u) return false;
    if (width > TMC_MAX_WIDTH || height > TMC_MAX_HEIGHT) return false;
    if (((width | height) & 1u) != 0u) return false; /* tight NV12 needs both chroma steps */
    pixels = (uint64_t)width * (uint64_t)height;
    return pixels <= (uint64_t)TMC_MAX_Y_BYTES;
}

static void tmc_state_clear_locked(void) {
    uint32_t i;
    for (i = 0; i < TMC_SLOT_COUNT; i++) g_tmc_slots[i].valid = false;
    g_tmc_bound = false;
    g_tmc_object = 0u;
    g_tmc_player = 0u;
}

static bool tmc_read_state(uint32_t object, TmcState *out) {
    uint32_t slot;
    uint32_t y_tex;
    uint32_t uv_tex;
    uint32_t y_src;
    uint32_t uv_src;
    uint32_t width;
    uint32_t height;
    uint32_t tex_off;
    uint8_t ready;

    memset(out, 0, sizeof *out);
    if (!tmc_rd32_off(object, TMC_OFF_PLAYER, &out->player) ||
        !tmc_rd32_off(object, TMC_OFF_WIDTH, &width) ||
        !tmc_rd32_off(object, TMC_OFF_HEIGHT, &height) ||
        !tmc_rd32_off(object, TMC_OFF_Y_SRC, &y_src) ||
        !tmc_rd32_off(object, TMC_OFF_UV_SRC, &uv_src) ||
        !tmc_rd8_off(object, TMC_OFF_READY, &ready) ||
        !tmc_rd32_off(object, TMC_OFF_SLOT, &slot) || slot >= TMC_SLOT_COUNT ||
        !tmc_add_u32(object, TMC_OFF_Y_TEX + slot * 4u, &tex_off) ||
        !tmc_rd32(tex_off, &y_tex) ||
        !tmc_add_u32(object, TMC_OFF_UV_TEX + slot * 4u, &tex_off) ||
        !tmc_rd32(tex_off, &uv_tex) || !tmc_dims_ok(width, height))
        return false;

    out->slot = slot;
    out->width = width;
    out->height = height;
    out->y_tex = y_tex;
    out->uv_tex = uv_tex;
    out->y_src = y_src;
    out->uv_src = uv_src;
    out->ready = ready;
    return true;
}

static TmcScope *tmc_scope_push(uint32_t kind, uint32_t object) {
    TmcScope *scope;

    tmc_lock();
    if (!g_tmc_installed) {
        tmc_unlock();
        return NULL;
    }
    if (g_tmc_depth >= TMC_SCOPE_MAX) {
        /* A depth overflow cannot be identified safely: drop every TLS scope. */
        g_tmc_depth = 0u;
        g_tmc_top = NULL;
        tmc_unlock();
        return NULL;
    }
    scope = &g_tmc_scopes[g_tmc_depth++];
    memset(scope, 0, sizeof *scope);
    scope->prev = g_tmc_top;
    scope->kind = kind;
    scope->object = object;
    scope->generation = g_tmc_generation;
    tmc_unlock();
    g_tmc_top = scope;
    return scope;
}

static TmcScope *tmc_top_scope(uint32_t kind) {
    TmcScope *scope = g_tmc_top;
    while (scope != NULL) {
        if (scope->kind == kind) return scope;
        scope = scope->prev;
    }
    return NULL;
}

static void tmc_scope_pop(TmcScope *scope) {
    if (scope == NULL || g_tmc_top != scope || g_tmc_depth == 0u) {
        /* Never let a mismatched original return keep a stale TLS capture. */
        g_tmc_depth = 0u;
        g_tmc_top = NULL;
        return;
    }
    g_tmc_top = scope->prev;
    g_tmc_depth--;
}

static void tmc_invalidate_identity(uint32_t object, const char *why) {
    if (object == 0u) return;
    tmc_lock();
    /* Any construction/destruction/player replacement is an identity event:
     * in-flight captures and draws must not publish across it. */
    g_tmc_generation++;
    if (g_tmc_bound && g_tmc_object == object) {
        tmc_state_clear_locked();
        LOG("[title_movie_capture] invalidated uMovie %08x (%s), generation %llu\n", object,
            why, (unsigned long long)g_tmc_generation);
    }
    tmc_unlock();
}

static void tmc_update_scope_identity(TmcScope *scope, uint32_t object) {
    uint32_t player = 0u;
    bool player_ok;

    scope->player_valid = false;
    if (object == 0u) {
        scope->foreign = true;
        return;
    }
    player_ok = tmc_rd32_off(object, TMC_OFF_PLAYER, &player);
    if (player_ok && player != 0u) {
        scope->player = player;
        scope->player_valid = true;
    }

    tmc_lock();
    if (g_tmc_bound && g_tmc_object == object &&
        (!scope->player_valid || player != g_tmc_player)) {
        /* The original +0x54 player identity changed without an observed
         * destructor: the old selected slots cannot be reused. */
        tmc_state_clear_locked();
        g_tmc_generation++;
        LOG("[title_movie_capture] uMovie %08x player changed, generation %llu\n", object,
            (unsigned long long)g_tmc_generation);
    }
    scope->foreign = g_tmc_bound && g_tmc_object != object;
    /* If this entry just retired the old player identity, the new player's
     * first update is allowed to publish against the new generation. */
    scope->generation = g_tmc_generation;
    tmc_unlock();
}

static void tmc_update_detour(Cpu *c) {
    uint32_t object = c->r[0];
    TmcScope *scope = tmc_scope_push(TMC_SCOPE_UPDATE, object);

    g_tmc_enter_update++;
    if (g_tmc_enter_update <= 8u || (g_tmc_enter_update & 63u) == 0u)
        LOG("[title_movie_capture-diag] update detour entry #%u object %08x\n",
            (unsigned)g_tmc_enter_update, (unsigned)object);

    if (scope != NULL) tmc_update_scope_identity(scope, object);
    fnhook_call_original(c, TMC_UPDATE_GUEST);
    if (scope != NULL) tmc_update_finish(scope, object);
    tmc_scope_pop(scope);
}

static void tmc_lock_detour(Cpu *c) {
    TmcScope *scope = tmc_top_scope(TMC_SCOPE_UPDATE);
    uint32_t lr = c->r[14];
    uint32_t out_guest = c->r[0];
    uint32_t texture = c->r[1];
    uint32_t slot = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t selected = 0u;
    uint32_t tex_off;
    uint32_t expected_out = 0u;
    uint32_t sp0 = 0u;
    bool is_y = lr == TMC_LR_LOCK_Y;
    bool is_uv = lr == TMC_LR_LOCK_UV;
    bool good = false;

    if (scope != NULL && (is_y || is_uv) && !scope->foreign && scope->player_valid) {
        good = c->r[2] == 0u && c->r[3] == 3u &&
               tmc_add_u32(c->r[13], is_y ? 0x10u : 0x20u, &expected_out) &&
               out_guest == expected_out && tmc_rd32(c->r[13], &sp0) && sp0 == 0u;
        good = good && tmc_rd32_off(scope->object, TMC_OFF_SLOT, &slot) &&
               slot < TMC_SLOT_COUNT &&
               tmc_rd32_off(scope->object, TMC_OFF_WIDTH, &width) &&
               tmc_rd32_off(scope->object, TMC_OFF_HEIGHT, &height) &&
               tmc_dims_ok(width, height);
        if (good) {
            good = tmc_add_u32(scope->object, (is_y ? TMC_OFF_Y_TEX : TMC_OFF_UV_TEX) + slot * 4u,
                               &tex_off) &&
                   tmc_rd32(tex_off, &selected) && selected != 0u && selected == texture;
        }
        if (good && is_y) {
            good = !scope->y_locked && !scope->uv_locked;
        } else if (good) {
            good = scope->y_locked && scope->slot == slot && scope->width == width &&
                   scope->height == height;
        }
    }

    fnhook_call_original(c, TMC_LOCK_GUEST); /* never replace the texture lock */
    if (scope == NULL || (!is_y && !is_uv)) return;

    scope->lock_seen = true;
    if (!good || !tmc_rd32(out_guest, &out_guest) || out_guest == 0u) {
        TmcState state;
        scope->lock_bad = true;
        /* The original update is already touching this object's textures.
         * Drop any older slot before a concurrent draw can borrow it. */
        tmc_lock();
        if (g_tmc_bound && g_tmc_object == scope->object) {
            if (tmc_read_state(scope->object, &state) && state.slot < TMC_SLOT_COUNT) {
                g_tmc_slots[state.slot].valid = false;
            } else {
                uint32_t i;
                for (i = 0; i < TMC_SLOT_COUNT; i++) g_tmc_slots[i].valid = false;
            }
        }
        tmc_unlock();
        return;
    }
    if (is_y) {
        scope->slot = slot;
        scope->width = width;
        scope->height = height;
        scope->y_tex = texture;
        scope->y_dst = out_guest;
        scope->y_bytes = width * height;
        scope->uv_bytes = scope->y_bytes / 2u;
        scope->y_locked = true;
        /* From the first successful original texture lock until this update
         * returns, a previously published slot is not borrowable.  The
         * original may clear or rewrite those textures on either branch. */
        tmc_lock();
        if (g_tmc_bound && g_tmc_object == scope->object &&
            g_tmc_player == scope->player && !g_tmc_slots[slot].updating) {
            g_tmc_slots[slot].updating = true;
            scope->owns_updating = true;
        }
        tmc_unlock();
    } else {
        scope->uv_tex = texture;
        scope->uv_dst = out_guest;
        scope->uv_locked = true;
    }
}

static bool tmc_capture_plane(TmcScope *scope, bool chroma, uint32_t dst, uint32_t src,
                              uint32_t bytes) {
    TmcState state;
    bool metadata_ok;
    bool slot_free;
    bool bound_ok;
    uint32_t expected;
    uint32_t end = 0u;
    uint8_t *dst_bytes;

    if (scope == NULL || scope->foreign || !scope->player_valid || scope->lock_bad) return false;
    if (chroma) {
        if (!scope->y_seen || scope->uv_seen || !scope->uv_locked) {
            scope->capture_failed = true;
            return false;
        }
    } else {
        /* Both locks precede either memcpy in f_b59ac0. */
        if (scope->y_seen || !scope->y_locked || !scope->uv_locked) {
            scope->capture_failed = true;
            return false;
        }
    }

    tmc_lock();
    metadata_ok = tmc_read_state(scope->object, &state) && state.slot == scope->slot &&
                  state.width == scope->width && state.height == scope->height &&
                  state.y_tex == scope->y_tex && state.uv_tex == scope->uv_tex &&
                  (chroma ? state.uv_src : state.y_src) == src && src != 0u &&
                  (chroma ? scope->uv_dst : scope->y_dst) == dst && dst != 0u;
    expected = chroma ? scope->uv_bytes : scope->y_bytes;
    /* Y reserves a free slot. UV must complete that same reservation. */
    slot_free = scope->slot < TMC_SLOT_COUNT &&
                (chroma ? (scope->owns_writing && g_tmc_slots[scope->slot].writing)
                        : !g_tmc_slots[scope->slot].writing) &&
                g_tmc_slots[scope->slot].readers == 0u &&
                (!g_tmc_slots[scope->slot].updating || scope->owns_updating);
    bound_ok = !g_tmc_bound ||
               (g_tmc_object == scope->object && g_tmc_player == scope->player);
    if (!metadata_ok || expected != bytes || !slot_free || !bound_ok ||
        g_tmc_generation != scope->generation || g_tmc_pool == NULL) {
        scope->capture_failed = true;
        tmc_unlock();
        return false;
    }

    if (!chroma) {
        g_tmc_slots[scope->slot].writing = true;
        scope->owns_writing = true;
    } else if (!g_tmc_slots[scope->slot].writing) {
        scope->capture_failed = true;
        tmc_unlock();
        return false;
    }
    dst_bytes = g_tmc_slots[scope->slot].nv12 + (chroma ? scope->y_bytes : 0u);
    tmc_unlock();

    if (bytes == 0u || !tmc_add_u32(src, bytes - 1u, &end)) {
        scope->capture_failed = true;
        return false;
    }
    {
        mhgu_aot_result read = mhgu_aot_read(src, bytes, dst_bytes);
        if (read.status != MHGU_AOT_OK || read.bytes_completed != bytes) {
            scope->capture_failed = true;
            return false;
        }
    }
    if (chroma) {
        scope->uv_src = src;
        scope->uv_seen = true;
    } else {
        scope->y_src = src;
        scope->y_seen = true;
    }
    return true;
}

static void tmc_memcpy_detour(Cpu *c) {
    TmcScope *scope = tmc_top_scope(TMC_SCOPE_UPDATE);
    uint32_t lr = c->r[14];
    bool is_y = lr == TMC_LR_UPDATE_Y;
    bool is_uv = lr == TMC_LR_UPDATE_UV;

    if (scope != NULL && (is_y || is_uv)) {
        (void)tmc_capture_plane(scope, is_uv, c->r[0], c->r[1], c->r[2]);
    }
    fnhook_call_original(c, TMC_MEMCPY_GUEST);
}

static bool tmc_publish(TmcScope *scope, uint32_t object) {
    TmcState state;
    TmcSlot *slot;
    bool ok = false;

    if (!scope->y_seen || !scope->uv_seen || scope->capture_failed || !scope->owns_writing ||
        scope->slot >= TMC_SLOT_COUNT)
        return false;

    /* All validation reads are host bridge copies, not guest calls; no
     * original function is entered while the capture mutex is held. */
    tmc_lock();
    slot = &g_tmc_slots[scope->slot];
    if (scope->player_valid && tmc_read_state(object, &state) && state.player == scope->player &&
        state.slot == scope->slot && state.width == scope->width &&
        state.height == scope->height && state.y_tex == scope->y_tex &&
        state.uv_tex == scope->uv_tex && state.y_src == scope->y_src &&
        state.uv_src == scope->uv_src && state.ready == 1u && slot->writing &&
        slot->readers == 0u && g_tmc_generation == scope->generation &&
        (!g_tmc_bound || (g_tmc_object == object && g_tmc_player == scope->player))) {
        if (!g_tmc_bound) {
            g_tmc_bound = true;
            g_tmc_object = object;
            g_tmc_player = scope->player;
            LOG("[title_movie_capture] bound uMovie %08x player %08x slot %u (%ux%u)\n",
                object, scope->player, scope->slot, scope->width, scope->height);
        }
        slot->valid = true;
        slot->width = scope->width;
        slot->height = scope->height;
        slot->y_bytes = scope->y_bytes;
        slot->uv_bytes = scope->uv_bytes;
        slot->y_tex = scope->y_tex;
        slot->uv_tex = scope->uv_tex;
        slot->sequence = ++g_tmc_sequence;
        if (scope->owns_updating) {
            slot->updating = false;
            scope->owns_updating = false;
        }
        ok = true;
    } else if (g_tmc_bound && g_tmc_object == object) {
        /* A two-plane attempt that cannot be verified must not leave an older
         * frame available for either the captured slot or the current one. */
        uint32_t current_slot = scope->slot;
        if (scope->slot < TMC_SLOT_COUNT) g_tmc_slots[scope->slot].valid = false;
        if (tmc_read_state(object, &state) && state.slot < TMC_SLOT_COUNT)
            current_slot = state.slot;
        if (current_slot < TMC_SLOT_COUNT) g_tmc_slots[current_slot].valid = false;
    }
    slot->writing = false;
    tmc_unlock();
    return ok;
}

static void tmc_update_finish(TmcScope *scope, uint32_t object) {
    bool published;

    if (scope == NULL || scope->foreign) return;

    published = tmc_publish(scope, object);
    /* Locking both textures without uploading either plane is a warm-up,
     * not a rejected frame. Keep the same invalidation rules below. */
    if (!published && scope->lock_seen && g_tmc_enter_update <= 8u &&
        (scope->lock_bad || scope->capture_failed || scope->y_seen || scope->uv_seen ||
         !scope->y_locked || !scope->uv_locked))
        LOG("[title_movie_capture] upload rejected slot %u lock %u/%u bad %u plane %u/%u failed %u\n",
            scope->slot, scope->y_locked, scope->uv_locked, scope->lock_bad,
            scope->y_seen, scope->uv_seen, scope->capture_failed);
    tmc_lock();
    if (scope->owns_updating && scope->slot < TMC_SLOT_COUNT)
        g_tmc_slots[scope->slot].updating = false;
    if (!published && (scope->lock_seen || scope->capture_failed)) {
        TmcState state;
        if (g_tmc_bound && g_tmc_object == object) {
            if (scope->slot < TMC_SLOT_COUNT) g_tmc_slots[scope->slot].valid = false;
            if (tmc_read_state(object, &state) && state.slot < TMC_SLOT_COUNT) {
                g_tmc_slots[state.slot].valid = false;
            } else {
                uint32_t i;
                for (i = 0; i < TMC_SLOT_COUNT; i++) g_tmc_slots[i].valid = false;
            }
        }
        if (scope->owns_writing && scope->slot < TMC_SLOT_COUNT)
            g_tmc_slots[scope->slot].writing = false;
    }
    tmc_unlock();
}

static void tmc_draw_detour(Cpu *c) {
    uint32_t object = c->r[0];
    uint32_t context = c->r[1];
    TmcScope *scope = tmc_scope_push(TMC_SCOPE_DRAW, object);

    g_tmc_enter_draw++;
    if (g_tmc_enter_draw <= 8u || (g_tmc_enter_draw & 63u) == 0u)
        LOG("[title_movie_capture-diag] draw detour entry #%u object %08x context %08x\n",
            (unsigned)g_tmc_enter_draw, (unsigned)object, (unsigned)context);

    if (scope != NULL) {
        scope->context = context;
        scope->draw_lr = c->r[14];
        scope->draw_sp = c->r[13];
        scope->player_valid = object != 0u && context != 0u &&
                              tmc_rd32_off(object, TMC_OFF_PLAYER, &scope->player) &&
                              scope->player != 0u;
    }
    fnhook_call_original(c, TMC_DRAW_GUEST);
    tmc_scope_pop(scope);
}

static void tmc_vertex_detour(Cpu *c) {
    TmcScope *scope = tmc_top_scope(TMC_SCOPE_DRAW);
    bool tail = c->r[14] == TMC_LR_VERTEX_TAIL;
    bool candidate = scope != NULL && (c->r[14] == TMC_LR_VERTEX || tail) &&
                     c->r[0] == scope->context && c->r[1] == 4u && c->r[2] == 16u;

    g_tmc_enter_vertex++;
    if (candidate) g_tmc_enter_vertex_cand++;
    if (MHGU_VERBOSE_PROBES && (g_tmc_enter_vertex <= 8u || (g_tmc_enter_vertex & 63u) == 0u))
        LOG("[title_movie_capture-diag] vertex detour entry #%u candidate %u scope %u\n",
            (unsigned)g_tmc_enter_vertex, (unsigned)candidate, (unsigned)(scope != NULL));

    fnhook_call_original(c, TMC_VERTEX_GUEST);
    if (candidate && !scope->vertex_seen) {
        scope->tail_quad = tail;
        scope->vertex_seen = true;
        scope->vertex = c->r[0];
    }
}

static bool tmc_read_vertices(uint32_t guest, float out[16]) {
    uint32_t bits[16];
    uint32_t i;
    mhgu_aot_result read;

    if (guest == 0u) return false;
    {
        uint32_t end;
        if (!tmc_add_u32(guest, 16u * 4u - 1u, &end)) return false;
    }
    read = mhgu_aot_read(guest, 16u * 4u, bits);
    if (read.status != MHGU_AOT_OK || read.bytes_completed != 16u * 4u) return false;
    for (i = 0u; i < 16u; i++)
        if ((bits[i] & 0x7F800000u) == 0x7F800000u) return false; /* NaN/Inf is not a real float */
    memcpy(out, bits, 16u * 4u);
    return true;
}

static void tmc_draw_submit(TmcScope *scope, const float vertices[16]) {
    TmcState state;
    TitleMovieCaptureSink sink;
    void *sink_user;
    TitleMovieSnapshot snapshot;
    TmcSlot *slot;
    uint32_t ctx_y;
    uint32_t ctx_uv0;
    uint32_t ctx_uv1;
    bool ok;

    if (scope == NULL || scope->foreign || !scope->player_valid) return;

    memset(&snapshot, 0, sizeof snapshot);
    tmc_lock();
    slot = NULL;
    ctx_y = ctx_uv0 = ctx_uv1 = 0u;
    ok = g_tmc_bound && g_tmc_object == scope->object && g_tmc_player == scope->player &&
         g_tmc_generation == scope->generation && tmc_read_state(scope->object, &state) &&
         state.player == scope->player && state.slot < TMC_SLOT_COUNT &&
         tmc_rd32_off(scope->context, TMC_OFF_CTX_Y, &ctx_y) &&
         tmc_rd32_off(scope->context, TMC_OFF_CTX_UV0, &ctx_uv0) &&
         tmc_rd32_off(scope->context, TMC_OFF_CTX_UV1, &ctx_uv1);
    if (ok) {
        slot = &g_tmc_slots[state.slot];
        ok = slot->valid && !slot->writing && !slot->updating &&
             slot->width == state.width &&
             slot->height == state.height && slot->y_tex == state.y_tex &&
             slot->uv_tex == state.uv_tex && ctx_y == slot->y_tex &&
             ctx_uv0 == slot->uv_tex && ctx_uv1 == slot->uv_tex;
    }
    if (ok) {
        slot->readers++;
        snapshot.guest_movie = scope->object;
        snapshot.guest_player = scope->player;
        snapshot.guest_context = scope->context;
        snapshot.slot = state.slot;
        snapshot.width = slot->width;
        snapshot.height = slot->height;
        snapshot.y = slot->nv12;
        snapshot.y_bytes = slot->y_bytes;
        snapshot.uv = slot->nv12 + slot->y_bytes;
        snapshot.uv_bytes = slot->uv_bytes;
        memcpy(snapshot.vertex_xyuv, vertices, sizeof snapshot.vertex_xyuv);
        snapshot.sequence = slot->sequence;
        snapshot.generation = g_tmc_generation;
        sink = g_tmc_sink;
        sink_user = g_tmc_sink_user;
    } else {
        sink = NULL;
        sink_user = NULL;
    }
    tmc_unlock();

    if (ok) {
        if (sink != NULL) sink(sink_user, &snapshot);
        tmc_lock();
        slot->readers--;
        tmc_unlock();
    }
}

static void tmc_submit_detour(Cpu *c) {
    TmcScope *scope = tmc_top_scope(TMC_SCOPE_DRAW);
    bool candidate = scope != NULL && scope->vertex_seen && !scope->quad_done &&
                     c->r[0] == scope->context &&
                     (scope->tail_quad ? (c->r[14] == scope->draw_lr &&
                                          c->r[13] == scope->draw_sp)
                                       : c->r[14] == TMC_LR_SUBMIT);
    float vertices[16];

    memset(vertices, 0, sizeof vertices);
    if (candidate) {
        /* Only the matching submit for the observed vertex allocation. */
        scope->quad_done = true;
        candidate = tmc_read_vertices(scope->vertex, vertices);
    }
    fnhook_call_original(c, TMC_SUBMIT_GUEST);
    if (candidate) {
        if (g_tmc_enter_vertex_cand <= 3u)
            LOG("[title_movie_capture] submit context %08x tail %u vertex %08x\n",
                scope->context, scope->tail_quad, scope->vertex);
        tmc_draw_submit(scope, vertices);
    }
}

static void tmc_ctor_detour(Cpu *c) {
    tmc_invalidate_identity(c->r[0], "constructor");
    fnhook_call_original(c, TMC_CTOR_GUEST);
}

static void tmc_player_create_detour(Cpu *c) {
    tmc_invalidate_identity(c->r[0], "player create");
    fnhook_call_original(c, TMC_PLAYER_CREATE_GUEST);
}

static void tmc_dtor_detour(Cpu *c) {
    tmc_invalidate_identity(c->r[0], "destructor");
    fnhook_call_original(c, TMC_DTOR_GUEST);
}

static const TmcHook g_tmc_hooks[] = {
    {TMC_UPDATE_GUEST, "<title_movie_capture_update>", tmc_update_detour},
    {TMC_MEMCPY_GUEST, "<title_movie_capture_memcpy>", tmc_memcpy_detour},
    {TMC_LOCK_GUEST, "<title_movie_capture_lock>", tmc_lock_detour},
    {TMC_DRAW_GUEST, "<title_movie_capture_draw>", tmc_draw_detour},
    {TMC_VERTEX_GUEST, "<title_movie_capture_vertex>", tmc_vertex_detour},
    {TMC_SUBMIT_GUEST, "<title_movie_capture_submit>", tmc_submit_detour},
    {TMC_CTOR_GUEST, "<title_movie_capture_ctor>", tmc_ctor_detour},
    {TMC_PLAYER_CREATE_GUEST, "<title_movie_capture_player>", tmc_player_create_detour},
    {TMC_DTOR_GUEST, "<title_movie_capture_dtor>", tmc_dtor_detour},
};

bool title_movie_capture_install(TitleMovieCaptureSink sink, void *user) {
    uint32_t detours[sizeof g_tmc_hooks / sizeof g_tmc_hooks[0]];
    size_t i;

    tmc_lock();
    if (g_tmc_installed) {
        g_tmc_sink = sink;
        g_tmc_sink_user = user;
        tmc_unlock();
        return true;
    }

    if (g_tmc_pool == NULL) {
        size_t bytes = (size_t)TMC_SLOT_COUNT * (size_t)TMC_MAX_NV12_BYTES;
        g_tmc_pool = (uint8_t *)malloc(bytes);
        if (g_tmc_pool == NULL) {
            tmc_unlock();
            LOG("[title_movie_capture] NV12 slot allocation failed: no hook installed\n");
            return false;
        }
        for (i = 0; i < TMC_SLOT_COUNT; i++)
            g_tmc_slots[i].nv12 = g_tmc_pool + i * (size_t)TMC_MAX_NV12_BYTES;
    }

    /* Preflight every original entry before registering or hooking anything. */
    for (i = 0; i < sizeof g_tmc_hooks / sizeof g_tmc_hooks[0]; i++) {
        if (dispatch_lookup(g_tmc_hooks[i].guest) == NULL) {
            LOG("[title_movie_capture] original entry %08x is not a static function: "
                "NOTREADY, no hook installed\n",
                g_tmc_hooks[i].guest);
            tmc_unlock();
            return false;
        }
        if (fnhook_get(g_tmc_hooks[i].guest) != 0u) {
            LOG("[title_movie_capture] entry %08x is already hooked: refusing to chain, "
                "no hook installed\n",
                g_tmc_hooks[i].guest);
            tmc_unlock();
            return false;
        }
    }

    for (i = 0; i < sizeof g_tmc_hooks / sizeof g_tmc_hooks[0]; i++) {
        detours[i] = hle_register(g_tmc_hooks[i].name, g_tmc_hooks[i].detour);
        if (detours[i] == 0u) {
            LOG("[title_movie_capture] hle_register(%s) failed: no hook installed\n",
                g_tmc_hooks[i].name);
            tmc_unlock();
            return false;
        }
    }

    for (i = 0; i < sizeof g_tmc_hooks / sizeof g_tmc_hooks[0]; i++) {
        if (!fnhook_set(g_tmc_hooks[i].guest, detours[i])) {
            size_t j;
            bool clean = true;
            for (j = 0; j < i; j++)
                if (!fnhook_set(g_tmc_hooks[j].guest, 0u)) clean = false;
            LOG("[title_movie_capture] fnhook_set(%08x) failed: rolled back %u hook(s)%s\n",
                g_tmc_hooks[i].guest, (unsigned)i,
                clean ? "" : " (a rollback unset also failed)");
            tmc_unlock();
            return false;
        }
    }

    g_tmc_bound = false;
    g_tmc_object = 0u;
    g_tmc_player = 0u;
    g_tmc_sequence = 0u;
    g_tmc_generation++;
    for (i = 0; i < TMC_SLOT_COUNT; i++) {
        g_tmc_slots[i].valid = false;
        g_tmc_slots[i].writing = false;
        g_tmc_slots[i].updating = false;
        g_tmc_slots[i].readers = 0u;
        g_tmc_slots[i].sequence = 0u;
    }
    g_tmc_sink = sink;
    g_tmc_sink_user = user;
    g_tmc_installed = true;
    tmc_unlock();

    LOG("[title_movie_capture] installed %u hooks; slots=%u max=%ux%u bytes=%u\n",
        (unsigned)(sizeof g_tmc_hooks / sizeof g_tmc_hooks[0]), TMC_SLOT_COUNT, TMC_MAX_WIDTH,
        TMC_MAX_HEIGHT, TMC_MAX_NV12_BYTES);
    return true;
}

void title_movie_capture_set_sink(TitleMovieCaptureSink sink, void *user) {
    tmc_lock();
    g_tmc_sink = sink;
    g_tmc_sink_user = user;
    tmc_unlock();
}

bool title_movie_capture_installed(void) {
    bool installed;
    tmc_lock();
    installed = g_tmc_installed;
    tmc_unlock();
    return installed;
}

/* Round-3 bounded diagnostic dump: detour-entry counters and the bind flag.  Called from
 * title_gui_present's frame-loss dump; observation only.  The two flags are read without
 * g_tmc_lock on purpose: this runs on the frame-loss path and must never become a
 * lock-ordering risk, and a stale diagnostic read cannot change any verdict. */
void title_movie_capture_dump_stats(void) {
    LOG("[title_movie_capture] DUMP: update %u draw %u vertex %u (candidates %u) bound %u "
        "installed %u\n",
        (unsigned)g_tmc_enter_update, (unsigned)g_tmc_enter_draw,
        (unsigned)g_tmc_enter_vertex, (unsigned)g_tmc_enter_vertex_cand,
        (unsigned)g_tmc_bound, (unsigned)g_tmc_installed);
}
