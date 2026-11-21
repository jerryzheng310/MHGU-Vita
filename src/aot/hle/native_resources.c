/* Original ARC resource-factory entry bridge for native CPU LMT/GUI/GMD members.
 *
 * The hook is installed only by native_resources_install() from boot, after
 * dispatch_init() and before the game's main thread.  Inside the detour:
 *   - every call whose LR is not the original ARC loader return address
 *     0xd3a7c0 is run through the untouched original factory;
 *   - a matched call reads exactly the original 80-byte entry key from r3 and
 *     accepts the reviewed LMT/GUI/GMD type hashes on the shared memory-stream
 *     path, plus SPK on its separate borrowed-stream path;
 *   - the reviewed native_cpu_store provider supplies the complete, SHA-256
 *     verified member; the guest destination is the game's own _Znwj buffer;
 *   - an original MtMemoryStream is created, its default owned 4 KiB buffer is
 *     cleaned with the original non-deleting cleanup, and the verified guest
 *     buffer is attached non-owning with the original external ctor;
 *   - the original factory itself is entered through fnhook_call_original, so
 *     its manager/typehandler/name/cache/refcount and the real fifth stack
 *     argument are the caller's, not helper state.
 *
 * Ownership is per bounded host context.  The context owns the store handle,
 * the guest _Znwj buffer and the original stream; guest callbacks always run
 * outside the context mutex with a complete Cpu saved/restored.  On an unknown
 * cleanup failure the concrete root stays in its used context slot: it is not
 * freed, dropped, reused or retried.  Pre-factory failures return 0 and log
 * NOTREADY.  Post-factory cleanup never fabricates an error from a no-status
 * original destructor, and the original factory R0 is propagated unchanged.
 *
 * For the reviewed SPK CPU profile (key type hash 0x02358e1a) a separate branch
 * runs before the LMT allocation path: the native member is preverified into a
 * 16 KiB host scratch buffer, reopened for serving, and the original borrowed
 * ARC entry stream in r1 (owned by the caller, never closed or deleted here) is
 * bound to a Read detour while the original factory runs.  That detour serves
 * the declared bytes from the native store in 16 KiB chunks; a read/status,
 * guest write or progress failure latches 0 and is never written to the guest.
 * SPK creates no _Znwj temp, MtMemoryStream, cleanup, attach or fifth argument.
 *
 * LMT, GUI and GMD share that memory-stream branch; the only difference is the
 * expected store kind.  GUI/GMD members were strict-inflated and header-checked
 * by the host stage, then their original parsers consume the attached stream
 * synchronously through Size/Read and copy or parse into their own storage.  The
 * bridge neither parses nor changes the payload and does not call GUI/GMD
 * GPU-ready or a new menu/render implementation; TEX and every other type stay
 * unsupported.
 *
 * This is not an ARC parser and not a second HLE provider: there is no runtime
 * decompression, no virtual RomFS, no new namespace, no RootReady and no
 * GPU/queue/present claim.  Only the reviewed LMT/SPK/GUI/GMD native CPU
 * profiles are accepted.
 */
#include "native_resources.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../../platform/vita/native_cpu_store.h"
#include "rt.h"

#define NR_FACTORY_GUEST 0xDCA65Cu
#define NR_READ_GUEST 0xD394A8u
#define NR_LOADER_LR 0xD3A7C0u
#define NR_LOAD_GUEST 0xD49E78u
#define NR_FINALIZE_GUEST 0x20107Cu

#define NR_STREAM_CREATE 0xA38494u
#define NR_STREAM_CLEANUP 0xA38634u
#define NR_STREAM_ATTACH 0xA385E8u
#define NR_STREAM_CLOSE 0xA38758u
#define NR_STREAM_DELETE 0xA38688u
#define NR_STREAM_IS_OPEN 0xA386F8u
#define NR_STREAM_READ 0xA38798u
#define NR_STREAM_SIZE 0xA39D00u
#define NR_STREAM_BYTES 0x1Cu
/* The original external-memory ctor call site raw 0x3cf2d0 passes r3 = 1:
 * bit 0 makes the stream readable, bit 2 (owned) stays clear and +8 stays 0. */
#define NR_STREAM_FLAGS 1u

#define NR_LMT_TYPE_HASH 0x76820D81u
#define NR_SPK_TYPE_HASH 0x02358E1Au
#define NR_GUI_TYPE_HASH 0x22948394u
#define NR_GMD_TYPE_HASH 0x242BB29Au
#define NR_DECLARED_MASK 0x1FFFFFFFu
#define NR_CHUNK_BYTES 16384u
#define NR_CONTEXTS 64u

typedef struct NrRoot {
    bool used;
    bool busy;
    bool store_owned;
    bool temp_owned;
    bool stream_owned;
    bool input_borrowed;
    bool read_failed;
    NativeCpuStore *store;
    uint32_t temp;
    uint32_t temp_bytes;
    uint32_t stream;
    uint32_t input_stream;
    uint32_t epoch;
    uint64_t read_consumed;
    uint32_t profile;
} NrRoot;

typedef struct NrReadBinding {
    NrRoot *ctx;
    uint32_t input_stream;
    uint32_t epoch;
} NrReadBinding;

