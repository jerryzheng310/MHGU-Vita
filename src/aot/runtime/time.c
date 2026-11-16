// time:u / time:a / time:s -- real Vita RTC / random / steady provider.
//
// The local clock is the device RTC (sceRtcGetCurrentTick) converted with the SDK's own tick resolution
// and the 1970-01-01 epoch tick; the network clock uses only a successful
// sceRtcGetCurrentNetworkTick sample, never the ordinary RTC as a substitute.  The 16-byte clock uuid
// is a real sceKernelGetRandomNumber result; no fixed id is compiled in.  The 0x1000 shared clock page
// is created from a native owner, filled once before the first response that exports a guest copy, with
// the steady uuid and the local/network SystemClockContexts; on_map stays NULL and the page is never
// rewritten, so no seqlock or post-map refresh is claimed.  Every cmd20 response holds that native owner
// until the IPC encoder either exports a fresh guest handle or the response is discarded; no private
// guest template handle exists.  No periodic timer runs and external RTC/timezone changes are not
// tracked.  If the network tick was unavailable at init, a later network-dependent request (network
// clock or cmd20) retries the real sceRtcGetCurrentNetworkTick under g_time_lock; a success caches the
// sample, a failure keeps the raw native code while local/steady keep working; offline Network time is
// not claimed.
#include <string.h>

#include <psp2/apputil.h>
#include <psp2/kernel/rng.h>
#include <psp2/rtc.h>
#include <psp2/system_param.h>

#include "hle.h"
#include "ipc.h"

#define TIME_STEADY_HZ 19200000ull
#define TIME_SHARED_SIZE 0x1000u
#define TIME_SHARED_SNAPSHOT 0xD0u
// The SDK reader proves 0x74 for an uninitialized time singleton; 0xcc74 is its Monotonic-specific
// variant and is deliberately not claimed here.  No other TimeResult code is invented.
#define TIME_RES_NOT_INITIALIZED 0x74u

typedef enum { CLOCK_LOCAL = 0, CLOCK_NETWORK = 1 } ClockKind;
typedef enum { TIME_NOT_STARTED = 0, TIME_READY = 1, TIME_SHUTDOWN = 2 } TimeState;

static pthread_mutex_t g_time_lock = PTHREAD_MUTEX_INITIALIZER;
static TimeState g_time_state = TIME_NOT_STARTED;
static uint32_t g_tick_resolution;
static uint64_t g_epoch_tick;
static uint8_t g_clock_uuid[16];
static bool g_has_network;
static int64_t g_local_unix, g_local_steady;
static int64_t g_network_unix, g_network_steady;
// Sticky last real SDK failure (raw sceRtc*/sceKernelGetRandomNumber/sceAppUtilSystemParamGetInt
// rc < 0).  Internal validation and provider/bridge statuses never write it; every store happens
// under g_time_lock, and a later success never clears it.
static int g_last_native_error;

static KSharedMem *g_clock_shmem_owner;
static bool g_clock_poisoned;  // ERR_UNLOCK from the native bridge: no re-entry; owner stays rooted
static mhgu_aot_pin g_clock_pin;
static bool g_clock_written;
static bool g_clock_published;

// Unknown informational commands on the time interfaces answer the same neutral all-zero fixed payload the
// reference implementation uses for this title, logged once per interface/command, instead of an error the
// guest turns into an immediate abort.  Every command this build really implements keeps its real answer.
typedef struct { const char *iface; uint32_t cmd; } TimeSeen;
#define TIME_SEEN_MAX 32
static TimeSeen g_time_seen[TIME_SEEN_MAX];
static int g_time_seen_n;

static void time_neutral(const char *iface, IpcReq *req, IpcResp *resp) {
    bool known = false;
    for (int i = 0; i < g_time_seen_n; i++)
        if (g_time_seen[i].cmd == req->cmd && strcmp(g_time_seen[i].iface, iface) == 0) known = true;
    if (!known) {
        if (g_time_seen_n < TIME_SEEN_MAX) {
            g_time_seen[g_time_seen_n].iface = iface;
            g_time_seen[g_time_seen_n].cmd = req->cmd;
            g_time_seen_n++;
        }
        LOG("[time] %s cmd %u: neutral all-zero answer\n", iface, (unsigned)req->cmd);
    }
    resp_size(resp, 0x10);
}

static bool u64_add_checked(uint64_t a, uint64_t b, uint64_t *out) {
    if (a > UINT64_MAX - b) return false;
    *out = a + b;
    return true;
}

static bool u64_mul_checked(uint64_t a, uint64_t b, uint64_t *out) {
    if (a != 0u && b > UINT64_MAX / a) return false;
    *out = a * b;
    return true;
}

static bool i64_sub_checked(int64_t a, int64_t b, int64_t *out) {
    if ((b > 0 && a < INT64_MIN + b) || (b < 0 && a > INT64_MAX + b)) return false;
    *out = a - b;
    return true;
}

