// audout:u / IAudioOut for the original game: the real Vita SceAudioOut consumer.
//
// PROTOCOL BASIS
//   The command table below is adapted from references/MHGURecomp/runtime/services/audio.c
//   (Copyright (c) 2026 Rokk, MIT License): audout:u ListAudioOuts/OpenAudioOut and the real
//   IAudioOut commands 0..13.  The SDL/nanosleep fallback, the silent 4096-byte size-0 default,
//   the queue-full drop, the always-OK default and the "GetPlayedSampleCount from a wall clock"
//   behaviour of that file are deliberately NOT copied.  This is a consumer of the game's own
//   AppendAudioOutBuffer data, not an independent player: it opens no MovieStore, starts no
//   playback clock, writes no WAV and runs no logging probe.
//
// REAL DEVICE
//   One public SceAudioOut MAIN port, 48000 Hz, S16 stereo, 1024 samples per Output call.  The
//   port is explicitly owned by an AudioOut context and released only through the SDK.  Port 0 is
//   a legal return value; it is not treated as an error.  SceAudioOutOutput is blocking and only a
//   negative return is an error: a positive return is never counted as samples, bytes or success
//   beyond "the call returned".  The game's PCM is copied byte-for-byte into a native bounce
//   buffer; a guest VA is never used as a native pointer and a tag is never used as an SDK UID.
//
// SUPPORTED BUFFER GEOMETRY
//   AudioOutBuffer is exactly {next, samples, capacity, size, offset}.  Only next == 0 is accepted.
//   The descriptor must be readable; samples/offset must be in the 32-bit guest space; size must
//   be a positive multiple of one whole 1024-frame stereo block (4096 bytes); offset must be
//   frame-aligned; offset <= capacity and size <= capacity - offset; data+offset+size must not
//   leave the guest space.  The complete data span is probed with mhgu_aot_read before the tag is
//   committed.  A partial tail cannot be submitted to a fixed 1024-frame port without padding, so
//   it is refused before commit rather than padded, dropped or reported as success.
//
// QUEUE / BACKPRESSURE / EVENT
//   64 total active tags are allowed, counting both the queue and the released-but-not-yet-collected
//   list.  Append refuses with R_OUT_OF_RESOURCE at that bound; no tag is ever dropped to make room.
//   A confirmed tag moves to the released list and the native producer event is signalled; the
//   guest's GetReleasedAudioOutBuffers consumes only the tags it really wrote.  RegisterBufferEvent
//   returns one response hold on the same native event through ipc_return_native_event, never a
//   hand-built copy handle.
//
// CLOCK BOUNDARY
//   There is no wall-clock playback claim.  A successful buffered Output adds one 1024-frame block
//   to the port-lifetime submitted_frames count.  GetAudioOutPlayedSampleCount asks the owned port's
//   public sceAudioOutGetRestSample for its real remaining samples and reports a monotonic lower
//   bound max(previous, submitted_frames - remaining).  If remaining exceeds the submission snapshot
//   (a block the SDK accepted but the worker has not booked yet), the previous value is kept instead
//   of allowing unsigned underflow or invented progress.  A successful Output(NULL) drain may
//   confirm all frames submitted at that lock, but never a later submission.  A successful next
//   Output/tag release is not itself called played.  The last tag is still released only after a real
//   drain, never on a timer.
//
// START / STOP / FLUSH / CLOSE
//   Start and Stop synchronize with the worker under the AudioOut mutex.  Stop stops submitting new
//   blocks, drains the one pending block with Output(NULL), and leaves queued tags queued for a later
//   Start; it does not leave a background player running.  Flush follows the real protocol's
//   "release appended and registered buffers" shape: it drains the in-flight block (SceAudioOut has
//   no cancel call), moves every queued tag to the released list and signals the event.  Volume is
//   implemented with sceAudioOutSetVolume, not a constant.  Unknown commands return R_INVALID_ENUM.
//
// FAILURE OWNERS
//   A close/join/drain/ReleasePort/native-event/mutex-destroy failure never frees or forgets the
//   real owner: the AudioOut is parked in an independent pending list and a later Open retries that
//   real close.  A Service is freed only after its on_close callback; the context is not given to a
//   Service that would free it on failure.
#include <assert.h>
#include <malloc.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/audioout.h>

#include "aot_memory.h"
#include "ipc.h"

#define AUDOUT_DEVICE_NAME "DeviceOut"
#define AUDOUT_DEVICE_NAME_BYTES 0x100u
#define AUDOUT_RATE 48000u
#define AUDOUT_CHANNELS 2u
#define AUDOUT_BYTES_PER_FRAME 4u  // S16 stereo
#define AUDOUT_PORT_SAMPLES 1024u
#define AUDOUT_BLOCK_BYTES (AUDOUT_PORT_SAMPLES * AUDOUT_BYTES_PER_FRAME)
#define AUDOUT_MAX_BUFFERS 64u
#define AUDOUT_STATE_STARTED 0u
#define AUDOUT_STATE_STOPPED 1u

static_assert(AUDOUT_BLOCK_BYTES == 4096u, "one S16 stereo 1024-frame block is 4096 bytes");
static_assert(AUDOUT_CHANNELS * sizeof(int16_t) == AUDOUT_BYTES_PER_FRAME,
              "the supported frame is S16 stereo");
static_assert(AUDOUT_DEVICE_NAME_BYTES == 0x100u, "AudioDeviceName is 0x100 bytes");

