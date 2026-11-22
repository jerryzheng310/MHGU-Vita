/* Real renderer-side owner/lease table -- see title_texture_binding.h. */
#include "title_texture_binding.h"

#include <pthread.h>
#include <stddef.h>
#include <string.h>

#include "native_gxm.h"
typedef struct TitleTextureBindingEntry {
    bool used;
    bool loaded;
    bool retired;
    bool load_failed; /* title_texture_load allocated/mapped but did not finish */
    uint32_t guest_rtexture;
    uint32_t guest_low;
    uint32_t leases; /* 0 or 1: one frame lease per texture */
    uint64_t generation;
    TitleTextureStatus texture_status;
    int texture_native_error;
    uint8_t key[TITLE_TEXTURE_KEY_BYTES];
    TitleTextureInfo info; /* complete probe identity saved at associate */
    TitleTexture texture;
} TitleTextureBindingEntry;

static TitleTextureBindingEntry g_entries[TITLE_TEXTURE_BINDING_MAX];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static TitleTextureBindingResult tb_result(TitleTextureBindingStatus status,
                                           TitleTextureStatus texture_status,
                                           int native_error) {
    return (TitleTextureBindingResult){status, texture_status, native_error};
}
static TitleTextureBindingResult tb_ok(void) { return tb_result(TITLE_TEXTURE_BINDING_OK, TITLE_TEXTURE_OK, 0); }

static TitleTextureBindingResult tb_lock(void) {
    int rc = pthread_mutex_lock(&g_lock);
    if (rc != 0) return tb_result(TITLE_TEXTURE_BINDING_LOCK, TITLE_TEXTURE_OK, rc);
    return tb_ok();
}

static TitleTextureBindingResult tb_unlock(TitleTextureBindingResult r) {
    int rc = pthread_mutex_unlock(&g_lock);
    return (rc != 0 && r.status == TITLE_TEXTURE_BINDING_OK)
               ? tb_result(TITLE_TEXTURE_BINDING_LOCK, TITLE_TEXTURE_OK, rc)
               : r;
}

/* Empty a slot but keep its generation so a stale lease cannot name a reuse. */
static void tb_clear(TitleTextureBindingEntry *e) {
    uint64_t generation = e->generation;
    memset(e, 0, sizeof *e);
    e->generation = generation;
    e->texture.uid = (SceUID)-1;
}

static bool tb_info_equal(const TitleTextureInfo *a, const TitleTextureInfo *b) {
    return a->version == b->version && a->width == b->width &&
           a->height == b->height && a->format == b->format &&
           a->source_mips == b->source_mips &&
           a->level0_bytes == b->level0_bytes &&
           a->payload_bytes == b->payload_bytes &&
           memcmp(a->sha256, b->sha256, TITLE_TEXTURE_SHA_BYTES) == 0;
}

static bool tb_identity_equal(const TitleTextureBindingEntry *e,
                              const uint8_t key[TITLE_TEXTURE_KEY_BYTES],
                              const TitleTextureInfo *info) {
    return memcmp(e->key, key, TITLE_TEXTURE_KEY_BYTES) == 0 &&
           tb_info_equal(&e->info, info);
}

/* Cache-only same-member identity: the first 76 raw-key bytes and every
 * TitleTextureInfo field (version/dimensions/format/mips/level0/payload/SHA)
 * agree; only the final 4-byte ARC payload offset may differ. */
static bool tb_identity_same_member(const TitleTextureBindingEntry *e,
                                    const uint8_t key[TITLE_TEXTURE_KEY_BYTES],
                                    const TitleTextureInfo *info) {
    return memcmp(e->key, key, TITLE_TEXTURE_KEY_BYTES - 4u) == 0 &&
           tb_info_equal(&e->info, info);
}

static bool tb_entry_live(const TitleTextureBindingEntry *e) {
    return e->used && !e->retired && !e->load_failed;
}

/* A no-resource, no-lease entry has no GXM work to defer: clear it in place
 * under the mutex.  A real CDRAM/map owner is only marked and waits for
 * collect after the caller's finish. */
static void tb_retire_locked(TitleTextureBindingEntry *e) {
    if (e->leases == 0u && !e->texture.uid_owned && !e->texture.mapped) {
        tb_clear(e);
        return;
    }
    e->retired = true;
}

/* Exact lookup by the pair, never by low alone.  A partial identity match sets
 * *conflict instead of being treated as a new owner. */