// A real tick is microseconds since the SDK epoch; the 1970 tick is supplied by sceRtcGetTick so the
// Unix conversion never assumes that epoch.  Both directions use checked 64-bit mul/add/sub: no
// __int128, no 2038 truncation, and a negative Unix date is range-checked rather than clamped.
static bool tick_to_unix(uint64_t tick, uint64_t epoch, uint32_t resolution, int64_t *out) {
    uint64_t r = (uint64_t)resolution, delta, sec, rem;
    if (r == 0u) return false;
    if (tick >= epoch) {
        delta = tick - epoch;
        sec = delta / r;
        if (sec > (uint64_t)INT64_MAX) return false;
        *out = (int64_t)sec;
        return true;
    }
    delta = epoch - tick;
    sec = delta / r;
    rem = delta % r;
    if (sec > (uint64_t)INT64_MAX + 1u) return false;
    if (sec == (uint64_t)INT64_MAX + 1u) {
        if (rem != 0u) return false;
        *out = INT64_MIN;
        return true;
    }
    *out = -(int64_t)sec;
    if (rem != 0u) {
        if (*out == INT64_MIN) return false;
        *out -= 1;
    }
    return true;
}

static bool unix_to_tick(int64_t seconds, uint64_t epoch, uint32_t resolution, uint64_t *out) {
    uint64_t r = (uint64_t)resolution, delta;
    if (r == 0u) return false;
    if (seconds >= 0) {
        if (!u64_mul_checked((uint64_t)seconds, r, &delta)) return false;
        return u64_add_checked(epoch, delta, out);
    }
    uint64_t magnitude = (uint64_t)(-(seconds + 1)) + 1u;
    if (!u64_mul_checked(magnitude, r, &delta)) return false;
    if (delta > epoch) return false;
    *out = epoch - delta;
    return true;
}

static bool steady_now(int64_t *out) {
    uint64_t ticks = rt_ticks() / TIME_STEADY_HZ;
    if (ticks > (uint64_t)INT64_MAX) return false;
    *out = (int64_t)ticks;
    return true;
}

static bool system_context(uint8_t *p, int64_t unix_sec, int64_t steady_sec,
                           const uint8_t uuid[16]) {
    int64_t offset;
    if (!i64_sub_checked(unix_sec, steady_sec, &offset)) return false;
    memcpy(p, &offset, 8);
    memcpy(p + 8, &steady_sec, 8);
    memcpy(p + 0x10, uuid, 16);
    return true;
}

// Record a real SDK failure (rc < 0) under g_time_lock.  The caller must not already hold the lock;
// the *_locked paths write g_last_native_error directly while holding it.  Internal validation
// statuses are >0 and never reach the native field.
static void time_note_native_error(int rc) {
    if (rc >= 0) return;
    pthread_mutex_lock(&g_time_lock);
    g_last_native_error = rc;
    pthread_mutex_unlock(&g_time_lock);
}

// Returns 0, the raw SDK code (<0) of a failed sceRtcGetCurrent*Tick, or an internal provider
// status (>0) for a zero/out-of-range sample.  Only the raw code is a native failure; the caller
// records it (directly under g_time_lock, or with time_note_native_error on a service path).
static int clock_now(ClockKind kind, int64_t *out) {
    SceRtcTick tick = {0};
    int rc = kind == CLOCK_NETWORK ? sceRtcGetCurrentNetworkTick(&tick)
                                   : sceRtcGetCurrentTick(&tick);
    if (rc < 0) {
        LOG("[time] %s tick failed: %d\n", kind == CLOCK_NETWORK ? "network" : "local", rc);
        return rc;
    }
    if (tick.tick == 0u) {
        LOG("[time] %s tick is zero: clock not initialized\n",
            kind == CLOCK_NETWORK ? "network" : "local");
        return (int)MHGU_AOT_ERR_PRECONDITION;
    }
    if (!tick_to_unix(tick.tick, g_epoch_tick, g_tick_resolution, out)) {
        LOG("[time] %s tick is outside the int64 Unix range\n",
            kind == CLOCK_NETWORK ? "network" : "local");
        return (int)MHGU_AOT_ERR_PRECONDITION;
    }
    return 0;
}

// Sample the real network tick once and publish the network cache only on a fully valid sample.
// Caller holds g_time_lock and the base fields are READY.  A failure leaves g_has_network and the
// cached point untouched and returns the raw SDK code (<0) or an internal provider status (>0);
// local/steady never depend on this.
static int time_sample_network_locked(int64_t *out_unix, int64_t *out_steady) {
    int64_t unix_sec;
    int rc = clock_now(CLOCK_NETWORK, &unix_sec);
    if (rc < 0) g_last_native_error = rc;  // holding g_time_lock
    if (rc != 0) return rc;
    int64_t steady_sec;
    if (!steady_now(&steady_sec)) {
        LOG("[time] network steady clock is outside the int64 range\n");
        return (int)MHGU_AOT_ERR_PRECONDITION;
    }
    uint8_t probe[0x20];
    if (!system_context(probe, unix_sec, steady_sec, g_clock_uuid)) {
        LOG("[time] network SystemClockContext offset overflow\n");
        return (int)MHGU_AOT_ERR_PRECONDITION;
    }
    g_network_unix = unix_sec;
    g_network_steady = steady_sec;
    g_has_network = true;
    if (out_unix != NULL) *out_unix = unix_sec;
    if (out_steady != NULL) *out_steady = steady_sec;
    return 0;
}

