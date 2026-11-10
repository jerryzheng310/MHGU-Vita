#include <pthread.h>
#include <stddef.h>
#include <string.h>

#include "native_gxm.h"
#include "rt.h"

#define NGX_PARAMETER_BUFFER_MIN 0x40000u

typedef struct NgxBlockState {
    bool owned;
    SceUID uid;
    void *base;
    SceSize bytes;
} NgxBlockState;

typedef struct NgxRoot {
    NgxPhase phase;
    NgxBusyOp busy_op;
    bool attempted;
    bool global_init_owned;
    bool context_owned;
    bool context_attempted;
    bool context_output_nonnull;
    bool uncertain;
    SceGxmContext *context;
    SceGxmContextParams context_params;
    NgxBlockState blocks[NGX_BLOCK_COUNT];
    uint32_t owned_mask;
    uint32_t mapped_mask;
    uint32_t map_uncertain_mask;
    bool usse_offset_known;
    bool borrowed;
    unsigned int usse_offset;
    int last_raw;
    NgxStep last_step;
    uint32_t last_block;
    uint64_t bytes_owned;
    NgxConfig cfg;
} NgxRoot;

static NgxRoot g_root;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static const char *const g_block_names[NGX_BLOCK_COUNT] = {
    "mhgu_gxm_host",
    "mhgu_gxm_vdm",
    "mhgu_gxm_vertex",
    "mhgu_gxm_fragment",
    "mhgu_gxm_usse"
};

static void ngx_lock(void) {
    int rc = pthread_mutex_lock(&g_lock);
    if (rc != 0) FATAL("native_gxm: mutex lock failed (%d)\n", rc);
}

static void ngx_unlock(void) {
    int rc = pthread_mutex_unlock(&g_lock);
    if (rc != 0) FATAL("native_gxm: mutex unlock failed (%d)\n", rc);
}

static mhgu_aot_result ngx_result(mhgu_aot_status status, int raw, NgxStep step, uint32_t block) {
    mhgu_aot_result r;
    r.status = status;
    r.platform_error = raw;
    r.bytes_completed = 0u;
    r.detail = ((uint32_t)step & 0xFFu) | ((block & 0xFFu) << 8);
    return r;
}

static uint32_t ngx_bit(unsigned int block) {
    return 1u << block;
}

/* The two flag sets the provider hands to sceGxmInitialize: the default set, and the
default set plus EXTENDED_FORMAT (the ETC1 requirement).  Everything else is refused
before any SDK call; the accepted value is passed through unchanged and the SDK's own
rc is what records whether the device accepted it. */
static bool ngx_init_flags_allowed(unsigned int flags) {
    const unsigned int defaults = (unsigned int)SCE_GXM_INITIALIZE_FLAG_DEFAULT;
    const unsigned int extended = (unsigned int)SCE_GXM_INITIALIZE_FLAG_EXTENDED_FORMAT;
    return flags == defaults || flags == (defaults | extended);
}

static mhgu_aot_result ngx_validate(const NgxConfig *cfg) {
    unsigned int i;
    if (cfg == NULL ||
        !ngx_init_flags_allowed(cfg->init.flags) ||
        cfg->init.displayQueueCallback == NULL ||
        cfg->init.displayQueueMaxPendingCount == 0u ||
        cfg->init.parameterBufferSize < NGX_PARAMETER_BUFFER_MIN ||
        cfg->blocks[NGX_BLOCK_HOST].bytes < (SceSize)SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE) {
        return ngx_result(MHGU_AOT_ERR_PRECONDITION, 0, NGX_STEP_VALIDATE, NGX_BLOCK_NONE);
    }
    for (i = 0u; i < (unsigned int)NGX_BLOCK_COUNT; i++) {
        if (cfg->blocks[i].bytes == 0u) {
            return ngx_result(MHGU_AOT_ERR_PRECONDITION, 0, NGX_STEP_VALIDATE, i);
        }
    }
    return ngx_result(MHGU_AOT_OK, 0, NGX_STEP_VALIDATE, NGX_BLOCK_NONE);
}