typedef struct NrApi {
    uint32_t znew;
    uint32_t zdel;
} NrApi;

static NrRoot g_nr_roots[NR_CONTEXTS];
static pthread_mutex_t g_nr_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_nr_installed;
static __thread NrReadBinding g_nr_binding;
static uint32_t g_nr_epoch;

static void nr_lock(void) {
    int rc = pthread_mutex_lock(&g_nr_lock);
    if (rc != 0) FATAL("native_resources: mutex lock failed (%d)\n", rc);
}

static void nr_unlock(void) {
    int rc = pthread_mutex_unlock(&g_nr_lock);
    if (rc != 0) FATAL("native_resources: mutex unlock failed (%d)\n", rc);
}

static uint32_t nr_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static const char *nr_kind_name(uint32_t kind) {
    switch (kind) {
    case NATIVE_CPU_STORE_KIND_LMT: return "LMT";
    case NATIVE_CPU_STORE_KIND_SPK: return "SPK";
    case NATIVE_CPU_STORE_KIND_GUI: return "GUI";
    case NATIVE_CPU_STORE_KIND_GMD: return "GMD";
    default: return "unknown";
    }
}

/* LMT/GUI/GMD share the original MtMemoryStream path; SPK does not. */
static bool nr_small_kind_for_type(uint32_t type_hash, uint32_t *out_kind) {
    if (type_hash == NR_LMT_TYPE_HASH) {
        *out_kind = NATIVE_CPU_STORE_KIND_LMT;
        return true;
    }
    if (type_hash == NR_GUI_TYPE_HASH) {
        *out_kind = NATIVE_CPU_STORE_KIND_GUI;
        return true;
    }
    if (type_hash == NR_GMD_TYPE_HASH) {
        *out_kind = NATIVE_CPU_STORE_KIND_GMD;
        return true;
    }
    return false;
}

static bool nr_require_entry(uint32_t addr, const char *name) {
    if (dispatch_lookup(addr) == NULL) {
        LOG("[native_resources] original %s entry %08x is not a static function: NOTREADY\n",
            name, addr);
        return false;
    }
    return true;
}

static bool nr_api_resolve(NrApi *api) {
    uint32_t znew;
    uint32_t zdel;

    memset(api, 0, sizeof *api);
    if (!nr_require_entry(NR_FACTORY_GUEST, "ARC factory") ||
        !nr_require_entry(NR_LOAD_GUEST, "LMT Load") ||
        !nr_require_entry(NR_FINALIZE_GUEST, "LMT Finalize") ||
        !nr_require_entry(NR_STREAM_CREATE, "MtMemoryStream create") ||
        !nr_require_entry(NR_STREAM_CLEANUP, "MtMemoryStream cleanup") ||
        !nr_require_entry(NR_STREAM_ATTACH, "MtMemoryStream attach") ||
        !nr_require_entry(NR_STREAM_CLOSE, "MtMemoryStream close") ||
        !nr_require_entry(NR_STREAM_DELETE, "MtMemoryStream delete") ||
        !nr_require_entry(NR_STREAM_IS_OPEN, "MtMemoryStream is-open") ||
        !nr_require_entry(NR_STREAM_READ, "MtMemoryStream read") ||
        !nr_require_entry(NR_STREAM_SIZE, "MtMemoryStream size"))
        return false;
    znew = loader_find_symbol("_Znwj");
    zdel = loader_find_symbol("_ZdlPv");
    if (znew == 0u || zdel == 0u || dispatch_lookup(znew) == NULL ||
        dispatch_lookup(zdel) == NULL) {
        LOG("[native_resources] original _Znwj/_ZdlPv pair is unavailable: NOTREADY; "
            "no guest allocation\n");
        return false;
    }
    api->znew = znew;
    api->zdel = zdel;
    return true;
}

static bool nr_context_acquire(NrRoot **out) {
    size_t i;

    *out = NULL;
    nr_lock();
    for (i = 0u; i < (size_t)NR_CONTEXTS; i++) {
        if (!g_nr_roots[i].used) {
            NrRoot *ctx = &g_nr_roots[i];
            memset(ctx, 0, sizeof *ctx);
            ctx->used = true;
            ctx->busy = true;
            ctx->epoch = ++g_nr_epoch;
            if (ctx->epoch == 0u)
                ctx->epoch = ++g_nr_epoch;
            nr_unlock();
            *out = ctx;
            return true;
        }
    }
    nr_unlock();
    LOG("[native_resources] bounded root contexts are exhausted (%u): NOTREADY; "
        "no resource fabricated\n", NR_CONTEXTS);
    return false;
}

static bool nr_context_finish(NrRoot *ctx) {
    bool store;
    bool temp;
    bool stream;

    nr_lock();
    /* Borrowed input is caller-owned: never close/delete/retain it here. */
    ctx->input_stream = 0u;
    ctx->input_borrowed = false;
    ctx->read_failed = false;
    ctx->profile = 0u;
    store = ctx->store_owned;
    temp = ctx->temp_owned;
    stream = ctx->stream_owned;
    if (!store && !temp && !stream)
        memset(ctx, 0, sizeof *ctx);
    else
        ctx->busy = false;
    nr_unlock();
    if (store || temp || stream) {
        LOG("[native_resources] NOTREADY: retained concrete roots store=%d temp=%d "
            "(%08x/%u) stream=%d (%08x); no free/drop/reuse/retry\n",
            store ? 1 : 0, temp ? 1 : 0, ctx->temp, ctx->temp_bytes, stream ? 1 : 0,
            ctx->stream);
        return false;
    }
    return true;
}