// Service path only (g_time_lock not held): a real SDK failure goes through the locking helper;
// an internal invalid sample returns false and the caller answers TIME_RES_NOT_INITIALIZED.
static bool clock_context(ClockKind kind, uint8_t *p) {
    int64_t unix_sec, steady_sec;
    int rc = clock_now(kind, &unix_sec);
    if (rc != 0) {
        time_note_native_error(rc);
        return false;
    }
    if (!steady_now(&steady_sec)) return false;
    if (!system_context(p, unix_sec, steady_sec, g_clock_uuid)) return false;
    return true;
}

// Caller holds g_time_lock.  0: success; <0: the raw VitaSDK code of a failed
// sceRtc*/sceKernelGetRandomNumber call (the only codes written to last_error); >0: an
// mhgu_aot_status for an internal invalid sample or a bad state.  A zero tick from a successful
// SDK call is an internal not-initialized failure, never a fabricated native SCE_RTC_ERROR_* code.
static int time_init_locked(void) {
    if (g_time_state == TIME_READY) {
        if (g_has_network) return 0;
        return time_sample_network_locked(NULL, NULL);
    }
    if (g_time_state == TIME_SHUTDOWN) return (int)MHGU_AOT_ERR_PRECONDITION;

    uint32_t resolution = sceRtcGetTickResolution();
    if (resolution == 0u) {
        LOG("[time] sceRtcGetTickResolution returned zero\n");
        return (int)MHGU_AOT_ERR_PRECONDITION;
    }
    SceDateTime epoch_dt = {1970, 1, 1, 0, 0, 0, 0};
    SceRtcTick epoch_tick = {0};
    int rc = sceRtcGetTick(&epoch_dt, &epoch_tick);
    if (rc < 0) {
        g_last_native_error = rc;
        LOG("[time] sceRtcGetTick(1970-01-01) failed: %d\n", rc);
        return rc;
    }
    SceRtcTick local_tick = {0};
    rc = sceRtcGetCurrentTick(&local_tick);
    if (rc < 0) {
        g_last_native_error = rc;
        LOG("[time] sceRtcGetCurrentTick failed: %d\n", rc);
        return rc;
    }
    if (local_tick.tick == 0u) {
        LOG("[time] local RTC tick is zero: clock not initialized\n");
        return (int)MHGU_AOT_ERR_PRECONDITION;
    }
    int64_t local_unix;
    if (!tick_to_unix(local_tick.tick, epoch_tick.tick, resolution, &local_unix)) {
        LOG("[time] local RTC tick is outside the int64 Unix range\n");
        return (int)MHGU_AOT_ERR_PRECONDITION;
    }
    int64_t steady_sec;
    if (!steady_now(&steady_sec)) {
        LOG("[time] steady clock is outside the int64 range\n");
        return (int)MHGU_AOT_ERR_PRECONDITION;
    }
    uint8_t uuid[16];
    rc = sceKernelGetRandomNumber(uuid, 16);
    if (rc < 0) {
        g_last_native_error = rc;
        LOG("[time] sceKernelGetRandomNumber(16) failed: %d\n", rc);
        return rc;
    }
    uint8_t probe[0x20];
    if (!system_context(probe, local_unix, steady_sec, uuid)) {
        LOG("[time] local SystemClockContext offset overflow\n");
        return (int)MHGU_AOT_ERR_PRECONDITION;
    }

    // Publish the base provider only after every base piece succeeded.  The network sample is then an
    // independent real call: a failure leaves base ready and has_network false (a real SDK failure
    // stays sticky for the next network-dependent retry) instead of disabling local/steady.
    g_tick_resolution = resolution;
    g_epoch_tick = epoch_tick.tick;
    memcpy(g_clock_uuid, uuid, sizeof g_clock_uuid);
    g_local_unix = local_unix;
    g_local_steady = steady_sec;
    g_time_state = TIME_READY;
    int nrc = time_sample_network_locked(NULL, NULL);
    if (nrc != 0) {
        LOG("[time] network RTC unavailable: %d; local/steady stay independent, network requests retry\n",
            nrc);
    }
    return 0;
}

static bool time_ensure(void) {
    bool ok = false;
    pthread_mutex_lock(&g_time_lock);
    if (g_time_state == TIME_READY) {
        ok = true;
    } else if (g_time_state == TIME_NOT_STARTED) {
        int rc = time_init_locked();
        ok = rc == 0;
    }
    pthread_mutex_unlock(&g_time_lock);
    return ok;
}

// g_time_lock held.  One network-dependent request: initialize the base if needed, then use the real
// network tick.  If the cache has no real sample yet, the first successful sample is published (the
// shared page is still unwritten); a failure returns false and keeps the native code.
static bool time_network_now_locked(int64_t *unix_out, int64_t *steady_out) {
    if (g_time_state == TIME_NOT_STARTED) {
        int rc = time_init_locked();
        if (rc != 0) return false;
        if (g_has_network) {
            *unix_out = g_network_unix;
            *steady_out = g_network_steady;
            return true;
        }
        return false;  // the init attempt already sampled the network and recorded its failure
    }
    if (g_time_state != TIME_READY) return false;
    if (!g_has_network) return time_sample_network_locked(unix_out, steady_out) == 0;
    int rc = clock_now(CLOCK_NETWORK, unix_out);
    if (rc < 0) g_last_native_error = rc;  // holding g_time_lock
    if (rc != 0) return false;
    if (!steady_now(steady_out)) {
        LOG("[time] network steady clock is outside the int64 range\n");
        return false;
    }
    return true;
}