static mhgu_aot_result ngx_start_fail(mhgu_aot_status status, int raw, NgxStep step, uint32_t block) {
    ngx_lock();
    g_root.busy_op = NGX_BUSY_NONE;
    g_root.phase = NGX_PHASE_START_PARTIAL;
    g_root.last_raw = raw;
    g_root.last_step = step;
    g_root.last_block = block;
    g_root.uncertain = false;
    ngx_unlock();
    return ngx_result(status, raw, step, block);
}

mhgu_aot_result ngx_start(const NgxConfig *cfg) {
    NgxConfig local;
    void *bases[NGX_BLOCK_COUNT] = {NULL};
    SceSize bytes[NGX_BLOCK_COUNT] = {0};
    unsigned int usse_offset = 0u;
    mhgu_aot_result vr;
    int rc;
    unsigned int i;

    if (cfg == NULL) {
        return ngx_result(MHGU_AOT_ERR_PRECONDITION, 0, NGX_STEP_VALIDATE, NGX_BLOCK_NONE);
    }
    local = *cfg;
    vr = ngx_validate(&local);
    if (vr.status != MHGU_AOT_OK) return vr;

    ngx_lock();
    if (g_root.busy_op != NGX_BUSY_NONE) {
        ngx_unlock();
        return ngx_result(MHGU_AOT_ERR_BUSY, 0, NGX_STEP_NONE, NGX_BLOCK_NONE);
    }
    if (g_root.attempted || g_root.phase != NGX_PHASE_UNSTARTED) {
        ngx_unlock();
        return ngx_result(MHGU_AOT_ERR_ALREADY, 0, NGX_STEP_NONE, NGX_BLOCK_NONE);
    }
    g_root.cfg = local;
    g_root.attempted = true;
    g_root.busy_op = NGX_BUSY_START;
    g_root.phase = NGX_PHASE_START_PARTIAL;
    g_root.last_raw = 0;
    g_root.last_step = NGX_STEP_INITIALIZE;
    g_root.last_block = NGX_BLOCK_NONE;
    ngx_unlock();

    /* The caller's flags go to the SDK unchanged (DEFAULT or DEFAULT|EXTENDED_FORMAT);
       the entry point stays sceGxmInitialize, and whether the device accepts
       EXTENDED_FORMAT is its real rc, recorded immediately below. */
    rc = sceGxmInitialize(&g_root.cfg.init);

    ngx_lock();
    g_root.last_raw = rc;
    g_root.last_step = NGX_STEP_INITIALIZE;
    g_root.last_block = NGX_BLOCK_NONE;
    if (rc != 0) {
        /* A REFUSED initialize consumed nothing: the SDK created no global state, no
         * block exists and the context was never attempted, so the provider returns
         * to UNSTARTED and a retry with different flags is legitimate.  The refusal
         * itself stays recorded in last_raw/last_step.  (Measured need: Vita3K
         * answers 0x805b0003 to DEFAULT|EXTENDED_FORMAT; the diagnostic then retries
         * with DEFAULT and keeps measuring the ETC1 texture calls.) */
        g_root.global_init_owned = false;
        g_root.attempted = false;
        g_root.phase = NGX_PHASE_UNSTARTED;
        g_root.uncertain = false;
        g_root.busy_op = NGX_BUSY_NONE;
        ngx_unlock();
        return ngx_result(MHGU_AOT_ERR_KERNEL, rc, NGX_STEP_INITIALIZE, NGX_BLOCK_NONE);
    }
    g_root.global_init_owned = true;
    g_root.last_raw = 0;
    ngx_unlock();

    for (i = 0u; i < (unsigned int)NGX_BLOCK_COUNT; i++) {
        const NgxBlock *b = &local.blocks[i];
        SceKernelAllocMemBlockOpt opt;
        SceUID uid;
        void *base = NULL;

        memset(&opt, 0, sizeof opt);
        opt.size = (SceSize)sizeof opt;
        if (b->alignment != 0u) {
            opt.attr = SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT;
            opt.alignment = b->alignment;
        }
        uid = sceKernelAllocMemBlock(g_block_names[i], b->type, b->bytes, &opt);
        ngx_lock();
        g_root.last_step = NGX_STEP_ALLOC;
        g_root.last_block = i;
        g_root.last_raw = (uid < 0) ? uid : 0;
        if (uid >= 0) {
            bytes[i] = b->bytes;
            g_root.blocks[i].owned = true;
            g_root.blocks[i].uid = uid;
            g_root.blocks[i].bytes = b->bytes;
            g_root.owned_mask |= ngx_bit(i);
            g_root.bytes_owned += (uint64_t)b->bytes;
        }
        ngx_unlock();
        if (uid < 0) {
            return ngx_start_fail(MHGU_AOT_ERR_KERNEL, uid, NGX_STEP_ALLOC, i);
        }

        rc = sceKernelGetMemBlockBase(uid, &base);
        ngx_lock();
        g_root.last_step = NGX_STEP_GETBASE;
        g_root.last_block = i;
        g_root.last_raw = rc;
        if (rc != 0) {
            ngx_unlock();
            return ngx_start_fail(MHGU_AOT_ERR_KERNEL, rc, NGX_STEP_GETBASE, i);
        }
        if (base == NULL) {
            g_root.last_raw = 0;
            ngx_unlock();
            return ngx_start_fail(MHGU_AOT_ERR_STORAGE, 0, NGX_STEP_GETBASE, i);
        }
        bases[i] = base;
        g_root.blocks[i].base = base;
        ngx_unlock();
    }

    for (i = (unsigned int)NGX_BLOCK_VDM; i <= (unsigned int)NGX_BLOCK_FRAGMENT; i++) {
        rc = sceGxmMapMemory(bases[i], bytes[i],
                             local.attrs[i - (unsigned int)NGX_BLOCK_VDM]);
        ngx_lock();
        g_root.last_step = NGX_STEP_MAP;
        g_root.last_block = i;
        g_root.last_raw = rc;
        if (rc == 0) {
            g_root.mapped_mask |= ngx_bit(i);
            g_root.map_uncertain_mask &= ~ngx_bit(i);
        } else {
            g_root.map_uncertain_mask |= ngx_bit(i);
        }
        ngx_unlock();
        if (rc != 0) {
            return ngx_start_fail(MHGU_AOT_ERR_KERNEL, rc, NGX_STEP_MAP, i);
        }
    }

    rc = sceGxmMapFragmentUsseMemory(bases[NGX_BLOCK_USSE], bytes[NGX_BLOCK_USSE], &usse_offset);
    ngx_lock();
    g_root.last_step = NGX_STEP_MAP_USSE;
    g_root.last_block = NGX_BLOCK_USSE;
    g_root.last_raw = rc;
    if (rc == 0) {
        g_root.mapped_mask |= ngx_bit(NGX_BLOCK_USSE);
        g_root.map_uncertain_mask &= ~ngx_bit(NGX_BLOCK_USSE);
        g_root.usse_offset = usse_offset;
        g_root.usse_offset_known = true;
    } else {
        g_root.map_uncertain_mask |= ngx_bit(NGX_BLOCK_USSE);
        g_root.usse_offset_known = false;
    }
    ngx_unlock();
    if (rc != 0) {
        return ngx_start_fail(MHGU_AOT_ERR_KERNEL, rc, NGX_STEP_MAP_USSE, NGX_BLOCK_USSE);
    }

    ngx_lock();
    memset(&g_root.context_params, 0, sizeof g_root.context_params);
    g_root.context_params.hostMem = bases[NGX_BLOCK_HOST];
    g_root.context_params.hostMemSize = bytes[NGX_BLOCK_HOST];
    g_root.context_params.vdmRingBufferMem = bases[NGX_BLOCK_VDM];
    g_root.context_params.vdmRingBufferMemSize = bytes[NGX_BLOCK_VDM];
    g_root.context_params.vertexRingBufferMem = bases[NGX_BLOCK_VERTEX];
    g_root.context_params.vertexRingBufferMemSize = bytes[NGX_BLOCK_VERTEX];
    g_root.context_params.fragmentRingBufferMem = bases[NGX_BLOCK_FRAGMENT];
    g_root.context_params.fragmentRingBufferMemSize = bytes[NGX_BLOCK_FRAGMENT];
    g_root.context_params.fragmentUsseRingBufferMem = bases[NGX_BLOCK_USSE];
    g_root.context_params.fragmentUsseRingBufferMemSize = bytes[NGX_BLOCK_USSE];
    g_root.context_params.fragmentUsseRingBufferOffset = usse_offset;
    g_root.context_attempted = true;
    g_root.last_step = NGX_STEP_CREATE;
    g_root.last_block = NGX_BLOCK_NONE;
    g_root.last_raw = 0;
    ngx_unlock();

    {
        SceGxmContext *ctx = NULL;
        rc = sceGxmCreateContext(&g_root.context_params, &ctx);
        ngx_lock();
        g_root.last_step = NGX_STEP_CREATE;
        g_root.last_block = NGX_BLOCK_NONE;
        g_root.last_raw = rc;
        if (rc == 0 && ctx != NULL) {
            g_root.context = ctx;
            g_root.context_owned = true;
            g_root.context_output_nonnull = true;
            g_root.uncertain = false;
            g_root.phase = NGX_PHASE_CONTEXT_OWNED;
            g_root.busy_op = NGX_BUSY_NONE;
            ngx_unlock();
            return ngx_result(MHGU_AOT_OK, 0, NGX_STEP_CREATE, NGX_BLOCK_NONE);
        }
        g_root.context = ctx;
        g_root.context_owned = false;
        g_root.context_output_nonnull = (ctx != NULL);
        g_root.uncertain = true;
        g_root.phase = NGX_PHASE_CONTEXT_UNCERTAIN;
        g_root.busy_op = NGX_BUSY_NONE;
        if (rc == 0) {
            g_root.last_raw = 0;
            ngx_unlock();
            return ngx_result(MHGU_AOT_ERR_STORAGE, 0, NGX_STEP_CREATE, NGX_BLOCK_NONE);
        }
        ngx_unlock();
        return ngx_result(MHGU_AOT_ERR_KERNEL, rc, NGX_STEP_CREATE, NGX_BLOCK_NONE);
    }
}

