/* Original ARC resource-factory entry bridge for native CPU LMT/SPK/GUI/GMD/GFD/
 * GII members.
 *
 * The hook is installed only by native_resources_install() from boot, after
 * dispatch_init() and before the game's main thread.  Inside the detour:
 *   - every call whose LR is not the original ARC loader return address
 *     0xd3a7c0 is run through the untouched original factory;
 *   - a matched call reads exactly the original 80-byte entry key from r3 and
 *     accepts the reviewed LMT/GUI/GMD/GFD/GII type hashes on the shared
 *     memory-stream path, plus SPK on its separate borrowed-stream path;
 *   - the four reviewed sound type hashes on that same loader LR fall through to
 *     the untouched original factory with the caller's own original ARC entry
 *     stream: no store lookup, no borrowed stream, no guest write;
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
 * original destructor, and on the LMT/GUI/GMD/GFD/GII and SPK paths the original
 * factory R0 is propagated unchanged.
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
 * LMT, GUI, GMD, GFD and GII share that memory-stream branch; the only
 * difference is the expected store kind.  GUI/GMD/GFD/GII members were
 * strict-inflated and structurally checked by the host stage, then their
 * original parsers consume the attached stream synchronously through Size/Read
 * and copy or parse into their own storage.  GFD/GII enter the same original
 * generic factory DTI/Load path; the bridge constructs no rGUIFont/rGUIIconInfo,
 * updates no guest layout and writes no resource route.  The bridge neither
 * parses nor changes the payload and does not call GUI/GMD/GFD/GII GPU-ready or
 * a new menu/render implementation.  A raw TEX key at the loader
 * return address takes a separate seam: the caller's original MtArc stream is
 * kept, the real original rTexture factory runs untouched under a scoped TLS
 * guard, and only its exact Load call creates the original low texture from the
 * verified single-level TTX probe (source_mips == 1) and associates the exact
 * probe metadata before that Load returns success.  The factory's returned R0
 * is accepted only after its rTexture vptr and +d0 low prove the same live
 * binding; a cache hit with no scoped Load may name that same member at another
 * ARC offset (one raw-key tail word only).  A proven abnormal rTexture
 * reference is consumed through the original rResource manager release
 * trampoline a87660, and an unknown vptr or unreadable field is retained, never
 * freed by guess.  A TEX member the seam cannot supply falls through to the
 * untouched original factory instead of returning 0: that is a multi-level store
 * member (probe OK, source_mips > 1 - the three HD_dl00/01/02_HQ chains) or a key
 * with no usable TTX row (the ten resident font pages), the only two TEX members
 * without a path in build/native-title-v243/evidence/title-arc-support-audit-v1/.
 * That is the multi-level contract of docs/formats/title-texture-store.md - refuse
 * native injection, keep the original Load/ARC path - and it uses the same mode as
 * the sound pass-through below: the caller's own Cpu and original MtArc stream,
 * no scope, no binding, no release, no guest write, one rate-limited log per key
 * digest and reason.  The original rTexture::Load keeps choosing its own q/g
 * levels; nothing is filled in here.  The GXM side of multi-level sampling and the
 * runtime content of the font pages remain open, and title_texture_binding still
 * associates single-level members only.  Every other reviewed-shape TEX failure
 * (declared size, format code, empty dimensions, stream identity) and every other
 * type stays refused with R0 = 0.
 *
 * The four sound types are a pass-through, not a bridge.  Their original Load
 * functions take bytes from the caller's stream through the sequential Read slot
 * (+0x34) and the Size slot (+0x4c) only, and no Seek (+0x50) appears in any of
 * the three stream branches or the two reader helpers, so the original ARC entry
 * stream in r1 is a complete source for them
 * (build/native-title-v243/evidence/title-sound-factory-abi-v1/ section 3, and
 * title-sound-adpcm-branches-v1 for the ADPCM stream-info branches; the loader
 * call site 0xd3a7ac/0xd3a7bc that yields LR 0xd3a7c0 is
 * build/native-title-v243/evidence/title-sound-bridge-gate-v3/).  title.arc is
 * deployed verbatim, so the original loader reads and inflates the original ARC0
 * bytes itself: the bridge selects nothing, fabricates no success and writes no
 * guest memory, and logs only the first pass of each type.  rSoundSourceOpus
 * 0x15542770 has no title.arc member and stays refused, like every other type
 * that was not reviewed.
 *
 * This is not an ARC parser and not a second HLE provider: there is no runtime
 * decompression, no virtual RomFS, no new namespace, no RootReady and no
 * GPU/queue/present claim.  Only the reviewed LMT/SPK/GUI/GMD/GFD/GII native CPU
 * profiles, the reviewed single-level TEX seam above, the TEX fall-through above
 * and the four reviewed sound pass-throughs are accepted.
 */
#include "native_resources.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../../platform/vita/native_cpu_store.h"
#include "../../platform/vita/title_texture.h"
#include "../../platform/vita/title_texture_binding.h"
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
#define NR_GFD_TYPE_HASH 0x2D462600u
#define NR_GII_TYPE_HASH 0x07F768AFu
/* Sound types whose original Load was reviewed to take bytes from the caller's
 * stream through the sequential Read slot (+0x34) and the Size slot (+0x4c)
 * only: no Seek (+0x50) appears in the three stream branches or the two reader
 * helpers, so on the ARC loader LR the original factory can run untouched with
 * the caller's own ARC entry stream.  Evidence:
 * build/native-title-v243/evidence/title-sound-factory-abi-v1/ (section 3 lists
 * the per-Load vtable slots, section 5 the title.arc member census) and
 * title-sound-adpcm-branches-v1.  rSoundSourceOpus 0x15542770 is deliberately
 * absent: title.arc has no member of that type, its Load was not reviewed, and
 * it keeps the existing interception. */