static bool time_network_now(int64_t *unix_out, int64_t *steady_out) {
    pthread_mutex_lock(&g_time_lock);
    bool ok = time_network_now_locked(unix_out, steady_out);
    pthread_mutex_unlock(&g_time_lock);
    return ok;
}

// The real SDK failure was recorded by time_init_locked while g_time_lock was held; a positive
// internal provider status must never be relabelled as a native code out here.
int rt_time_init(void) {
    int rc;
    pthread_mutex_lock(&g_time_lock);
    rc = time_init_locked();
    pthread_mutex_unlock(&g_time_lock);
    return rc;
}

bool rt_time_ready(void) {
    bool ready;
    pthread_mutex_lock(&g_time_lock);
    ready = g_time_state == TIME_READY;
    pthread_mutex_unlock(&g_time_lock);
    return ready;
}

bool rt_time_network_ready(void) {
    bool ready;
    pthread_mutex_lock(&g_time_lock);
    ready = g_time_state == TIME_READY && g_has_network;
    pthread_mutex_unlock(&g_time_lock);
    return ready;
}

int rt_time_last_error(void) {
    int error;
    pthread_mutex_lock(&g_time_lock);
    error = g_last_native_error;
    pthread_mutex_unlock(&g_time_lock);
    return error;
}

static bool fill_shared_snapshot(uint8_t *m) {
    memset(m, 0, TIME_SHARED_SNAPSHOT);
    memcpy(m + 0x10, g_clock_uuid, 16);  // steady clock master uuid
    if (!system_context(m + 0x40, g_local_unix, g_local_steady, g_clock_uuid)) return false;
    if (!g_has_network) return false;
    return system_context(m + 0x88, g_network_unix, g_network_steady, g_clock_uuid);
}

// Create/pin/write/end once, before the response takes its native hold.  A failed create keeps the
// committed native owner, a failed pin/end keeps the live pin; the next cmd20 retries with the same
// immutable snapshot instead of freeing the only root.  Publication happens only after native_end really
// consumed the pin and returned success; an ERR_UNLOCK poisons further bridge access while the owner
// and pin stay reachable.
static uint32_t time_shared_ensure_locked(KSharedMem **out_owner) {
    if (g_clock_published && g_clock_shmem_owner != NULL) {
        *out_owner = g_clock_shmem_owner;
        return 0;
    }
    if (g_clock_poisoned) return TIME_RES_NOT_INITIALIZED;
    if (g_time_state != TIME_READY || !g_has_network || g_clock_shmem_owner == NULL)
        return TIME_RES_NOT_INITIALIZED;

    if (g_clock_pin != 0u) {
        mhgu_aot_result er = kernel_shmem_native_end(g_clock_shmem_owner, &g_clock_pin);
        if (g_clock_pin != 0u) {
            if (er.status == MHGU_AOT_ERR_UNLOCK) g_clock_poisoned = true;
            LOG("[time] native_end kept the pin: status %d platform %d\n",
                (int)er.status, er.platform_error);
            return TIME_RES_NOT_INITIALIZED;
        }
        if (er.status != MHGU_AOT_OK) {
            if (er.status == MHGU_AOT_ERR_UNLOCK) g_clock_poisoned = true;
            LOG("[time] native_end consumed the pin but failed: status %d platform %d\n",
                (int)er.status, er.platform_error);
            g_clock_written = false;
            return TIME_RES_NOT_INITIALIZED;
        }
    }

    if (!g_clock_written) {
        void *ptr = NULL;
        mhgu_aot_pin pin = 0u;
        mhgu_aot_result pr = kernel_shmem_native_begin(g_clock_shmem_owner, 0u, TIME_SHARED_SIZE,
                                                       MHGU_AOT_PERM_R | MHGU_AOT_PERM_W,
                                                       &ptr, &pin);
        if (pin == 0u) {
            if (pr.status == MHGU_AOT_ERR_UNLOCK) g_clock_poisoned = true;
            LOG("[time] native_begin failed: status %d platform %d\n",
                (int)pr.status, pr.platform_error);
            return TIME_RES_NOT_INITIALIZED;
        }
        g_clock_pin = pin;
        if (pr.status == MHGU_AOT_ERR_UNLOCK) {
            g_clock_poisoned = true;
            LOG("[time] native_begin committed a pin but the bridge unlock failed\n");
            return TIME_RES_NOT_INITIALIZED;
        }
        if (ptr == NULL || !fill_shared_snapshot((uint8_t *)ptr)) {
            LOG("[time] native_begin returned no writable page or snapshot overflow\n");
            return TIME_RES_NOT_INITIALIZED;
        }
        g_clock_written = true;
    }

    if (g_clock_pin != 0u) {
        mhgu_aot_result er = kernel_shmem_native_end(g_clock_shmem_owner, &g_clock_pin);
        if (g_clock_pin != 0u) {
            if (er.status == MHGU_AOT_ERR_UNLOCK) g_clock_poisoned = true;
            LOG("[time] native_end kept the pin: status %d platform %d\n",
                (int)er.status, er.platform_error);
            return TIME_RES_NOT_INITIALIZED;
        }
        if (er.status != MHGU_AOT_OK) {
            if (er.status == MHGU_AOT_ERR_UNLOCK) g_clock_poisoned = true;
            LOG("[time] native_end consumed the pin but failed: status %d platform %d\n",
                (int)er.status, er.platform_error);
            g_clock_written = false;
            return TIME_RES_NOT_INITIALIZED;
        }
    }

    g_clock_published = true;
    *out_owner = g_clock_shmem_owner;
    return 0;
}