mhgu_aot_result ngx_query(NgxInfo *out) {
    if (out == NULL) {
        return ngx_result(MHGU_AOT_ERR_PRECONDITION, 0, NGX_STEP_QUERY, NGX_BLOCK_NONE);
    }
    ngx_lock();
    if (g_root.busy_op != NGX_BUSY_NONE) {
        memset(out, 0, sizeof *out);
        out->busy_op = g_root.busy_op;
        out->snapshot_valid = false;
        ngx_unlock();
        return ngx_result(MHGU_AOT_ERR_BUSY, 0, NGX_STEP_QUERY, NGX_BLOCK_NONE);
    }
    memset(out, 0, sizeof *out);
    out->snapshot_valid = true;
    out->phase = g_root.phase;
    out->busy_op = NGX_BUSY_NONE;
    out->global_init_owned = g_root.global_init_owned;
    out->context_owned = g_root.context_owned;
    out->context_attempted = g_root.context_attempted;
    out->context_output_nonnull = g_root.context_output_nonnull;
    out->uncertain = g_root.uncertain;
    out->owned_mask = g_root.owned_mask;
    out->mapped_mask = g_root.mapped_mask;
    out->map_uncertain_mask = g_root.map_uncertain_mask;
    out->usse_offset_known = g_root.usse_offset_known;
    out->borrowed = g_root.borrowed;
    out->last_raw = g_root.last_raw;
    out->last_step = g_root.last_step;
    out->last_block = g_root.last_block;
    out->bytes_owned = g_root.bytes_owned;
    ngx_unlock();
    return ngx_result(MHGU_AOT_OK, 0, NGX_STEP_QUERY, NGX_BLOCK_NONE);
}