static TitleTextureBindingEntry *tb_lookup_locked(uint32_t guest_rtexture,
                                                  uint32_t guest_low,
                                                  bool *conflict) {
    unsigned int i;
    *conflict = false;
    for (i = 0u; i < TITLE_TEXTURE_BINDING_MAX; i++) {
        TitleTextureBindingEntry *e = &g_entries[i];
        if (!e->used) continue;
        if (e->guest_rtexture == guest_rtexture) {
            if (e->guest_low == guest_low) return e;
            *conflict = true;
            return NULL;
        }
        if (e->guest_low == guest_low) {
            *conflict = true;
            return NULL;
        }
    }
    return NULL;
}

TitleTextureBindingResult title_texture_binding_associate(
    uint32_t guest_rtexture, uint32_t guest_low,
    const uint8_t key[TITLE_TEXTURE_KEY_BYTES],
    const TitleTextureInfo *info) {
    TitleTextureBindingResult r;
    TitleTextureBindingEntry *e;
    bool conflict;
    unsigned int i;

    if (guest_rtexture == 0u || guest_low == 0u || key == NULL || info == NULL ||
        !title_texture_info_complete_chain(info))
        return tb_result(TITLE_TEXTURE_BINDING_INVALID, TITLE_TEXTURE_OK, 0);
    r = tb_lock();
    if (r.status != TITLE_TEXTURE_BINDING_OK) return r;

    e = tb_lookup_locked(guest_rtexture, guest_low, &conflict);
    if (e != NULL) {
        if (!tb_identity_equal(e, key, info)) {
            r = tb_result(TITLE_TEXTURE_BINDING_CONFLICT, TITLE_TEXTURE_OK, 0);
        } else if (e->retired) {
            r = tb_result(TITLE_TEXTURE_BINDING_RETIRED, TITLE_TEXTURE_OK, 0);
        } else if (e->load_failed) {
            r = tb_result(TITLE_TEXTURE_BINDING_LOAD, e->texture_status,
                          e->texture_native_error);
        } else {
            /* Idempotent live repeat: keep the lease generation untouched. */
            r = tb_ok();
        }
        return tb_unlock(r);
    }
    if (conflict)
        return tb_unlock(tb_result(TITLE_TEXTURE_BINDING_CONFLICT,
                                   TITLE_TEXTURE_OK, 0));
    for (i = 0u; i < TITLE_TEXTURE_BINDING_MAX; i++) {
        if (!g_entries[i].used) break;
    }
    if (i == TITLE_TEXTURE_BINDING_MAX) {
        r = tb_result(TITLE_TEXTURE_BINDING_FULL, TITLE_TEXTURE_OK, 0);
        return tb_unlock(r);
    }
    e = &g_entries[i];
    tb_clear(e);
    e->generation++;
    if (e->generation == 0u) e->generation = 1u;
    e->used = true;
    e->guest_rtexture = guest_rtexture;
    e->guest_low = guest_low;
    memcpy(e->key, key, TITLE_TEXTURE_KEY_BYTES);
    e->info = *info;
    r = tb_ok();
    return tb_unlock(r);
}

TitleTextureBindingResult title_texture_binding_matches(
    uint32_t guest_rtexture, uint32_t guest_low,
    const uint8_t key[TITLE_TEXTURE_KEY_BYTES],
    const TitleTextureInfo *info, bool allow_same_member_at_other_offset,
    bool *matches) {
    TitleTextureBindingResult r;
    TitleTextureBindingEntry *e;
    bool conflict;

    if (matches == NULL) return tb_result(TITLE_TEXTURE_BINDING_INVALID, TITLE_TEXTURE_OK, 0);
    *matches = false;
    if (guest_rtexture == 0u || guest_low == 0u || key == NULL || info == NULL)
        return tb_result(TITLE_TEXTURE_BINDING_INVALID, TITLE_TEXTURE_OK, 0);
    r = tb_lock();
    if (r.status != TITLE_TEXTURE_BINDING_OK) return r;
    e = tb_lookup_locked(guest_rtexture, guest_low, &conflict);
    (void)conflict;
    if (e != NULL && tb_entry_live(e) &&
        (tb_identity_equal(e, key, info) ||
         (allow_same_member_at_other_offset &&
          tb_identity_same_member(e, key, info))))
        *matches = true;
    r = tb_ok();
    return tb_unlock(r);
}