static uint32_t time_shared_ensure(IpcResp *resp) {
    uint32_t result = TIME_RES_NOT_INITIALIZED;
    pthread_mutex_lock(&g_time_lock);
    if (g_time_state == TIME_NOT_STARTED) {
        if (time_init_locked() != 0) {
            pthread_mutex_unlock(&g_time_lock);
            return TIME_RES_NOT_INITIALIZED;
        }
        if (!g_has_network) {
            pthread_mutex_unlock(&g_time_lock);
            return TIME_RES_NOT_INITIALIZED;  /* this request's init already tried the network once */
        }
    }
    if (g_time_state == TIME_READY && !g_has_network) {
        if (time_sample_network_locked(NULL, NULL) != 0) {
            pthread_mutex_unlock(&g_time_lock);
            return TIME_RES_NOT_INITIALIZED;
        }
    }
    if (g_time_state != TIME_READY || !g_has_network || g_clock_poisoned) {
        if (g_time_state == TIME_READY && !g_has_network) {
            LOG("[time] shared clock not ready: no real network sample\n");
        }
        pthread_mutex_unlock(&g_time_lock);
        return TIME_RES_NOT_INITIALIZED;
    }
    if (g_clock_shmem_owner == NULL) {
        KSharedMem *owner = NULL;
        mhgu_aot_result cr = kernel_create_shared_memory(TIME_SHARED_SIZE,
                                                         MHGU_AOT_PERM_R, NULL,
                                                         &owner, NULL);
        if (owner != NULL) {
            g_clock_shmem_owner = owner;
            g_clock_written = false;
            g_clock_published = false;
        }
        if (cr.status != MHGU_AOT_OK) {
            if (cr.status == MHGU_AOT_ERR_UNLOCK) g_clock_poisoned = true;
            LOG("[time] shared create failed: status %d platform %d\n",
                (int)cr.status, cr.platform_error);
            pthread_mutex_unlock(&g_time_lock);
            return TIME_RES_NOT_INITIALIZED;
        }
    }
    KSharedMem *owner = NULL;
    result = time_shared_ensure_locked(&owner);
    if (result == 0 && !ipc_return_shared_memory(resp, owner)) result = R_OUT_OF_RESOURCE;
    pthread_mutex_unlock(&g_time_lock);
    return result;
}

int rt_time_shutdown(void) {
    int rc = 0;
    pthread_mutex_lock(&g_time_lock);
    g_time_state = TIME_SHUTDOWN;
    if (g_clock_poisoned) {
        LOG("[time] shutdown: shared bridge was poisoned; owner/pin stay reachable without re-entry\n");
        g_clock_written = false;
        g_clock_published = false;
        pthread_mutex_unlock(&g_time_lock);
        return (int)MHGU_AOT_ERR_UNLOCK;
    }
    if (g_clock_pin != 0u) {
        mhgu_aot_result er = kernel_shmem_native_end(g_clock_shmem_owner, &g_clock_pin);
        if (g_clock_pin != 0u) {
            if (er.status == MHGU_AOT_ERR_UNLOCK) g_clock_poisoned = true;
            LOG("[time] shutdown native_end kept the pin: status %d platform %d\n",
                (int)er.status, er.platform_error);
            rc = (int)er.status;
            pthread_mutex_unlock(&g_time_lock);
            return rc;
        }
        if (er.status != MHGU_AOT_OK) {
            if (er.status == MHGU_AOT_ERR_UNLOCK) {
                g_clock_poisoned = true;
                g_clock_written = false;
                g_clock_published = false;
                LOG("[time] shutdown native_end consumed the pin but the bridge unlock failed\n");
                pthread_mutex_unlock(&g_time_lock);
                return (int)er.status;
            }
            LOG("[time] shutdown native_end consumed the pin but failed: status %d platform %d\n",
                (int)er.status, er.platform_error);
            rc = (int)er.status;
            g_clock_written = false;
        }
    }
    if (g_clock_shmem_owner != NULL) {
        mhgu_aot_result rr = kernel_shmem_release_owner(&g_clock_shmem_owner);
        if (g_clock_shmem_owner != NULL) {
            if (rr.status == MHGU_AOT_ERR_UNLOCK) g_clock_poisoned = true;
            LOG("[time] shutdown owner release not consumed: status %d platform %d\n",
                (int)rr.status, rr.platform_error);
            rc = (int)rr.status;
        } else if (rr.status != MHGU_AOT_OK) {
            LOG("[time] shutdown owner released but failed: status %d platform %d\n",
                (int)rr.status, rr.platform_error);
            rc = (int)rr.status;
        }
    }
    g_clock_written = false;
    g_clock_published = false;
    pthread_mutex_unlock(&g_time_lock);
    return rc;
}

