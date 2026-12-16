/* Original textured GUI quad: submit observation at 0xb3eff4 and consumption observation at
 * 0xdbe9c8.  Both ends of the original path are observed independently; this module does not
 * pair them, replace them or enable them.
 *   - scope 0xc4feb4 (only LR 0xc4fe48, r0 = GUI, r1 = GUI ctx, [ctx+4] = draw ctx);
 *   - submit 0xb3eff4 (only LR 0xc50238, r1 = 4, r2 = 0) for that same draw ctx;
 *   - consumer 0xdbe9c8 (LR 0xdbe718 or 0xdbd8dc, r0 = renderer, [renderer+0x94] = cmd buffer);
 *   - bind 0xdc1764 identifies the command for DrawArrays at LR 0xdc0150.
 * Every detour runs the original function.  Nothing here creates a frame, a GXM object or
 * an NVN translation, and no callback is installed by this header.
 *
 * Snapshot side.  After the original submit returned, ctx+0x6c (draw serial) and ctx+0x40
 * (queue count) must both have advanced by exactly one and ctx+0x3c (queue base) must be
 * unchanged.  The 8-byte queue entry at queue_base + old_count*8 is read only then, so its
 * word 1 is the command pointer b3f0fc writes and word 0 is the original sort key.  The slot
 * is never read before the submit and no stale generation is retained.  The sort key is not a
 * submission order.  The first 0x1c bytes of the command are read and kept only when kind
 * bits16..19 are 0, command word 0 bits 0..14 carry the same serial low 15 bits, and command
 * +0x14/+0x18 are 4/0.  The vertex, texture and low-texture identities stay the reviewed
 * ones: tag [draw+0x1d8] must be exactly 0xd7376b18 and the selector must be 1, the value
 * c4fd88 reads through GOT 0x1a3efb4 -> 0x1992628 +4 (the second TGUI/VS-PS_GUI_Texture
 * pass).  The texture object is still required to have vptr 0x19936dc and a nonzero +0xd0
 * equal to draw+0x2054.
 *
 * Matrix and coord.  Both original writer paths into draw+0x18bc are copied: 0xc4eb9c when
 * gui+0x56 bit 0x40 is clear (it applies the z offset) and 0xc3e3b0 when the bit is set (no z
 * offset).  The 64 bytes are the original's current writer copy, not proof that an execution
 * side has been bound to it.  The six CBGUICoord floats at draw+0x18dc are still read only
 * when the original DTI entry + 4 bit 0x4 requests them, and a failed read rejects the whole
 * snapshot rather than publishing a partial one.  Colours, blend state and the UV shader are
 * not derived here.
 *
 * Issue side.  The consumer scope is TLS, bounded to four nested calls and never borrowed
 * from a parent.  At the original LR the renderer's one-frame queue interval is read exactly
 * as the original does at 0xdbea08..0xdbea4c: slot = (u32 [renderer+0x33f4c]) ^
 * (u8 [renderer+0x1f]), only 0 or 1 accepted; queue_begin = [renderer+0x43bb10+slot*4];
 * item count = [renderer+0x43bb18+slot*4]; queue_end = queue_begin + count*8 computed in
 * u64.  An unread, empty or overflowing interval rejects the issue.  The queue is not
 * scanned and the command pointer is not treated as a queue-slot address.  This interval is
 * the original frame's sort input for a future composer; cross-frame ownership is not part
 * of this module.  A TitleGuiIssue reports only the original-semantic candidate: renderer,
 * cmd buffer, command pointer, the seven raw words and their serial low 15 bits,
 * mode/first/count and that interval, plus its own sequence counter.  It carries no
 * recorded-snapshot, GUI or texture association and does not claim a match.  It is not by
 * itself GUI success or a GPU draw.
 *
 * Consumed NVN state.  At the exact 0xdc0150 nvnCommandBufferDrawArrays entry, nvn.c copies
 * the live, guest-identity-checked NvnCmdBuf protocol state into the typed TitleGuiLiveState
 * under g_lock: the current bound program's validated guest pointer, recording and
 * recording_failed, the active attribute count plus all 16 raw packed attribute words, the
 * active stream count plus the four raw stride/divisor pairs this GUI path binds, and the
 * full 64-bit vertex-buffer address/size plus the bind-resolved flag of those four streams.
 * It also resolves the exact stream-0 source chain command+0x10 -> geometry[0] ->
 * bufferRecord+0x20, reads that NVNbuffer guest object's handle word, and, under g_lock,
 * looks it up with buf_of and requires its guest identity to match; only the guest pointers
 * and the checked NvnBuffer.address/size are copied, never a host pointer or opaque handle.
 * No NvnCmdBuf host address, table pointer or handle enters the struct.  The observer is
 * called after the lock is released; a state that cannot be read is reported with
 * state.valid = 0 and the issue candidate is still emitted.  These flags are live protocol
 * observations, not device acceptance.
 *
 * Fixed-function receipt.  The same live copy also carries the small original state objects and
 * the mandatory protocol setters as value-only state: the exact bytes the existing
 * BindBlendState/BindChannelMaskState/BindColorState/BindDepthStencilState/BindPolygonState/
 * BindMultisampleState HLE reads, the named int viewport/scissor of the single setters, and the
 * raw blend-color/alpha-ref/polygon-offset/depth-clamp/stencil-ref/mask/value-mask values.
 * Each feature has its own valid flag; a zero flag means "not bound / not a usable value", never
 * an NVN default.  A non-finite float is still copied raw but its valid flag is 0; an unreadable
 * SetBlendColor array keeps the existing poison, while an out-of-range stencil face stores
 * nothing and does not poison.  Stencil values are front/back independent under the reference
 * face bits 1/2/3.
 * The receipt is a CPU protocol value copy only: it does not imply rasterization, a GXM/NVN
 * object, a GPU bind, a present or device acceptance.  Accepted BeginRecording and a nonempty
 * Call/Copy clear it; a plural SetViewports/SetScissors clears only the viewport/scissor receipt
 * it can overlap (index 0), and the unhandled depth range does not rewrite x/y/w/h.
 *
 * Sampler observation.  The same live NvnCmdBuf copy also carries the current recording's
 * validated sampler-pool identity (guest object, host handle, monotonic generation and
 * parent memory-pool lifetime id) and the exact fragment-stage 1 / index 0 combined
 * NVNtextureHandle.  The pool is accepted only while that same parent memory pool is still
 * live; a null, unreadable or non-live pool clears the identity.  Accepted BeginRecording
 * and a nonempty CallCommands/CopyCommands clear every sampler observation; an empty or
 * non-overlapping BindTextures leaves it untouched.  The combined 32-bit value is not
 * interpreted as a preset, a GXM sampler or a GPU descriptor.  nvnCommandBufferBindSeparateSamplers
 * is not decoded: because its argument ABI is unreviewed and it could replace stage 1 slot 0,
 * the port conservatively clears that one slot's observation rather than retaining a stale
 * value.
 *
 * Sampler receipt.  At the draw the live registration in the same bound pool is found by
 * (pool handle, 12-bit samplerID); its entry revision, active pool generation and parent
 * memory-pool lifetime are revalidated under g_lock and its 64-byte value state is copied
 * field by field into TitleGuiSamplerReceipt.  No sampler-table scan happens per draw: the
 * bind or pool-change observation caches at most one registration index/revision, and the
 * draw either validates that entry or leaves the receipt invalid.  The receipt carries
 * the guest pool pointer, generation, 12-bit id, registered sampler guest pointer, combined
 * handle and typed value state; it never carries a host pointer or the opaque NVNsampler HLE
 * handle.  In title_gui_capture_texture2d()/title_gui_capture_quad_sources() a present
 * receipt is copied only when the raw low-record +0x34 and sampler-record +0x30 words have
 * the exact 20/12-bit widths, their GetTextureHandle formula equals the observed combined
 * handle, and sampler_record+0x38 is exactly the registered sampler guest pointer.  A
 * missing or mismatched receipt leaves source.sampler.valid = 0 and does not fail the
 * existing geometry/uniform receipt.  Valid means the draw-time NVN descriptor value was
 * found; it is not the chosen preset, a real GXM sampler, a GPU bind or a draw.
 *
 * Render-target and acquired-window receipt.  For the exact original SetRenderTargets call
 * (0xdc1200 blx -> LR 0xdc1204) and a live 0xdbe9c8 consumer scope, nvn.c separately records
 * the raw count, colors/views array pointers, depth/depthView and the first view/depthView
 * 0x1C-byte prefixes.  The observation is stored only while cb->recording; accepted
 * BeginRecording, any later SetRenderTargets and nonempty Call/Copy clear that recording
 * observation.  The first color and depth NVNtexture guest +0 handles are resolved with
 * tex_of at the bind and rechecked with the same guest, 64-bit lifetime and live parent
 * memory pool at the draw; only guest metadata is exported.  A separate token is established
 * only by the exact original nvnWindowAcquireTexture (0xa6a2e4 blx -> LR 0xa6a2e8,
 * sync=owner+0x4700 (nonzero), window=owner+0x4740, out=owner+0x46fc) while the capture is
 * installed, and is cleared by other acquires and a matching QueuePresentTexture FREE.  At
 * the draw the owner is renderer+0x34100 from the same consumer scope; the slot/collection/
 * low/window guest reads are a value-only candidate before g_lock, and the token and live
 * NvnWindow ACQUIRED slot are matched under the same final g_lock section as the RT copy.
 * `direct_texture_match` additionally requires that candidate scope and current
 * cb->recording.  The receipt never
 * enables a view, creates GXM state, calls the device or claims a draw/present; a nonempty
 * view can still be refused by the existing HLE and its raw wire values are still reported.
 * The eventual present at 0xdc05cc is not consumed by this module.
 *
 * Texture 2D side.  title_gui_capture_texture2d() is valid only while the issue sink is
 * borrowing the exact TitleGuiIssue pointer it received.  It re-reads that command, follows
 * the live original record/program and root SPK metadata, accepts only the four reviewed
 * GUI Texture 2D variants, and copies their original constant-buffer values into the
 * caller's own TitleGuiTexture2D.  Before publishing, it also requires the exact original
 * source table: [program+0x38] wrapper, and 0xdc17cc adds 8 to that address, so the
 * NVNprogram argument the original passes at 0xdc17d4 is wrapper+8; it must equal the
 * state's program.  The guest word at wrapper+8 itself is the opaque HLE handle, not an
 * identity.  [program+0x3c] live IA table at +0 (16 raw attribute words) and +0x40 (4 raw
 * stride/divisor pairs) must equal the copied NVN state exactly, and the live 16 attribute
 * words must also equal the reviewed IAGUI layout {0x22, 0x18025, 0x20016, 0, ...}; stream 0
 * must be stride 24 / divisor 0 and streams 1..3 must be idle.  The original geometry record command+0x10 must
 * still be the same guest pointer the state resolved at the draw, and must still name the
 * same first-stream buffer record; its stride byte must be 24, its +0x20 must still be the
 * same NVNbuffer guest pointer, [record+0x14] must not exceed that live buffer's checked
 * size, the checked NvnBuffer.address plus [geom+0x14] must equal the captured stream-0
 * BindVertexBuffer address exactly in u64 with no overflow, and [record+0x14] minus
 * [geom+0x14] must equal the captured stream-0 BindVertexBuffer length.  A same-size bind
 * alone is not accepted.  The last binding-record descriptor
 * (0xdc1f9c..0xdc21f0) supplies the actual low/sampler record slots; the low record's vptr
 * must be 0x19914a8, and [low+0x34] / [sampler+0x30] are copied unmodified.  A rejected call
 * leaves the output untouched.  It does not write guest memory, install a hook, create
 * GXM/NVN objects, translate a draw, infer a GXM sampler, unpack a colour, or claim that a
 * live NVN shader bind or GPU draw was verified.  title_gui_capture_quad_sources() applies
 * the same borrow/variant/source proof but returns only TitleGuiConsumedSource, without
 * reading the constant buffers.
 */