typedef struct AudOutBuffer {
    uint64_t tag;
    uint32_t samples;  // guest base, validated to the 32-bit guest space
    uint32_t offset;   // byte offset inside samples, frame-aligned
    uint32_t size;     // validated whole-block byte size
    uint32_t blocks;
    uint32_t blocks_done;  // blocks accepted by a real Output, not yet confirmed
} AudOutBuffer;

typedef struct AudioOut {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    pthread_t thread;
    bool lock_init;
    bool cond_init;
    bool thread_created;
    bool thread_joined;
    bool lock_destroyed;
    bool cond_destroyed;

    bool exit;
    bool failed;
    int native_error;  // only a real negative SDK rc, never a fabricated count
    uint32_t state;    // 0 started, 1 stopped (the reference wire values)

    int port;
    bool port_open;
    KEvent *event;  // native producer hold, kept until close really releases it
    bool output_started;
    float volume;  // real SDK volume, initially max per audioout.h

    bool worker_idle;
    bool worker_exited;
    bool flush_req;
    bool flush_ok;

    bool pending;       // one block accepted by Output, awaiting the next real output/drain
    bool pending_last;  // that pending block was the last block of its tag
    uint64_t submitted_frames;  // successful buffered Output blocks, 1024 frames each
    uint64_t reported_frames;   // monotonic conservative consumed lower bound for cmd10

    uint32_t qhead;
    uint32_t qcount;
    AudOutBuffer queue[AUDOUT_MAX_BUFFERS];
    uint64_t released[AUDOUT_MAX_BUFFERS];
    uint32_t released_n;

    // SceAudioOutOutput is the public blocking call; the real device probe reuses one PCM block
    // across calls, so one 64-aligned 4096-byte bounce is the SDK staging rule used here.  The
    // delayed pending flag is tag-transit accounting; cmd10 uses real device remaining samples.
    uint8_t bounce[AUDOUT_BLOCK_BYTES] __attribute__((aligned(64)));

    struct AudioOut *pending_next;  // independent owner list, guarded by g_audout_close_lock
} AudioOut;

static pthread_mutex_t g_audout_close_lock = PTHREAD_MUTEX_INITIALIZER;
static AudioOut *g_audout_pending;

static void audout_io_close(Service *s);
static void audout_io(Service *s, IpcReq *req, IpcResp *resp);
static void *audout_worker(void *arg);

// ---- guest copies --------------------------------------------------------------------------------
// IpcBuf.addr/size are still guest-space uint64 values.  Every access goes through the bridge; no
// G2H/native pointer and no unchecked IN dereference is used for a buffer descriptor.
static bool audout_span(const IpcBuf *b, uint64_t need) {
    if (b == NULL) return false;
    if (b->addr > UINT32_MAX || b->size > UINT32_MAX) return false;
    if (need > b->size) return false;
    if (b->addr > (uint64_t)MHGU_AOT_GUEST_LIMIT) return false;
    if (b->addr + b->size > (uint64_t)MHGU_AOT_GUEST_LIMIT) return false;
    return true;
}

static bool audout_read_guest(uint32_t addr, uint32_t size, void *dst) {
    mhgu_aot_result r = mhgu_aot_read(addr, size, dst);
    return r.status == MHGU_AOT_OK && r.bytes_completed == size;
}

static bool audout_write_guest(uint32_t addr, uint32_t size, const void *src) {
    mhgu_aot_result r = mhgu_aot_write(addr, size, src);
    return r.status == MHGU_AOT_OK && r.bytes_completed == size;
}

static bool audout_zero_guest(uint32_t addr, uint32_t size) {
    uint8_t zero[64] = {0};
    while (size != 0u) {
        uint32_t n = size < (uint32_t)sizeof zero ? size : (uint32_t)sizeof zero;
        if (!audout_write_guest(addr, n, zero)) return false;
        addr += n;
        size -= n;
    }
    return true;
}

// ---- tag accounting (caller holds a->lock, except after the worker has been joined) --------------
// Confirm the one pending block after a real Output/drain.  This is tag-transit accounting, not a
// played-sample claim: the tag moves to released only when its last block was the one confirmed,
// while cmd10 asks the device for its real remaining samples.  The total-active-tag bound makes the
// released ring unable to overflow here; a violation is failClosed, never a silent tag drop.
static bool audout_confirm_pending_locked(AudioOut *a) {
    bool released = false;
    if (!a->pending) return false;

    if (a->pending_last) {
        if (a->qcount == 0u || a->released_n >= AUDOUT_MAX_BUFFERS) {
            a->failed = true;
            a->native_error = 0;
            a->state = AUDOUT_STATE_STOPPED;
            a->worker_idle = false;
            pthread_cond_broadcast(&a->cond);
            LOG("[audout] internal tag accounting failure: a confirmed tag has no released slot\n");
            return false;
        }
        a->released[a->released_n++] = a->queue[a->qhead].tag;
        a->qhead = (a->qhead + 1u) % AUDOUT_MAX_BUFFERS;
        a->qcount--;
        released = true;
    }
    a->pending = false;
    a->pending_last = false;
    return released;
}

static void audout_fail_locked(AudioOut *a, int rc, const char *what) {
    a->failed = true;
    a->native_error = rc;
    a->state = AUDOUT_STATE_STOPPED;
    a->worker_idle = false;
    pthread_cond_broadcast(&a->cond);
    LOG("[audout] %s failed: rc=%d; state stopped, queued tags retained\n", what, rc);
}