TitleTextureBindingResult title_texture_binding_resolve_low(
    uint32_t guest_low, bool *found, uint32_t *guest_rtexture,
    TitleTextureInfo *info_out) {
    TitleTextureBindingResult r;
    TitleTextureBindingEntry *match = NULL;
    unsigned int i;

    if (found == NULL || guest_rtexture == NULL || info_out == NULL)
        return tb_result(TITLE_TEXTURE_BINDING_INVALID, TITLE_TEXTURE_OK, 0);
    *found = false;
    *guest_rtexture = 0u;
    memset(info_out, 0, sizeof *info_out);
    if (guest_low == 0u)
        return tb_result(TITLE_TEXTURE_BINDING_INVALID, TITLE_TEXTURE_OK, 0);
    r = tb_lock();
    if (r.status != TITLE_TEXTURE_BINDING_OK) return r;

    /* Lookup only: count live entries naming this low, never load or lease. */
    for (i = 0u; i < TITLE_TEXTURE_BINDING_MAX; i++) {
        TitleTextureBindingEntry *e = &g_entries[i];
        if (!tb_entry_live(e) || e->guest_low != guest_low) continue;
        if (match != NULL) {
            r = tb_result(TITLE_TEXTURE_BINDING_CONFLICT, TITLE_TEXTURE_OK, 0);
            return tb_unlock(r);
        }
        match = e;
    }
    if (match != NULL) {
        *guest_rtexture = match->guest_rtexture;
        *info_out = match->info;
        *found = true;
    }
    r = tb_ok();
    return tb_unlock(r);
}

TitleTextureBindingResult title_texture_binding_acquire(
    uint32_t guest_rtexture, uint32_t guest_low, TitleTextureLease *lease,
    const SceGxmTexture **texture) {
    TitleTextureBindingResult r;
    TitleTextureBindingEntry *e;
    TitleTextureStatus load_status;
    TitleTextureLease none = {0u, 0u};
    NgxInfo info;
    mhgu_aot_result query;
    bool conflict;
    int rc = 0;

    if (guest_rtexture == 0u || guest_low == 0u || lease == NULL || texture == NULL)
        return tb_result(TITLE_TEXTURE_BINDING_INVALID, TITLE_TEXTURE_OK, 0);
    *lease = none;
    *texture = NULL;
    r = tb_lock();
    if (r.status != TITLE_TEXTURE_BINDING_OK) return r;

    e = tb_lookup_locked(guest_rtexture, guest_low, &conflict);
    if (e == NULL) {
        r = tb_result(conflict ? TITLE_TEXTURE_BINDING_CONFLICT
                               : TITLE_TEXTURE_BINDING_UNKNOWN,
                      TITLE_TEXTURE_OK, 0);
        return tb_unlock(r);
    }
    if (e->load_failed) {
        r = tb_result(TITLE_TEXTURE_BINDING_LOAD, e->texture_status,
                      e->texture_native_error);
        return tb_unlock(r);
    }
    if (e->retired) {
        r = tb_result(TITLE_TEXTURE_BINDING_RETIRED, TITLE_TEXTURE_OK, 0);
        return tb_unlock(r);
    }
    if (e->leases != 0u) {
        r = tb_result(TITLE_TEXTURE_BINDING_BUSY, TITLE_TEXTURE_OK, 0);
        return tb_unlock(r);
    }
    /* Never build a descriptor against an uninitialised renderer. */
    query = ngx_query(&info);
    if (query.status != MHGU_AOT_OK || !info.snapshot_valid ||
        !info.global_init_owned) {
        r = tb_result(TITLE_TEXTURE_BINDING_GPU, TITLE_TEXTURE_OK,
                      query.platform_error);
        return tb_unlock(r);
    }
    if (!e->loaded) {
        load_status = title_texture_load(TITLE_TEXTURE_ROOT, e->key, &e->info,
                                         &e->texture, &rc);
        if (load_status != TITLE_TEXTURE_OK) {
            e->texture_status = load_status;
            e->texture_native_error = rc;
            if (e->texture.uid_owned || e->texture.mapped) e->load_failed = true;
            r = tb_result(TITLE_TEXTURE_BINDING_LOAD, load_status, rc);
            return tb_unlock(r);
        }
        e->loaded = true;
    }
    e->leases = 1u;
    e->generation++;
    if (e->generation == 0u) e->generation = 1u; /* keep every lease nonzero */
    lease->slot = (uint32_t)(e - g_entries) + 1u;
    lease->generation = e->generation;
    *texture = &e->texture.texture;
    r = tb_ok();
    return tb_unlock(r);
}