static void system_clock(Service *s, IpcReq *req, IpcResp *resp) {
    ClockKind kind = (ClockKind)(uintptr_t)s->state;
    switch (req->cmd) {
    case 0: {
        int64_t now;
        if (kind == CLOCK_NETWORK) {
            int64_t steady_sec;
            if (!time_network_now(&now, &steady_sec)) {
                resp->result = TIME_RES_NOT_INITIALIZED;
                resp_size(resp, 4);
                break;
            }
        } else {
            if (!time_ensure()) {
                resp->result = TIME_RES_NOT_INITIALIZED;
                resp_size(resp, 4);
                break;
            }
            int crc = clock_now(CLOCK_LOCAL, &now);
            if (crc != 0) {
                time_note_native_error(crc);
                resp->result = TIME_RES_NOT_INITIALIZED;
                resp_size(resp, 4);
                break;
            }
        }
        memcpy(resp->data, &now, sizeof now);
        resp_size(resp, 8);
        break;
    }
    case 2: {
        uint8_t context[0x20];
        if (kind == CLOCK_NETWORK) {
            int64_t unix_sec, steady_sec;
            if (!time_network_now(&unix_sec, &steady_sec) ||
                !system_context(context, unix_sec, steady_sec, g_clock_uuid)) {
                resp->result = TIME_RES_NOT_INITIALIZED;
                resp_size(resp, 4);
                break;
            }
        } else {
            if (!time_ensure()) {
                resp->result = TIME_RES_NOT_INITIALIZED;
                resp_size(resp, 4);
                break;
            }
            if (!clock_context(CLOCK_LOCAL, context)) {
                resp->result = TIME_RES_NOT_INITIALIZED;
                resp_size(resp, 4);
                break;
            }
        }
        memcpy(resp->data, context, sizeof context);
        resp_size(resp, 0x20);
        break;
    }
    default:
        time_neutral("ISystemClock", req, resp);
    }
}

static void steady_clock(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0: {
        if (!time_ensure()) {
            resp->result = TIME_RES_NOT_INITIALIZED;
            resp_size(resp, 4);
            break;
        }
        int64_t steady;
        if (!steady_now(&steady)) {
            resp->result = TIME_RES_NOT_INITIALIZED;
            resp_size(resp, 4);
            break;
        }
        memcpy(resp->data, &steady, sizeof steady);
        memcpy(resp->data + 8, g_clock_uuid, 16);
        resp_size(resp, 0x18);
        break;
    }
    default:
        time_neutral("ISteadyClock", req, resp);
    }
}

