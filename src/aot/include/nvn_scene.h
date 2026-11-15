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
// TWO READERS.  The 64-slot history API below is DIAGNOSTIC and RECORDING-PERIOD state: the HLE handlers
// fill it while the game calls them, so it is useful for logs and tests but it is NOT the authority for a
// submitted command list and it is never used by the decoder.  The production reader is the recorded
// command-stream API at the end of this header: it decodes the real guest CmdRec stream at submission time,
// preserves CALL order, and commits an immutable packet set.  It does not execute GPU work, signal a fence,
// or present anything.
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
//
// VERTEX STATE.  A separate read-only record per Draw carries the authoritative vertex state the original
// command buffer held: up to 16 raw 4-byte attribute words, up to 16 raw {stride, divisor} stream words, and
// all 16 64-bit vertex-buffer address/size records.  The words are copied verbatim; no format, stride, divisor
// or index conversion is invented here.  `resolved` means only that the recorded 64-bit address fits a readable
// 32-bit guest span at capture; an unsupported address keeps its full value and is never truncated to a VA.
//
// BUDGET.  One vertex record is 632 bytes on the 32-bit target, so the 64-slot vertex ring is 64 * 632 = 40,448
// resident bytes.  The whole draw capture ring is 731,136 bytes: 1,792 draw summaries + 688,128 texture
// snapshots + 256 texture counts + 512 sequence stamps + 40,448 vertex records.  Nothing is allocated per draw.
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

// One vertex-buffer range as the original command buffer recorded it.  address and size are the complete 64-bit
// values, never the low word of a truncated VA.  resolved is 1 only when address is nonzero and the whole
// [address, address+size) range was a readable 32-bit guest span at capture; when it is 0 the raw values are
// unsupported metadata, not a VA the native side may dereference.  reserved is always 0.
typedef struct {
    uint64_t address, size;
    uint32_t resolved, reserved;
} mhgu_nvn_scene_vertex_buffer;

// One raw NVNvertexStreamState word pair: stride at +0, divisor at +4.  Divisor 0/1 is not interpreted here.
typedef struct {
    uint32_t stride, divisor;
} mhgu_nvn_scene_vertex_stream;

// The complete vertex state committed with one Draw.  attrib[] holds the raw packed 4-byte NVNvertexAttribState
// words: format in bits 0:7, stream index in bits 8:12, and relative offset in bits 13:31 (that field has signed
// meaning but every raw bit is preserved).  stream[] holds stride/divisor verbatim.  Index fields are raw too:
// indexed is 1 only for DrawElements, index_type is the original type id (no CPU reorder and no 1-byte-to-U16
// promotion), index_count is the original element count, and index_address is the full 64-bit address even
// though mhgu_nvn_scene_draw keeps only its low 32 bits.  index_resolved is 1 only when the full type/count
// span is a readable 32-bit guest span; it never rewrites the raw type or address.  Counts are 0..16; vb_count
// is the command buffer's high-water mark, not a validity mask, and vb[] always carries all 16 records.
typedef struct {
    uint32_t mode, count, first, indexed;
    uint32_t index_type, index_count, index_resolved, reserved;
    uint64_t index_address;
    uint32_t attrib_count, attrib[16];
    uint32_t stream_count;
    mhgu_nvn_scene_vertex_stream stream[16];
    uint32_t vb_count, vb_reserved;
    mhgu_nvn_scene_vertex_buffer vb[16];
} mhgu_nvn_scene_vertex_state;

// One source-vertex geometry span frozen at submission execution for the supported XYUV DrawArrays subset.  Only
// the bytes the Draw actually addresses are owned: [source_start, source_start+bytes), including any interleaved
// stride padding; this is not the whole vertex buffer and no byte is transformed.  source_start is a complete
// 64-bit source VA kept as trace identity only and must not be dereferenced.  `owned` is 1 only when the full
// span was copied with bytes_completed == bytes; a Draw outside the subset has no owned span and its reader
// returns MHGU_NVN_SCENE_UNSUPPORTED rather than an empty success.  This record is 48 bytes on the 32-bit target.
typedef struct {
    uint64_t source_start;
    uint64_t bytes;
    uint32_t stride, offset;
    uint32_t count, first;
    uint32_t format, mode;
    uint32_t owned, reserved;
} mhgu_nvn_scene_draw_geometry_info;