mhgu_aot_result ngx_borrow_begin(SceGxmContext **ctx) {
    if (ctx == NULL) {
        return ngx_result(MHGU_AOT_ERR_PRECONDITION, 0, NGX_STEP_NONE, NGX_BLOCK_NONE);
    }
    ngx_lock();
    if (g_root.busy_op != NGX_BUSY_NONE) {
        ngx_unlock();
        return ngx_result(MHGU_AOT_ERR_BUSY, 0, NGX_STEP_NONE, NGX_BLOCK_NONE);
    }
    if (g_root.borrowed) {
        ngx_unlock();
        return ngx_result(MHGU_AOT_ERR_ALREADY, 0, NGX_STEP_NONE, NGX_BLOCK_NONE);
    }
    if (g_root.phase != NGX_PHASE_CONTEXT_OWNED || !g_root.context_owned ||
        g_root.context == NULL) {
        /* START_PARTIAL, START_FAILED, CONTEXT_UNCERTAIN, RELEASE_* and UNSTARTED all
         * refuse: only an owned, non-NULL context is ever exported. */
        ngx_unlock();
        return ngx_result(MHGU_AOT_ERR_PRECONDITION, 0, NGX_STEP_NONE, NGX_BLOCK_NONE);
    }
    g_root.borrowed = true;
    g_root.last_raw = 0;
    g_root.last_step = NGX_STEP_CREATE;
    g_root.last_block = NGX_BLOCK_NONE;
    *ctx = g_root.context;
    ngx_unlock();
    return ngx_result(MHGU_AOT_OK, 0, NGX_STEP_CREATE, NGX_BLOCK_NONE);
}