#ifndef MHGU_VITA_TITLE_GUI_CAPTURE_H
#define MHGU_VITA_TITLE_GUI_CAPTURE_H

#include <stdbool.h>
#include <stdint.h>

/* The original command body is allocated as 0x20 bytes; only the reviewed first 0x1c bytes
 * are read and checked, because the command ABI ends at command+0x18. */
#define TITLE_GUI_COMMAND_WORDS 7u

/* The original GUI path binds exactly 16 packed attribute words and 4 vertex streams; only
 * those reviewed bounds are carried here. */
#define TITLE_GUI_ATTRIB_COUNT 16u
#define TITLE_GUI_STREAM_COUNT 4u

/* Raw byte counts of the original small state blobs, exactly the spans the existing HLE reads
 * (reference objects.c:683-805 and cmdbuf.c:114-119).  They are object sizes, not a guessed
 * private layout. */
#define TITLE_GUI_BLEND_BYTES 8u
#define TITLE_GUI_CHANNEL_MASK_BYTES 4u
#define TITLE_GUI_COLOR_STATE_BYTES 4u
#define TITLE_GUI_DEPTH_STENCIL_BYTES 8u
#define TITLE_GUI_POLYGON_BYTES 4u
#define TITLE_GUI_MULTISAMPLE_BYTES 0x18u