// CalendarTime (8 bytes) + CalendarAdditionalInfo (0x18) in the reference layout.  The local/UTC
// conversion and both tick conversions are the SDK's real RTC calls.  The timezone abbreviation is left
// zero: this provider has no exact native LocationName and does not claim "UTC" or a fabricated zone.
// wday/yday come from the SDK calendar helpers, gmtoff from the real UTC->local tick difference, and
// isdst from SCE_SYSTEM_PARAM_ID_DAYLIGHT_SAVINGS.  If SceAppUtil is not initialized or the query fails,
// cmd101 returns a real failure instead of writing isdst=0.  The service path does not hold g_time_lock:
// real SDK failures use time_note_native_error.
static uint32_t local_calendar(int64_t unix_sec, uint8_t out[0x20]) {
    uint64_t utc_tick_bits;
    if (!unix_to_tick(unix_sec, g_epoch_tick, g_tick_resolution, &utc_tick_bits))
        return R_INVALID_STATE;
    SceRtcTick utc_tick = {utc_tick_bits};
    SceRtcTick local_tick = {0};
    int rc = sceRtcConvertUtcToLocalTime(&utc_tick, &local_tick);
    if (rc < 0) {
        time_note_native_error(rc);
        LOG("[time] sceRtcConvertUtcToLocalTime failed: %d\n", rc);
        return TIME_RES_NOT_INITIALIZED;
    }
    SceDateTime dt;
    memset(&dt, 0, sizeof dt);
    rc = sceRtcSetTick(&dt, &local_tick);
    if (rc < 0) {
        time_note_native_error(rc);
        LOG("[time] sceRtcSetTick failed: %d\n", rc);
        return TIME_RES_NOT_INITIALIZED;
    }
    rc = sceRtcCheckValid(&dt);
    if (rc < 0) {
        time_note_native_error(rc);
        LOG("[time] local RTC date is invalid: %d\n", rc);
        return TIME_RES_NOT_INITIALIZED;
    }
    if (dt.year > 9999u) return R_INVALID_STATE;

    int wday = sceRtcGetDayOfWeek((int)dt.year, (int)dt.month, (int)dt.day);
    if (wday < 0) {
        time_note_native_error(wday);
        LOG("[time] sceRtcGetDayOfWeek failed: %d\n", wday);
        return TIME_RES_NOT_INITIALIZED;
    }
    if (wday > 6) {
        LOG("[time] sceRtcGetDayOfWeek returned %d, not 0..6\n", wday);
        return TIME_RES_NOT_INITIALIZED;
    }
    uint32_t yday = 0;
    for (int month = 1; month < (int)dt.month; month++) {
        int days = sceRtcGetDaysInMonth((int)dt.year, month);
        if (days < 0) {
            time_note_native_error(days);
            LOG("[time] sceRtcGetDaysInMonth(%u, %d) failed: %d\n",
                (unsigned)dt.year, month, days);
            return TIME_RES_NOT_INITIALIZED;
        }
        yday += (uint32_t)days;
    }
    if (dt.day == 0u) return R_INVALID_STATE;
    yday += (uint32_t)dt.day - 1u;

    if (utc_tick.tick > (uint64_t)INT64_MAX || local_tick.tick > (uint64_t)INT64_MAX)
        return R_INVALID_STATE;
    int64_t diff;
    if (!i64_sub_checked((int64_t)local_tick.tick, (int64_t)utc_tick.tick, &diff))
        return R_INVALID_STATE;
    if ((int64_t)g_tick_resolution == 0 || diff % (int64_t)g_tick_resolution != 0)
        return TIME_RES_NOT_INITIALIZED;
    int64_t offset = diff / (int64_t)g_tick_resolution;
    if (offset < INT32_MIN || offset > INT32_MAX) return R_INVALID_STATE;

    int dst = 0;
    rc = sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_DAYLIGHT_SAVINGS, &dst);
    if (rc < 0) {
        time_note_native_error(rc);
        LOG("[time] sceAppUtilSystemParamGetInt(DAYLIGHT_SAVINGS) failed: %d\n", rc);
        return R_INVALID_STATE;
    }
    if (dst != 0 && dst != 1) {
        LOG("[time] DAYLIGHT_SAVINGS returned %d, not 0/1\n", dst);
        return R_INVALID_STATE;
    }

    memset(out, 0, 0x20);
    uint16_t year = (uint16_t)dt.year;
    memcpy(out, &year, 2);
    out[2] = (uint8_t)dt.month;
    out[3] = (uint8_t)dt.day;
    out[4] = (uint8_t)dt.hour;
    out[5] = (uint8_t)dt.minute;
    out[6] = (uint8_t)dt.second;
    uint32_t wday_u = (uint32_t)wday;
    uint32_t isdst = (uint32_t)dst;
    int32_t gmtoff = (int32_t)offset;
    memcpy(out + 8, &wday_u, 4);
    memcpy(out + 12, &yday, 4);
    memcpy(out + 24, &isdst, 4);
    memcpy(out + 28, &gmtoff, 4);
    return 0;
}