// One fixed, execution-time snapshot of the six source fixed-function state objects bound to a Draw.  The bytes
// are copied verbatim at decode time; no enum, blend factor, compare function or GXM mapping is normalized here.
// valid_mask records only state that an actual Bind*/SetDepthRange(s) command executed: bits 0..7 are the eight
// blend targets, bit 8 color, bit 9 channel mask, bit 10 depth-stencil, bit 11 multisample, bit 12 polygon, and
// bit 13 depth range index 0.  Absent bits mean "no explicit source state", never "disabled/default".  The six
// packed records are the reference's object sizes: blend 8, color 4, channel mask 4, depth-stencil 8,
// multisample 24, polygon 4; depth_range0 keeps the original float bits of source range 0.  This record is 124
// bytes on the 32-bit target; it is transport, not a native pipeline-ready claim.
#define MHGU_NVN_SCENE_STATE_BLEND_TARGET(t) (1u << (t))
#define MHGU_NVN_SCENE_STATE_BLEND_MASK 0x000000FFu
#define MHGU_NVN_SCENE_STATE_COLOR 0x00000100u
#define MHGU_NVN_SCENE_STATE_CHANNEL_MASK 0x00000200u
#define MHGU_NVN_SCENE_STATE_DEPTH_STENCIL 0x00000400u
#define MHGU_NVN_SCENE_STATE_MULTISAMPLE 0x00000800u
#define MHGU_NVN_SCENE_STATE_POLYGON 0x00001000u
#define MHGU_NVN_SCENE_STATE_DEPTH_RANGE0 0x00002000u
typedef struct {
    uint8_t blend[8][8];
    uint8_t color[4];
    uint32_t channel_mask;
    uint8_t depth_stencil[8];
    uint8_t multisample[24];
    uint8_t polygon[4];
    uint32_t depth_range0[2];  // original float bits, not converted to GXM depth range
    uint32_t valid_mask;
    uint32_t reserved;
} mhgu_nvn_scene_draw_state;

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

// The source SamplerBuilder/Sampler value fields, copied verbatim from the reference's NvnSamplerDesc
// (nvn.h:69-74).  This is 64 bytes: 8 u32 (min/mag/wrap[3]/compare_mode/compare_func/reduction), 4 float
// (lod_min/lod_max/lod_bias/max_aniso), and 16 raw border bytes.  border is untyped: float/int/uint setters
// all copy the same 16 bytes and this record keeps them unchanged.  No backend pointer, no 32-byte GPU
// compiled descriptor, and no enum is rewritten.
typedef struct {
    uint32_t min_filter, mag_filter, wrap[3], compare_mode, compare_func, reduction;
    float lod_min, lod_max, lod_bias, max_aniso;
    uint32_t border[4];
} mhgu_nvn_scene_sampler_state;

// One immutable per-Draw sampler profile, aligned with the Draw's active texture entry by the same ordinal.
// handle is the complete source NVNtextureHandle; pool_guest/pool_id/pool_generation identify the live pool
// lifetime, entry_id is the 12-bit samplerID and entry_revision is the pool entry's register generation.  state
// is the 64-byte value copy frozen at submission execution, never a pointer into the guest pool or the host
// table.  This record is 104 bytes on the 32-bit target: 4 u64 + 2 u32 + 64-byte state.
typedef struct {
    uint64_t handle;
    uint64_t pool_id;
    uint64_t pool_generation;
    uint64_t entry_revision;
    uint32_t pool_guest;
    uint32_t entry_id;
    mhgu_nvn_scene_sampler_state state;
} mhgu_nvn_scene_sampler_profile;

// The source texture channel swizzle and depth-stencil mode frozen with one active texture entry of a Draw.
// swizzle is the raw builder bytes at +0x28..0x2B (source default 2,3,4,5); depth_stencil_mode is the raw
// u32 at builder+0x2C.  The bytes are captured from the live NvnTexture at decode execution, never synthesized
// from the format.  This is frozen metadata only: it does not claim a GPU-ready texture.  The record is 8 bytes.
typedef struct {
    uint8_t swizzle[4];
    uint32_t depth_stencil_mode;
} mhgu_nvn_scene_texture_layout;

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
#define MHGU_NVN_SCENE_INCOMPLETE 7   // decode failed; nothing was published and no partial Draw exists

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