/* The original 24-byte GUI vertex: x/y/z, packed colour, u/v.  packed_color and the float
 * bit patterns are copied verbatim.  The reviewed IAGUI layout makes packed_color a
 * little-endian R8G8B8A8_UNORM word (low byte R .. high byte A); this header records that
 * static mapping only and does not unpack it. */
typedef struct TitleGuiVertex {
    float x;
    float y;
    float z;
    uint32_t packed_color;
    float u;
    float v;
} TitleGuiVertex;

typedef struct TitleGuiSnapshot {
    uint32_t guest_gui;      /* r0 at 0xc4feb4 */
    uint32_t guest_gui_ctx;  /* r1 at 0xc4feb4 */
    uint32_t guest_draw_ctx; /* [gui_ctx+4], r0 at 0xb3eff4 */
    uint32_t guest_texture;  /* [[gui+0x104]+0x28] */
    uint32_t guest_low_texture; /* [guest_texture+0xd0], nonzero and == draw+0x2054 */
    uint32_t guest_texture_tag; /* [draw_ctx+0x1d8], exactly 0xd7376b18 when published */
    uint32_t guest_vertices; /* ring base + ctx+0x138 offset */
    uint32_t vertex_base;    /* [[[0x1a38eb8]]+0xb0] ring vertex base */
    uint32_t vertex_offset;  /* ctx+0x138 == [gui+0xbc] */
    uint32_t guest_matrix;   /* [draw_ctx+0x18bc]; see matrix_writer */
    uint32_t guest_coord;    /* [draw_ctx+0x18dc] when entry+4 bit 2 is set */
    uint32_t shader_selector; /* (ctx+0x168 >> 8) & 0xff, exactly 1 */
    uint32_t matrix_writer;  /* 0xc4eb9c (z offset) or 0xc3e3b0 (no z offset) */
    uint32_t draw_serial;    /* ctx+0x6c before the original submit */
    uint32_t draw_serial_after; /* ctx+0x6c after; exactly before + 1 */
    uint32_t serial_low;     /* draw_serial & 0x7fff, as the original packs it */
    uint32_t draw_state_raw; /* raw ctx+0x54 before the original submit; not blend */
    uint32_t gui_flags56;    /* raw byte gui+0x56 (bit 0x40 selects the matrix writer) */
    uint32_t queue_base;     /* [ctx+0x3c] before the original submit */
    uint32_t queue_entry;    /* queue_base + old_count*8, the slot written by the submit */
    uint32_t queue_count;    /* ctx+0x40 before the original submit */
    uint32_t queue_count_after; /* ctx+0x40 after; exactly before + 1 */
    uint32_t queue_sort_key; /* queue entry word 0 read after the original submit */
    uint32_t guest_command;  /* queue entry word 1 read after; b3f0fc wrote the body pointer */
    uint32_t command_words[TITLE_GUI_COMMAND_WORDS]; /* first 0x1c bytes after the submit */
    bool has_matrix;         /* [draw+0x18bc] nonzero and all 64 bytes read */
    bool has_coord;          /* DTI entry+4 bit 0x4 set and all 24 bytes read */
    TitleGuiVertex vertices[4];
    float matrix[16];        /* raw 64 bytes, no conversion; current writer copy only */
    float coord[6];          /* raw six floats, no conversion */
    uint32_t sequence;       /* +1 per published snapshot (wraps modulo 2^32) */
} TitleGuiSnapshot;

