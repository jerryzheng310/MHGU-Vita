// Host-side NVN scene capture API for a future native renderer.
//
// This is a native C interface, not a guest ABI and not a pointer into the mutable capture ring.  The records
// below are plain host structs and are copied out under the NVN HLE lock, so a caller never observes a torn
// sequence/texture set and never holds a ring pointer.
//
// WHAT THESE RECORDS ARE.  Draw geometry (mode/count/first/index/vertex streams) plus the texture binding and
// resolution identity that the HLE could prove at the original Draw: stage 0..5, slot 0..31, the complete opaque
// 64-bit NVNtextureHandle, resolved texture handle, guest source identity, descriptor id, data VA identity, view
// identity and the unapplied flag.
//
// WHAT THEY ARE NOT.  The Draw record still carries no width/height/format/block layout or sampleable pointer:
// texture_va is an identity, not a claim that the bytes can be sampled with the current layout, and view_guest
// is recorded as unapplied.  A separate read-only payload API below exposes ONLY the linear source bytes
// captured by the supported nvnTextureWriteTexels subset (NULL view, full level 0, 1x1 blocks, R8/RG8/RGBA8/
// BGRA8).  It does not claim that every original upload path is captured, and it exposes neither GXM/swizzled
// storage nor a GPU binding or rendering.
//
// SEQUENCES.  Each original Draw gets a process-local, nonzero, strictly monotonic uint64 sequence; the first is
// 1 and the producer fails closed rather than wrap.  The ring keeps the newest MHGU_NVN_SCENE_DRAW_RING draws.
// A requested sequence older than bounds.oldest_seq has been overwritten, not silently replaced by a newer draw.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define MHGU_NVN_SCENE_DRAW_RING 64u
#define MHGU_NVN_SCENE_TEXTURES_PER_DRAW 192u

// One original Draw.  `first` is the first vertex or index; addresses are the 32-bit guest GPU addresses this
// port records.  The field set is the same seven u32 words the existing NvnDraw ring keeps.
typedef struct {
    uint32_t mode, count, first;
    uint32_t ib_addr, ib_format;
    uint32_t vb_addr, streams;
} mhgu_nvn_scene_draw;

// One active texture binding as that Draw saw it.  stage/index are 0..5 / 0..31.  texture_va is 0 whenever
// resolved is false.  texture_guest and texture_live_id are the guest source identity and descriptor id the
// registration proved; view_guest is an identity only.  texture_epoch is the NvnTexture lifetime id (t.id) and
// upload_revision is the payload revision at this Draw; both are snapshotted so a later rewrite of the same
// texture object cannot make an old Draw read the new bytes.  payload_valid is false when this Draw saw no valid
// captured payload, including while a write is staging or after a failed write.  The record is 56 bytes on the
// 32-bit target: payload_valid occupies what was padding before the two u64 fields.
typedef struct {
    uint64_t handle;
    uint32_t texture_tex, texture_guest, texture_live_id, view_guest;
    uint64_t texture_va;
    uint8_t stage, index;
    bool resolved, view_unapplied;
    bool payload_valid;
    uint64_t texture_epoch;
    uint64_t upload_revision;
} mhgu_nvn_scene_texture;

// oldest_seq/newest_seq are 0 only when has_draws is false.  draw_count is always 0..MHGU_NVN_SCENE_DRAW_RING.
typedef struct {
    bool has_draws;
    uint64_t oldest_seq;
    uint64_t newest_seq;
    uint32_t draw_count;
} mhgu_nvn_scene_bounds;

// int32_t, not a short enum, so the native ABI is stable under -fshort-enums.
typedef int32_t mhgu_nvn_scene_status;
#define MHGU_NVN_SCENE_OK 0           // copy completed, or bounds returned
#define MHGU_NVN_SCENE_NOT_READY 1    // no draws yet, or requested_seq is newer than newest_seq
#define MHGU_NVN_SCENE_OVERWRITTEN 2  // requested_seq is older than oldest_seq; the slot now holds a newer draw
#define MHGU_NVN_SCENE_CAPACITY 3     // capacity too small; required_out holds the needed texture count
#define MHGU_NVN_SCENE_INVALID 4      // a native argument is invalid, or the producer's slot stamp is inconsistent
#define MHGU_NVN_SCENE_STALE_TEXTURE 5 // the Draw snapshot's texture epoch/revision no longer matches a live payload
#define MHGU_NVN_SCENE_UNSUPPORTED 6  // the texture, view or payload is outside the captured WriteTexels subset

// Returns OK unless out is NULL.  With no draws, has_draws is false and oldest/newest are 0.
mhgu_nvn_scene_status mhgu_nvn_scene_get_bounds(mhgu_nvn_scene_bounds *out);

// Reads one committed Draw and all of its active texture bindings.  summary_out and required_out are required;
// textures_out may be NULL only when capacity is 0.  capacity is the number of mhgu_nvn_scene_texture entries
// writable at textures_out (it may exceed 192; required never does).
//
// On MHGU_NVN_SCENE_CAPACITY, required_out is the exact needed count and neither summary_out nor textures_out is
// written, so a short buffer is never reported as a partial success.  On success both are written from the same
// lock-held snapshot.  On NOT_READY/OVERWRITTEN/INVALID, required_out is 0 and no output record is written.
mhgu_nvn_scene_status mhgu_nvn_scene_read_draw(uint64_t requested_seq,
                                               mhgu_nvn_scene_draw *summary_out,
                                               mhgu_nvn_scene_texture *textures_out,
                                               uint32_t capacity,
                                               uint32_t *required_out);

// Metadata for one captured linear texture payload.  format is the original NVNformat id (never rewritten to a
// UNORM stand-in); row_stride is width * bytes/block (the supported source has no padding); bytes is the exact
// full payload size.  texture_epoch/upload_revision must match both the Draw snapshot and the live texture.
typedef struct {
    uint32_t format;
    uint32_t width, height;
    uint32_t row_stride;
    uint64_t bytes;
    uint64_t texture_epoch;
    uint64_t upload_revision;
} mhgu_nvn_scene_texture_payload_info;

// Copies one captured payload out of an immutable Draw snapshot.  texture_index is the index into the
// textures_out array returned by mhgu_nvn_scene_read_draw.  dst is a native host buffer, never a guest pointer;
// it may be NULL only when capacity is 0 (to query required_out).  The same lock as the producer is held for the
// whole check-and-copy, so no native payload pointer escapes.  On CAPACITY, required_out is the exact byte count
// and neither info_out nor dst is written.  On STALE_TEXTURE or UNSUPPORTED, required_out is 0 and neither
// info_out nor dst is written: a newer payload is never substituted for the snapshot.  On OK the full payload and
// info_out are written.  Existing NOT_READY/OVERWRITTEN/INVALID/CAPACITY meanings are unchanged.
mhgu_nvn_scene_status mhgu_nvn_scene_read_texture_payload(
    uint64_t requested_seq, uint32_t texture_index, mhgu_nvn_scene_texture_payload_info *info_out,
    void *dst, uint64_t capacity, uint64_t *required_out);