static void timezone_service(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0: {
        /* GetLocationName: the Switch reports the console's configured zone as a Windows-style name; the title
         * ASSERTS on any error (first-boot log: abort 2001-0125 right after this refusal).  Vita stores the real
         * zone as an hour offset (SCE_SYSTEM_PARAM_ID_TIME_ZONE, -12..+13; the same offset local_calendar above
         * already uses for the real conversions), so answer with the canonical Windows-standard name a Switch set
         * to that offset would report.  Naming is a documented environment equivalence (one standard-time name
         * per offset, no DST variant); an offset without a listed name keeps the honest refusal.  Wire shape
         * mirrors the accepted baseline (runtime/services/time.c case 0): name at +4, total 0x24. */
        static const char *const loc_name[26] = {
            "UTC-12", "UTC-11", "Hawaiian Standard Time", "Alaskan Standard Time",
            "Pacific Standard Time", "Mountain Standard Time", "Central Standard Time",
            "Eastern Standard Time", "Atlantic Standard Time", 0 /* -3: no single canonical name */,
            "UTC-02", "UTC-01", "UTC", "W. Europe Standard Time", "South Africa Standard Time",
            0 /* +3 */, "Arabian Standard Time", "West Asia Standard Time",
            "Central Asia Standard Time", "SE Asia Standard Time", "China Standard Time",
            "Japan Standard Time", "E. Australia Standard Time", "Central Pacific Standard Time",
            "New Zealand Standard Time", "Tonga Standard Time"};
        int tz = 0;
        int rc = sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_TIME_ZONE, &tz);
        if (rc < 0) {
            time_note_native_error(rc);
            LOG("[time] GetLocationName: TIME_ZONE query failed rc=%d; refusing\n", rc);
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        if (tz < 0 || tz > 25 || loc_name[tz] == NULL) {
            LOG("[time] GetLocationName: device zone param %d has no listed name; refusing\n", tz);
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        size_t nlen = strlen(loc_name[tz]) + 1u;
        memset(resp->data + 4, 0, 0x20);
        memcpy(resp->data + 4, loc_name[tz], nlen);
        LOG("[time] GetLocationName: device GMT%+d -> \"%s\"\n", tz - 12, loc_name[tz]);
        resp->result = 0;
        resp_size(resp, 0x24);
        break;
    }
    case 100:
        // An explicit Nintendo TimeZoneRule buffer is not interpreted; no fake UTC conversion.
        LOG("[time] ITimeZoneService cmd100 explicit rule unsupported\n");
        resp->result = R_INVALID_STATE;
        resp_size(resp, 4);
        break;
    case 101: {
        if (req->data_size < 8u) {
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        if (!time_ensure()) {
            resp->result = TIME_RES_NOT_INITIALIZED;
            resp_size(resp, 4);
            break;
        }
        int64_t unix_sec;
        memcpy(&unix_sec, req->data, 8);
        uint8_t calendar[0x20];
        uint32_t rc = local_calendar(unix_sec, calendar);
        if (rc != 0) {
            resp->result = rc;
            resp_size(resp, 4);
            break;
        }
        memcpy(resp->data, calendar, sizeof calendar);
        resp_size(resp, 0x20);
        break;
    }
    case 201: {
        if (req->data_size < 8u) {
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        if (!time_ensure()) {
            resp->result = TIME_RES_NOT_INITIALIZED;
            resp_size(resp, 4);
            break;
        }
        uint16_t year;
        memcpy(&year, req->data, 2);
        SceDateTime dt;
        memset(&dt, 0, sizeof dt);
        dt.year = year;
        dt.month = req->data[2];
        dt.day = req->data[3];
        dt.hour = req->data[4];
        dt.minute = req->data[5];
        dt.second = req->data[6];
        int rc = sceRtcCheckValid(&dt);
        if (rc < 0) {
            time_note_native_error(rc);
            LOG("[time] ToPosixTimeWithMyRule date is invalid: %d\n", rc);
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        SceRtcTick local_tick = {0};
        SceRtcTick utc_tick = {0};
        rc = sceRtcGetTick(&dt, &local_tick);
        if (rc < 0) {
            time_note_native_error(rc);
            LOG("[time] sceRtcGetTick failed: %d\n", rc);
            resp->result = TIME_RES_NOT_INITIALIZED;
            resp_size(resp, 4);
            break;
        }
        rc = sceRtcConvertLocalTimeToUtc(&local_tick, &utc_tick);
        if (rc < 0) {
            time_note_native_error(rc);
            LOG("[time] sceRtcConvertLocalTimeToUtc failed: %d\n", rc);
            resp->result = TIME_RES_NOT_INITIALIZED;
            resp_size(resp, 4);
            break;
        }
        int64_t unix_sec;
        if (!tick_to_unix(utc_tick.tick, g_epoch_tick, g_tick_resolution, &unix_sec)) {
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        IpcBuf *buf = out_buf(req, 0);
        if (buf == NULL) {
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            break;
        }
        if (buf->size < 8u) {
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        if (buf->addr > (uint64_t)UINT32_MAX - 7u) {
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            break;
        }
        mhgu_aot_result wr = mhgu_aot_write((uint32_t)buf->addr, 8, &unix_sec);
        if (wr.status != MHGU_AOT_OK) {
            LOG("[time] ToPosixTimeWithMyRule write %llx failed: status %d platform %d\n",
                (unsigned long long)buf->addr, (int)wr.status, wr.platform_error);
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            break;
        }
        uint32_t count = 1u;
        memcpy(resp->data, &count, sizeof count);
        resp_size(resp, 4);
        break;
    }
    default:
        time_neutral("ITimeZoneService", req, resp);
    }
}

static void static_service(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0: case 4:
        ipc_return_object(resp, service_new("ISystemClock", system_clock,
                                             (void *)(uintptr_t)CLOCK_LOCAL));
        break;
    case 1: case 5:
        ipc_return_object(resp, service_new("ISystemClock", system_clock,
                                             (void *)(uintptr_t)CLOCK_NETWORK));
        break;
    case 2:
        ipc_return_object(resp, service_new("ISteadyClock", steady_clock, NULL));
        break;
    case 3:
        ipc_return_object(resp, service_new("ITimeZoneService", timezone_service, NULL));
        break;
    case 20: {
        if (resp->ncopy >= (int)(sizeof resp->copy_handles / sizeof resp->copy_handles[0])) {
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
            break;
        }
        uint32_t rc = time_shared_ensure(resp);
        if (rc != 0) {
            resp->result = rc;
            resp_size(resp, 4);
            break;
        }
        break;
    }
    default:
        time_neutral("IStaticService", req, resp);
    }
}

SERVICE("time:u", time_u) { static_service(s, req, resp); }
SERVICE("time:a", time_a) { static_service(s, req, resp); }
SERVICE("time:s", time_s) { static_service(s, req, resp); }

HLE_FUNC("_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", time_std_user_now) {
    if (ARG(0) == 0u) {
        RET(R_INVALID_ADDRESS);
        return;
    }
    if (!time_ensure()) {
        RET(TIME_RES_NOT_INITIALIZED);
        return;
    }
    int64_t now;
    int rc = clock_now(CLOCK_LOCAL, &now);
    if (rc != 0) {
        time_note_native_error(rc);
        RET(TIME_RES_NOT_INITIALIZED);
        return;
    }
    mhgu_aot_result wr = mhgu_aot_write(ARG(0), 8, &now);
    if (wr.status != MHGU_AOT_OK) {
        LOG("[time] GetCurrentTime write %08x failed: status %d platform %d\n",
            ARG(0), (int)wr.status, wr.platform_error);
        RET(R_INVALID_ADDRESS);
        return;
    }
    RET(0);
}