/* The 64-byte NVNsampler value state, copied field by field from a live registration.  This is
 * a typed value copy only: no host pointer, opaque NVNsampler HLE handle, GPU-compiled
 * descriptor or GXM sampler is present. */
typedef struct TitleGuiSamplerState {
    uint32_t min_filter, mag_filter, wrap[3], compare_mode, compare_func, reduction;
    float lod_min, lod_max, lod_bias, max_aniso;
    uint32_t border[4];
} TitleGuiSamplerState;

/* Optional draw-time sampler receipt.  `valid = 1` only when the current recording had a live,
 * parent-checked sampler pool and the authoritative stage=1/index=0 bind resolved to a live
 * registration in that same pool with a matching generation/entry revision.  The fields are
 * guest values or a by-value state copy; no NVNsampler HLE handle is exported.  `sampler_id`
 * is the 12-bit half of `combined_handle`, whose low 20 bits are the textureID.  A missing or
 * unproven value leaves every field zero and is not by itself a geometry/uniform failure. */
typedef struct TitleGuiSamplerReceipt {
    uint32_t valid;
    uint32_t pool_guest;        /* live NVNsamplerPool guest object */
    uint64_t pool_generation;   /* active pool generation at the draw */
    uint32_t sampler_id;        /* 12-bit samplerID from combined_handle */
    uint32_t sampler_guest;     /* registration's sampler guest pointer */
    uint64_t combined_handle;   /* (textureID & 0xfffff) | ((samplerID & 0xfff) << 20) */
    TitleGuiSamplerState state; /* registered 64-byte value copy */
} TitleGuiSamplerReceipt;

/* The actual number of color targets the original SetRenderTargets call passed; the reviewed
 * title path uses one, but a raw larger value is retained only to show why no direct match is
 * claimed. */
#define TITLE_GUI_RT_COLORS 8u

/* The original NVNtextureView guest object's first 0x1C bytes: setmask@0, the min/num u16
 * levels pair at +0x4/+0x6, the min/num u16 layers pair at +0x8/+0xa, format@+0xC, four
 * swizzle bytes at +0x10..+0x13, depth/stencil mode@+0x14 and target@+0x18, exactly as the
 * nvnTextureViewSet* setters write them.  The reference getters name the second u16 of each
 * pair numLevels/numLayers, not an inclusive maximum.  Only bytes actually read are
 * nonzero-valid. */
#define TITLE_GUI_VIEW_PREFIX_BYTES 0x1Cu

/* Value-only NvnTexture metadata resolved through the guest +0 opaque handle and tex_of at the
 * draw.  No opaque handle, host pointer or table pointer is exported.  `lifetime` is the
 * NvnTexture record id; `guest` is the guest object the handle was read from. */
typedef struct {
    uint32_t valid;
    uint32_t guest;
    uint64_t lifetime;
    uint32_t target, format, flags, width, height, depth, levels, samples;
    uint32_t swizzle[4];
    uint32_t depth_stencil_mode;
} TitleGuiTextureMeta;

/* Wire receipt for the exact original SetRenderTargets call at 0xdc1200 (LR 0xdc1204).
 * `valid` means the raw count/pointers were captured and the arrays needed by that count were
 * read; a nonempty view/depthView can still have valid=1 even though the existing HLE refuses
 * the call and poisons the recording.  `first_view_prefix`/`depth_view_prefix` are the raw
 * 0x1C byte prefixes of the two guest NVNtextureView objects, not decoded values.  `color`
 * and `depth_texture` are live draw-time tex_of results and are independent of the HLE's
 * accept/refuse result.  `direct_texture_match` is 1 only when the acquired-window candidate
 * is in scope, cb->recording is current, n=1 and the complete pointer/lifetime and original
 * acquired-window checks below hold; it is not a view suitability, copy, present or
 * device-acceptance claim. */