// Signal the registered buffer event.  No AudioOut mutex and no other lock is held here; the event
// producer hold lives until after the worker is joined, so the pointer is stable for this call.
static void audout_signal(AudioOut *a) {
    KEvent *ev = a->event;
    if (ev == NULL) return;
    pthread_mutex_lock(&g_klock);
    kernel_signal(ev);
    pthread_mutex_unlock(&g_klock);
}

// ---- worker -------------------------------------------------------------------------------------
// Drain exactly the one pending block.  This is a real blocking SceAudioOutOutput(port, NULL), not
// a sleep or a timer.  Caller is the worker; it holds no AudioOut mutex across the SDK call.
static bool audout_worker_drain(AudioOut *a, bool *released) {
    int port;

    pthread_mutex_lock(&a->lock);
    if (a->exit || a->failed) {
        pthread_mutex_unlock(&a->lock);
        return false;
    }
    if (!a->pending) {
        pthread_mutex_unlock(&a->lock);
        return true;
    }
    port = a->port;
    a->worker_idle = false;
    pthread_mutex_unlock(&a->lock);

    int rc = sceAudioOutOutput(port, NULL);

    pthread_mutex_lock(&a->lock);
    if (rc < 0) {
        audout_fail_locked(a, rc, "sceAudioOutOutput(NULL)");
        pthread_mutex_unlock(&a->lock);
        return false;
    }
    // A complete NULL drain confirms every frame submitted at this lock; later submissions stay
    // outside this known point.
    if (a->submitted_frames > a->reported_frames) a->reported_frames = a->submitted_frames;
    if (a->pending) {
        bool rel = audout_confirm_pending_locked(a);
        if (a->failed) {
            pthread_mutex_unlock(&a->lock);
            return false;
        }
        if (rel) *released = true;
    }
    a->worker_idle = false;
    pthread_mutex_unlock(&a->lock);
    return true;
}

// Flush follows the real IAudioOut shape: drain the one in-flight block (the public SDK has no
// cancel), then move every appended/queued tag to released and signal the buffer event.  Unplayed
// tags are not added to the sample count.
static bool audout_worker_flush(AudioOut *a) {
    bool signal = false;
    int port;

    pthread_mutex_lock(&a->lock);
    if (a->exit || a->failed) {
        a->flush_req = false;
        a->flush_ok = false;
        pthread_cond_broadcast(&a->cond);
        pthread_mutex_unlock(&a->lock);
        return false;
    }
    bool pending = a->pending;
    port = a->port;
    a->worker_idle = false;
    pthread_mutex_unlock(&a->lock);

    if (pending) {
        int rc = sceAudioOutOutput(port, NULL);
        pthread_mutex_lock(&a->lock);
        if (rc < 0) {
            audout_fail_locked(a, rc, "flush drain");
            a->flush_req = false;
            a->flush_ok = false;
            pthread_cond_broadcast(&a->cond);
            pthread_mutex_unlock(&a->lock);
            return false;
        }
        if (a->submitted_frames > a->reported_frames) a->reported_frames = a->submitted_frames;
        if (a->pending) {
            bool rel = audout_confirm_pending_locked(a);
            if (a->failed) {
                a->flush_req = false;
                a->flush_ok = false;
                pthread_cond_broadcast(&a->cond);
                pthread_mutex_unlock(&a->lock);
                return false;
            }
            if (rel) signal = true;
        }
        pthread_mutex_unlock(&a->lock);
    }

    pthread_mutex_lock(&a->lock);
    while (a->qcount > 0u) {
        if (a->released_n >= AUDOUT_MAX_BUFFERS) {
            audout_fail_locked(a, 0, "flush released ring full");
            a->flush_req = false;
            a->flush_ok = false;
            pthread_cond_broadcast(&a->cond);
            pthread_mutex_unlock(&a->lock);
            return false;
        }
        a->released[a->released_n++] = a->queue[a->qhead].tag;
        a->qhead = (a->qhead + 1u) % AUDOUT_MAX_BUFFERS;
        a->qcount--;
        signal = true;
    }
    a->qhead = 0;
    a->pending = false;
    a->pending_last = false;
    a->flush_req = false;
    a->flush_ok = true;
    pthread_cond_broadcast(&a->cond);
    pthread_mutex_unlock(&a->lock);
    if (signal) audout_signal(a);
    return true;
}