TitleTextureBindingResult title_texture_binding_release(
    TitleTextureLease lease, bool gpu_quiesced) {
    TitleTextureBindingResult r;
    TitleTextureBindingEntry *e;

    if (lease.slot == 0u || lease.slot > TITLE_TEXTURE_BINDING_MAX)
        return tb_result(TITLE_TEXTURE_BINDING_LEASE, TITLE_TEXTURE_OK, 0);
    r = tb_lock();
    if (r.status != TITLE_TEXTURE_BINDING_OK) return r;
    e = &g_entries[lease.slot - 1u];
    if (!e->used || e->generation != lease.generation || e->leases == 0u) {
        r = tb_result(TITLE_TEXTURE_BINDING_LEASE, TITLE_TEXTURE_OK, 0);
        return tb_unlock(r);
    }
    if (!gpu_quiesced) {
        r = tb_result(TITLE_TEXTURE_BINDING_GPU, TITLE_TEXTURE_OK, 0);
        return tb_unlock(r);
    }
    e->leases = 0u; /* one lease only: never decrement another token */
    e->generation++; /* invalidate stale copies once unpinned */
    if (e->generation == 0u) e->generation = 1u;
    r = tb_ok();
    return tb_unlock(r);
}

TitleTextureBindingResult title_texture_binding_retire(
    uint32_t guest_rtexture, uint32_t guest_low) {
    TitleTextureBindingResult r;
    TitleTextureBindingEntry *e;
    bool conflict;

    if (guest_rtexture == 0u || guest_low == 0u)
        return tb_result(TITLE_TEXTURE_BINDING_INVALID, TITLE_TEXTURE_OK, 0);
    r = tb_lock();
    if (r.status != TITLE_TEXTURE_BINDING_OK) return r;
    e = tb_lookup_locked(guest_rtexture, guest_low, &conflict);
    if (e != NULL) {
        tb_retire_locked(e);
        r = tb_ok();
    } else {
        r = conflict ? tb_result(TITLE_TEXTURE_BINDING_CONFLICT, TITLE_TEXTURE_OK, 0)
                     : tb_ok(); /* not a title binding: nothing to mark */
    }
    return tb_unlock(r);
}

TitleTextureBindingResult title_texture_binding_retire_low(uint32_t guest_low) {
    TitleTextureBindingResult r;
    TitleTextureBindingEntry *found = NULL;
    unsigned int i;

    if (guest_low == 0u)
        return tb_result(TITLE_TEXTURE_BINDING_INVALID, TITLE_TEXTURE_OK, 0);
    r = tb_lock();
    if (r.status != TITLE_TEXTURE_BINDING_OK) return r;
    for (i = 0u; i < TITLE_TEXTURE_BINDING_MAX; i++) {
        TitleTextureBindingEntry *e = &g_entries[i];
        if (!e->used || e->guest_low != guest_low) continue;
        if (found != NULL) {
            r = tb_result(TITLE_TEXTURE_BINDING_CONFLICT, TITLE_TEXTURE_OK, 0);
            return tb_unlock(r);
        }
        found = e;
    }
    if (found != NULL) tb_retire_locked(found);
    r = tb_ok(); /* an unassociated low is not a title binding */
    return tb_unlock(r);
}

TitleTextureBindingResult title_texture_binding_collect(bool gpu_quiesced) {
    TitleTextureBindingResult r;
    unsigned int i;

    /* release and collect need the caller's real finish or unsubmitted proof. */
    if (!gpu_quiesced)
        return tb_result(TITLE_TEXTURE_BINDING_GPU, TITLE_TEXTURE_OK, 0);
    r = tb_lock();
    if (r.status != TITLE_TEXTURE_BINDING_OK) return r;
    for (i = 0u; i < TITLE_TEXTURE_BINDING_MAX; i++) {
        TitleTextureBindingEntry *e = &g_entries[i];
        TitleTextureStatus release_status;
        int rc = 0;
        if (!e->used || e->leases != 0u) continue;
        if (!e->retired && !e->load_failed) continue;
        release_status = title_texture_release(&e->texture, true, &rc);
        if (release_status != TITLE_TEXTURE_OK) {
            r = tb_result(TITLE_TEXTURE_BINDING_RETAINED, release_status, rc);
            return tb_unlock(r);
        }
        if (e->retired) {
            tb_clear(e);
        }
        /* A live load-failed entry still names a low the guest holds: its
         * CDRAM/mapping has now been reclaimed, but the logical identity and
         * failure status stay until retire. */
    }
    r = tb_ok();
    return tb_unlock(r);
}