static uint32_t nr_guest_call(Cpu *c, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2,
                              uint32_t a3) {
    Cpu saved = *c;
    uint32_t ret;

    c->r[0] = a0;
    c->r[1] = a1;
    c->r[2] = a2;
    c->r[3] = a3;
    c->r[14] = 0u;
    c->pc = fn;
    /* Exact original entry, not an override: the same bypass the factory uses. */
    fnhook_call_original(c, fn);
    ret = c->r[0];
    *c = saved;
    return ret;
}

static bool nr_guest_rw_span(uint32_t guest, uint32_t bytes) {
    mhgu_aot_region_info info;
    mhgu_aot_result result;

    if (guest == 0u || bytes == 0u || bytes > NATIVE_CPU_STORE_MAX_MEMBER_BYTES) return false;
    if ((uint64_t)guest + (uint64_t)bytes > MHGU_AOT_GUEST_LIMIT) return false;
    result = mhgu_aot_query(guest, &info);
    if (result.status != MHGU_AOT_OK) return false;
    if ((info.perm & (MHGU_AOT_PERM_R | MHGU_AOT_PERM_W)) !=
        (MHGU_AOT_PERM_R | MHGU_AOT_PERM_W))
        return false;
    if ((uint64_t)guest + (uint64_t)bytes >
        (uint64_t)info.guest + (uint64_t)info.size)
        return false;
    return true;
}

static bool nr_read_key(uint32_t guest, uint8_t key[NATIVE_CPU_STORE_KEY_BYTES]) {
    mhgu_aot_result result =
        mhgu_aot_read(guest, NATIVE_CPU_STORE_KEY_BYTES, key);

    if (result.status != MHGU_AOT_OK ||
        result.bytes_completed != NATIVE_CPU_STORE_KEY_BYTES) {
        LOG("[native_resources] full 80-byte entry key read at %08x failed: status %d "
            "copied %u; NOTREADY\n", guest, (int)result.status, result.bytes_completed);
        return false;
    }
    return true;
}

static bool nr_read_fifth(const Cpu *c, uint8_t fifth[4]) {
    mhgu_aot_result result = mhgu_aot_read(c->r[13], 4u, fifth);

    if (result.status != MHGU_AOT_OK || result.bytes_completed != 4u) {
        LOG("[native_resources] fifth stack argument at sp=%08x is not readable: status %d "
            "copied %u; NOTREADY\n", c->r[13], (int)result.status, result.bytes_completed);
        return false;
    }
    return true;
}

static bool nr_write_fifth(const Cpu *c, const uint8_t fifth[4]) {
    mhgu_aot_result result = mhgu_aot_write(c->r[13], 4u, fifth);

    if (result.status != MHGU_AOT_OK || result.bytes_completed != 4u) {
        LOG("[native_resources] fifth stack argument restore at sp=%08x failed: status %d "
            "copied %u; NOTREADY\n", c->r[13], (int)result.status, result.bytes_completed);
        return false;
    }
    return true;
}

static bool nr_check_info(const NativeCpuStoreInfo *info,
                          const uint8_t key[NATIVE_CPU_STORE_KEY_BYTES],
                          uint32_t declared, uint32_t kind) {
    uint64_t max_bytes;
    uint32_t type_hash;

    if (info->status != NATIVE_CPU_STORE_STATUS_OK ||
        info->state != NATIVE_CPU_STORE_STATE_READY || !info->snapshot_valid ||
        info->verified || info->hash_finalized)
        return false;
    if (kind == NATIVE_CPU_STORE_KIND_LMT) {
        type_hash = NR_LMT_TYPE_HASH;
        max_bytes = (uint64_t)NATIVE_CPU_STORE_MAX_MEMBER_BYTES;
    } else if (kind == NATIVE_CPU_STORE_KIND_SPK) {
        type_hash = NR_SPK_TYPE_HASH;
        max_bytes = (uint64_t)NATIVE_CPU_STORE_MAX_SPK_MEMBER_BYTES;
    } else if (kind == NATIVE_CPU_STORE_KIND_GUI) {
        type_hash = NR_GUI_TYPE_HASH;
        max_bytes = (uint64_t)NATIVE_CPU_STORE_MAX_MEMBER_BYTES;
    } else if (kind == NATIVE_CPU_STORE_KIND_GMD) {
        type_hash = NR_GMD_TYPE_HASH;
        max_bytes = (uint64_t)NATIVE_CPU_STORE_MAX_MEMBER_BYTES;
    } else {
        return false;
    }
    if (info->kind != kind || info->row_flags != 0u ||
        info->type_hash != type_hash)
        return false;
    if (info->catalog_rows == 0u || info->catalog_flags != 1u) return false;
    if (info->expected_bytes != (uint64_t)declared ||
        info->declared_size != declared)
        return false;
    if (info->expected_bytes == 0u || info->expected_bytes > max_bytes)
        return false;
    if ((nr_rd32(key + 72u) & NR_DECLARED_MASK) != declared) return false;
    if (memcmp(info->source_key, key, NATIVE_CPU_STORE_KEY_BYTES) != 0) return false;
    return true;
}