static void *audout_worker(void *arg) {
    AudioOut *a = arg;

    for (;;) {
        bool signal = false;

        pthread_mutex_lock(&a->lock);
        if (a->exit || a->failed) {
            pthread_mutex_unlock(&a->lock);
            break;
        }
        if (a->flush_req) {
            pthread_mutex_unlock(&a->lock);
            if (!audout_worker_flush(a)) break;
            continue;
        }

        if (a->state == AUDOUT_STATE_STOPPED) {
            if (!a->pending) {
                a->worker_idle = true;
                pthread_cond_broadcast(&a->cond);
                pthread_cond_wait(&a->cond, &a->lock);
                pthread_mutex_unlock(&a->lock);
                continue;
            }
            pthread_mutex_unlock(&a->lock);
            if (!audout_worker_drain(a, &signal)) break;
            if (signal) audout_signal(a);
            continue;
        }

        // Started.  A pending block from the head tag is confirmed by the next real Output; when
        // the head tag is already fully submitted the next block must come from the following tag,
        // or (no following tag) the last block is confirmed by a real NULL drain.
        if (a->qcount == 0u) {
            if (!a->pending) {
                a->worker_idle = true;
                pthread_cond_broadcast(&a->cond);
                pthread_cond_wait(&a->cond, &a->lock);
                pthread_mutex_unlock(&a->lock);
                continue;
            }
            pthread_mutex_unlock(&a->lock);
            if (!audout_worker_drain(a, &signal)) break;
            if (signal) audout_signal(a);
            continue;
        }

        uint32_t slot = a->qhead;
        AudOutBuffer *cur = &a->queue[slot];
        if (cur->blocks_done >= cur->blocks) {
            if (!a->pending || !a->pending_last) {
                audout_fail_locked(a, 0, "queue head fully submitted without a pending last block");
                pthread_mutex_unlock(&a->lock);
                break;
            }
            if (a->qcount == 1u) {
                pthread_mutex_unlock(&a->lock);
                if (!audout_worker_drain(a, &signal)) break;
                if (signal) audout_signal(a);
                continue;
            }
            slot = (a->qhead + 1u) % AUDOUT_MAX_BUFFERS;
            cur = &a->queue[slot];
            if (cur->blocks_done >= cur->blocks) {
                audout_fail_locked(a, 0, "second queued tag already fully submitted");
                pthread_mutex_unlock(&a->lock);
                break;
            }
        }

        uint32_t block = cur->blocks_done;
        uint32_t addr = cur->samples + cur->offset + block * AUDOUT_BLOCK_BYTES;
        bool last = (block + 1u == cur->blocks);
        mhgu_aot_result rr = mhgu_aot_read(addr, AUDOUT_BLOCK_BYTES, a->bounce);
        if (rr.status != MHGU_AOT_OK || rr.bytes_completed != AUDOUT_BLOCK_BYTES) {
            LOG("[audout] worker: guest block %08x+%u unreadable (status %d copied %u); queue retained\n",
                (unsigned)addr, (unsigned)AUDOUT_BLOCK_BYTES, (int)rr.status,
                (unsigned)rr.bytes_completed);
            audout_fail_locked(a, 0, "guest PCM read");
            pthread_mutex_unlock(&a->lock);
            break;
        }
        a->worker_idle = false;
        int port = a->port;
        pthread_mutex_unlock(&a->lock);

        int rc = sceAudioOutOutput(port, a->bounce);

        pthread_mutex_lock(&a->lock);
        if (rc < 0) {
            audout_fail_locked(a, rc, "sceAudioOutOutput");
            pthread_mutex_unlock(&a->lock);
            break;
        }
        a->output_started = true;
        a->submitted_frames += AUDOUT_PORT_SAMPLES;
        if (a->pending) {
            bool rel = audout_confirm_pending_locked(a);
            if (a->failed) {
                pthread_mutex_unlock(&a->lock);
                break;
            }
            signal = rel;
        }
        // slot still names the tag this block belongs to, including the case where the previous
        // head tag was just released and slot became the new qhead.
        a->queue[slot].blocks_done++;
        a->pending = true;
        a->pending_last = last;
        a->worker_idle = false;
        pthread_mutex_unlock(&a->lock);
        if (signal) audout_signal(a);
    }

    pthread_mutex_lock(&a->lock);
    bool failed = a->failed;
    a->flush_req = false;
    a->flush_ok = false;
    a->worker_exited = true;
    a->worker_idle = false;
    pthread_cond_broadcast(&a->cond);
    pthread_mutex_unlock(&a->lock);
    if (failed) audout_signal(a);  // real producer event wakes a guest blocked on GetReleased
    return NULL;
}

// ---- close / independent pending owners ---------------------------------------------------------
// A failed close must keep every real owner.  The caller serializes attempts with g_audout_close_lock.
static bool audout_close_attempt(AudioOut *a) {
    if (a == NULL) return true;

    if (a->lock_init && !a->lock_destroyed) {
        pthread_mutex_lock(&a->lock);
        a->exit = true;
        if (a->cond_init && !a->cond_destroyed) pthread_cond_broadcast(&a->cond);
        pthread_mutex_unlock(&a->lock);
    } else {
        a->exit = true;
    }

    if (a->thread_created && !a->thread_joined) {
        int rc = pthread_join(a->thread, NULL);
        if (rc != 0) {
            LOG("[audout] close: pthread_join failed (%d); thread/context retained\n", rc);
            return false;
        }
        a->thread_joined = true;
    }

    // After a successful join the worker is gone and the only remaining Output is this real drain.
    bool need_drain = a->port_open && (a->output_started || a->pending);
    if (need_drain) {
        int rc = sceAudioOutOutput(a->port, NULL);
        if (rc < 0) {
            LOG("[audout] close: final drain failed rc=%d; port/context retained\n", rc);
            return false;
        }
        bool locked = a->lock_init && !a->lock_destroyed;
        if (locked) pthread_mutex_lock(&a->lock);
        // A complete NULL drain confirms the submitted count at this lock; later submissions do not
        // exist after the worker was joined.
        if (a->submitted_frames > a->reported_frames) a->reported_frames = a->submitted_frames;
        if (a->pending) (void)audout_confirm_pending_locked(a);
        bool cleared = !a->pending;
        if (locked) pthread_mutex_unlock(&a->lock);
        if (!cleared) {
            LOG("[audout] close: pending block could not be cleared; context retained\n");
            return false;
        }
    }

    if (a->port_open) {
        int rc = sceAudioOutReleasePort(a->port);
        if (rc != 0) {
            LOG("[audout] close: sceAudioOutReleasePort(%d) failed rc=%d; port retained\n", a->port, rc);
            return false;
        }
        a->port_open = false;
    }

    if (a->event != NULL) {
        uint32_t r = kernel_release_native_event(&a->event);
        if (r != R_OK_ || a->event != NULL) {
            LOG("[audout] close: native event release failed (0x%08x); event retained\n", r);
            return false;
        }
    }

    // Destroy the condition before the mutex, and never broadcast a condition that was already
    // destroyed on an earlier partial attempt.
    if (a->cond_init && !a->cond_destroyed) {
        int rc = pthread_cond_destroy(&a->cond);
        if (rc != 0) {
            LOG("[audout] close: pthread_cond_destroy failed (%d); context retained\n", rc);
            return false;
        }
        a->cond_destroyed = true;
    }
    if (a->lock_init && !a->lock_destroyed) {
        int rc = pthread_mutex_destroy(&a->lock);
        if (rc != 0) {
            LOG("[audout] close: pthread_mutex_destroy failed (%d); context retained\n", rc);
            return false;
        }
        a->lock_destroyed = true;
    }
    return true;
}