// Reads the vertex state committed with one Draw.  out is required; NULL is INVALID.  The sequence rules are
// exactly those of mhgu_nvn_scene_read_draw: NOT_READY when there are no draws or requested_seq is newer than
// newest_seq, OVERWRITTEN when requested_seq is older than oldest_seq, and INVALID when the slot stamp does not
// match.  On those statuses no field of *out is written.  On OK the whole plain record is copied under the same
// lock as the producer; no pointer into the mutable ring escapes.  This is transport metadata only: it does not
// claim that a GPU consumed the buffers, that the format/stride/divisor combination is renderable, or that an
// unresolved address may be used as a 32-bit VA.
mhgu_nvn_scene_status mhgu_nvn_scene_read_vertex_state(uint64_t requested_seq,
                                                       mhgu_nvn_scene_vertex_state *out);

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

// ---- recorded command-stream submissions (production reader) --------------------------------------------
// The 64-slot Draw ring above is DIAGNOSTIC and RECORDING-PERIOD state: it is filled by the HLE handlers when
// the game calls them and is useful for logs/tests, but it is not the authority for a submitted command list.
// The API below is the real reader of the guest CmdRec stream the command-buffer HLE writes (80-byte header +
// 8-aligned extra, op values from references/MHGURecomp/runtime/nvn/nvn.h).  It decodes the guest 8-byte
// handle array at submit time and commits a bounded, immutable scene packet set.  It does not execute GPU
// work, signal a fence, or present anything.
//
// TRANSPORT LIMITS (local policy, not NVN SDK limits): 65536 executed records, CALL depth 8, 1024 draws,
// 8 MiB of real owned staging plus retained submission blocks, and at most 2 published submissions.  The
// oldest published sequence is OVERWRITTEN by the next success; sequences never wrap.  A decode that hits a
// malformed record, an unsupported opcode, a bad/zero handle, a cycle/budget overrun, or an allocation or
// budget failure publishes NOTHING and returns MHGU_NVN_SCENE_INCOMPLETE.  No partial Draw is published.
#define MHGU_NVN_SCENE_SUBMISSION_MAX_RECORDS 65536u
#define MHGU_NVN_SCENE_SUBMISSION_CALL_DEPTH 8u
#define MHGU_NVN_SCENE_SUBMISSION_MAX_DRAWS 1024u
#define MHGU_NVN_SCENE_SUBMISSION_MAX_BYTES (8u * 1024u * 1024u)
#define MHGU_NVN_SCENE_SUBMISSION_SLOTS 2u

// Bounds of the published submission slots.  submission_count is 0..MHGU_NVN_SCENE_SUBMISSION_SLOTS, not a
// Draw count; oldest/newest are the retained sequence range and are 0 only when has_submissions is false.
typedef struct {
    bool has_submissions;
    uint64_t oldest_seq;
    uint64_t newest_seq;
    uint32_t submission_count;
} mhgu_nvn_scene_submission_bounds;

typedef struct {
    uint64_t seq;
    uint64_t guest_handles;   // VA of the guest 8-byte handle array (identity; 0 when handle_count is 0)
    uint64_t retained_bytes;  // exact malloc size still owned by this published submission
    uint32_t queue_guest;     // the queue object identity passed to the decoder (never dereferenced here)
    uint32_t handle_count;
    uint32_t draw_count;      // 0..MHGU_NVN_SCENE_SUBMISSION_MAX_DRAWS
    uint32_t record_count;    // executed CmdRec records, including END/JUMP/BARRIER
    uint32_t texture_count;   // total active texture entries over all draws
    uint32_t complete;        // 1: every top-level list ended in CMD_END; 0 is reserved for a receipt
    uint32_t reserved;        // 0
} mhgu_nvn_scene_submission_info;