#define NR_SOUND_ADPCM_TYPE_HASH   0x79C47B59u /* rSoundSourceADPCM    Load d6ad4c */
#define NR_SOUND_BANK_TYPE_HASH    0x15D782FBu /* rSoundBank  (SBKR)   Load a7654c */
#define NR_SOUND_REQUEST_TYPE_HASH 0x1BCC4966u /* rSoundRequest (SRQR) Load d67a0c */
#define NR_SOUND_STQR_TYPE_HASH    0x167DBBFFu /* rSoundStreamRequest  Load d6cae0 */
#define NR_SOUND_TYPES 4u
#define NR_DECLARED_MASK 0x1FFFFFFFu
#define NR_CHUNK_BYTES 16384u
#define NR_CONTEXTS 64u

/* Single-level original rTexture TEX seam.  The raw ARC key type selects it;
 * the caller-owned MtArc stream, the original rTexture object and the real
 * low texture are all validated against their original ABI identities before
 * anything guest-visible is written. */
#define NR_TEX_TYPE_HASH 0x241F5DEBu
#define NR_STREAM_VPTR 0x1992740u
#define NR_STREAM_SIZE_SLOT 0x4Cu
#define NR_STREAM_SIZE_FN 0xD3AB94u
#define NR_STREAM_DECLARED 0x1Cu
#define NR_RTEXTURE_VPTR 0x19936DCu
#define NR_RTEXTURE_DECLARED 0x54u
#define NR_RTEXTURE_LOW 0xD0u
#define NR_METADATA_WORDS 7u
#define NR_METADATA_BYTES (NR_METADATA_WORDS * 4u)
#define NR_LOW_VPTR 0x19914A8u
#define NR_LOW_ALLOC_GUEST 0xD0804Cu
#define NR_LOW_ALLOC_BYTES 0x210u
#define NR_LOW_ALLOC_ALIGN 0x10u
#define NR_LOW_INIT_GUEST 0xD09098u
#define NR_LOW_DELETE_GUEST 0xD096A4u
#define NR_LOW_FINAL_DTOR_GUEST 0xD093ECu
#define NR_TEXTURE_LOAD_GUEST 0xD51464u
#define NR_LOAD_RET_LR 0xDCAC84u
#define NR_RRES_RELEASE_GUEST 0xA87660u /* original rResource manager release trampoline */
#define NR_LOW_STACK_WORDS 8u
#define NR_LOW_STACK_BYTES (NR_LOW_STACK_WORDS * 4u)
#define NR_TEX_LOW_FORMAT_BC1 0x13u
#define NR_TEX_LOW_FORMAT_BC3 0x17u
#define NR_TEX_LOW_FORMAT_RGBA8 0x7u
#define NR_TEX_LOW_SCRATCH 16u

/* Outcome of the TEX seam for one raw TEX key.
 *
 * NR_TEX_HANDLED is the reviewed single-level seam exactly as audited: it ran
 * the original factory under its scope and the caller must publish `work`.
 * NR_TEX_ORIGINAL is the multi-level / no-TTX fall-through demanded by the
 * multi-level contract in docs/formats/title-texture-store.md ("reject native
 * injection, keep the original Load/ARC path"): the seam supplies nothing, so
 * the caller runs the untouched original factory with the caller's own
 * registers and its own original MtArc stream, exactly like the four sound
 * types below.  The store holds no usable bytes for these keys - the three
 * HD_dl00/01/02_HQ members are multi-level TTX v2 chains whose original span is
 * the Tegra layout, not our GXM chain
 * (build/native-title-v243/evidence/title-tex-multilevel-original-span-v4/),
 * and the ten resident.font_festa_*_HQ pages have no TTX row at all
 * (build/native-title-v243/evidence/title-arc-support-audit-v1/) - while title
 * ARC is deployed verbatim, so the original loader is a complete source.  The
 * q/g/+0xe4/+0xe8 level selection stays the original code's own business; this
 * seam fills in nothing.  NR_TEX_REFUSED keeps the reviewed NOTREADY rejection
 * (R0 = 0) for every other TEX shape, including the stream-identity checks.
 * Static only: the GXM multi-level sample and the font-page runtime content are
 * still open, and title_texture_binding still associates single-level only. */
typedef enum {
    NR_TEX_HANDLED = 0,  /* single-level seam supplied the object */
    NR_TEX_ORIGINAL = 1, /* fall through to the untouched original factory */
    NR_TEX_REFUSED = 2   /* reviewed NOTREADY rejection, R0 = 0 */
} NrTexOutcome;

/* The two fall-through reasons keep independent counters and independent
 * first-key log budgets so the two paths stay distinguishable in one log. */
#define NR_TEX_PASS_MULTI_LEVEL 0u
#define NR_TEX_PASS_NO_TTX 1u
#define NR_TEX_PASS_REASONS 2u
#define NR_TEX_PASS_LOG_KEYS 16u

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

/* Per-thread guard for exactly one original factory invocation and its exact
 * caller-owned MtArc stream.  Only the TEX factory branch publishes it, and
 * only around the untouched original factory call. */
typedef struct NrTexScope {
    bool active;
    bool load_seen;
    bool associated;
    uint32_t stream;
    uint32_t declared;
    TitleTextureInfo info;
    uint32_t format;
    uint32_t low;
    uint8_t key[NATIVE_CPU_STORE_KEY_BYTES];
} NrTexScope;

typedef struct NrApi {
    uint32_t znew;
    uint32_t zdel;
} NrApi;