// Park a context whose real close could not finish.  The Service is allowed to free itself after
// on_close; this list independently owns the AudioOut and its port/thread/event/bounce.
static void audout_retire(AudioOut *a) {
    bool closed;
    if (a == NULL) return;

    pthread_mutex_lock(&g_audout_close_lock);
    closed = audout_close_attempt(a);
    if (!closed) {
        a->pending_next = g_audout_pending;
        g_audout_pending = a;
    }
    pthread_mutex_unlock(&g_audout_close_lock);
    if (closed) free(a);
}

// Called at Open before a new port is requested: retry real closes, never hide a failure.
static void audout_retry_pending(void) {
    AudioOut **link = &g_audout_pending;

    pthread_mutex_lock(&g_audout_close_lock);
    while (*link != NULL) {
        AudioOut *a = *link;
        if (audout_close_attempt(a)) {
            *link = a->pending_next;
            a->pending_next = NULL;
            free(a);
        } else {
            link = &a->pending_next;
        }
    }
    pthread_mutex_unlock(&g_audout_close_lock);
}

static void audout_io_close(Service *s) {
    AudioOut *a = s->state;
    s->state = NULL;
    audout_retire(a);
}

// ---- IAudioOut commands -------------------------------------------------------------------------
static uint32_t audout_start(AudioOut *a) {
    uint32_t result = R_OK_;

    pthread_mutex_lock(&a->lock);
    if (a->failed || a->exit || !a->port_open || !a->thread_created) {
        result = R_INVALID_STATE;
    } else {
        a->state = AUDOUT_STATE_STARTED;
        a->worker_idle = false;
        pthread_cond_broadcast(&a->cond);
    }
    pthread_mutex_unlock(&a->lock);
    return result;
}

static uint32_t audout_stop(AudioOut *a) {
    uint32_t result = R_OK_;

    pthread_mutex_lock(&a->lock);
    if (a->failed || !a->port_open || !a->thread_created) {
        result = R_INVALID_STATE;
    } else {
        a->state = AUDOUT_STATE_STOPPED;
        a->worker_idle = false;
        pthread_cond_broadcast(&a->cond);
        while (!a->worker_idle && !a->failed && !a->worker_exited)
            pthread_cond_wait(&a->cond, &a->lock);
        if (a->failed || a->worker_exited) result = R_INVALID_STATE;
    }
    pthread_mutex_unlock(&a->lock);
    return result;
}

// AppendAudioOutBuffer (cmd 3/7).  Validate the complete descriptor and data span before taking a
// tag slot; a malformed or unsupported buffer is refused, never committed and then silently lost.
static void audout_append(AudioOut *a, IpcReq *req, IpcResp *resp) {
    IpcBuf *b = in_buf(req, 0);
    uint64_t fields[5];
    uint64_t tag;
    uint32_t samples, offset, size, blocks;
    uint64_t data;

    if (req->data == NULL || req->data_size < 8u || !audout_span(b, 0x28u)) {
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return;
    }
    memcpy(&tag, req->data, sizeof tag);
    if (!audout_read_guest((uint32_t)b->addr, 0x28u, fields)) {
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return;
    }
    if (fields[0] != 0u) {
        LOG("[audout] append: linked next=%llx is unsupported\n",
            (unsigned long long)fields[0]);
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        return;
    }
    if (fields[1] > UINT32_MAX || fields[3] > UINT32_MAX || fields[4] > UINT32_MAX) {
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return;
    }
    samples = (uint32_t)fields[1];
    offset = (uint32_t)fields[4];
    size = (uint32_t)fields[3];
    if (size == 0u || (size % AUDOUT_BLOCK_BYTES) != 0u || (offset % AUDOUT_BYTES_PER_FRAME) != 0u) {
        LOG("[audout] append: size=%u offset=%u is not a whole 1024-frame S16 stereo block\n",
            (unsigned)size, (unsigned)offset);
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        return;
    }
    if (fields[4] > fields[2] || (uint64_t)size > fields[2] - fields[4]) {
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        return;
    }
    data = (uint64_t)samples + offset;
    if (data > UINT32_MAX || data + size > (uint64_t)MHGU_AOT_GUEST_LIMIT) {
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return;
    }

    // Prove every byte of the guest PCM span is readable before the tag is committed.
    blocks = size / AUDOUT_BLOCK_BYTES;
    for (uint32_t i = 0; i < blocks; i++) {
        uint64_t at = data + (uint64_t)i * AUDOUT_BLOCK_BYTES;
        uint8_t probe[AUDOUT_BLOCK_BYTES];
        if (at > UINT32_MAX ||
            !audout_read_guest((uint32_t)at, AUDOUT_BLOCK_BYTES, probe)) {
            LOG("[audout] append: guest PCM block %llu is unreadable\n", (unsigned long long)i);
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            return;
        }
    }

    pthread_mutex_lock(&a->lock);
    if (a->failed || a->exit) {
        pthread_mutex_unlock(&a->lock);
        resp->result = R_INVALID_STATE;
        resp_size(resp, 4);
        return;
    }
    if (a->qcount + a->released_n >= AUDOUT_MAX_BUFFERS) {
        pthread_mutex_unlock(&a->lock);
        LOG("[audout] append: %u active tags; refusing without dropping any tag\n",
            (unsigned)(a->qcount + a->released_n));
        resp->result = R_OUT_OF_RESOURCE;
        resp_size(resp, 4);
        return;
    }
    AudOutBuffer *slot = &a->queue[(a->qhead + a->qcount) % AUDOUT_MAX_BUFFERS];
    slot->tag = tag;
    slot->samples = samples;
    slot->offset = offset;
    slot->size = size;
    slot->blocks = blocks;
    slot->blocks_done = 0;
    a->qcount++;
    a->worker_idle = false;
    pthread_cond_broadcast(&a->cond);
    pthread_mutex_unlock(&a->lock);
}