// One immutable 16-byte snapshot of the two process-lifetime source device mode words, taken under the
// decoder lock at submission time together with the queue identity.  The reference keeps two static uint32_t
// values (references/MHGURecomp/runtime/nvn/objects.c:57-63): C initializes both to 0, the Set handlers store
// the raw r1 value without validating it, the Get handlers return that raw value, and device Initialize /
// Finalize do not reset them.  This port keeps the same process-lifetime semantics; it does not invent a
// per-device copy or a reset.  valid_mask bit 0 is window_origin_mode and bit 1 is depth_mode; both bits are
// known from that source initial 0, so this producer writes 3.  The values are returned raw: a native consumer
// must accept only 0/1 and reject every other value instead of guessing a mode.  The old 56-byte
// mhgu_nvn_scene_submission_info is unchanged.
typedef struct {
    uint32_t queue_guest;
    uint32_t window_origin_mode;
    uint32_t depth_mode;
    uint32_t valid_mask;
} mhgu_nvn_scene_submission_device_state;

// Decodes one real queue submission.  queue_guest is an identity only.  count is the number of 8-byte
// NVNcommandHandle entries in the guest array at handles_guest (handles_guest may be 0 only when count is 0).
// The decoder
// executes the recorded state changes in CALL order, so a callee's bind affects a caller's later Draw even
// when the callee draws nothing.  It reads live texture/pool/parent identity at this moment and snapshots the
// epoch/upload revision into each packet; it never reads the diagnostic 64-slot ring.  On OK *submission_seq
// is the new nonzero, strictly increasing sequence and one atomic commit published the info/draw/vertex/texture
// packet set.  On INCOMPLETE *submission_seq is 0 and no previously published submission was changed.
mhgu_nvn_scene_status mhgu_nvn_scene_decode_submission(uint32_t queue_guest, uint32_t count,
                                                       uint32_t handles_guest,
                                                       uint64_t *submission_seq);

mhgu_nvn_scene_status mhgu_nvn_scene_get_submission_bounds(mhgu_nvn_scene_submission_bounds *out);

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_info(uint64_t submission_seq,
                                                          mhgu_nvn_scene_submission_info *out);

// Reads the 16-byte device-state snapshot of one published submission.  The sequence/slot stamp and the
// published block size are checked under the same decoder lock as the copy.  On failure no field of *out is
// written.  This reader does not alter or extend mhgu_nvn_scene_submission_info.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_device_state(
    uint64_t submission_seq, mhgu_nvn_scene_submission_device_state *out);

// Reads one Draw packet (28-byte summary, 632-byte vertex state) and its active texture entries.  required_out
// receives the exact texture count; on CAPACITY neither summary/vertex nor textures is written.  On
// NOT_READY/OVERWRITTEN/INVALID/INCOMPLETE nothing is written.  The copy is made under the decoder lock.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_draw(
    uint64_t submission_seq, uint32_t draw_ordinal, mhgu_nvn_scene_draw *summary_out,
    mhgu_nvn_scene_vertex_state *vertex_out, mhgu_nvn_scene_texture *textures_out, uint32_t capacity,
    uint32_t *required_out);

// Copies the owned source-vertex span of one submission Draw.  info_out and required_out are required; dst may
// be NULL only when capacity is 0 (query).  The sequence/slot stamp, Draw ordinal and every stored offset are
// checked under the same lock as the copy, from the immutable published block only; no guest memory is read.
// On CAPACITY only required_out (the exact byte count) is written.  A Draw whose profile/index/format/stride/
// mode/count was outside the frozen subset is UNSUPPORTED with required_out 0 and no info/bytes written; it is
// never reported as an empty OK.  On other failures nothing but required_out=0 is written.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_draw_geometry(
    uint64_t submission_seq, uint32_t draw_ordinal, mhgu_nvn_scene_draw_geometry_info *info_out,
    void *dst, uint64_t capacity, uint64_t *required_out);

// Reads the fixed source-state snapshot of one submission Draw.  OK with valid_mask 0 is an honest "no explicit
// state bound"; it is not a disabled/default claim and does not enable a native Draw.  The sequence/lock rules
// are those of mhgu_nvn_scene_read_submission_draw; on failure no field of *out is written.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_draw_state(uint64_t submission_seq,
                                                                uint32_t draw_ordinal,
                                                                mhgu_nvn_scene_draw_state *out);