static void nr_close_store(NrRoot *ctx) {
    NativeCpuStore *store;
    NativeCpuStoreStatus status;

    if (!ctx->store_owned) return;
    store = ctx->store;
    status = native_cpu_store_close(&store);
    if (status == NATIVE_CPU_STORE_STATUS_OK && store == NULL) {
        ctx->store = NULL;
        ctx->store_owned = false;
        return;
    }
    ctx->store = store;
    ctx->store_owned = store != NULL;
    LOG("[native_resources] store close did not release (status %d ptr %p): actual owner "
        "retained; NOTREADY\n", (int)status, (void *)store);
}

static void nr_free_temp(NrRoot *ctx, Cpu *c, const NrApi *api) {
    uint32_t temp;

    if (!ctx->temp_owned) return;
    temp = ctx->temp;
    if (temp == 0u) {
        ctx->temp_owned = false;
        ctx->temp_bytes = 0u;
        return;
    }
    if (api->zdel == 0u || dispatch_lookup(api->zdel) == NULL) {
        LOG("[native_resources] original _ZdlPv is unavailable; guest temp %08x retained\n",
            temp);
        return;
    }
    (void)nr_guest_call(c, api->zdel, temp, 0u, 0u, 0u);
    LOG("[native_resources] original _ZdlPv(%08x) released the guest temp\n", temp);
    ctx->temp = 0u;
    ctx->temp_owned = false;
    ctx->temp_bytes = 0u;
}

static void nr_delete_stream(NrRoot *ctx, Cpu *c) {
    uint32_t stream;

    if (!ctx->stream_owned) return;
    stream = ctx->stream;
    if (ctx->input_borrowed && stream == ctx->input_stream) {
        LOG("[native_resources] borrowed ARC entry stream %08x is never closed/deleted "
            "by the bridge\n", stream);
        return;
    }
    if (stream == 0u) {
        ctx->stream_owned = false;
        return;
    }
    if (dispatch_lookup(NR_STREAM_CLOSE) == NULL ||
        dispatch_lookup(NR_STREAM_DELETE) == NULL) {
        LOG("[native_resources] original stream close/delete is unavailable; stream %08x "
            "retained\n", stream);
        return;
    }
    (void)nr_guest_call(c, NR_STREAM_CLOSE, stream, 0u, 0u, 0u);
    (void)nr_guest_call(c, NR_STREAM_DELETE, stream, 0u, 0u, 0u);
    LOG("[native_resources] original stream close/delete(%08x) released the stream\n",
        stream);
    ctx->stream = 0u;
    ctx->stream_owned = false;
}

static bool nr_spk_preverify(const uint8_t key[NATIVE_CPU_STORE_KEY_BYTES],
                             uint32_t declared, NrRoot *ctx) {
    uint8_t scratch[NR_CHUNK_BYTES];
    NativeCpuStore *store = NULL;
    NativeCpuStoreInfo info;
    NativeCpuStoreStatus status;
    uint64_t expected;
    uint64_t total = 0u;

    status = native_cpu_store_open_key(key, &store);
    if (status != NATIVE_CPU_STORE_STATUS_OK || store == NULL) {
        if (store != NULL) {
            ctx->store = store;
            ctx->store_owned = true;
        }
        LOG("[native_resources] SPK preverify open failed (status %d, out %p): "
            "NOTREADY\n", (int)status, (void *)store);
        return false;
    }
    status = native_cpu_store_get_info(store, &info);
    if (status != NATIVE_CPU_STORE_STATUS_OK ||
        !nr_check_info(&info, key, declared, NATIVE_CPU_STORE_KIND_SPK)) {
        LOG("[native_resources] SPK preverify metadata mismatch: status %d kind %u "
            "type %08x expected %llu declared %u: NOTREADY\n", (int)status,
            info.kind, info.type_hash, (unsigned long long)info.expected_bytes,
            info.declared_size);
        goto fail;
    }
    expected = info.expected_bytes;
    while (total < expected) {
        uint64_t remaining = expected - total;
        uint32_t want = remaining > (uint64_t)sizeof scratch
                            ? (uint32_t)sizeof scratch
                            : (uint32_t)remaining;
        uint32_t got = 0u;

        status = native_cpu_store_read_chunk(store, scratch, want, &got);
        if (status != NATIVE_CPU_STORE_STATUS_OK) {
            LOG("[native_resources] SPK preverify read failed at %llu/%llu "
                "(status %d, chunk %u): NOTREADY\n",
                (unsigned long long)total, (unsigned long long)expected,
                (int)status, got);
            goto fail;
        }
        if (got == 0u || got > want) {
            LOG("[native_resources] SPK preverify made no valid progress (%u of %u) "
                "at %llu/%llu: NOTREADY\n", got, want,
                (unsigned long long)total, (unsigned long long)expected);
            goto fail;
        }
        total += (uint64_t)got;
        status = native_cpu_store_get_info(store, &info);
        if (status != NATIVE_CPU_STORE_STATUS_OK || info.current_bytes != total ||
            info.expected_bytes != expected) {
            LOG("[native_resources] SPK preverify progress mismatch at %llu/%llu "
                "(status %d current %llu): NOTREADY\n",
                (unsigned long long)total, (unsigned long long)expected,
                (int)status, (unsigned long long)info.current_bytes);
            goto fail;
        }
    }
    status = native_cpu_store_get_info(store, &info);
    if (status != NATIVE_CPU_STORE_STATUS_OK || !info.verified ||
        !info.hash_finalized || info.current_bytes != expected) {
        LOG("[native_resources] SPK preverify is not fully SHA-256 verified: "
            "status %d verified %d finalized %d current %llu/%llu: NOTREADY\n",
            (int)status, info.verified ? 1 : 0, info.hash_finalized ? 1 : 0,
            (unsigned long long)info.current_bytes,
            (unsigned long long)expected);
        goto fail;
    }
    status = native_cpu_store_close(&store);
    if (status != NATIVE_CPU_STORE_STATUS_OK || store != NULL) {
        ctx->store = store;
        ctx->store_owned = store != NULL;
        LOG("[native_resources] SPK preverify close retained (status %d ptr %p): "
            "NOTREADY; no second slot/reopen\n", (int)status, (void *)store);
        return false;
    }
    return true;

fail:
    status = native_cpu_store_close(&store);
    if (status != NATIVE_CPU_STORE_STATUS_OK || store != NULL) {
        ctx->store = store;
        ctx->store_owned = store != NULL;
        LOG("[native_resources] SPK preverify cleanup close retained (status %d "
            "ptr %p): NOTREADY; no second slot/reopen\n",
            (int)status, (void *)store);
    }
    return false;
}