// GetReleasedAudioOutBuffers (cmd 5/8).  The writable range is cleared and the tags are written
// before the released list is consumed; a failed write leaves every tag queued for a retry.
static void audout_get_released(AudioOut *a, IpcReq *req, IpcResp *resp) {
    IpcBuf *b = out_buf(req, 0);
    uint32_t capacity, n;

    if (!audout_span(b, 8u)) {
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return;
    }
    capacity = (uint32_t)(b->size / 8u);
    if (capacity > AUDOUT_MAX_BUFFERS) capacity = AUDOUT_MAX_BUFFERS;

    pthread_mutex_lock(&a->lock);
    if (a->failed && a->released_n == 0u) {
        pthread_mutex_unlock(&a->lock);
        resp->result = R_INVALID_STATE;
        resp_size(resp, 4);
        return;
    }
    n = a->released_n < capacity ? a->released_n : capacity;
    // Only the 64-tag legal prefix is cleared; the SDK reads entry 0 even when n == 0.
    if (!audout_zero_guest((uint32_t)b->addr, capacity * 8u)) {
        pthread_mutex_unlock(&a->lock);
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return;
    }
    if (n != 0u) {
        uint64_t tags[AUDOUT_MAX_BUFFERS];
        for (uint32_t i = 0; i < n; i++) tags[i] = a->released[i];
        if (!audout_write_guest((uint32_t)b->addr, n * 8u, tags)) {
            pthread_mutex_unlock(&a->lock);
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            return;
        }
        if (a->released_n > n)
            memmove(a->released, a->released + n, (a->released_n - n) * sizeof(uint64_t));
        a->released_n -= n;
    }
    pthread_mutex_unlock(&a->lock);

    OUT(uint32_t, 0) = n;
    resp_size(resp, 4);
}

static void audout_contains(AudioOut *a, IpcReq *req, IpcResp *resp) {
    uint64_t tag;
    bool found = false;

    if (req->data == NULL || req->data_size < 8u) {
        resp->result = R_INVALID_STATE;
        resp_size(resp, 4);
        return;
    }
    memcpy(&tag, req->data, sizeof tag);
    pthread_mutex_lock(&a->lock);
    for (uint32_t i = 0; i < a->qcount; i++) {
        if (a->queue[(a->qhead + i) % AUDOUT_MAX_BUFFERS].tag == tag) found = true;
    }
    for (uint32_t i = 0; i < a->released_n; i++) {
        if (a->released[i] == tag) found = true;
    }
    pthread_mutex_unlock(&a->lock);
    OUT(uint8_t, 0) = found ? 1u : 0u;
    resp_size(resp, 1);
}

static void audout_flush(AudioOut *a, IpcResp *resp) {
    bool ok = false;

    pthread_mutex_lock(&a->lock);
    if (a->state == AUDOUT_STATE_STARTED && !a->failed && !a->exit && a->thread_created) {
        a->flush_req = true;
        a->flush_ok = false;
        a->worker_idle = false;
        pthread_cond_broadcast(&a->cond);
        while (a->flush_req && !a->failed && !a->worker_exited)
            pthread_cond_wait(&a->cond, &a->lock);
        if (!a->flush_req) {
            ok = a->flush_ok;
        } else {
            a->flush_req = false;  // worker exited without servicing it
            ok = false;
        }
    }
    pthread_mutex_unlock(&a->lock);

    OUT(uint8_t, 0) = ok ? 1u : 0u;
    resp_size(resp, 1);
}