// The top-level guest handle and its index in the submitted 8-byte array that produced this Draw, including
// when the Draw came from a CALL callee.  This is the source relationship; it is not list ownership.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_draw_source(uint64_t submission_seq,
                                                                 uint32_t draw_ordinal,
                                                                 uint64_t *handle_out,
                                                                 uint32_t *index_out);

// Reads one captured linear texture payload of a submission Draw by texture ordinal in that Draw's active
// entry array.  It uses that packet's texture_epoch/upload_revision, never the newest texture bytes.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_texture_payload(
    uint64_t submission_seq, uint32_t draw_ordinal, uint32_t texture_ordinal,
    mhgu_nvn_scene_texture_payload_info *info_out, void *dst, uint64_t capacity, uint64_t *required_out);

// Reads the frozen sampler profile paired with one active texture ordinal of a submission Draw.  The ordinal
// is the same one accepted by mhgu_nvn_scene_read_submission_texture_payload; the profile comes only from the
// immutable published block, under the same lock and sequence-slot stamp checks.  A missing pool/entry at
// decode time fails the whole submission, so there is no default-sampler row here.  Unknown source enum/border
// values are returned raw; this reader does not map them to GXM and does not claim native readiness.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_sampler_profile(
    uint64_t submission_seq, uint32_t draw_ordinal, uint32_t texture_ordinal,
    mhgu_nvn_scene_sampler_profile *out);

// Reads the frozen source texture layout paired with one active texture ordinal of a submission Draw.  The
// ordinal is the same one accepted by payload/sampler readers; the record comes only from the immutable
// published block, under the same lock and sequence-slot stamp checks.  On failure *out is not written and no
// live guest memory, UID or host pointer is touched.  The values are raw source state; a native consumer must
// reject unsupported swizzle/mode instead of substituting an identity/default.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_texture_layout(
    uint64_t submission_seq, uint32_t draw_ordinal, uint32_t texture_ordinal,
    mhgu_nvn_scene_texture_layout *out);

// ---- ordered scene actions and their execution-time pipeline snapshots -----------------------------------
// The submission packets above keep the old Draw ABI exactly (28-byte summary, 632-byte vertex state, 56-byte
// texture entry, 56-byte submission info).  This section is additive: every executed Draw, ColorClear and
// DepthStencilClear record gets one action in the real order the decoder executed it, and a Draw action carries
// the ordinal of the matching mhgu_nvn_scene_read_submission_draw packet.  Clear actions create no vertex state
// and no UBO copy; they carry only the one render target they actually touched and the raw clear words.  Neither
// order, target identity, nor uniform bytes are inferred from a backbuffer, a movie frame or the diagnostic
// 64-slot ring.
//
// A render-target entry exists only for a non-NULL source target (colors 0..7, depth index 8), so an action
// never carries a fabricated zero target.  `guest` is the source NVNtexture* identity; `texture`/`texture_epoch`
// are the live host table handle and lifetime id proved at execution, and `format/width/height/depth/levels/
// samples` are copied from that live host record only.  When the object cannot be proved live at execution,
// `resolved` is 0 and `texture`/`texture_epoch` are 0: a native consumer must treat `guest` as the captured
// source identity and must not bind a slot that has since been reused.  No guest private padding and no 28-byte
// host NvnTextureView layout is read; a non-NULL view is refused at record time instead.
//
// A uniform entry exists only for a (stage 0..5, slot 0..17) range that was active at that Draw.  The bytes are
// copied from the guest range while the Draw record is decoded into the same owned submission block, with the
// exact source address/size kept; a zero range is unbound and is not replaced by zero-filled data.  A range
// that vanished, cannot be read, or would exceed the 8 MiB real owned-byte budget fails the whole submission
// with MHGU_NVN_SCENE_INCOMPLETE rather than being truncated.  The payload reader below copies from that frozen
// per-action copy, never from later guest memory and never through a native pointer.
//
// The 2048-action cap is a local transport policy, not an NVN SDK limit.  The existing 65536-record/1024-draw/
// 2-submission/8 MiB caps are unchanged, and every action, target, uniform descriptor and uniform byte is part
// of the same real malloc accounting and the same atomic publish.
#define MHGU_NVN_SCENE_SUBMISSION_MAX_ACTIONS 2048u
#define MHGU_NVN_SCENE_PIPELINE_STAGES 6u   // reference objects.c stage_mask: 1u << stage, stages 0..5
#define MHGU_NVN_SCENE_UNIFORM_STAGES 6u    // reference exec.c:694 ubuf[6][18]
#define MHGU_NVN_SCENE_UNIFORM_SLOTS 18u
#define MHGU_NVN_SCENE_RT_COLORS 8u