typedef struct {
    uint32_t valid;
    uint32_t n;                 /* raw r1 word; only 0..8 is a readable count */
    uint32_t colors;            /* guest pointer to the NVNtexture pointer array */
    uint32_t views;             /* guest pointer to the NVNtextureView pointer array */
    uint32_t depth;             /* guest NVNtexture passed on the stack */
    uint32_t depth_view;        /* guest NVNtextureView passed on the stack */
    uint32_t first_color;       /* colors[0], when n > 0 and the array was read */
    uint32_t first_view;        /* views[0], when n > 0 and the array was read */
    uint32_t first_view_valid;
    uint8_t first_view_prefix[TITLE_GUI_VIEW_PREFIX_BYTES];
    uint32_t depth_view_valid;
    uint8_t depth_view_prefix[TITLE_GUI_VIEW_PREFIX_BYTES];
    TitleGuiTextureMeta color;
    TitleGuiTextureMeta depth_texture;
    uint32_t direct_texture_match;
} TitleGuiRenderTarget;

/* The original acquired-window receipt for the draw.  `acquire_token` is set only by the exact
 * 0xa6a2e4 BLX path (LR 0xa6a2e8; sync=owner+0x4700, nonzero), on a successful
 * nvnWindowAcquireTexture while the capture is installed, and is monotonic within one process
 * lifetime; zero means unavailable.  `owner` is the checked renderer+0x34100 guest value,
 * `window` is owner+0x4740, `slot` is [owner+0x46fc], `low` is the collection entry
 * [owner+0x48c0+4*slot] (with [owner+0x48cc]/[owner+0x48d0] required to equal low/slot),
 * `low_texture` is [low+0x3c] and must have been readable and nonzero for valid=1;
 * `rt_binding_match` is only the equality of that raw guest value with the captured first
 * color.  `texture` is the live NvnWindow slot's initialized texture metadata; the live
 * window must not be pending_clear and its id/lifetime and the texture id must still match
 * the acquisition.  valid=1 is a wire receipt, not draw or device acceptance, and can still
 * be present when recording_failed (e.g. a refused view).  No host pointer or opaque handle
 * is exported. */
typedef struct {
    uint32_t valid;
    uint64_t acquire_token;
    uint32_t owner;
    uint32_t window;
    uint64_t window_lifetime;
    uint32_t slot;
    uint32_t low;
    uint32_t low_texture;
    uint32_t rt_binding_match;
    TitleGuiTextureMeta texture;
} TitleGuiWindowReceipt;

/* Value-only fixed-function state of the current recording.  Each `*_valid` flag is independent
 * and zero means the original did not bind that state in this recording; it is never replaced by
 * an NVN default.  Blend keeps the RT0 record only (blob target byte 0 == 0); its other fields
 * are that blob's srcC/dstC/srcA/dstA/eqC/eqA/advanced bytes.  The title's observed GUI preset is
 * color src5/dst6, alpha src2/dst6, eqC/eqA=1, advanced=0 with a full channel mask; that is static
 * evidence, not a default written by this module, and only ColorState byte 0 bit 0 can make the
 * RT0 blend "known disabled".  Channel mask is the 32-bit word (4 bits per target).  Color state
 * keeps byte 0 (one blend-enable bit per target), byte 1 logic op and byte 2 alpha test.  The
 * depth-stencil, polygon and multisample blobs are kept verbatim as raw bytes.  Viewport/scissor
 * are the named int arguments of the single setters; the plural
 * setters do not decode their arrays.  The protocol fields below are the exact raw setter
 * values; a float field's valid flag is 1 only when every float in that call was finite, and
 * depth_clamp has no value restriction because the original passes a byte XOR 1.  Stencil valid
 * masks use bit 0 = front and bit 1 = back (reference face values 1/2/3); a face outside 1..3
 * stores nothing and does not poison.  There is no guest pointer, host handle, GPU descriptor or
 * GXM state here.  A zero valid flag is unknown, so e.g. blend_valid == 0 must not be read as
 * "blend disabled". */
typedef struct TitleGuiFixedState {
    uint32_t blend_valid;           /* RT0 blend record, blob byte 0 == 0 */
    uint32_t blend_src_color;
    uint32_t blend_dst_color;
    uint32_t blend_src_alpha;
    uint32_t blend_dst_alpha;
    uint32_t blend_eq_color;
    uint32_t blend_eq_alpha;
    uint32_t blend_advanced;

    uint32_t channel_mask_valid;
    uint32_t channel_mask;          /* 4 bits per color target, raw word */

    uint32_t color_valid;
    uint32_t color_blend_enable;    /* byte 0: bit t enables blend on target t */
    uint32_t color_logic_op;        /* byte 1 */
    uint32_t color_alpha_test;      /* byte 2 */

    uint32_t depth_stencil_valid;
    uint8_t depth_stencil[TITLE_GUI_DEPTH_STENCIL_BYTES];

    uint32_t polygon_valid;
    uint8_t polygon[TITLE_GUI_POLYGON_BYTES];

    uint32_t multisample_valid;
    uint8_t multisample[TITLE_GUI_MULTISAMPLE_BYTES];

    uint32_t viewport_valid;
    int32_t viewport_x, viewport_y, viewport_w, viewport_h;

    uint32_t scissor_valid;
    int32_t scissor_x, scissor_y, scissor_w, scissor_h;

    uint32_t blend_color_valid;
    float blend_color[4];           /* exact four raw float arguments */

    uint32_t alpha_ref_valid;
    float alpha_ref;                /* exact raw float argument */

    uint32_t polygon_offset_valid;
    float polygon_offset_factor;
    float polygon_offset_units;
    float polygon_offset_clamp;

    uint32_t depth_clamp_valid;
    uint32_t depth_clamp;           /* raw u32 setter word; any value is representable */

    uint32_t stencil_ref_valid;     /* bit 0 front, bit 1 back */
    uint32_t stencil_ref_front;
    uint32_t stencil_ref_back;
    uint32_t stencil_mask_valid;
    uint32_t stencil_mask_front;
    uint32_t stencil_mask_back;
    uint32_t stencil_value_mask_valid;
    uint32_t stencil_value_mask_front;
    uint32_t stencil_value_mask_back;
} TitleGuiFixedState;