static void audout_set_volume(AudioOut *a, IpcReq *req, IpcResp *resp) {
    float volume;
    int port;
    int vol[2];
    int rc;

    if (req->data == NULL || req->data_size < 4u) {
        resp->result = R_INVALID_STATE;
        resp_size(resp, 4);
        return;
    }
    memcpy(&volume, req->data, sizeof volume);
    if (!(volume >= 0.0f && volume <= 1.0f)) {  // also rejects NaN
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        return;
    }

    pthread_mutex_lock(&a->lock);
    bool ready = a->port_open && !a->failed && !a->exit;
    port = a->port;
    pthread_mutex_unlock(&a->lock);
    if (!ready) {
        resp->result = R_INVALID_STATE;
        resp_size(resp, 4);
        return;
    }

    // The protocol's f32 is 0..1; SceAudioOut's per-channel volume is 0..SCE_AUDIO_OUT_MAX_VOL.
    vol[0] = vol[1] = (int)(volume * (float)SCE_AUDIO_OUT_MAX_VOL + 0.5f);
    rc = sceAudioOutSetVolume(port,
                              (SceAudioOutChannelFlag)(SCE_AUDIO_VOLUME_FLAG_L_CH |
                                                       SCE_AUDIO_VOLUME_FLAG_R_CH),
                              vol);
    if (rc != 0) {
        LOG("[audout] SetAudioOutVolume: sceAudioOutSetVolume rc=%d\n", rc);
        resp->result = R_INVALID_STATE;
        resp_size(resp, 4);
        return;
    }

    pthread_mutex_lock(&a->lock);
    if (!a->failed && !a->exit) a->volume = volume;
    pthread_mutex_unlock(&a->lock);
}

static void audout_io(Service *s, IpcReq *req, IpcResp *resp) {
    AudioOut *a = s->state;
    if (a == NULL) {
        resp->result = R_INVALID_STATE;
        resp_size(resp, 4);
        return;
    }

    switch (req->cmd) {
    case 0:  // GetAudioOutState
        pthread_mutex_lock(&a->lock);
        OUT(uint32_t, 0) = a->state;
        pthread_mutex_unlock(&a->lock);
        resp_size(resp, 4);
        break;
    case 1:  // Start
        resp->result = audout_start(a);
        if (resp->result != R_OK_) resp_size(resp, 4);
        break;
    case 2:  // Stop
        resp->result = audout_stop(a);
        if (resp->result != R_OK_) resp_size(resp, 4);
        break;
    case 3:  // AppendAudioOutBuffer
    case 7:  // AppendAudioOutBufferAuto
        audout_append(a, req, resp);
        break;
    case 4:  // RegisterBufferEvent
        if (!ipc_return_native_event(resp, a->event)) {
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
        }
        break;
    case 5:  // GetReleasedAudioOutBuffers
    case 8:  // GetReleasedAudioOutBuffersAuto
        audout_get_released(a, req, resp);
        break;
    case 6:  // ContainsAudioOutBuffer
        audout_contains(a, req, resp);
        break;
    case 9:  // GetAudioOutBufferCount
        pthread_mutex_lock(&a->lock);
        OUT(uint32_t, 0) = a->qcount;
        pthread_mutex_unlock(&a->lock);
        resp_size(resp, 4);
        break;
    case 10: {  // GetAudioOutPlayedSampleCount: real device remaining, conservative lower bound
        int port;
        bool ready;
        uint64_t submitted;
        uint64_t reported;

        pthread_mutex_lock(&a->lock);
        port = a->port;
        ready = a->port_open && !a->exit;
        submitted = a->submitted_frames;
        reported = a->reported_frames;
        pthread_mutex_unlock(&a->lock);
        if (!ready) {
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }

        int rest = sceAudioOutGetRestSample(port);
        if (rest < 0) {
            LOG("[audout] GetRestSample port %d rc=%d; no fabricated remaining\n", port, rest);
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }

        pthread_mutex_lock(&a->lock);
        if (a->port_open && !a->exit) {
            uint64_t value = reported;
            // rest is a query-time snapshot.  submitted was captured before the query, so a block
            // accepted by the SDK but not yet booked can make rest larger; keep the old value then.
            if ((uint64_t)rest <= submitted) {
                uint64_t consumed = submitted - (uint64_t)rest;
                if (consumed > value) value = consumed;
            }
            if (value > a->submitted_frames) value = a->submitted_frames;
            if (value > a->reported_frames) a->reported_frames = value;
            reported = a->reported_frames;
        }
        pthread_mutex_unlock(&a->lock);

        OUT(uint64_t, 0) = reported;
        resp_size(resp, 8);
        break;
    }
    case 11:  // FlushAudioOutBuffers
        audout_flush(a, resp);
        break;
    case 12:  // SetAudioOutVolume
        audout_set_volume(a, req, resp);
        break;
    case 13:  // GetAudioOutVolume
        pthread_mutex_lock(&a->lock);
        OUT(float, 0) = a->volume;
        pthread_mutex_unlock(&a->lock);
        resp_size(resp, 4);
        break;
    default:
        LOG("[audout] IAudioOut cmd %u is unsupported\n", (unsigned)req->cmd);
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        break;
    }
}