mhgu_aot_result ngx_borrow_end(void) {
    ngx_lock();
    if (!g_root.borrowed) {
        ngx_unlock();
        return ngx_result(MHGU_AOT_ERR_NO_BORROW, 0, NGX_STEP_NONE, NGX_BLOCK_NONE);
    }
    /* Clears the pin only; the phase and every ring root stay exactly as Create left them. */
    g_root.borrowed = false;
    g_root.last_raw = 0;
    ngx_unlock();
    return ngx_result(MHGU_AOT_OK, 0, NGX_STEP_NONE, NGX_BLOCK_NONE);
}

mhgu_aot_result ngx_release(void) {
    bool ctx_owned;
    SceGxmContext *ctx;
    bool owned[NGX_BLOCK_COUNT];
    bool needs_unmap[NGX_BLOCK_COUNT];
    SceUID uids[NGX_BLOCK_COUNT];
    void *bases[NGX_BLOCK_COUNT];
    SceSize bytes[NGX_BLOCK_COUNT];
    int first_raw = 0;
    NgxStep first_step = NGX_STEP_NONE;
    uint32_t first_block = NGX_BLOCK_NONE;
    bool had_error = false;
    bool any_owned = false;
    unsigned int i;

    ngx_lock();
    if (g_root.busy_op != NGX_BUSY_NONE) {
        ngx_unlock();
        return ngx_result(MHGU_AOT_ERR_BUSY, 0, NGX_STEP_NONE, NGX_BLOCK_NONE);
    }
    if (g_root.phase == NGX_PHASE_UNSTARTED ||
        g_root.phase == NGX_PHASE_START_FAILED ||
        g_root.phase == NGX_PHASE_RELEASED) {
        ngx_unlock();
        return ngx_result(MHGU_AOT_ERR_PRECONDITION, 0, NGX_STEP_NONE, NGX_BLOCK_NONE);
    }
    if (g_root.uncertain || g_root.phase == NGX_PHASE_CONTEXT_UNCERTAIN) {
        ngx_unlock();
        return ngx_result(MHGU_AOT_ERR_BUSY, 0, NGX_STEP_NONE, NGX_BLOCK_NONE);
    }
    if (g_root.borrowed) {
        /* A live borrow pins the context: no Destroy, no Unmap, no Free. */
        ngx_unlock();
        return ngx_result(MHGU_AOT_ERR_BUSY, 0, NGX_STEP_NONE, NGX_BLOCK_NONE);
    }
    g_root.busy_op = NGX_BUSY_RELEASE;
    ctx_owned = g_root.context_owned;
    ctx = g_root.context;
    for (i = 0u; i < (unsigned int)NGX_BLOCK_COUNT; i++) {
        owned[i] = g_root.blocks[i].owned;
        needs_unmap[i] = ((g_root.mapped_mask | g_root.map_uncertain_mask) & ngx_bit(i)) != 0u;
        uids[i] = g_root.blocks[i].uid;
        bases[i] = g_root.blocks[i].base;
        bytes[i] = g_root.blocks[i].bytes;
    }
    ngx_unlock();

    if (ctx_owned && ctx == NULL) {
        FATAL("native_gxm: context owned without pointer\n");
    }

    if (ctx_owned) {
        int rc = sceGxmDestroyContext(ctx);
        ngx_lock();
        g_root.last_step = NGX_STEP_DESTROY;
        g_root.last_block = NGX_BLOCK_NONE;
        g_root.last_raw = rc;
        if (rc != 0) {
            g_root.context = ctx;
            g_root.context_owned = true;
            g_root.context_output_nonnull = true;
            g_root.uncertain = true;
            g_root.phase = NGX_PHASE_CONTEXT_UNCERTAIN;
            g_root.busy_op = NGX_BUSY_NONE;
            ngx_unlock();
            return ngx_result(MHGU_AOT_ERR_KERNEL, rc, NGX_STEP_DESTROY, NGX_BLOCK_NONE);
        }
        g_root.context = NULL;
        g_root.context_owned = false;
        g_root.context_attempted = true;
        g_root.uncertain = false;
        ngx_unlock();
    }

    if (needs_unmap[NGX_BLOCK_USSE]) {
        int rc = sceGxmUnmapFragmentUsseMemory(bases[NGX_BLOCK_USSE]);
        ngx_lock();
        g_root.last_step = NGX_STEP_UNMAP_USSE;
        g_root.last_block = NGX_BLOCK_USSE;
        g_root.last_raw = rc;
        if (rc == 0) {
            needs_unmap[NGX_BLOCK_USSE] = false;
            g_root.mapped_mask &= ~ngx_bit(NGX_BLOCK_USSE);
            g_root.map_uncertain_mask &= ~ngx_bit(NGX_BLOCK_USSE);
            g_root.usse_offset_known = false;
        } else if (!had_error) {
            had_error = true;
            first_raw = rc;
            first_step = NGX_STEP_UNMAP_USSE;
            first_block = NGX_BLOCK_USSE;
        }
        ngx_unlock();
    }

    for (i = (unsigned int)NGX_BLOCK_FRAGMENT; i >= (unsigned int)NGX_BLOCK_VDM; i--) {
        int rc;
        if (!needs_unmap[i]) continue;
        rc = sceGxmUnmapMemory(bases[i]);
        ngx_lock();
        g_root.last_step = NGX_STEP_UNMAP;
        g_root.last_block = i;
        g_root.last_raw = rc;
        if (rc == 0) {
            needs_unmap[i] = false;
            g_root.mapped_mask &= ~ngx_bit(i);
            g_root.map_uncertain_mask &= ~ngx_bit(i);
        } else if (!had_error) {
            had_error = true;
            first_raw = rc;
            first_step = NGX_STEP_UNMAP;
            first_block = i;
        }
        ngx_unlock();
    }

    for (i = (unsigned int)NGX_BLOCK_COUNT; i > 0u; i--) {
        unsigned int b = i - 1u;
        int rc;
        if (!owned[b]) continue;
        if (needs_unmap[b]) continue;
        rc = sceKernelFreeMemBlock(uids[b]);
        ngx_lock();
        g_root.last_step = NGX_STEP_FREE;
        g_root.last_block = b;
        g_root.last_raw = rc;
        if (rc == 0) {
            owned[b] = false;
            g_root.blocks[b].owned = false;
            g_root.blocks[b].uid = 0;
            g_root.blocks[b].base = NULL;
            g_root.blocks[b].bytes = 0u;
            g_root.owned_mask &= ~ngx_bit(b);
            if (g_root.bytes_owned < (uint64_t)bytes[b]) {
                FATAL("native_gxm: bytes_owned underflow\n");
            }
            g_root.bytes_owned -= (uint64_t)bytes[b];
        } else if (!had_error) {
            had_error = true;
            first_raw = rc;
            first_step = NGX_STEP_FREE;
            first_block = b;
        }
        ngx_unlock();
    }

    ngx_lock();
    g_root.busy_op = NGX_BUSY_NONE;
    if (had_error) {
        g_root.last_raw = first_raw;
        g_root.last_step = first_step;
        g_root.last_block = first_block;
    }
    for (i = 0u; i < (unsigned int)NGX_BLOCK_COUNT; i++) {
        if (g_root.blocks[i].owned) {
            any_owned = true;
            break;
        }
    }
    if (!any_owned && !g_root.context_owned) {
        g_root.phase = NGX_PHASE_RELEASED;
    } else {
        g_root.phase = NGX_PHASE_RELEASE_PARTIAL;
    }
    ngx_unlock();

    if (had_error) {
        return ngx_result(MHGU_AOT_ERR_KERNEL, first_raw, first_step, first_block);
    }
    return ngx_result(MHGU_AOT_OK, 0, NGX_STEP_NONE, NGX_BLOCK_NONE);
}
