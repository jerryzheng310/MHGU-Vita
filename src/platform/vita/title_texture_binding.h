/* Host owner/lease bridge from a proven original rTexture low identity to an
 * already-verified TTX/GXM texture.  No guest write, static menu, frame or
 * present is created here.
 *
 * ABI / TRUST (associate): guest_rtexture and guest_low are 32-bit AArch32
 * guest addresses, never host pointers.  Only the reviewed original
 * factory/rTexture::Load seam may associate, and it does so inside the scoped
 * original Load detour after the original low was allocated and initialized,
 * before that Load returns success to the factory: guest_rtexture is that exact
 * original object, guest_low is the nonzero low handle just constructed, key is
 * the exact 80-byte raw ARC table entry the factory matched, and info is the
 * complete title_texture_probe result for that key (version/width/height/
 * format/source_mips/level0_bytes/payload_bytes and verified whole-payload
 * SHA-256).  Nothing is derived
 * from a file name, GUI order, colour or a guessed key.  This layer does not
 * read guest memory; the caller owns that proof.  key and info are copied and
 * need not stay valid.  The pair is one-to-one: the same low with another
 * owner, or the same owner with another low/key/info, is refused.  An identical
 * repeat is accepted only while the entry is live (not retired, not
 * load-failed), keeps its lease generation and never revives a retired or failed
 * entry.  No owner is created for an unproven pair.  The caller must establish
 * the TEX type before associate (title_texture_probe is the no-GXM check) and
 * only a complete chain associates: v1 source_mips == 1, or a v2 square
 * RGBA8 power-of-two chain complete to 1x1 with exact level0/payload lengths
 * and whole-chain SHA-256.  A v1 source_mips > 1 record is mip0-only and is
 * refused here too; this layer never rebuilds, downgrades or substitutes a
 * TEX.
 *
 * ACQUIRE: exactly one lease per entry (texture) per native frame.  A second
 * acquire for the same pair while that lease is live returns BUSY; the entry's
 * live lease/descriptor stay untouched.  A caller in the same frame that
 * already holds this low must reuse the borrowed descriptor instead of
 * acquiring again.  With no live lease the next acquire advances generation
 * to a new nonzero value, so a copied old token can never release a later
 * lease.  Acquire refuses unless the real in-process renderer provider reports
 * that sceGxmInitialize completed (ngx_query snapshot_valid + global_init_owned).
 * It loads the exact associated key through title_texture_load(TITLE_TEXTURE_ROOT,
 * key, info) on first use: that call re-checks the saved complete probe
 * metadata (key type TEX plus version/dimensions/format/source_mips/level0/
 * payload/SHA) against the same fd's header before allocating, and still hashes
 * the entire payload itself.  For a complete v2 chain the returned GXM
 * descriptor carries source_mips levels; v1 cannot carry more than one.
 * It never copies crypto, guesses colour or invents a descriptor.  A failure
 * before allocation leaves the pair retryable; after allocation/mapping no
 * lease or texture is exposed, that owner is retained with the live identity
 * and a later collect reclaims only the GPU/CDRAM resource.  The returned
 * SceGxmTexture is borrowed and stable only while the lease is live, including
 * after retire.
 *
 * LIFECYCLE: retire/retire_low are only for the original final low destruction
 * entry.  retire matches the exact pair; retire_low matches guest_low alone
 * because that destructor receives only the low.  Under the same mutex, an
 * entry with no CDRAM/map owner and no lease is cleared in place (generation
 * kept, no GXM call); an entry that owns a real CDRAM block or mapping is only
 * marked retired so collect can free it after the real finish.  Neither path
 * ever disturbs a live lease.  A low shared by more than one entry is CONFLICT
 * and nothing is marked.  release ends the frame's one lease; collect frees a
 * retired entry only after the caller's real sceGxmFinish and with zero leases,
 * and for a live entry whose lazy load allocated but failed it reclaims the
 * CDRAM/mapping while preserving the entry's logical identity and failure
 * status because the guest still names that low.  Identity is therefore never
 * dropped under a still-live owner; only a retired owner loses its slot.
 * Unmap/Free failure keeps the real handle in the entry and returns RETAINED
 * with the real rc; a texture still named by a live lease is never replaced or
 * freed early.  Each lease must be released exactly once; a duplicate release
 * is LEASE.  This file installs no Boot hook, does not replace the original
 * factory and makes no title-ready claim; connecting the factory is later.
 */
#ifndef MHGU_VITA_TITLE_TEXTURE_BINDING_H
#define MHGU_VITA_TITLE_TEXTURE_BINDING_H

#include <psp2/gxm.h>

#include <stdbool.h>
#include <stdint.h>

#include "title_texture.h"

#define TITLE_TEXTURE_BINDING_MAX 64u