// ---- audout:u -----------------------------------------------------------------------------------
static void audout_open(IpcReq *req, IpcResp *resp) {
    IpcBuf *name_out;
    AudioOut *a;
    Service *svc;
    uint32_t rate;
    uint16_t channels;
    int port;
    uint32_t er;

    if (req->data == NULL || req->data_size < 6u) {
        resp->result = R_INVALID_STATE;
        resp_size(resp, 4);
        return;
    }
    memcpy(&rate, req->data, sizeof rate);
    memcpy(&channels, req->data + 4u, sizeof channels);
    if (rate == 0u) rate = AUDOUT_RATE;
    if (channels == 0u) channels = (uint16_t)AUDOUT_CHANNELS;
    if (rate != AUDOUT_RATE || channels != (uint16_t)AUDOUT_CHANNELS) {
        LOG("[audout] OpenAudioOut: requested rate=%u channels=%u; only 48000/stereo is supported\n",
            (unsigned)rate, (unsigned)channels);
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        return;
    }

    name_out = out_buf(req, 0);
    if (name_out != NULL && name_out->size != 0u &&
        !audout_span(name_out, AUDOUT_DEVICE_NAME_BYTES)) {
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return;
    }

    audout_retry_pending();

    a = (AudioOut *)memalign(64u, sizeof *a);
    if (a != NULL) memset(a, 0, sizeof *a);
    if (a == NULL) {
        resp->result = R_OUT_OF_RESOURCE;
        resp_size(resp, 4);
        return;
    }
    a->port = -1;
    a->state = AUDOUT_STATE_STOPPED;
    a->volume = 1.0f;
    if (pthread_mutex_init(&a->lock, NULL) != 0) {
        free(a);
        resp->result = R_OUT_OF_RESOURCE;
        resp_size(resp, 4);
        return;
    }
    a->lock_init = true;
    if (pthread_cond_init(&a->cond, NULL) != 0) {
        audout_retire(a);
        resp->result = R_OUT_OF_RESOURCE;
        resp_size(resp, 4);
        return;
    }
    a->cond_init = true;

    port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, (int)AUDOUT_PORT_SAMPLES,
                               (int)AUDOUT_RATE, SCE_AUDIO_OUT_MODE_STEREO);
    if (port < 0) {
        LOG("[audout] OpenAudioOut: sceAudioOutOpenPort rc=%d; refusing open\n", port);
        audout_retire(a);
        resp->result = R_OUT_OF_RESOURCE;
        resp_size(resp, 4);
        return;
    }
    a->port = port;
    a->port_open = true;

    er = kernel_create_native_event(&a->event, NULL);
    if (er != R_OK_ || a->event == NULL) {
        LOG("[audout] OpenAudioOut: native event creation failed (0x%08x)\n", er);
        audout_retire(a);
        resp->result = er == R_OK_ ? R_OUT_OF_RESOURCE : er;
        resp_size(resp, 4);
        return;
    }

    if (pthread_create(&a->thread, NULL, audout_worker, a) != 0) {
        LOG("[audout] OpenAudioOut: worker pthread_create failed\n");
        audout_retire(a);
        resp->result = R_OUT_OF_RESOURCE;
        resp_size(resp, 4);
        return;
    }
    a->thread_created = true;

    if (name_out != NULL && name_out->size != 0u) {
        uint8_t name[AUDOUT_DEVICE_NAME_BYTES] = {0};
        memcpy(name, AUDOUT_DEVICE_NAME, sizeof(AUDOUT_DEVICE_NAME));
        if (!audout_write_guest((uint32_t)name_out->addr, AUDOUT_DEVICE_NAME_BYTES, name)) {
            LOG("[audout] OpenAudioOut: out name write failed; refusing open\n");
            audout_retire(a);
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            return;
        }
    }

    OUT(uint32_t, 0) = AUDOUT_RATE;
    OUT(uint32_t, 4) = AUDOUT_CHANNELS;
    OUT(uint32_t, 8) = 2u;  // PCM16
    OUT(uint32_t, 12) = AUDOUT_STATE_STOPPED;
    resp_size(resp, 16);

    svc = service_new("IAudioOut", audout_io, a);
    if (svc == NULL) {
        audout_retire(a);
        resp->result = R_OUT_OF_RESOURCE;
        resp_size(resp, 4);
        return;
    }
    svc->state = a;
    svc->on_close = audout_io_close;
    ipc_return_object(resp, svc);
    if (resp->failed) {
        LOG("[audout] OpenAudioOut: response could not hold the IAudioOut service\n");
    } else {
        LOG("[audout] opened 48000 Hz stereo on real SceAudioOut port %d\n", port);
    }
}

SERVICE("audout:u", audout_u) {
    (void)s;
    switch (req->cmd) {
    case 0:  // ListAudioOuts
    case 2: {  // ListAudioOutsAuto
        IpcBuf *b = out_buf(req, 0);
        if (b != NULL && b->size >= AUDOUT_DEVICE_NAME_BYTES) {
            uint8_t name[AUDOUT_DEVICE_NAME_BYTES] = {0};
            if (!audout_span(b, AUDOUT_DEVICE_NAME_BYTES)) {
                resp->result = R_INVALID_ADDRESS;
                resp_size(resp, 4);
                break;
            }
            memcpy(name, AUDOUT_DEVICE_NAME, sizeof(AUDOUT_DEVICE_NAME));
            if (!audout_write_guest((uint32_t)b->addr, AUDOUT_DEVICE_NAME_BYTES, name)) {
                resp->result = R_INVALID_ADDRESS;
                resp_size(resp, 4);
                break;
            }
            OUT(uint32_t, 0) = 1u;
        } else {
            OUT(uint32_t, 0) = 0u;  // no name buffer: the real service reports an empty list
        }
        resp_size(resp, 4);
        break;
    }
    case 1:  // OpenAudioOut
    case 3:  // OpenAudioOutAuto
        audout_open(req, resp);
        break;
    default:
        LOG("[audout] audout:u cmd %u is unsupported\n", (unsigned)req->cmd);
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        break;
    }
}