/* Value-only live NVN command-buffer state copied under g_lock at the exact 0xdc0150 draw.
 * `valid` is 1 only when the same guest command buffer was still live and not finalize
 * pending; when it is 0 every command-buffer field below is zero (the process-lifetime device
 * mode values are still reported) and the issue remains only a candidate.  The optional
 * `rt`/`window` sub-receipts keep their own valid flags and may be independently unavailable
 * even when `valid` is 1.  `attrib_words` is live only in [0, attrib_count); `stream_*`,
 * `vb_address`, `vb_size` and `vb_resolved` cover streams 0..3 only, matching the reviewed
 * four-stream GUI bind.  The vb_geometry/vb_record/vb_source/vb_base/vb_source_size source
 * receipt covers stream 0.  `sampler` is the optional registration value receipt; its valid
 * flag is independent of the geometry fields. */
typedef struct TitleGuiLiveState {
    uint32_t valid;
    uint32_t program;          /* validated cb->program guest pointer (the original's
                                * wrapper+8), 0 if unavailable */
    uint32_t recording;        /* cb->recording at the draw, raw 0/1 */
    uint32_t recording_failed; /* cb->recording_failed at the draw, raw 0/1 */
    uint32_t attrib_count;     /* 0..16; 16 is the reviewed GUI bind */
    uint32_t attrib_words[TITLE_GUI_ATTRIB_COUNT];
    uint32_t stream_count;     /* 0..16; 4 is the reviewed GUI bind */
    uint32_t stream_stride[TITLE_GUI_STREAM_COUNT];
    uint32_t stream_divisor[TITLE_GUI_STREAM_COUNT];
    uint64_t vb_address[TITLE_GUI_STREAM_COUNT]; /* complete BindVertexBuffer address */
    uint64_t vb_size[TITLE_GUI_STREAM_COUNT];    /* complete BindVertexBuffer size */
    uint32_t vb_resolved[TITLE_GUI_STREAM_COUNT]; /* full span was readable at bind */
    /* Stream-0 source identity resolved from the same draw's command+0x10 -> geometry[0]
     * -> bufferRecord+0x20 chain.  vb_geometry, vb_record and vb_source are raw guest
     * pointers; vb_base/vb_source_size are the matching live NvnBuffer.address/size read
     * under g_lock.  No NvnBuffer host pointer or opaque handle is copied. */
    uint32_t vb_geometry;      /* [command+0x10], the geometry record at the draw */
    uint32_t vb_record;        /* [vb_geometry+0], the first-stream buffer record */
    uint32_t vb_source;        /* [vb_record+0x20], the NVNbuffer guest pointer */
    uint64_t vb_base;          /* checked NvnBuffer.address at the draw */
    uint64_t vb_source_size;   /* checked NvnBuffer.size at the draw */
    TitleGuiSamplerReceipt sampler; /* optional registration value; valid=0 when unavailable */
    /* The two receipts below are value copies.  `rt` is copied under g_lock from the current
     * recording; `window` uses guest owner-field reads performed by a value-only candidate
     * before that lock and is resolved against the live window/texture tables under the same
     * final g_lock.  Their valid flags are independent of the geometry/sampler/uniform
     * acceptance above. */
    TitleGuiRenderTarget rt;
    TitleGuiWindowReceipt window;
    /* Fixed-function value receipt from the same recording; every sub-valid flag is independent.
     * `window_origin_mode`/`depth_mode` are the process-lifetime raw device words and their
     * `*_set` flags say whether the original setter ran; no off-by-one conversion is applied. */
    TitleGuiFixedState fixed;
    uint32_t window_origin_mode;
    uint32_t window_origin_mode_set;
    uint32_t depth_mode;
    uint32_t depth_mode_set;
} TitleGuiLiveState;

/* A consumer-side candidate observation of the original draw command.  It is emitted on the
 * consuming host thread from the reviewed LR only; it is not matched to a snapshot and is
 * not evidence of GUI success or a GPU draw. */