typedef enum TitleTextureBindingStatus {
    TITLE_TEXTURE_BINDING_OK = 0,
    TITLE_TEXTURE_BINDING_INVALID = 1,  /* bad argument */
    TITLE_TEXTURE_BINDING_UNKNOWN = 2,  /* exact pair was never associated */
    TITLE_TEXTURE_BINDING_CONFLICT = 3, /* identity already names another owner/low/key */
    TITLE_TEXTURE_BINDING_FULL = 4,     /* all live entries are in use */
    TITLE_TEXTURE_BINDING_RETIRED = 5,  /* original low was destroyed */
    TITLE_TEXTURE_BINDING_LEASE = 6,    /* zero/stale lease; no live pin */
    TITLE_TEXTURE_BINDING_GPU = 7,      /* GXM not initialized, or no finish/unsubmitted proof */
    TITLE_TEXTURE_BINDING_LOAD = 8,     /* title_texture_load failed; no descriptor */
    TITLE_TEXTURE_BINDING_RETAINED = 9, /* release failed; owner/handle retained */
    TITLE_TEXTURE_BINDING_LOCK = 10,    /* pthread lock/unlock failed; see rc */
    TITLE_TEXTURE_BINDING_BUSY = 11     /* entry already has its frame lease */
} TitleTextureBindingStatus;

typedef struct TitleTextureLease {
    uint32_t slot;      /* 0 = none; 1..TITLE_TEXTURE_BINDING_MAX */
    uint64_t generation;
} TitleTextureLease;

typedef struct TitleTextureBindingResult {
    TitleTextureBindingStatus status;
    TitleTextureStatus texture_status; /* LOAD/RETAINED: real title_texture status */
    int native_error;                  /* real SDK/pthread rc; 0 for local refusal */
} TitleTextureBindingResult;

TitleTextureBindingResult title_texture_binding_associate(
    uint32_t guest_rtexture, uint32_t guest_low,
    const uint8_t key[TITLE_TEXTURE_KEY_BYTES],
    const TitleTextureInfo *info);

/* Exact live identity predicate, no GXM and no load.  Under the mutex this
 * reports true only for an associated entry with this exact pair, key and full
 * info, not retired and not load-failed.  With
 * allow_same_member_at_other_offset set (cache-only: the caller must pass false
 * after a scoped original Load), a live entry also matches when the raw keys
 * agree through byte 75 and differ only in the final 4-byte payload offset,
 * while the complete metadata and payload SHA stay identical; that flag never
 * changes the stored key, lookup, or lazy load.  Unknown pair/identity returns
 * OK with *matches = false; lock failure returns LOCK. */
TitleTextureBindingResult title_texture_binding_matches(
    uint32_t guest_rtexture, uint32_t guest_low,
    const uint8_t key[TITLE_TEXTURE_KEY_BYTES],
    const TitleTextureInfo *info, bool allow_same_member_at_other_offset,
    bool *matches);

/* Lookup-only reverse mapping from guest_low to the pair identity.  It never
 * acquires, loads, allocates, calls GXM, creates an owner or writes guest
 * memory; it is not a second acquire path.  Under the same mutex it counts
 * only live entries (used, not retired, not load-failed) whose guest_low is
 * equal.  Exactly one returns OK with *found = true, a complete-by-value copy
 * of that entry's guest_rtexture and TitleTextureInfo, and changes no entry;
 * zero returns OK with *found = false and all outputs left zeroed (a retired
 * or load-failed entry does not count and is never revived by this call); two
 * or more return CONFLICT with *found = false, no fill, no mark and no entry
 * change.  NULL found/guest_rtexture/info_out or guest_low == 0 is INVALID.
 *
 * An entry exists only because the reviewed original Load/factory seam
 * associated that exact key and complete info for this exact pair.  This is
 * therefore a reverse lookup of an already-proven pair inside that same Load,
 * not a recorded snapshot, not an observation of a sorted queue and not a
 * cross-frame pointer pairing; if uniqueness does not hold it is CONFLICT.
 * The caller must still verify the current guest state [rtexture+0xd0] == low
 * (rTexture vptr 0x19936dc, low vptr 0x19914a8) before use; this module does
 * not read guest memory and does not perform that check.  OK here does not
 * mean the texture is loaded, leased or drawable. */
TitleTextureBindingResult title_texture_binding_resolve_low(
    uint32_t guest_low, bool *found, uint32_t *guest_rtexture,
    TitleTextureInfo *info_out);

TitleTextureBindingResult title_texture_binding_acquire(
    uint32_t guest_rtexture, uint32_t guest_low, TitleTextureLease *lease,
    const SceGxmTexture **texture);

TitleTextureBindingResult title_texture_binding_release(
    TitleTextureLease lease, bool gpu_quiesced);

TitleTextureBindingResult title_texture_binding_retire(
    uint32_t guest_rtexture, uint32_t guest_low);

/* Original final low destructor: match guest_low alone, then under the mutex
 * clear a slot with no CDRAM/map owner and no lease in place (generation kept,
 * no GXM), or mark an entry that owns resources retired for a later collect.
 * A low shared by multiple entries is CONFLICT and nothing is marked; an
 * unassociated low is OK (nothing to mark). */
TitleTextureBindingResult title_texture_binding_retire_low(uint32_t guest_low);

TitleTextureBindingResult title_texture_binding_collect(bool gpu_quiesced);

#endif /* MHGU_VITA_TITLE_TEXTURE_BINDING_H */