#define MHGU_NVN_SCENE_ACTION_DRAW 0u
#define MHGU_NVN_SCENE_ACTION_CLEAR_COLOR 1u
#define MHGU_NVN_SCENE_ACTION_CLEAR_DEPTH_STENCIL 2u

// One compact non-NULL render target as it stood when the action executed.  `index` is 0..7 for a colour
// attachment and 8 for depth.  `texture`/`texture_epoch` are a captured host identity, not a promise that the
// object is still live; compare both against the live table before binding, and never bind on identity alone.
typedef struct {
    uint32_t index, guest;
    uint32_t texture;
    uint32_t format, width, height, depth, levels, samples;
    uint32_t resolved, reserved;
    uint64_t texture_epoch;
} mhgu_nvn_scene_render_target;

// One active uniform range and the exact byte count frozen with this action.  `bytes_valid` is 1 for an entry
// this reader can copy; `address`/`size` are the raw source NVNbufferRange (64-bit, never truncated), and
// `bytes` equals `size`.  Unbound slots are absent, not zero-filled.
typedef struct {
    uint32_t stage, slot;
    uint32_t bytes_valid, reserved;
    uint64_t address, size;
    uint64_t bytes;
} mhgu_nvn_scene_uniform;

// One frozen source-stage snapshot carried by an action.  `code_addr` is the complete 64-bit source GPU
// address and `control_va` is the complete 32-bit guest VA; neither is dereferenceable by the reader and
// neither is a copy of shader code.  `header_sha256` covers exactly the 0x80-byte marker+SPH header only.  It
// is an identity hint, not a full shader-code hash and not the PMF per-shader hash.  `flags` keeps source
// acceptance separate from native readiness: MHGU_NVN_SCENE_PROGRAM_NATIVE_PIPELINE_READY is never set by this
// slice, and SetShaders returning true means only that the source metadata was accepted.
//
// MHGU_NVN_SCENE_PROGRAM_SOURCE_XYUV is set only on an exact full-content match of the fixed 248-byte VS or
// 184-byte FS extent at code_addr+0x30 (SPH50 included, the 0x30 marker excluded) against the known
// handwritten-math source profile.  A VS hit and an FS hit are independent; neither alone proves a pair.  This
// flag is source identity only: it does not compile/register a native GXP, does not make a Draw ready, and
// never sets NATIVE_PIPELINE_READY.  NGR still rejects every Draw until geometry, texture, sampler and graphic
// state are separately complete.  header_sha256 keeps its original 0x80-byte-header meaning.
#define MHGU_NVN_SCENE_PROGRAM_HEADER_BYTES 0x80u
#define MHGU_NVN_SCENE_PROGRAM_SOURCE_ACCEPTED 0x1u
#define MHGU_NVN_SCENE_PROGRAM_NATIVE_GXP_REQUIRED 0x2u
#define MHGU_NVN_SCENE_PROGRAM_NATIVE_PIPELINE_READY 0x4u  /* never set in this slice */
#define MHGU_NVN_SCENE_PROGRAM_CONSTANT_SPAN_VALID 0x8u    /* capture-time readability only, no byte copied */
#define MHGU_NVN_SCENE_PROGRAM_SOURCE_XYUV 0x10u           /* exact 248B VS / 184B FS content; not Draw-ready */