static bool nr_spk_bridge(Cpu *work, const uint8_t key[NATIVE_CPU_STORE_KEY_BYTES],
                          uint32_t declared) {
    NrRoot *ctx = NULL;
    NativeCpuStore *store = NULL;
    NativeCpuStoreInfo info;
    NativeCpuStoreStatus status;
    Cpu entry = *work;

    if (!nr_context_acquire(&ctx)) return false;
    if (!nr_spk_preverify(key, declared, ctx)) {
        (void)nr_context_finish(ctx);
        return false;
    }
    status = native_cpu_store_open_key(key, &store);
    if (status != NATIVE_CPU_STORE_STATUS_OK || store == NULL) {
        if (store != NULL) {
            ctx->store = store;
            ctx->store_owned = true;
        }
        LOG("[native_resources] SPK serving store open failed (status %d, out %p): "
            "NOTREADY\n", (int)status, (void *)store);
        (void)nr_context_finish(ctx);
        return false;
    }
    ctx->store = store;
    ctx->store_owned = true;
    status = native_cpu_store_get_info(store, &info);
    if (status != NATIVE_CPU_STORE_STATUS_OK ||
        !nr_check_info(&info, key, declared, NATIVE_CPU_STORE_KIND_SPK)) {
        LOG("[native_resources] SPK serving store metadata mismatch: status %d "
            "kind %u type %08x expected %llu declared %u: NOTREADY\n",
            (int)status, info.kind, info.type_hash,
            (unsigned long long)info.expected_bytes, info.declared_size);
        nr_close_store(ctx);
        (void)nr_context_finish(ctx);
        return false;
    }
    ctx->input_stream = entry.r[1];
    ctx->input_borrowed = true;
    ctx->read_consumed = 0u;
    ctx->read_failed = false;
    ctx->profile = NATIVE_CPU_STORE_KIND_SPK;

    g_nr_binding.ctx = ctx;
    g_nr_binding.input_stream = ctx->input_stream;
    g_nr_binding.epoch = ctx->epoch;
    fnhook_call_original(work, NR_FACTORY_GUEST);
    g_nr_binding.ctx = NULL;
    g_nr_binding.input_stream = 0u;
    g_nr_binding.epoch = 0u;

    if (work->r[0] != 0u) {
        status = native_cpu_store_get_info(store, &info);
        if (ctx->read_failed ||
            (ctx->read_consumed != 0u &&
             (ctx->read_consumed != (uint64_t)declared ||
              status != NATIVE_CPU_STORE_STATUS_OK || !info.verified ||
              !info.hash_finalized ||
              info.current_bytes != (uint64_t)declared))) {
            LOG("[native_resources] SPK factory returned %08x without the declared/"
                "verified/hash-finalized proof (consumed %llu/%u status %d verified "
                "%d finalized %d): NOTREADY; R0 forced 0\n", work->r[0],
                (unsigned long long)ctx->read_consumed, declared, (int)status,
                info.verified ? 1 : 0, info.hash_finalized ? 1 : 0);
            work->r[0] = 0u;
        } else if (ctx->read_consumed == 0u) {
            LOG("[native_resources] SPK factory returned %08x without a second-pass "
                "read (original cache hit; not called verified)\n", work->r[0]);
        } else {
            LOG("[native_resources] SPK factory returned %08x after %u verified "
                "bytes on borrowed stream %08x\n", work->r[0], declared,
                ctx->input_stream);
        }
    }
    nr_close_store(ctx);
    (void)nr_context_finish(ctx);
    return true;
}