typedef struct TitleGuiIssue {
    uint32_t renderer;       /* r0 at 0xdbe9c8 */
    uint32_t cmd_buffer;     /* [renderer+0x94] captured before the original consumer ran */
    uint32_t command;        /* r11 or r4 as selected by the preceding bind site */
    uint32_t mode;           /* r1 at 0xdc014c */
    uint32_t first;          /* DrawArrays 0 or indexed strip first vertex */
    uint32_t count;          /* DrawArrays 4 or indexed strip index count */
    uint32_t command_words[TITLE_GUI_COMMAND_WORDS]; /* re-read at consumption */
    uint32_t serial_low;     /* command word 0 bits 0..14 */
    uint32_t queue_begin;    /* [renderer+0x43bb10+slot*4], original one-frame queue base */
    uint32_t queue_end;      /* queue_begin + item_count*8, computed in u64; nonempty */
    TitleGuiLiveState state; /* copied under g_lock at nvnCommandBufferDrawArrays; never a pointer */
    uint32_t sequence;       /* +1 per emitted issue (wraps modulo 2^32) */
} TitleGuiIssue;

/* The UV interpretation of the original PS_GUI_Texture variant.  These are the only three
 * modes the reviewed GUI evidence covers. */
#define TITLE_GUI_UV_BASIC 0u
#define TITLE_GUI_UV_WRAP 1u
#define TITLE_GUI_UV_CLAMP 2u

/* The immutable original source receipt for one consumed GUI quad.  Every field is a raw
 * guest value or a checked copy: no host pointer, NvnCmdBuf address, GXM sampler or colour
 * unpack is present.  It is produced only from the exact borrowed TitleGuiIssue and the
 * live original record/IA/geometry chain; failure leaves it untouched. */
typedef struct TitleGuiConsumedSource {
    uint32_t program_index;    /* reviewed SPK index: 3688, 2952, 2550 or 4035 */
    uint32_t wrapper;          /* [spk_program+0x38], live original wrapper */
    uint32_t nvn_program;      /* wrapper+8, must equal issue->state.program */
    uint32_t ia;               /* [spk_program+0x3c], live original IA table */
    uint32_t attrib_count;     /* exactly 16 */
    uint32_t attrib_words[TITLE_GUI_ATTRIB_COUNT]; /* raw IA+0; exact IAGUI layout */
    uint32_t stream_count;     /* exactly 4 */
    uint32_t stream_stride[TITLE_GUI_STREAM_COUNT]; /* raw IA+0x40 pairs */
    uint32_t stream_divisor[TITLE_GUI_STREAM_COUNT];
    uint64_t stream0_address;  /* captured BindVertexBuffer address at the original draw */
    uint64_t stream0_size;     /* [buffer_record+0x14] - [geom+0x14], equals the captured size */
    uint32_t stream0_resolved; /* captured bind-resolved flag */
    uint32_t geom;             /* command+0x10 original geometry record */
    uint32_t buffer_record;    /* [geom+0], first-stream owner; must equal state.vb_record */
    uint32_t geom_stride;      /* byte geom+0x10, exactly 24 */
    uint32_t geom_offset;      /* [geom+0x14] */
    uint32_t buffer_size;      /* [buffer_record+0x14] */
    uint32_t buffer_source;    /* [buffer_record+0x20], nonzero; must equal state.vb_source */
    uint32_t record;           /* [command+0xc], actual SPK binding record */
    uint32_t texture_group_word; /* last descriptor w0: low index / sampler index */
    uint32_t low_index;        /* texture_group_word >> 16, checked < program+0x44 */
    uint32_t sampler_index;    /* (texture_group_word >> 6) & 1023, checked < +0x44 */
    uint32_t low_record;       /* [record+0xc+4*low_index], actual binding slot */
    uint32_t sampler_record;   /* [record+0xc+4*sampler_index], actual binding slot */
    uint32_t low_id;           /* [low_record+0x34], unmodified */
    uint32_t sampler_id;       /* [sampler_record+0x30], unmodified */
    TitleGuiSamplerReceipt sampler; /* optional: raw id/formula/guest proof plus typed value */
    TitleGuiVertex vertices[4]; /* exact 96 bytes at stream0_address; no unpacking */
} TitleGuiConsumedSource;

/* An owned, value-only copy of the original GUI Texture 2D constants.  It is produced only
 * by title_gui_capture_texture2d() from the exact live issue; it is not a draw, a GPU
 * binding, or a texture record.  The uniform fields keep their original meaning; `source`
 * is the separately proven immutable source receipt for the same issue. */
typedef struct TitleGuiTexture2D {
    uint32_t program_id;    /* reviewed SPK program index: 3688, 2952, 2550 or 4035 */
    uint32_t uv_mode;       /* TITLE_GUI_UV_BASIC / WRAP / CLAMP */
    float matrix[16];       /* CBGUIMatrix fGUIMatrix, all 64 original bytes */
    float world[4];         /* CBGUIGlobal fGUIWMatrix first 16 bytes */
    float proj[4];          /* CBViewProjection bytes +0x118,+0x11c,+0x128,+0x12c */
    float inv_size[2];      /* CBGUICoord +0x10,+0x14 */
    float uv_rect[4];       /* CBGUICoord +0x0,+0x4,+0x8,+0xc: lo_u,lo_v,hi_u,hi_v */
    float scale[4];         /* CBGUIColor fGUIColorScale; unity when no colour variant */
    float ambient[4];       /* CBGUIColor fGUIAmbientColor; zero when no colour variant */
    TitleGuiConsumedSource source; /* raw consumed IA/geometry/low/sampler/vertex receipt */
} TitleGuiTexture2D;