static NrRoot g_nr_roots[NR_CONTEXTS];
static pthread_mutex_t g_nr_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_nr_installed;
static __thread NrReadBinding g_nr_binding;
static __thread NrTexScope g_nr_tex_scope;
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
    case NATIVE_CPU_STORE_KIND_GFD: return "GFD";
    case NATIVE_CPU_STORE_KIND_GII: return "GII";
    default: return "unknown";
    }
}

/* LMT/GUI/GMD share the original MtMemoryStream path with GFD/GII; SPK does not. */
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
    if (type_hash == NR_GFD_TYPE_HASH) {
        *out_kind = NATIVE_CPU_STORE_KIND_GFD;
        return true;
    }
    if (type_hash == NR_GII_TYPE_HASH) {
        *out_kind = NATIVE_CPU_STORE_KIND_GII;
        return true;
    }
    return false;
}

static uint64_t nr_small_max_bytes(uint32_t kind) {
    switch (kind) {
    case NATIVE_CPU_STORE_KIND_LMT:
    case NATIVE_CPU_STORE_KIND_GUI:
    case NATIVE_CPU_STORE_KIND_GMD:
        return (uint64_t)NATIVE_CPU_STORE_MAX_MEMBER_BYTES;
    case NATIVE_CPU_STORE_KIND_GFD:
        return (uint64_t)NATIVE_CPU_STORE_MAX_GFD_MEMBER_BYTES;
    case NATIVE_CPU_STORE_KIND_GII:
        return (uint64_t)NATIVE_CPU_STORE_MAX_GII_MEMBER_BYTES;
    default:
        return 0u;
    }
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

static bool nr_guest_rw_span(uint64_t guest, uint32_t bytes) {
    mhgu_aot_region_info info;
    mhgu_aot_result result;

    if (guest == 0u || bytes == 0u || bytes > NATIVE_CPU_STORE_MAX_MEMBER_BYTES) return false;
    if (guest > 0xffffffffu || (uint64_t)bytes > MHGU_AOT_GUEST_LIMIT - guest) return false;
    result = mhgu_aot_query((uint32_t)guest, &info);
    if (result.status != MHGU_AOT_OK) return false;
    if ((info.perm & (MHGU_AOT_PERM_R | MHGU_AOT_PERM_W)) !=
        (MHGU_AOT_PERM_R | MHGU_AOT_PERM_W))
        return false;
    if (guest + (uint64_t)bytes >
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
    } else if (kind == NATIVE_CPU_STORE_KIND_GFD) {
        type_hash = NR_GFD_TYPE_HASH;
        max_bytes = (uint64_t)NATIVE_CPU_STORE_MAX_GFD_MEMBER_BYTES;
    } else if (kind == NATIVE_CPU_STORE_KIND_GII) {
        type_hash = NR_GII_TYPE_HASH;
        max_bytes = (uint64_t)NATIVE_CPU_STORE_MAX_GII_MEMBER_BYTES;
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

/* ---- real single-level original rTexture TEX seam ----------------------- */

static bool nr_guest_read_u32(uint64_t guest, uint32_t *out) {
    mhgu_aot_result result;

    if (guest == 0u || guest > 0xffffffffu - 3u) return false;
    result = mhgu_aot_read((uint32_t)guest, 4u, (uint8_t *)out);
    return result.status == MHGU_AOT_OK && result.bytes_completed == 4u;
}

static uint32_t nr_float_bits(float value) {
    uint32_t bits;

    memcpy(&bits, &value, sizeof bits);
    return bits;
}

static bool nr_tex_low_format(uint32_t format, uint32_t *code) {
    switch (format) {
    case TITLE_TEXTURE_FORMAT_BC1:
        *code = NR_TEX_LOW_FORMAT_BC1;
        return true;
    case TITLE_TEXTURE_FORMAT_BC3:
        *code = NR_TEX_LOW_FORMAT_BC3;
        return true;
    case TITLE_TEXTURE_FORMAT_RGBA8:
        *code = NR_TEX_LOW_FORMAT_RGBA8;
        return true;
    default:
        return false;
    }
}

/* The low constructor's stack words live below the caller's real guest sp:
 * one checked scratch block for an 8-word ARM call, never a host pointer. */
static bool nr_tex_stack_ok(uint32_t sp) {
    uint32_t base;

    if (sp < NR_LOW_STACK_BYTES) return false;
    base = (sp - NR_LOW_STACK_BYTES) & ~7u;
    return nr_guest_rw_span(base, NR_LOW_STACK_BYTES);
}

static bool nr_guest_call_stack(Cpu *c, uint32_t fn, uint32_t a0, uint32_t a1,
                                uint32_t a2, uint32_t a3, const uint32_t *args,
                                uint32_t words, uint32_t *out_ret) {
    Cpu saved = *c;
    uint32_t bytes = words * 4u;
    uint32_t sp;
    mhgu_aot_result write;

    if (words == 0u || args == NULL || saved.r[13] < bytes) return false;
    sp = (saved.r[13] - bytes) & ~7u;
    if (!nr_guest_rw_span(sp, bytes)) return false;
    write = mhgu_aot_write(sp, bytes, (const uint8_t *)args);
    if (write.status != MHGU_AOT_OK || write.bytes_completed != bytes) return false;

    c->r[0] = a0;
    c->r[1] = a1;
    c->r[2] = a2;
    c->r[3] = a3;
    c->r[13] = sp;
    c->r[14] = 0u;
    c->pc = fn;
    fnhook_call_original(c, fn);
    if (out_ret != NULL) *out_ret = c->r[0];
    *c = saved;
    return true;
}

/* Original final low destructor d093ec: mark the binding retired first, under
 * the binding mutex and with no GXM work, then run the untouched destructor. */
static void native_resources_low_dtor_detour(Cpu *c) {
    uint32_t low = c->r[0];

    if (low != 0u) {
        TitleTextureBindingResult result = title_texture_binding_retire_low(low);
        if (result.status != TITLE_TEXTURE_BINDING_OK) {
            LOG("[native_resources] low %08x retire before original final destructor "
                "returned status %d\n", low, (int)result.status);
        }
    }
    fnhook_call_original(c, NR_LOW_FINAL_DTOR_GUEST);
}

/* Original rTexture virtual Load d51464.  Only the factory's exact call site
 * (LR dcac84) for the guarded stream is handled; every other call stays the
 * original function.  A scoped validation failure never falls back to the
 * compressed ARC parser: it returns Load failure and leaves the factory to
 * refuse the entry. */
static void native_resources_tex_load_detour(Cpu *c) {
    Cpu saved = *c;
    NrTexScope *scope = &g_nr_tex_scope;
    uint32_t object = saved.r[0];
    uint32_t stream = saved.r[1];
    uint32_t vptr = 0u;
    uint32_t size_field = 0u;
    uint32_t low_field = 0u;
    uint32_t low = 0u;
    uint32_t ctor_ret = 0u;
    uint32_t low_vptr = 0u;
    uint32_t args[NR_LOW_STACK_WORDS];
    uint32_t metadata[NR_METADATA_WORDS];
    uint64_t metadata_guest;
    mhgu_aot_result write;
    TitleTextureBindingResult bind;
    Cpu work;

    if (!scope->active || saved.r[14] != NR_LOAD_RET_LR || stream != scope->stream) {
        fnhook_call_original(c, NR_TEXTURE_LOAD_GUEST);
        return;
    }
    if (scope->load_seen) {
        LOG("[native_resources] TEX Load %08x stream %08x already hit this exact scoped "
            "factory: duplicate rejected, no cache success claimed\n", object, stream);
        goto zero;
    }
    scope->load_seen = true;
    if (object == 0u || !nr_guest_read_u32(object, &vptr) ||
        vptr != NR_RTEXTURE_VPTR) {
        LOG("[native_resources] TEX Load object %08x vptr %08x is not %08x: scoped "
            "NOTREADY; no compressed ARC fallback\n", object, vptr, NR_RTEXTURE_VPTR);
        goto zero;
    }
    if (!nr_guest_read_u32((uint64_t)object + NR_RTEXTURE_DECLARED, &size_field) ||
        size_field != scope->declared) {
        LOG("[native_resources] TEX Load object %08x +54 size %u is not declared %u: "
            "scoped NOTREADY\n", object, size_field, scope->declared);
        goto zero;
    }
    if (!nr_guest_read_u32((uint64_t)object + NR_RTEXTURE_LOW, &low_field) ||
        low_field != 0u) {
        LOG("[native_resources] TEX Load object %08x initial low %08x is not 0: scoped "
            "NOTREADY\n", object, low_field);
        goto zero;
    }
    metadata_guest = (uint64_t)object + NR_RTEXTURE_LOW;
    if (metadata_guest > 0xffffffffu ||
        !nr_guest_rw_span(metadata_guest, NR_METADATA_BYTES)) {
        LOG("[native_resources] TEX Load metadata %08x+d0..+eb is not one guest RW view: "
            "scoped NOTREADY\n", object);
        goto zero;
    }
    if (!nr_tex_stack_ok(saved.r[13])) {
        LOG("[native_resources] TEX Load guest scratch stack below sp=%08x is not RW: "
            "scoped NOTREADY\n", saved.r[13]);
        goto zero;
    }

    work = saved;
    low = nr_guest_call(&work, NR_LOW_ALLOC_GUEST, NR_LOW_ALLOC_BYTES, NR_LOW_ALLOC_ALIGN,
                        0u, 0u);
    if (low == 0u) {
        LOG("[native_resources] original low allocate(%#x,%#x) returned NULL: scoped "
            "NOTREADY\n", NR_LOW_ALLOC_BYTES, NR_LOW_ALLOC_ALIGN);
        goto zero;
    }
    if (!nr_guest_rw_span(low, NR_LOW_ALLOC_BYTES)) {
        LOG("[native_resources] original low %08x full %#x-byte span is not guest RW: "
            "retained, no unsafe destructor\n", low, NR_LOW_ALLOC_BYTES);
        goto retain;
    }
    /* One normal 2D low init with the real original format code and the same
     * absent pixel input the original dynamic caller passes. */
    args[0] = 1u;
    args[1] = scope->format;
    args[2] = 0u;
    args[3] = 0u;
    args[4] = 0u;
    args[5] = 0u;
    args[6] = 0u;
    args[7] = NR_TEX_LOW_SCRATCH;
    if (!nr_guest_call_stack(&work, NR_LOW_INIT_GUEST, low, scope->info.width,
                             scope->info.height, 1u, args, NR_LOW_STACK_WORDS,
                             &ctor_ret)) {
        LOG("[native_resources] original low init(%08x,%u,%u) stack call setup failed: "
            "low retained, no unsafe destructor\n", low, scope->info.width,
            scope->info.height);
        goto retain;
    }
    if (ctor_ret != low || !nr_guest_read_u32(low, &low_vptr) || low_vptr != NR_LOW_VPTR) {
        LOG("[native_resources] original low init returned %08x vptr %08x (want %08x/%08x): "
            "retained, no unsafe destructor\n", ctor_ret, low_vptr, low, NR_LOW_VPTR);
        goto retain;
    }
    bind = title_texture_binding_associate(object, low, scope->key, &scope->info);
    if (bind.status != TITLE_TEXTURE_BINDING_OK) {
        LOG("[native_resources] title_texture_binding_associate(%08x,%08x) failed: status "
            "%d texture %d native %d\n", object, low, (int)bind.status,
            (int)bind.texture_status, bind.native_error);
        goto abort_low;
    }
    metadata[0] = low;
    metadata[1] = nr_float_bits(1.0f / (float)scope->info.width);
    metadata[2] = nr_float_bits(1.0f / (float)scope->info.height);
    metadata[3] = scope->info.width;
    metadata[4] = scope->info.height;
    metadata[5] = 1u;
    metadata[6] = 0u;
    /* Re-check the complete d0..eb span as one RW view at the actual write
     * point, and that the first-field low pointer still names its full low
     * object: the guest will own that pointer. */
    if (metadata_guest > 0xffffffffu ||
        !nr_guest_rw_span(metadata_guest, NR_METADATA_BYTES) ||
        !nr_guest_rw_span(low, NR_LOW_ALLOC_BYTES)) {
        LOG("[native_resources] TEX metadata %08x+d0..+eb or first-field low %08x is no "
            "longer guest RW before write: aborting without publishing low\n",
            object, low);
        goto abort_low;
    }
    write = mhgu_aot_write((uint32_t)metadata_guest, sizeof metadata,
                           (const uint8_t *)metadata);
    if (write.status != MHGU_AOT_OK || write.bytes_completed != sizeof metadata) {
        LOG("[native_resources] TEX metadata write at %08x+d0 failed: status %d copied %u "
            "of %u\n", object, (int)write.status, write.bytes_completed,
            (unsigned)sizeof metadata);
        if (write.bytes_completed == 0u) goto abort_low;
        /* The guest may already hold low through the first d0 word (ERR_UNLOCK
         * can follow a completed copy).  Never delete it under that guest
         * reference: retire the identity, retain the low and let the original
         * factory's own a87660 failure release handle it.  No second write. */
        bind = title_texture_binding_retire_low(low);
        if (bind.status != TITLE_TEXTURE_BINDING_OK) {
            LOG("[native_resources] partial metadata write retire returned status %d; low "
                "%08x retained\n", (int)bind.status, low);
            goto retain;
        }
        LOG("[native_resources] partial metadata write (%u of %u bytes) published low %08x; "
            "retired and retained for the original factory a87660 release\n",
            write.bytes_completed, (unsigned)sizeof metadata, low);
        goto retain;
    }
    scope->low = low;
    scope->associated = true;
    *c = saved;
    c->r[0] = 1u;
    LOG("[native_resources] TEX Load %08x associated original low %08x and wrote d0..eb; "
        "R0=1\n", object, low);
    return;

abort_low:
    /* The low was fully constructed and its vptr re-checked below, so the
     * original deleting destructor is the only sanctioned cleanup.  Retire the
     * binding first; any uncertainty retains the low instead of guessing. */
    bind = title_texture_binding_retire_low(low);
    if (bind.status != TITLE_TEXTURE_BINDING_OK) {
        LOG("[native_resources] retire before abort returned status %d; low %08x "
            "retained\n", (int)bind.status, low);
        goto retain;
    }
    if (!nr_guest_read_u32(low, &low_vptr) || low_vptr != NR_LOW_VPTR) {
        LOG("[native_resources] low %08x vptr is now %08x; retained, no guess "
            "destructor\n", low, low_vptr);
        goto retain;
    }
    {
        Cpu cleanup = saved;
        (void)nr_guest_call(&cleanup, NR_LOW_DELETE_GUEST, low, 0u, 0u, 0u);
    }
    LOG("[native_resources] original low deleting destructor released %08x after retire\n",
        low);
    goto zero;

retain:
    LOG("[native_resources] TEX low %08x retained: no proven original cleanup\n", low);
zero:
    *c = saved;
    c->r[0] = 0u;
}

/* Never trust a nonzero factory R0.  A returned object is accepted only when it
 * is really the reviewed rTexture (vptr 0x19936dc), its +d0 low is readable and
 * the binding reports the exact live pair/key/info.  When this invocation ran
 * no scoped original Load (scope->load_seen false), that is a real factory
 * cache/name hit: the returned pair may name the same member from another ARC,
 * so key comparison may ignore the final 4-byte payload offset only.  A scoped
 * Load return always requires its own associated low and exact key.  A proven
 * rTexture that is not that live binding is an abnormal cache/duplicate object:
 * consume exactly the one reference the factory returned with the original
 * rResource manager release trampoline a87660.  An unknown vptr or unreadable
 * field is only reported and retained, never released by guess. */
static bool nr_tex_accept_factory_result(Cpu *work, const NrTexScope *scope,
                                         bool allow_same_member_at_other_offset) {
    uint32_t object = work->r[0];
    uint32_t vptr = 0u;
    uint32_t low = 0u;
    TitleTextureBindingResult match;
    bool matched = false;

    if (object == 0u) {
        LOG("[native_resources] original TEX factory returned NULL: rejected, no cache "
            "success fabricated\n");
        return false;
    }
    if (!nr_guest_read_u32(object, &vptr) || vptr != NR_RTEXTURE_VPTR) {
        LOG("[native_resources] original TEX factory returned %08x vptr %08x is not rTexture "
            "%08x: retained, not released\n", object, vptr, NR_RTEXTURE_VPTR);
        return false;
    }
    if (!nr_guest_read_u32((uint64_t)object + NR_RTEXTURE_LOW, &low)) {
        LOG("[native_resources] original TEX factory returned rTexture %08x whose +d0 low is "
            "unreadable: retained, not released\n", object);
        return false;
    }
    if (!allow_same_member_at_other_offset &&
        (!scope->associated || low != scope->low)) {
        LOG("[native_resources] original TEX factory returned rTexture %08x low %08x, not "
            "the scoped Load low %08x: rejected, no cache alias accepted\n",
            object, low, scope->low);
    } else if (low != 0u) {
        match = title_texture_binding_matches(object, low, scope->key, &scope->info,
                                              allow_same_member_at_other_offset,
                                              &matched);
        if (match.status != TITLE_TEXTURE_BINDING_OK) {
            LOG("[native_resources] returned rTexture %08x low %08x binding match failed: "
                "status %d native %d; retained, not released\n", object, low,
                (int)match.status, match.native_error);
            return false;
        }
        if (matched) {
            LOG("[native_resources] returned rTexture %08x low %08x is the live binding%s: "
                "accepted\n", object, low,
                allow_same_member_at_other_offset ? " (same member other offset)" : "");
            return true;
        }
    }
    {
        Cpu release = *work;
        uint32_t release_ret = nr_guest_call(&release, NR_RRES_RELEASE_GUEST, object, 0u,
                                             0u, 0u);
        LOG("[native_resources] returned rTexture %08x low %08x is not the accepted live "
            "binding: original %08x consumed one factory reference -> %08x; rejected\n",
            object, low, NR_RRES_RELEASE_GUEST, release_ret);
    }
    return false;
}

/* Rate-limited evidence for one TEX fall-through.  Independent counter per
 * reason, plus one LOG the first time a key digest is seen for that reason
 * (bounded per-reason log budget; further distinct keys are counted silently).
 * Like the sound pass-through it touches no store row, no borrowed-stream
 * binding, no guest memory and no register; the state shares the file's existing
 * context mutex and the log is emitted after that mutex is released. */
static void nr_tex_log_first_pass(unsigned reason, uint32_t key_guest,
                                  const uint8_t key[NATIVE_CPU_STORE_KEY_BYTES],
                                  int value_a, int value_b);

/* Original factory branch for one raw TEX key.  Probe and stream identity are
 * checked before the factory runs; the untouched factory is called with the
 * caller's real MtArc stream and publishes the result itself.  A probe failure
 * (no TTX row) and a multi-level probe result both return NR_TEX_ORIGINAL before
 * any scope is published, so the caller can still hand the caller's own Cpu and
 * MtArc stream to the untouched original factory. */
static NrTexOutcome nr_tex_factory(Cpu *work, const uint8_t key[NATIVE_CPU_STORE_KEY_BYTES],
                                   uint32_t declared) {
    TitleTextureInfo info;
    TitleTextureStatus probe;
    int native_error = 0;
    NrTexScope scope;
    NrTexScope saved_scope;
    NrTexScope result_scope;
    uint32_t stream = work->r[1];
    uint32_t vptr = 0u;
    uint32_t slot = 0u;
    uint32_t stream_declared = 0u;
    uint32_t format_code = 0u;

    memset(&info, 0, sizeof info);
    if (stream == 0u || declared == 0u ||
        declared > TITLE_TEXTURE_MAX_PAYLOAD_BYTES) {
        LOG("[native_resources] TEX entry declared %u / stream %08x is outside the reviewed "
            "scope: NOTREADY\n", declared, stream);
        return NR_TEX_REFUSED;
    }
    probe = title_texture_probe(TITLE_TEXTURE_ROOT, key, &info, &native_error);
    if (probe != TITLE_TEXTURE_OK) {
        /* No TTX row (or an unreadable/invalid one): the native seam supplies
         * nothing, but the verbatim title/resident ARC is still the original
         * source, so the original Load/ARC path is kept - fall through instead
         * of returning R0 = 0. */
        nr_tex_log_first_pass(NR_TEX_PASS_NO_TTX, work->r[3], key, (int)probe,
                              native_error);
        return NR_TEX_ORIGINAL;
    }
    if (info.source_mips != 1u) {
        /* Multi-level store member: refusing native injection is the audited
         * contract, but refusing must not remove the original path.  Fall
         * through with no scope, no binding, no downgrade and no filled-in
         * q/g/+0xe4/+0xe8 (docs/formats/title-texture-store.md). */
        nr_tex_log_first_pass(NR_TEX_PASS_MULTI_LEVEL, work->r[3], key,
                              (int)info.source_mips, 0);
        return NR_TEX_ORIGINAL;
    }
    if (!nr_tex_low_format(info.format, &format_code)) {
        LOG("[native_resources] TEX format %u has no reviewed original low code: NOTREADY\n",
            info.format);
        return NR_TEX_REFUSED;
    }
    if (info.width == 0u || info.height == 0u || info.payload_bytes == 0u) {
        LOG("[native_resources] TEX probe returned empty dimensions/payload (%ux%u, %u): "
            "NOTREADY\n", info.width, info.height, info.payload_bytes);
        return NR_TEX_REFUSED;
    }
    if (!nr_guest_read_u32(stream, &vptr) || vptr != NR_STREAM_VPTR) {
        LOG("[native_resources] ARC stream %08x vptr %08x is not the original MtArc stream "
            "%08x: NOTREADY\n", stream, vptr, NR_STREAM_VPTR);
        return NR_TEX_REFUSED;
    }
    if (!nr_guest_read_u32(NR_STREAM_VPTR + NR_STREAM_SIZE_SLOT, &slot) ||
        slot != NR_STREAM_SIZE_FN) {
        LOG("[native_resources] ARC stream vtable +%#x is %08x, not original Size %08x: "
            "NOTREADY\n", NR_STREAM_SIZE_SLOT, slot, NR_STREAM_SIZE_FN);
        return NR_TEX_REFUSED;
    }
    if (!nr_guest_read_u32((uint64_t)stream + NR_STREAM_DECLARED, &stream_declared) ||
        stream_declared != declared) {
        LOG("[native_resources] ARC stream %08x declared %u is not the entry declared %u: "
            "NOTREADY\n", stream, stream_declared, declared);
        return NR_TEX_REFUSED;
    }

    memset(&scope, 0, sizeof scope);
    scope.active = true;
    scope.stream = stream;
    scope.declared = declared;
    scope.info = info;
    scope.format = format_code;
    memcpy(scope.key, key, NATIVE_CPU_STORE_KEY_BYTES);
    saved_scope = g_nr_tex_scope;
    g_nr_tex_scope = scope;
    fnhook_call_original(work, NR_FACTORY_GUEST);
    result_scope = g_nr_tex_scope;
    g_nr_tex_scope = saved_scope;
    LOG("[native_resources] original TEX factory returned %08x (stream %08x load_seen %d "
        "associated %d low %08x)\n", work->r[0], stream, result_scope.load_seen ? 1 : 0,
        result_scope.associated ? 1 : 0, result_scope.low);
    /* Only a factory cache/name hit (no scoped Load this invocation) may match
     * the same member at another ARC offset. */
    if (!nr_tex_accept_factory_result(work, &result_scope,
                                      !result_scope.load_seen)) {
        if (result_scope.associated && result_scope.low != 0u) {
            TitleTextureBindingResult retired =
                title_texture_binding_retire_low(result_scope.low);
            if (retired.status != TITLE_TEXTURE_BINDING_OK) {
                LOG("[native_resources] failed factory retire of low %08x returned status "
                    "%d; identity retained\n", result_scope.low, (int)retired.status);
            }
        }
        return NR_TEX_REFUSED;
    }
    return NR_TEX_HANDLED;
}

/* Log-only FNV-1a digest over the opaque 80-byte entry key: it names one member
 * in a log line without interpreting the key layout and without copying guest
 * bytes into the log. */
static uint32_t nr_key_digest(const uint8_t key[NATIVE_CPU_STORE_KEY_BYTES]) {
    uint32_t hash = 2166136261u;
    uint32_t i;

    for (i = 0u; i < NATIVE_CPU_STORE_KEY_BYTES; i++)
        hash = (hash ^ (uint32_t)key[i]) * 16777619u;
    return hash;
}

static void nr_tex_log_first_pass(unsigned reason, uint32_t key_guest,
                                  const uint8_t key[NATIVE_CPU_STORE_KEY_BYTES],
                                  int value_a, int value_b) {
    static uint32_t passes[NR_TEX_PASS_REASONS];
    static uint32_t seen[NR_TEX_PASS_REASONS][NR_TEX_PASS_LOG_KEYS];
    static unsigned used[NR_TEX_PASS_REASONS];
    uint32_t digest = nr_key_digest(key);
    uint32_t total;
    unsigned slot;
    bool known = false;
    bool first = false;

    if (reason >= NR_TEX_PASS_REASONS) return;
    nr_lock();
    passes[reason]++;
    total = passes[reason];
    for (slot = 0u; slot < used[reason]; slot++) {
        if (seen[reason][slot] != digest) continue;
        known = true;
        break;
    }
    if (!known && used[reason] < NR_TEX_PASS_LOG_KEYS) {
        seen[reason][used[reason]] = digest;
        used[reason]++;
        first = true;
    }
    nr_unlock();
    /* A full per-reason log budget is still counted, just never logged again. */
    if (!first) return;
    if (reason == NR_TEX_PASS_MULTI_LEVEL) {
        LOG("[native_resources] TEX key %08x (digest %08x) is a multi-level store member "
            "(source_mips %d): multi-level original path, the untouched original factory "
            "runs with the caller's registers and its own original MtArc stream; no scope, "
            "no binding, no release, no guest write (multi-level passes %u)\n",
            key_guest, digest, value_a, total);
    } else {
        LOG("[native_resources] TEX key %08x (digest %08x) has no usable TTX row (probe "
            "status %d native %d): no TTX original path, the untouched original factory "
            "runs with the caller's registers and its own original MtArc stream; no scope, "
            "no binding, no release, no guest write (no-TTX passes %u)\n",
            key_guest, digest, value_a, value_b, total);
    }
}

/* True for the four reviewed sound type hashes only.  Every type counts its own
 * passes through an independent counter and logs its first one; a pass touches
 * no store row, no borrowed-stream binding, no guest memory and no register.  The
 * counters share the file's existing context mutex, and the log is emitted after
 * that mutex is released. */
static bool nr_sound_passes_through(uint32_t type_hash, uint32_t key_guest,
                                    const uint8_t key[NATIVE_CPU_STORE_KEY_BYTES]) {
    static uint32_t passes[NR_SOUND_TYPES];
    unsigned index;
    bool first;

    switch (type_hash) {
    case NR_SOUND_ADPCM_TYPE_HASH:   index = 0u; break;
    case NR_SOUND_BANK_TYPE_HASH:    index = 1u; break;
    case NR_SOUND_REQUEST_TYPE_HASH: index = 2u; break;
    case NR_SOUND_STQR_TYPE_HASH:    index = 3u; break;
    default: return false;
    }
    nr_lock();
    first = passes[index] == 0u;
    passes[index]++;
    nr_unlock();
    if (first) {
        LOG("[native_resources] sound type %08x at entry key %08x (digest %08x) falls "
            "through to the original factory: no store lookup, no borrowed stream, no "
            "guest write; the original loader reads sequentially\n", type_hash,
            key_guest, nr_key_digest(key));
    }
    return true;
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
    if (nr_rd32(key + 64u) == NR_TEX_TYPE_HASH) {
        NrTexOutcome tex;

        if (declared == 0u || declared > TITLE_TEXTURE_MAX_PAYLOAD_BYTES) {
            LOG("[native_resources] TEX entry declared %u is outside 1..%u: NOTREADY\n",
                declared, TITLE_TEXTURE_MAX_PAYLOAD_BYTES);
            goto zero;
        }
        work = entry;
        tex = nr_tex_factory(&work, key, declared);
        if (tex == NR_TEX_ORIGINAL) {
            /* Multi-level member, or no TTX row at all: the native seam supplies
             * nothing, so the untouched original factory runs with the caller's
             * registers and its own original ARC entry stream, exactly like the
             * LR-mismatch case above and the four sound types below.  `c` is
             * still the caller's Cpu (the seam only worked on the `work` copy and
             * published no scope, associated no binding, released nothing and
             * wrote no guest byte), and the original loader reads/inflates the
             * verbatim ARC member itself; the original rTexture::Load selects its
             * own q/g levels. */
            fnhook_call_original(c, NR_FACTORY_GUEST);
            return;
        }
        if (tex != NR_TEX_HANDLED) goto zero;
        *c = work;
        return;
    }
    /* The four reviewed sound types fall through to the untouched original
     * factory with the caller's registers and its own original ARC entry stream,
     * exactly like the LR-mismatch case above: title.arc is deployed verbatim and
     * those loaders only read the stream sequentially (see the NR_SOUND_*
     * defines).  Every other unreviewed type, rSoundSourceOpus 0x15542770 first
     * of them, still goes to zero below. */
    if (nr_sound_passes_through(nr_rd32(key + 64u), entry.r[3], key)) {
        fnhook_call_original(c, NR_FACTORY_GUEST);
        return;
    }
    if (!nr_small_kind_for_type(nr_rd32(key + 64u), &kind) || declared == 0u ||
        declared > nr_small_max_bytes(kind)) {
        LOG("[native_resources] entry key type hash/size is not a reviewed "
            "LMT/GUI/GMD/GFD/GII profile: NOTREADY; no compressed ARC/inflate/RomFS "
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

static bool nr_tex_require_entries(void) {
    return nr_require_entry(NR_LOW_ALLOC_GUEST, "rTexture low allocate") &&
           nr_require_entry(NR_LOW_INIT_GUEST, "rTexture low init") &&
           nr_require_entry(NR_LOW_DELETE_GUEST, "rTexture low deleting destructor") &&
           nr_require_entry(NR_LOW_FINAL_DTOR_GUEST, "rTexture low final destructor") &&
           nr_require_entry(NR_TEXTURE_LOAD_GUEST, "rTexture Load") &&
           nr_require_entry(NR_RRES_RELEASE_GUEST, "rResource manager release");
}

bool native_resources_install(void) {
    NrApi api;
    uint32_t read_detour = 0u;
    uint32_t factory_detour = 0u;
    uint32_t tex_load_detour = 0u;
    uint32_t low_dtor_detour = 0u;
    bool read_hooked = false;
    bool factory_hooked = false;
    bool tex_load_hooked = false;
    bool low_dtor_hooked = false;

    if (g_nr_installed) return true;
    if (!nr_api_resolve(&api)) {
        LOG("[native_resources] installation preflight failed: no hook installed\n");
        return false;
    }
    if (!nr_tex_require_entries()) {
        LOG("[native_resources] rTexture TEX preflight failed: no hook installed\n");
        return false;
    }
    read_detour = hle_register("<native_resources_read>", native_resources_read_detour);
    if (read_detour == 0u) goto fail;
    if (!fnhook_set(NR_READ_GUEST, read_detour)) goto fail;
    read_hooked = true;
    factory_detour = hle_register("<native_resources_factory>", native_resources_detour);
    if (factory_detour == 0u) goto fail;
    if (!fnhook_set(NR_FACTORY_GUEST, factory_detour)) goto fail;
    factory_hooked = true;
    tex_load_detour =
        hle_register("<native_resources_tex_load>", native_resources_tex_load_detour);
    if (tex_load_detour == 0u) goto fail;
    if (!fnhook_set(NR_TEXTURE_LOAD_GUEST, tex_load_detour)) goto fail;
    tex_load_hooked = true;
    low_dtor_detour =
        hle_register("<native_resources_low_dtor>", native_resources_low_dtor_detour);
    if (low_dtor_detour == 0u) goto fail;
    if (!fnhook_set(NR_LOW_FINAL_DTOR_GUEST, low_dtor_detour)) goto fail;
    low_dtor_hooked = true;
    g_nr_installed = true;
    LOG("[native_resources] installed Read %08x, factory %08x, TEX Load %08x and low "
        "destructor %08x hooks\n", NR_READ_GUEST, NR_FACTORY_GUEST, NR_TEXTURE_LOAD_GUEST,
        NR_LOW_FINAL_DTOR_GUEST);
    return true;

fail:
    if (low_dtor_hooked) (void)fnhook_set(NR_LOW_FINAL_DTOR_GUEST, 0u);
    if (tex_load_hooked) (void)fnhook_set(NR_TEXTURE_LOAD_GUEST, 0u);
    if (factory_hooked) (void)fnhook_set(NR_FACTORY_GUEST, 0u);
    if (read_hooked) (void)fnhook_set(NR_READ_GUEST, 0u);
    LOG("[native_resources] installation failed after partial setup: cleared every installed "
        "hook; no hook active\n");
    return false;
}