static void native_resources_read_detour(Cpu *c) {
    Cpu saved = *c;
    NrRoot *ctx = g_nr_binding.ctx;
    uint8_t chunk[NR_CHUNK_BYTES];
    NativeCpuStoreInfo info;
    NativeCpuStoreStatus status;
    uint64_t expected;
    uint64_t remaining;
    uint32_t want;
    uint32_t done = 0u;

    if (ctx == NULL || saved.r[0] != g_nr_binding.input_stream ||
        ctx->epoch != g_nr_binding.epoch ||
        ctx->profile != NATIVE_CPU_STORE_KIND_SPK) {
        fnhook_call_original(c, NR_READ_GUEST);
        return;
    }
    if (ctx->read_failed) {
        *c = saved;
        c->r[0] = 0u;
        return;
    }
    status = native_cpu_store_get_info(ctx->store, &info);
    if (status != NATIVE_CPU_STORE_STATUS_OK || !info.snapshot_valid ||
        info.state == NATIVE_CPU_STORE_STATE_FAILED) {
        LOG("[native_resources] SPK stream read has no usable native snapshot "
            "(status %d state %u): latched 0\n", (int)status, info.state);
        ctx->read_failed = true;
        *c = saved;
        c->r[0] = 0u;
        return;
    }
    expected = info.expected_bytes;
    if (ctx->read_consumed >= expected) {
        *c = saved;
        c->r[0] = 0u;
        return;
    }
    remaining = expected - ctx->read_consumed;
    want = saved.r[2];
    if ((uint64_t)want > remaining) {
        want = (uint32_t)remaining;
    }
    if (want == 0u) {
        *c = saved;
        c->r[0] = 0u;
        return;
    }
    while (done < want) {
        uint32_t part = want - done;
        uint32_t got = 0u;
        mhgu_aot_result write;
        uint64_t guest;

        if (part > NR_CHUNK_BYTES) part = NR_CHUNK_BYTES;
        status = native_cpu_store_read_chunk(ctx->store, chunk, part, &got);
        if (status != NATIVE_CPU_STORE_STATUS_OK) {
            LOG("[native_resources] SPK stream read failed at %llu/%llu (status "
                "%d, chunk %u): latched 0; got bytes are discarded\n",
                (unsigned long long)ctx->read_consumed,
                (unsigned long long)expected, (int)status, got);
            ctx->read_failed = true;
            *c = saved;
            c->r[0] = 0u;
            return;
        }
        if (got == 0u || got > part) {
            LOG("[native_resources] SPK stream read made no valid progress (%u of "
                "%u): latched 0\n", got, part);
            ctx->read_failed = true;
            *c = saved;
            c->r[0] = 0u;
            return;
        }
        guest = (uint64_t)saved.r[1] + (uint64_t)done;
        if (guest > 0xffffffffu) {
            LOG("[native_resources] SPK stream guest destination overflows at "
                "%08x+%u: latched 0\n", saved.r[1], done);
            ctx->read_failed = true;
            *c = saved;
            c->r[0] = 0u;
            return;
        }
        write = mhgu_aot_write((uint32_t)guest, got, chunk);
        if (write.status != MHGU_AOT_OK || write.bytes_completed != got) {
            LOG("[native_resources] SPK stream guest write at %08x failed: status "
                "%d copied %u of %u: latched 0\n", (uint32_t)guest,
                (int)write.status, write.bytes_completed, got);
            ctx->read_failed = true;
            *c = saved;
            c->r[0] = 0u;
            return;
        }
        done += got;
        status = native_cpu_store_get_info(ctx->store, &info);
        if (status != NATIVE_CPU_STORE_STATUS_OK ||
            info.current_bytes != ctx->read_consumed + (uint64_t)done ||
            info.expected_bytes != expected) {
            LOG("[native_resources] SPK stream progress mismatch at %llu/%llu "
                "(status %d current %llu): latched 0\n",
                (unsigned long long)ctx->read_consumed,
                (unsigned long long)expected, (int)status,
                (unsigned long long)info.current_bytes);
            ctx->read_failed = true;
            *c = saved;
            c->r[0] = 0u;
            return;
        }
    }
    ctx->read_consumed += (uint64_t)done;
    *c = saved;
    c->r[0] = done;
}