typedef struct {
    uint64_t code_addr;
    uint64_t program_id;
    uint64_t source_epoch;
    uint32_t control_va;
    uint32_t const_offset;
    uint32_t const_size;
    uint32_t stage;
    uint32_t header_bytes;
    uint32_t flags;
    uint8_t header_sha256[32];
} mhgu_nvn_scene_program_stage;

// One executed scene action.  `draw_ordinal` is meaningful only for MHGU_NVN_SCENE_ACTION_DRAW and indexes
// mhgu_nvn_scene_read_submission_draw.  `target_count`/`uniform_count` size the compact arrays returned by the
// readers below.  `source_handle`/`source_index` are the top-level submitted 8-byte handle and its index (also
// for callee actions); `source_address` is the guest address of the actual CmdRec and `source_depth` is its CALL
// depth.  Program refs are the raw guest program identities (0 = no binding for that stage) and program_mask is
// the mask the guest passed to BindProgram; this struct does not carry host lifetime.  The additive program
// reader below returns the frozen lifetime/source snapshot without changing these fields or making them
// dereferenceable.  viewport/scissor are index 0 with their "set" flags.  Clear actions use clear_index/clear_mask/clear_mode
// (0 float, 1 int, 2 uint), the four raw colour words, and the raw float depth bits plus its masks; a Draw
// action leaves those fields zero and carries a draw ordinal instead.
typedef struct {
    uint32_t kind, draw_ordinal, target_count, uniform_count;
    uint64_t source_handle;
    uint32_t source_index, source_depth, source_address, reserved;
    uint32_t program_ref[MHGU_NVN_SCENE_PIPELINE_STAGES];
    uint32_t program_mask[MHGU_NVN_SCENE_PIPELINE_STAGES];
    float viewport[4];
    int32_t scissor[4];
    uint32_t viewport_set, scissor_set;
    uint32_t clear_index, clear_mask, clear_mode;
    uint32_t color[4];
    uint32_t depth_bits, depth_mask, stencil, stencil_mask;
    uint32_t reserved2[4];
} mhgu_nvn_scene_action;

// Returns the exact action count of one published submission.  The old 56-byte submission info is unchanged.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_action_count(uint64_t submission_seq,
                                                                  uint32_t *action_count_out);

// Reads one action's fixed snapshot and its compact non-NULL render targets.  On CAPACITY only required_out
// (the target count) is written and neither action nor targets is touched; on any other failure nothing is
// written.  capacity is the number of mhgu_nvn_scene_render_target entries writable at targets_out; targets_out
// may be NULL only when capacity is 0.  All copies happen under the decoder lock and no pointer escapes.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_action(
    uint64_t submission_seq, uint32_t action_ordinal, mhgu_nvn_scene_action *out,
    mhgu_nvn_scene_render_target *targets_out, uint32_t capacity, uint32_t *required_out);

// Reads one active source stage frozen with a Draw action.  The copy comes only from the owned submission
// block: code_addr/control_va are identities, not pointers, and no guest memory is read.  A stage with no bound
// source program returns MHGU_NVN_SCENE_UNSUPPORTED; no other stage's snapshot is substituted.  The returned
// flags never claim native readiness; a native GXM consumer that cannot prove native GXP must reject the whole
// submission and must not signal a fence or present.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_action_program(
    uint64_t submission_seq, uint32_t action_ordinal, uint32_t stage,
    mhgu_nvn_scene_program_stage *out);

// Reads the action's compact active uniform descriptors.  On CAPACITY only required_out is written; on success
// the descriptors are copied.  Membership is exactly the (stage,slot) set the Draw saw.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_action_uniforms(
    uint64_t submission_seq, uint32_t action_ordinal, mhgu_nvn_scene_uniform *out, uint32_t capacity,
    uint32_t *required_out);

// Copies one frozen uniform payload by the action's (stage,slot).  An action without that active binding is
// MHGU_NVN_SCENE_UNSUPPORTED.  required_out is the exact byte count; on CAPACITY it is the only field written,
// and no partial copy is made.  dst is a native host buffer, never a guest or native-object pointer.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_uniform_payload(
    uint64_t submission_seq, uint32_t action_ordinal, uint32_t stage, uint32_t slot,
    void *dst, uint64_t capacity, uint64_t *required_out);