/* Called on the original submit's host thread, after the original returned.  Must not write
 * guest memory.  The snapshot and its pointers are borrowed only for the callback. */
typedef void (*TitleGuiCaptureSink)(void *user, const TitleGuiSnapshot *snapshot);

/* Called on the consuming host thread when the original LR's candidate command and queue
 * interval were read.  Must not write guest memory.  The issue is borrowed only for the
 * callback. */
typedef void (*TitleGuiIssueSink)(void *user, const TitleGuiIssue *issue);

/* One-shot installation: verify the original instruction words, require all four entries to
 * be recompiled functions with no existing hook, register the detours, then install all four
 * hooks or roll back the ones already installed.  Both sinks may be NULL; they share user.
 * Intended to run before guest threads exist. */
bool title_gui_capture_install(TitleGuiCaptureSink sink, TitleGuiIssueSink issue_sink, void *user);

/* Replace the snapshot sink (and the shared user).  The issue sink is left unchanged. */
void title_gui_capture_set_sink(TitleGuiCaptureSink sink, void *user);

/* Replace the issue sink without changing the shared user. */
void title_gui_capture_set_issue_sink(TitleGuiIssueSink issue_sink);

/* Returns the renderer and command buffer of the current exact 0xdbe9c8 consumer scope.  It is
 * available only on that consumer's thread and only between the reviewed entry and return; the
 * exact 0xdc0150/0xdc1204 LR checks stay in nvn.c.  No guest memory is read and no lock is
 * taken.  Returns false when no reviewed consumer scope is live. */
bool title_gui_capture_current_consumer(uint32_t *renderer, uint32_t *cmd_buffer);

bool title_gui_capture_installed(void);

/* Consume the current scope's bind once at LR 0xdc0150. Zero on a missing or
 * mismatched origin. Called before resolving the vertex buffer from command+0x10. */
uint32_t title_gui_capture_take_draw_command(uint32_t cmd_buffer, uint32_t sp,
                                             uint32_t r4, uint32_t r11);

/* Called only from the nvnCommandBufferDrawArrays HLE when its guest LR is exactly 0xdc0150.
 * Arguments are guest cmd buffer, mode, first, count, the resolved command pointer and
 * the value-only live state that nvn.c copied under g_lock (NULL/valid=0 when unavailable).
 * This function only reads guest memory and reports that candidate; it never matches it to a
 * snapshot, never writes guest memory and never changes the caller's return value or
 * counters.  A missing state does not suppress the candidate issue. */
void title_gui_capture_observe_draw_arrays(uint32_t cmd_buffer, uint32_t mode, uint32_t first,
                                           uint32_t count, uint32_t command,
                                           const TitleGuiLiveState *state, uint64_t sampled);

/* DrawElementsBaseVertex, u16 strip. Reuse the same live SPK/IA/texture
 * validation. first is the resolved first vertex, count is the index count. */
#define TITLE_GUI_STRIP_MAX_QUADS 384u
void title_gui_capture_indexed_strip(uint32_t cmd_buffer, uint32_t body, uint32_t count,
                                     uint64_t address, uint32_t base, const TitleGuiLiveState *state);

/* Called only synchronously from inside the issue sink, passing the exact TitleGuiIssue
 * pointer that sink received.  Rejects a copied or stale issue, an unknown key/program, a
 * non-reviewed NVN state, a non-recording/failed/stale command buffer, and every other
 * original GUI path.  It also requires the live [program+0x38]/+0x3c source table, the
 * command+0x10 geometry record, the exact IAGUI 16-word IA layout and the last descriptor's
 * low/sampler slots to match the copied state and the reviewed stream-0 layout.  The optional
 * sampler sub-receipt is copied only when the raw low/sampler words reproduce the observed
 * combined handle under GetTextureHandle's exact 20/12-bit formula and sampler_record+0x38
 * is the registered sampler guest pointer; otherwise sampler.valid stays 0 and the geometry
 * and uniform result is unchanged.  On success writes a complete own-value copy (uniform
 * fields plus the raw source sub-receipt) to *out; on failure *out is untouched.  Never
 * writes guest memory, never retains a pointer after the sink returns, and is not a draw or
 * GPU-bind claim. */
bool title_gui_capture_texture2d(const TitleGuiIssue *issue, TitleGuiTexture2D *out);

/* Same borrow and variant proof as title_gui_capture_texture2d(), but returns only the
 * immutable source receipt.  It does not read the constant buffers, does not depend on the
 * uniform values, and leaves *out untouched on every refusal.  It is optional: the same
 * receipt is embedded in TitleGuiTexture2D.source. */
bool title_gui_capture_quad_sources(const TitleGuiIssue *issue, TitleGuiConsumedSource *out);

/* Round-3 bounded diagnostic (observation only): print every nonzero gate-1 sub-check
 * refusal counter and the total.  No state change, no guest reads, no predicate feeds
 * on it.  Called from title_gui_present's frame-loss dump. */
void title_gui_capture_dump_refusals(void);

/* Round-3 bounded diagnostic (observation only): the last guest read this unit attempted, the
 * value it produced, and the derived SPK program index.  Called at the exact gate-1 refusal. */
void title_gui_capture_dump_last_read(void);

#endif /* MHGU_VITA_TITLE_GUI_CAPTURE_H */