static void native_resources_detour(Cpu *c) {
    Cpu entry = *c;
    NrApi api;
    NrRoot *ctx = NULL;
    uint8_t key[NATIVE_CPU_STORE_KEY_BYTES];
    uint8_t fifth[4];
    uint32_t declared;
    uint32_t kind = 0u;
    uint32_t temp = 0u;
    uint32_t stream = 0u;
    NativeCpuStore *store = NULL;
    NativeCpuStoreStatus status;
    NativeCpuStoreInfo info;
    uint64_t expected;
    uint64_t total;
    bool temp_valid = false;
    Cpu work;

    if (entry.r[14] != NR_LOADER_LR) {
        fnhook_call_original(c, NR_FACTORY_GUEST);
        return;
    }

    if (!nr_read_key(entry.r[3], key)) goto zero;
    declared = nr_rd32(key + 72u) & NR_DECLARED_MASK;
    if (nr_rd32(key + 64u) == NR_SPK_TYPE_HASH) {
        if (declared == 0u ||
            declared > NATIVE_CPU_STORE_MAX_SPK_MEMBER_BYTES) {
            LOG("[native_resources] SPK entry declared %u is outside 1..64 MiB: "
                "NOTREADY\n", declared);
            goto zero;
        }
        work = entry;
        if (!nr_spk_bridge(&work, key, declared)) goto zero;
        *c = work;
        return;
    }
    if (!nr_small_kind_for_type(nr_rd32(key + 64u), &kind) || declared == 0u ||
        declared > NATIVE_CPU_STORE_MAX_MEMBER_BYTES) {
        LOG("[native_resources] entry key type hash/size is not a reviewed "
            "LMT/GUI/GMD profile: NOTREADY; no compressed ARC/inflate/RomFS "
            "fallback\n");
        goto zero;
    }
    if (!nr_api_resolve(&api)) goto zero;
    if (!nr_read_fifth(&entry, fifth)) goto zero;
    if (!nr_context_acquire(&ctx)) goto zero;

    status = native_cpu_store_open_key(key, &store);
    if (status != NATIVE_CPU_STORE_STATUS_OK) {
        if (store != NULL) {
            ctx->store = store;
            ctx->store_owned = true;
        }
        LOG("[native_resources] native store open failed (status %d, out %p): NOTREADY\n",
            (int)status, (void *)store);
        goto fail_zero;
    }
    if (store == NULL) {
        LOG("[native_resources] native store open reported OK without an owner: NOTREADY\n");
        goto fail_zero;
    }
    ctx->store = store;
    ctx->store_owned = true;

    status = native_cpu_store_get_info(store, &info);
    if (status != NATIVE_CPU_STORE_STATUS_OK ||
        !nr_check_info(&info, key, declared, kind)) {
        LOG("[native_resources] native store metadata is not the exact %s row: status %d "
            "kind %u type %08x expected %llu declared %u verified %d: NOTREADY\n",
            nr_kind_name(kind), (int)status, info.kind, info.type_hash,
            (unsigned long long)info.expected_bytes, info.declared_size,
            info.verified ? 1 : 0);
        goto fail_close_temp;
    }
    expected = info.expected_bytes;

    temp = nr_guest_call(&entry, api.znew, declared, 0u, 0u, 0u);
    if (temp == 0u) {
        LOG("[native_resources] original _Znwj(%u) returned NULL: NOTREADY\n", declared);
        goto fail_close_temp;
    }
    if (!nr_guest_rw_span(temp, declared)) {
        LOG("[native_resources] original _Znwj temp %08x full %u-byte span is not guest RW: "
            "NOTREADY; pointer retained, no unsafe destructor\n", temp, declared);
        ctx->temp = temp;
        ctx->temp_owned = true;
        ctx->temp_bytes = declared;
        goto fail_close_no_temp_free;
    }
    ctx->temp = temp;
    ctx->temp_owned = true;
    ctx->temp_bytes = declared;
    temp_valid = true;

    total = 0u;
    while (total < expected) {
        uint8_t chunk[NR_CHUNK_BYTES];
        uint64_t remaining = expected - total;
        uint32_t want = remaining > (uint64_t)sizeof chunk ? (uint32_t)sizeof chunk
                                                           : (uint32_t)remaining;
        uint32_t got = 0u;
        mhgu_aot_result write;

        status = native_cpu_store_read_chunk(store, chunk, want, &got);
        if (status != NATIVE_CPU_STORE_STATUS_OK) {
            LOG("[native_resources] native member read failed at %llu/%llu (status %d, "
                "chunk %u): NOTREADY; factory not called\n",
                (unsigned long long)total, (unsigned long long)expected, (int)status, got);
            goto fail_close_temp_valid;
        }
        if (got == 0u || got > want) {
            LOG("[native_resources] native member read made no valid progress (%u of %u) at "
                "%llu/%llu: NOTREADY; factory not called\n", got, want,
                (unsigned long long)total, (unsigned long long)expected);
            goto fail_close_temp_valid;
        }
        write = mhgu_aot_write(temp + (uint32_t)total, got, chunk);
        if (write.status != MHGU_AOT_OK || write.bytes_completed != got) {
            LOG("[native_resources] guest write of native member at %08x+%llu failed: "
                "status %d copied %u of %u: NOTREADY; factory not called\n",
                temp, (unsigned long long)total, (int)write.status, write.bytes_completed,
                got);
            goto fail_close_temp_valid;
        }
        total += (uint64_t)got;
        status = native_cpu_store_get_info(store, &info);
        if (status != NATIVE_CPU_STORE_STATUS_OK || info.current_bytes != total ||
            info.expected_bytes != expected) {
            LOG("[native_resources] native member progress mismatch at %llu/%llu "
                "(status %d current %llu): NOTREADY; factory not called\n",
                (unsigned long long)total, (unsigned long long)expected, (int)status,
                (unsigned long long)info.current_bytes);
            goto fail_close_temp_valid;
        }
    }

    status = native_cpu_store_get_info(store, &info);
    if (status != NATIVE_CPU_STORE_STATUS_OK || !info.verified ||
        !info.hash_finalized || info.current_bytes != expected) {
        LOG("[native_resources] native member is not fully SHA-256 verified: status %d "
            "verified %d finalized %d current %llu/%llu: NOTREADY; factory not called\n",
            (int)status, info.verified ? 1 : 0, info.hash_finalized ? 1 : 0,
            (unsigned long long)info.current_bytes, (unsigned long long)expected);
        goto fail_close_temp_valid;
    }

    nr_close_store(ctx);
    if (ctx->store_owned) {
        LOG("[native_resources] store owner retained after close: NOTREADY; factory not "
            "called\n");
        goto fail_temp_only;
    }

    stream = nr_guest_call(&entry, NR_STREAM_CREATE, 0u, 0u, 0u, 0u);
    if (stream == 0u) {
        LOG("[native_resources] original MtMemoryStream create returned NULL: NOTREADY\n");
        goto fail_temp_only;
    }
    if (!nr_guest_rw_span(stream, NR_STREAM_BYTES)) {
        LOG("[native_resources] original stream %08x 0x1c-byte object span is not guest RW: "
            "NOTREADY; stream retained, no unsafe destructor\n", stream);
        ctx->stream = stream;
        ctx->stream_owned = true;
        goto fail_temp_only;
    }
    ctx->stream = stream;
    ctx->stream_owned = true;
    if (nr_guest_call(&entry, NR_STREAM_CLEANUP, stream, 0u, 0u, 0u) != stream) {
        LOG("[native_resources] original MtMemoryStream default cleanup return mismatch: "
            "NOTREADY; stream retained\n");
        goto fail_temp_only;
    }
    if (nr_guest_call(&entry, NR_STREAM_ATTACH, stream, temp, declared, NR_STREAM_FLAGS) !=
        stream) {
        LOG("[native_resources] original MtMemoryStream non-own attach return mismatch: "
            "NOTREADY; stream and source temp retained\n");
        goto fail_no_free;
    }

    if (!nr_write_fifth(&entry, fifth)) goto fail_no_free;

    work = entry;
    work.r[1] = stream;
    fnhook_call_original(&work, NR_FACTORY_GUEST);
    LOG("[native_resources] original factory returned %08x for %s %u bytes stream %08x\n",
        work.r[0], nr_kind_name(kind), declared, stream);

    {
        /* Cleanup guest calls use the caller's known stack and save/restore this copy; the original
         * factory's complete Cpu and R0 stay in `work` and are propagated unchanged below. */
        Cpu cleanup = work;
        cleanup.r[13] = entry.r[13];
        nr_delete_stream(ctx, &cleanup);
        if (!ctx->stream_owned)
            nr_free_temp(ctx, &cleanup, &api);
        else
            LOG("[native_resources] stream retained; its source temp is retained with it\n");
    }
    (void)nr_context_finish(ctx);
    *c = work;
    return;

fail_close_temp_valid:
    nr_close_store(ctx);
    if (temp_valid) nr_free_temp(ctx, &entry, &api);
    goto fail_zero;
fail_close_no_temp_free:
    nr_close_store(ctx);
    goto fail_zero;
fail_close_temp:
    nr_close_store(ctx);
    nr_free_temp(ctx, &entry, &api);
    goto fail_zero;
fail_temp_only:
    nr_free_temp(ctx, &entry, &api);
    goto fail_zero;
fail_no_free:
    goto fail_zero;
fail_zero:
    (void)nr_context_finish(ctx);
zero:
    *c = entry;
    c->r[0] = 0u;
}

bool native_resources_install(void) {
    NrApi api;
    uint32_t detour;
    uint32_t read_detour;

    if (g_nr_installed) return true;
    if (!nr_api_resolve(&api)) {
        LOG("[native_resources] installation preflight failed: no hook installed\n");
        return false;
    }
    read_detour = hle_register("<native_resources_read>", native_resources_read_detour);
    if (read_detour == 0u) {
        LOG("[native_resources] Read HLE registration failed: no hook installed\n");
        return false;
    }
    if (!fnhook_set(NR_READ_GUEST, read_detour)) {
        LOG("[native_resources] fnhook_set(%08x) failed: factory hook is not installed\n",
            NR_READ_GUEST);
        return false;
    }
    detour = hle_register("<native_resources_factory>", native_resources_detour);
    if (detour == 0u) {
        LOG("[native_resources] HLE registration failed: factory hook is not installed\n");
        return false;
    }
    if (!fnhook_set(NR_FACTORY_GUEST, detour)) {
        LOG("[native_resources] fnhook_set(%08x) failed: factory hook is not installed\n",
            NR_FACTORY_GUEST);
        return false;
    }
    g_nr_installed = true;
    LOG("[native_resources] installed Read hook %08x -> HLE %08x and factory hook "
        "%08x -> HLE %08x\n", NR_READ_GUEST, read_detour, NR_FACTORY_GUEST, detour);
    return true;
}
